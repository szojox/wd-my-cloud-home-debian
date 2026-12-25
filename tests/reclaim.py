#!/usr/bin/env python3
"""Tests installer/reclaim-android, update-kernel and install-empty --system on image files, with the power cut at every step. Needs root, Linux, about 1 GB in /dev/shm for each job.

reclaim.py [-j jobs] [text]      all tests, or only those with this text in their names
Each test disk has the factory partitions, Android in slot A and a small Debian in slot B and on partition 23. The scripts run in their own
mount namespace with partition 23 as /, so they see what they see on the NAS. A start goes through tests/bootloader.py (slot, checksums) and
then through the decisions of installer/init-disk. "Power cut": the scripts are killed right before a command that writes, or in the middle of dd.
"""
import concurrent.futures as cf, contextlib, fcntl, gzip, hashlib, itertools, os, pathlib, re, shutil, signal, struct, subprocess, sys, tempfile, time, zlib
HERE = pathlib.Path(__file__).resolve().parent; INST = HERE.parent / 'installer'; sys.path[:0] = [str(HERE), str(INST)]
import bootloader, gpt
bootloader.print = lambda *a, **k: None     # redirect_stdout is not for threads
SHM = pathlib.Path(tempfile.mkdtemp(prefix='reclaim-', dir='/dev/shm')); SECTORS = 32_000_000; ANDROID = b'ANDROID KERNEL' * 1000
WRITERS = 'dd rsync mkfs.ext4 e2label resize2fs e2fsck umount losetup sync'.split()
def sh(*a, **k): return subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True, **k).stdout.strip()
LOCKS = {}     # udev leaves a locked disk alone. Otherwise it reads the partitions again after every write, and they vanish for a moment
def unlock(d):
    if d in LOCKS: os.close(LOCKS.pop(d))
@contextlib.contextmanager
def loop(img, dev=None):
    d = dev or sh('losetup', '-f', '--show', '-P', img)
    if dev: sh('losetup', '-P', dev, img)
    try:
        LOCKS[d] = os.open(d, os.O_RDONLY); fcntl.flock(LOCKS[d], fcntl.LOCK_EX); good = 0; end = time.time() + 30; again = time.time() + 2
        while os.path.getsize(img) == SECTORS * 512 and good < 6:
            good = good + 1 if all(os.path.exists(f'{d}p{p}') for p in (1, 18, 23, 24)) else 0; time.sleep(.04); now = time.time(); assert now < end, f'{d}: the partitions do not appear'
            if not good and now > again: again = now + 2; subprocess.run(['blockdev', '--rereadpt', d], capture_output=True)
        yield d
    finally: unlock(d); subprocess.run(['losetup', '-d', d])
@contextlib.contextmanager
def mounted(dev, *opt):
    m = tempfile.mkdtemp(dir=SHM); sh('mount', *opt, dev, m)
    try: yield pathlib.Path(m)
    finally: sh('bash', '-c', 'for i in $(seq 1 40); do umount "$0" && exit 0; sleep .1; done; exit 1', m); os.rmdir(m)

def cpio(files):
    out = b''
    for n, d in [*files.items(), ('TRAILER!!!', b'')]:
        n = n.encode() + b'\0'; h = b'070701' + b''.join(b'%08X' % x for x in (0, 0o100755, 0, 0, 1, 0, len(d), 0, 0, 0, 0, len(n), 0)) + n
        out += h + bytes(-len(h) % 4) + d + bytes(-len(d) % 4)
    return out + bytes(-len(out) % 512)
def uncpio(b):     # also several archives in a row, a later file wins: as the kernel does it
    f, o = {}, 0
    while o < len(b):
        if b[o] == 0: o += 4; continue
        assert b[o:o + 6] == b'070701', 'initramfs format'; v = [int(b[o + 6 + i * 8:o + 14 + i * 8], 16) for i in range(13)]; n = b[o + 110:o + 109 + v[11]].decode(); o += 110 + v[11]; o += -o % 4
        if n != 'TRAILER!!!': f[n.removeprefix('./')] = b[o:o + v[6]]
        o += v[6]; o += -o % 4
    return f
