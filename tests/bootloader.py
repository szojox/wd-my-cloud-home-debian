#!/usr/bin/env python3
"""Starts a disk image the way the boot loader does (logic read from its code), without the hardware.

bootloader.py <disk image or device> [directory]     prints which slot starts; with a directory also writes kernel, dtb, initramfs there

SATA -> partition 18 of the GPT -> FAT32 file bootConfig -> slot -> boot table in sector 34 -> files with checksums.
When anything is wrong it prints "USB": the real one then starts from the stick, and without a stick writes its own partition table.
"""
import pathlib, struct, sys, zlib
u16 = lambda b, o: struct.unpack_from('<H', b, o)[0]
u32 = lambda b, o: struct.unpack_from('<I', b, o)[0]

def reader(f):
    def r(sector, count): f.seek(sector * 512); return f.read(count * 512)
    return r

def partition18(r):
    h = r(1, 1); assert h[:8] == b'EFI PART', 'no GPT'; assert zlib.crc32(h[:16] + bytes(4) + h[20:92]) == u32(h, 16), 'GPT header checksum'
    e = r(2, 32); assert zlib.crc32(e) == u32(h, 88), 'GPT entries checksum'; return struct.unpack_from('<Q', e, 17 * 128 + 32)[0]

def fat32(r, p, name):
    b = r(p, 1); assert u16(b, 11) == 512 and u16(b, 22) == 0 and b[82:87] == b'FAT32', 'not FAT32'
    spc, reserved, fats, size = b[13], u16(b, 14), b[16], u32(b, 36); data = p + reserved + fats * size
    def chain(k):
        w = b''
        while 2 <= k < 0x0ffffff8: w += r(data + (k - 2) * spc, spc); k = u32(r(p + reserved + k * 4 // 512, 1), k * 4 % 512) & 0x0fffffff
        return w
    directory, long_name = chain(u32(b, 44)), ''
    for o in range(0, len(directory), 32):
        x = directory[o:o + 32]
        if x[0] == 0: break
        if x[0] == 0xe5: long_name = ''; continue
        if x[11] == 15: long_name = (x[1:11] + x[14:26] + x[28:32]).decode('utf-16le').split('\0')[0].rstrip('\uffff') + ('' if x[0] & 0x40 else long_name); continue
        if long_name == name: return chain(u16(x, 26) | u16(x, 20) << 16)[:u32(x, 28)]
        long_name = ''
    return None

def start(f, cbr='A'):
    """-> (slot, bootConfig, {type: data}); cbr = the slot remembered in the SPI environment"""
    r = reader(f)
    try: bc = fat32(r, partition18(r), 'bootConfig')
    except AssertionError as e: bc = None; print('bootConfig:', e)
    state = nbr = bna = None
    if bc and len(bc) == 8:
        a = bc.decode().split(':')
        if len(a) == 4 and a[3][:1] == ';': state, nbr, bna = int(a[0]), a[1], int(a[2])
    assert state not in (1, 3, 5), 'a state that writes to SPI or needs GOLD'
    slot = nbr if state == 2 and 1 <= bna <= 5 and nbr in 'AB' else cbr
    t = r(34, 0x22 - 0x20 + 14); assert t[:8] == b'VERONA__', 'no boot table'; pl, fl = u32(t, 0x18), u32(t, 0x1c)
    assert t[0xc] == 1 and sum(t[12:0x20 + pl + fl]) & 0xffffffff == u32(t, 8), 'boot table checksum'
    kinds, files = {'A': (2, 4, 6, 7), 'B': (0x2b, 3, 5, 0x2c)}[slot], {}
    for o in range(0x20 + pl, 0x20 + pl + fl, 32):
        ty = t[o]; addr, off, size, _, sc = struct.unpack_from('<5I', t, o + 6)
        if ty not in kinds or not addr: continue
        assert off % 512 == 0; d = r(off // 512, (size + 511) // 512)[:size]; assert sum(d) & 0xffffffff == sc, f'checksum of file type {ty:#x}'; files[ty] = d
    assert set(kinds[:3]) <= set(files), 'the slot is not complete'; return slot, bc, [files[x] for x in kinds[:3]]

if __name__ == '__main__':
    if len(sys.argv) not in (2, 3): sys.exit(__doc__)
    with open(sys.argv[1], 'rb') as f:
        try: slot, bc, files = start(f)
        except AssertionError as e: print('USB:', e); sys.exit(3)
    print(f'slot {slot}, bootConfig {bc!r}, kernel {len(files[0])} B, DTB {len(files[1])} B, initramfs {len(files[2])} B')
    if len(sys.argv) == 3: [(pathlib.Path(sys.argv[2]) / n).write_bytes(d) for n, d in zip(('kernel', 'dtb', 'initramfs'), files)]