def kernel(version):
    d = bytearray(os.urandom(200_000) + version.encode() + bytes(300_000)); struct.pack_into('<QQ', d, 8, 0x200000, len(d)); d[56:60] = b'ARMd'; return gzip.compress(bytes(d), 9, mtime=0)

def tree(root):
    for d in 'bin sbin lib lib64'.split(): (root / d).symlink_to('usr/' + d)
    for d in 'usr/lib/systemd usr/local/lib/nas etc dev proc sys run tmp srv/data var/lib var/log root/installer mnt home boot'.split(): (root / d).mkdir(parents=True)
    (root / 'usr/lib/systemd/systemd').write_text('x'); (root / 'usr/lib/systemd/systemd').chmod(0o755)
    (root / 'etc/fstab').write_text('LABEL=nas-root / ext4 noatime 0 1\n'); (root / 'etc/machine-id').write_text('0123456789abcdef\n'); shutil.copy(INST / 'common.sh', root / 'usr/local/lib/nas')
    for f in ('reclaim-android', 'common.sh', 'slotb.py', 'gpt.py', 'keep-debian', 'update-kernel', 'install-empty'): shutil.copy(INST / f, root / 'root/installer'); (root / 'root/installer' / f).chmod(0o755)
    for i in range(40): (root / f'home/{i}').write_bytes(os.urandom(300_000)); os.chown(root / f'home/{i}', 1000 + i, 100)
    os.link(root / 'home/1', root / 'home/hardlink'); os.setxattr(root / 'home/2', 'user.x', b'y'); os.mknod(root / 'home/node', 0o600 | 0o020000, os.makedev(1, 3))
def manifest(root):
    s = {}
    for p in sorted(root.rglob('*')):
        r = str(p.relative_to(root))
        if r.startswith(('lost+found', 'etc/alternatives', 'var/log', 'var/lib/nas-slot', 'usr/local/lib/nas')): continue
        st = p.lstat(); s[r] = (st.st_mode, st.st_uid, st.st_gid, st.st_nlink if p.is_file() else 0, hashlib.md5(p.read_bytes()).hexdigest() if p.is_file() and not p.is_symlink() else '')
    return s

def kernel_package(p, initrd, version):     # what kernel-package.sh makes, as far as update-kernel looks at it
    p.mkdir(); (p / 'VERSION').write_text('9.9.9-test\n'); (p / 'kernel-b.img').write_bytes(kernel(version)); (p / 'dtb-b.img').write_bytes(os.urandom(30000)); (p / 'initramfs-disk.img').write_bytes(gzip.compress(initrd + cpio({'./etc/new': b'x'}), 9, mtime=0).ljust(4 << 20, b'\0'))
    (p / 'm/lib/modules/9.9.9-test').mkdir(parents=True); (p / 'm/lib/modules/9.9.9-test/modules.dep').write_text(''); sh('tar', '-C', p / 'm', '-czf', p / 'modules.tgz', 'lib'); shutil.rmtree(p / 'm')
    for f in ('config', 'System.map'): (p / f'{f}-9.9.9-test').write_text('x')
    (p / 'SHA256SUMS').write_text(sh('bash', '-c', 'cd "$0" && sha256sum *', p) + '\n')
def make_base():
    img = SHM / 'base.img'; img.touch(); os.truncate(img, SECTORS * 512); a, b = gpt.gpt(SECTORS); w = SHM / 'w'; w.mkdir()
    with open(img, 'r+b') as f: f.write(a); f.seek((SECTORS - 1) * 512); f.write(b)
    initrd = cpio({'./init': (INST / 'init-disk').read_bytes(), './etc/rescue': b'x'})
    (w / 'kernel-b.img').write_bytes(kernel(open('/proc/version').read())); (w / 'dtb-b.img').write_bytes(os.urandom(30843)); (w / 'initramfs-disk.img').write_bytes(gzip.compress(initrd, 9, mtime=0).ljust(4 << 20, b'\0'))
    # a factory boot table: four areas, GOLD entries, slot A, unused slot B entries, audio firmware
    t = bytearray(8192); t[:8] = b'VERONA__'; struct.pack_into('<IIIII', t, 0xc, 1, 0, 0x400, 0xc0, 0x160); fs = {2: (2, ANDROID), 4: (5, os.urandom(9999)), 6: (3, os.urandom(1 << 20)), 7: (7, os.urandom(900_000))}; first = dict(enumerate((s for _, s in gpt.LAYOUT), 1))
    for i, k in enumerate((0x1f, 0x20, 0x21, 0x22, 0x25, 2, 3, 4, 5, 6, 7)):
        o = 0xe0 + i * 32; t[o] = k; t[o + 1] = 0x80
        if k in fs: n, d = fs[k]; struct.pack_into('<IIIII', t, o + 6, 0x1000000 * k, first[n] * 512, len(d), 0, sum(d) & 0xffffffff)
        elif k in (3, 5): struct.pack_into('<II', t, o + 6, 0, {3: 200704, 5: 133120}[k] * 512)
    struct.pack_into('<I', t, 8, sum(t[12:0x20 + 0xc0 + 0x160]) & 0xffffffff); (w / 'p1.img').write_bytes(t)
    for k, (n, d) in fs.items(): (w / f'p{n}.img').write_bytes(d)
    sh('python3', INST / 'slotb.py', w, w, w)
    with loop(img) as L:
        for n, f in ((1, 'fw_table-b.bin'), (2, 'p2'), (3, 'p3'), (5, 'p5'), (7, 'p7'), (4, 'initramfs-disk'), (6, 'dtb-b'), (8, 'kernel-b')): (pathlib.Path(f'{L}p{n}')).write_bytes((w / (f if '.' in f else f + '.img')).read_bytes())
        sh('mkfs.vfat', '-F', 32, '-s', 1, L + 'p18')
        with mounted(L + 'p18') as m: (m / 'bootConfig').write_bytes(b'2:B:1:;\n')
        for p in (19, 20, 21, 22): sh('mkfs.ext4', '-q', '-F', f'{L}p{p}')
        sh('mkfs.ext4', '-q', '-F', '-L', 'nas-root', '-m', 1, '-O', '^orphan_file', L + 'p23'); sh('mkfs.ext4', '-q', '-F', L + 'p24')
        with mounted(L + 'p23') as m: tree(m); man = manifest(m)
        with mounted(L + 'p24') as m: (m / 'photo').write_bytes(os.urandom(5_000_000))
    kernel_package(w / 'pkg', initrd, open('/proc/version').read() + 'NEW')
    stick = SHM / 'stick.img'; stick.touch(); os.truncate(stick, 100 << 20); sh('mkfs.ext4', '-q', '-F', stick)
    with loop(stick) as L:
        with mounted(L) as m:
            tree(m); (m / 'var/log/ram-journal').mkdir(); i = m / 'root/installer'
            for f in (w / 'pkg').iterdir(): shutil.copy(f, i)
            (i / 'initramfs-a.img').write_bytes(gzip.compress(cpio({'./init': (INST / 'init-disk').read_bytes(), './etc/slot': b'A\n'}), 9, mtime=0).ljust(4 << 20, b'\0'))
            (i / 'SHA256SUMS').write_text(sh('bash', '-c', 'cd "$0" && sha256sum *.img *.py', i) + '\n'); global STICK_MAN; STICK_MAN = manifest(m)
    return img, stick, man
def digest(img, *ranges):     # only what is not zero: the images are mostly holes
    h = hashlib.md5(); f = os.open(img, os.O_RDONLY)
    for start_, end in ranges:
        o = start_
        while o < end:
            try: o = max(o, os.lseek(f, o, os.SEEK_DATA) & -4096)
            except OSError: break
            stop = min(end, os.lseek(f, o, os.SEEK_HOLE))
            while o < stop:
                b = os.pread(f, min(4096, end - o), o)
                if b.strip(b'\0'): h.update(b'%d ' % o + b)
                o += 4096
    os.close(f); return h.hexdigest()
P23, P24, P24_END, END = 9609216 * 512, 13803520 * 512, (SECTORS - 4) * 512, SECTORS * 512
def outside(img): return digest(img, (0, P23), (P24, END))     # everything except partition 23: mounting the system there changes it anyway

WRAP = '''#!/bin/bash
n=$(($(cat /run/w/count)+1)); echo $n > /run/w/count; echo "$n @N@ $*" >> /run/w/commands; [ $n != "$(cat /run/w/stop)" ] || { [ "$(cat /run/w/torn)" != 1 ] || { a=(); for x; do case "$x" in if=/tmp/*|if=*.img) head -c $(($(stat -c %s "${x#if=}")/2)) "${x#if=}" > /tmp/torn; x=if=/tmp/torn;; esac; a+=("$x"); done; @R@ "${a[@]}"; }; touch /run/w/cut; sleep 1000; }
exec @R@ "$@"'''
INNER = r'''set -e; R=$1; ROOT=$2; W=$3; shift 3; mount --make-rprivate /; mount $ROOT $R; touch $W/mounted; for d in usr lib64 dev sys; do [ ! -d /$d ] || [ -L /$d ] || mount --rbind /$d $R/$d; done; mount -t proc proc $R/proc; mount -t tmpfs t $R/run; mount -t tmpfs t $R/tmp
mkdir $R/run/w $R/run/old; mount --bind $W $R/run/w; mkdir -p $R/etc/alternatives; mount --bind /etc/alternatives $R/etc/alternatives; cd $R; pivot_root . run/old; umount -l /run/old; export PATH=/run/w/bin:/usr/sbin:/usr/bin; cd /; exec "$@"'''
def run(img, *cmd, stop=0, torn=0, stick=None, before=''):
    """-> (exit code or None after a power cut, output, commands)"""
    w = pathlib.Path(tempfile.mkdtemp(dir=SHM)); (w / 'bin').mkdir(); r = pathlib.Path(tempfile.mkdtemp(dir=SHM))
    for n, v in (('count', 0), ('stop', stop), ('torn', torn), ('commands', '')): (w / n).write_text(str(v))
    for n in WRITERS: (w / 'bin' / n).write_text(WRAP.replace('@N@', n).replace('@R@', shutil.which(n)))
    (w / 'bin/systemctl').write_text('#!/bin/sh\n[ "$1" = reboot ] || [ "$*" = "is-active -q ssh" ]\n'); (w / 'bin/ip').write_text('#!/bin/sh\necho inet\n')
    for f in (w / 'bin').iterdir(): f.chmod(0o755)
    with contextlib.ExitStack() as s:
        if stick:     # each run has its own stick. On the NAS the stick's system is always /dev/loop0, here it only says so
            own = w / 'stick.img'; sh('cp', '--sparse=always', stick, own); s.callback(own.unlink); root = s.enter_context(loop(own))
            before = 'findmnt() { [ "$*" = "-no SOURCE /" ] && echo /dev/loop0 || /usr/bin/findmnt "$@"; }; export -f findmnt; ' + before
        L = s.enter_context(loop(img)); root = root if stick else L + 'p23'
        e = dict(os.environ, TEST_DISK=L + 'p', TEST_WHOLE_DISK=L); out = open(w / 'out', 'w+')
        p = subprocess.Popen(['unshare', '-mpf', '--kill-child', 'bash', '-c', INNER, '-', r, root, w, 'bash', '-c', before + ' "$@"', '-', *cmd], env=e, stdout=out, stderr=out, stdin=subprocess.DEVNULL)
        while p.poll() is None and not (w / 'cut').exists():
            if L in LOCKS and (w / 'mounted').exists(): unlock(L)     # partition 23 is in use now, or the script takes the lock itself
            time.sleep(.02)
        cut = p.poll() is None
        if cut: p.kill()
        p.wait()
        if cut:     # the loop device inside the disk, which the script had no time to detach
            time.sleep(.2)
            for x in sh('losetup', '-ln', '-O', 'NAME,BACK-FILE').splitlines():
                if x.split()[1].rsplit('/')[-1] == os.path.basename(L): subprocess.run(['losetup', '-d', x.split()[0]])
        out.seek(0); return None if cut else p.returncode, out.read(), (w / 'commands').read_text().splitlines()

def start(img, up=True, man=None):
    """One power-on. up=False: the power goes off before boot-ok. -> 'A'/'B' for Debian from that slot, ANDROID, RESCUE or USB"""
    try:
        with open(img, 'rb') as f: slot, bc, (k, _, i) = bootloader.start(f)
    except AssertionError as e: return f'USB ({e})'
    if k == ANDROID: return 'ANDROID'
    f = uncpio(zlib.decompress(i, 31)); assert b'no-android' in f['init'] and f.get('etc/slot', b'B\n').strip().decode() == slot
    with loop(img) as L:
        with mounted(L + 'p18') as m: (m / 'bootConfig').write_bytes(b'2:A:1:;\n' if (m / 'no-android').exists() else b'0:F:0:;\n')
        if subprocess.run(['blkid', '-p', '-s', 'LABEL', '-o', 'value', L + 'p23'], capture_output=True, text=True).stdout.strip() != 'nas-root': return 'RESCUE'
        assert subprocess.run(['e2fsck', '-p', L + 'p23'], capture_output=True).returncode < 2
        with mounted(L + 'p23') as m: x = manifest(m); want = man or MAN; diff = {k for k in {**want, **x} if want.get(k) != x.get(k) and not (man and k == 'etc/machine-id')}; assert not diff, f'files changed: {diff}'
        if up:
            with mounted(L + 'p18') as m: (m / 'bootConfig').write_bytes(b'2:B:1:;\n')
    return slot
TOOL = '/root/installer/reclaim-android'
def data(img):
    return digest(img, (P24, P24_END))     # the last sector holds the backup header of the partition table
def idle_upgrades():     # Debian always has an idle process with this name. It must not stop step 2
    with copy(STAGE[1]) as img: c, o, _ = run(img, TOOL, '--yes', before='mkdir -p /var/lib/dpkg; touch /var/lib/dpkg/lock-frontend; cp /usr/bin/sleep /tmp/unattended-upgr; /tmp/unattended-upgr 999 &'); assert c == 0 and 'Step 2 of 3 DONE' in o, o
def finished(img):
    c, o, _ = run(img, TOOL); assert c == 0 and 'Nothing left to do' in o, o
    a, b = gpt.gpt(SECTORS, True)
    with open(img, 'rb') as f: assert f.read(len(a)) == a; f.seek((SECTORS - 1) * 512); assert f.read(512) == b
    with loop(img) as L:
        assert subprocess.run(['e2fsck', '-fn', L + 'p23'], capture_output=True).returncode == 0; x = sh('dumpe2fs', '-h', L + 'p23'); assert int(re.search(r'Block count: +(\d+)', x)[1]) * 4096 > 6.2e9
    assert data(img) == DATA, 'DATA PARTITION CHANGED'
    assert [start(img, False), start(img, False), start(img, False)] == ['B', 'A', 'A'] and start(img) == 'A' and start(img) == 'B'      # power cuts in a row: always Debian
def to_the_end(img):
    for _ in range(4):
        c, o, _ = run(img, TOOL, '--yes'); assert c == 0, o; assert start(img) == 'B'
        if 'Nothing left to do' in o: return finished(img)
    raise AssertionError('does not end: ' + o)
@contextlib.contextmanager
def copy(src):
    f = SHM / f'd{time.time_ns()}.img'; sh('cp', '--sparse=always', src, f)
    try: yield f
    finally: f.unlink()

def cut(stage, n, torn, stick=None):
    with copy(STAGE[stage]) as img:
        c, o, k = run(img, TOOL, '--yes', stop=n, torn=torn, stick=stick)
        assert c is None, f'not cut: {o}'; what = k[-1][:75]
        # until step 1 is complete a second power cut, during the next start, still leads to Android. Afterwards any number of them is harmless
        want = 'B' if stage == 0 else 'BAA'; got = [start(img, stage == 0 or i == 2) for i in range(len(want))]; assert got == list(want), f'{what}: after the power cut starts {got}'
        if stage: assert start(img) == 'B'
        assert data(img) == DATA; to_the_end(img); return what
def refuses(name, text, stage=0, before='', change=None, args=(TOOL, '--yes'), stick=None):
    with copy(STAGE[stage]) as img:
        if change:
            with loop(img) as L: change(L)
        h = outside(img); c, o, _ = run(img, *args, before=before, stick=stick); assert c not in (0, None) and text in o, f'{name}: {c} {o}'
        assert outside(img) == h, f'{name}: something was written'

# --- update-kernel on a disk without Android. Partition 24 is mounted, the modules go to a tmpfs, never to the PC's own /usr
UK = '''mount -t tmpfs t /usr/local; mkdir -p /usr/local/lib/nas; cp /root/installer/common.sh /usr/local/lib/nas/; mount -t tmpfs t /usr/lib/modules; mount -t tmpfs t /boot; mount ${TEST_DISK}24 /srv/data; cd /srv/data/system/pkg;'''
def with_package(img, old):     # the package, and the partitions 1, 4, 6, 8 of the disk "old" as the previous kernel
    with loop(old) as L: saved = {p: pathlib.Path(f'{L}p{p}').read_bytes() for p in (1, 4, 6, 8)}
    with loop(img) as L, mounted(L + 'p24') as m:
        s = m / 'system'; s.mkdir(exist_ok=True); shutil.copytree(SHM / 'w/pkg', s / 'pkg', dirs_exist_ok=True); c = s / 'previous-kernel'; c.mkdir(exist_ok=True)
        for f in ('update-kernel', 'slotb.py'): shutil.copy(INST / f, s / 'pkg'); (s / 'pkg' / f).chmod(0o755)
        for p, d in saved.items(): (c / f'p{p}.img').write_bytes(d)
        (c / 'SHA256SUMS').write_text(sh('bash', '-c', 'cd "$0" && sha256sum p*.img', c) + '\n')
def slot_kernel(img, slot):
    with loop(img) as L: return hashlib.md5(pathlib.Path(f"{L}p{dict(A=2, B=8)[slot]}").read_bytes()).hexdigest()
def each(f, n, jobs=3):     # f(1) ... f(n)
    with cf.ThreadPoolExecutor(jobs) as ex: list(ex.map(f, range(1, n + 1)))
    return f'{n} power cuts'
def kernel_update(*args):     # the whole way and then with the power cut at each command. Slot A must start whatever happens
    with copy(STAGE[3]) as img:
        with_package(img, BASE); a, b = slot_kernel(img, 'A'), slot_kernel(img, 'B'); full = SHM / f'u{time.time_ns()}.img'; sh('cp', '--sparse=always', img, full)
        try:
            c, o, k = run(full, './update-kernel', *args, before=UK); assert c == 0, o
            assert slot_kernel(full, 'A') == a and (slot_kernel(full, 'B') == b) == (args == ('--rollback',)), 'wrong kernel'
            assert [start(full, False), start(full, False), start(full, False)] == ['B', 'A', 'A'] and start(full) == 'A' and start(full) == 'B'
        finally: full.unlink()
        def one(n):
            with copy(img) as x:
                c, o, kk = run(x, './update-kernel', *args, stop=n, torn=1, before=UK); assert c is None, o
                got = [start(x, False), start(x, False)]; assert got in (['B', 'A'], ['A', 'A']), f'{kk[-1][:80]}: {got}'
                c, o, _ = run(x, './update-kernel', *args, before=UK); assert c == 0, f'{kk[-1][:80]}: again: {o}'; assert start(x) == 'B'
                if args != ('--rollback',):     # the repeated update must not have replaced the last good kernel
                    c, o, _ = run(x, './update-kernel', '--rollback', before=UK); assert c == 0 and slot_kernel(x, 'B') == b, f'{kk[-1][:80]}: rollback: {o}'; assert start(x) == 'B'
        return each(one, len(k))
def reinstall():     # install-empty --system: whenever it is interrupted, the same command works again and the data stays
    e = 'export TEST_SERIAL=SER1;'; tool = '/root/installer/install-empty'
    with copy(STAGE[3]) as img:
        c, o, _ = run(img, tool, stick=STICK, before=e); assert c == 0 and 'KEEP the data' in o, o
        with copy(img) as x: c, o, k = run(x, tool, '--system', 'SER1', stick=STICK, before=e); assert c == 0, o; assert start(x, man=STICK_MAN) == 'B' and data(x) == DATA
        def one(n):
            with copy(img) as x:
                c, o, kk = run(x, tool, '--system', 'SER1', stick=STICK, stop=n, torn=1, before=e); assert c is None, o
                c, o, _ = run(x, tool, '--system', 'SER1', stick=STICK, before=e); assert c == 0, f'{kk[-1][:80]}: again: {o}'; assert start(x, man=STICK_MAN) == 'B' and start(x, man=STICK_MAN) == 'B' and data(x) == DATA
        return each(one, len(k), 4)

if __name__ == '__main__':
    jobs = int(sys.argv[sys.argv.index('-j') + 1]) if '-j' in sys.argv else 4; t0 = time.time(); bad = 0
    try:
        BASE, STICK, MAN = make_base(); STAGE = [BASE]; DATA = data(BASE); assert start(BASE) == 'B'; sys.stdout.reconfigure(line_buffering=True); print(f'test disk ready, {time.time()-t0:.0f} s')
        h = outside(BASE); c, o, _ = run(BASE, TOOL); assert c == 0 and 'CHECK OK, nothing written' in o and outside(BASE) == h, o
        counts = []
        for i in range(3):     # the normal way, one step at a time
            f = SHM / f'stage{i+1}.img'; sh('cp', '--sparse=always', STAGE[-1], f); c, o, k = run(f, TOOL, '--yes'); assert c == 0, o; print(f'--- step {i+1}\n{o.strip()}'); counts.append(k); assert start(f) == 'B'; STAGE.append(f)
        finished(STAGE[3]); print(f'normal way: OK, {time.time()-t0:.0f} s')
        tests = [(f'power cut, step {s+1}', cut, s, n, torn) for s in range(3) for n, k in enumerate(counts[s], 1) for torn in ([0, 1] if ' dd if=/tmp/' in k and not re.search(r'fw_table|gpt-start', k) else [0])]
        no = 'Stopped with an error'
        tests += [('refuses: ' + n, refuses, n, *a) for n, *a in (
            ('running from slot A', 'spare slot A', 0, 'mount -t tmpfs t /mnt; cat() { [ "$1" != /dev/.nas-slot ] && /usr/bin/cat "$@" || echo A; }; export -f cat;'),
            ('Android partition mounted', 'partition 21 is mounted', 0, 'mount -o ro ${TEST_DISK}21 /mnt;'),
            ('boot-ok not finished', 'slot B is not selected', 0, '', lambda L: boot_config(L, b'0:F:0:;\n')),
            ('another kernel in slot B', 'not the one running now', 0, 'echo Linux version 9.9.9 > /tmp/v; mount --bind /tmp/v /proc/version;'),
            ('unknown partition table', 'neither the factory one nor ours', 0, '', lambda L: subprocess.run(['dd', 'if=/dev/urandom', f'of={L}', 'bs=1', 'seek=440', 'count=4', 'conv=notrunc,fsync'], capture_output=True)),
            ('packages being installed', 'packages are being installed', 1, '''mkdir -p /var/lib/dpkg; python3 -c 'import fcntl,time; f=open("/var/lib/dpkg/lock-frontend","w"); fcntl.lockf(f,fcntl.LOCK_EX); time.sleep(99)' & while [ ! -e /var/lib/dpkg/lock-frontend ]; do sleep .1; done; sleep 1;'''),
            ('Android partition in fstab', 'is in /etc/fstab', 0, 'echo "${TEST_DISK}19 /mnt ext4 ro 0 0" >> /etc/fstab;'))]
        tests += [('unattended-upgrades is idle', idle_upgrades), ('kernel update without Android', kernel_update, '-', '--yes'), ('rollback to a kernel saved before Android was removed', kernel_update, '--rollback')]
        def boot_config(L, x):
            with mounted(L + 'p18') as m: (m / 'bootConfig').write_bytes(x)
        def stick_all():
            with copy(BASE) as img:
                c, o, k = run(img, TOOL, '--yes', stick=STICK); assert c == 0 and 'Nothing left to do' in o, o; assert start(img) == 'B'; finished(img); return k
        def stick_repair():
            with copy(STAGE[3]) as img:
                a, b = gpt.gpt(SECTORS)
                with open(img, 'r+b') as f: f.write(a)
                s = start(img); assert s == 'RESCUE', s; c, o, _ = run(img, TOOL, '--yes', stick=STICK); assert c == 0 and 'REPAIRED' in o, o; assert start(img) == 'B'; finished(img)
        def spare_returns():
            with copy(STAGE[3]) as img:
                assert start(img, False) == 'B' and start(img, False) == 'A'; b = 'cat() { [ "$1" != /dev/.nas-slot ] && /usr/bin/cat "$@" || echo A; }; export -f cat; mount --bind /root/installer /usr/local/lib/nas 2>/dev/null || { mount -t tmpfs t /usr/local; mkdir -p /usr/local/lib/nas; cp /root/installer/common.sh /usr/local/lib/nas/; };'
                for i in range(4):
                    c, o, _ = run(img, '/root/installer/keep-debian', before=b); assert c == 0 and (f'{i+1} of 3' in o if i < 3 else 'failed 3 times' in o), o
                    s = start(img, False); assert s == ('B' if i < 3 else 'A'), s
        tests = [('Reinstall Debian, interrupted and repeated', reinstall)] + tests + [('from the stick, all steps', stick_all), ('from the stick, factory partition table put back', stick_repair), ('spare slot returns to slot B, 3 times at most', spare_returns)]
        only = sys.argv[-1] if len(sys.argv) in (2, 4) else ''; tests = [t for t in tests if only in t[0]]; done = len(tests)
        with cf.ThreadPoolExecutor(jobs) as ex:
            fs = {ex.submit(f, *a): (n, a) for n, f, *a in tests}
            for r in cf.as_completed(fs):
                n, a = fs[r]
                try: x = r.result(); print('OK  ', n, x or '')
                except Exception as e: bad += 1; print('BAD ', n, a[:3], type(e).__name__, str(e)[-900:])
        print(f'{done} tests, {bad} bad, {time.time()-t0:.0f} s')
    finally: shutil.rmtree(SHM, ignore_errors=True)
    sys.exit(bool(bad))
