#!/usr/bin/env python3
"""Tests of the JPEG codec, to run on the NAS. Standard library only.

jpeg.py enc <raw pictures> <width> <height> <NV12|YU12|NV16|422P|NV24|GREY> <out.mjpg> [quality] [restart interval]
jpeg.py dec <pictures.mjpg> <NV12|...> <out.raw>       every picture has the same size; the raw file has no padding
"""
import ctypes, fcntl, mmap, os, select, struct, sys, time, glob
PIX, BUF = 208, 88
S_FMT, REQBUFS, QUERYBUF, QBUF, DQBUF, STREAMON, S_CTRL = (0xc0d05605, 0xc0145608, 0xc0585609, 0xc058560f, 0xc0585611, 0x40045612, 0xc008561c)
CHROMA = {'NV12': (2, 2, 1), 'YU12': (2, 2, 0), 'NV16': (2, 1, 1), '422P': (2, 1, 0), 'NV24': (1, 1, 1), 'GREY': (0, 0, 0)}
def device(name): return next('/dev/' + p.split('/')[4] for p in glob.glob('/sys/class/video4linux/*/name') if open(p).read().strip() == name)
def fmt(f, typ, w, h, cc, size=0):
    b = bytearray(PIX); struct.pack_into('<IxxxxIIIIII', b, 0, typ, w, h, struct.unpack('<I', cc.encode())[0], 1, 0, size); fcntl.ioctl(f, S_FMT, b); return struct.unpack_from('<IIIIII', b, 8)
def bufs(f, typ, n):
    b = bytearray(struct.pack('<IIIIBxxx', n, typ, 1, 0, 0)); fcntl.ioctl(f, REQBUFS, b); o = []
    for i in range(struct.unpack_from('<I', b)[0]):
        q = bytearray(BUF); struct.pack_into('<II', q, 0, i, typ); struct.pack_into('<I', q, 60, 1); fcntl.ioctl(f, QUERYBUF, q); off, = struct.unpack_from('<I', q, 64); n, = struct.unpack_from('<I', q, 72); o.append(mmap.mmap(f, n, offset=off))
    return o
def q(f, typ, i, used=0): b = bytearray(BUF); struct.pack_into('<IIII', b, 0, i, typ, used, 0); struct.pack_into('<I', b, 60, 1); fcntl.ioctl(f, QBUF, b)
def dq(f, typ): b = bytearray(BUF); struct.pack_into('<II', b, 0, 0, typ); struct.pack_into('<I', b, 60, 1); fcntl.ioctl(f, DQBUF, b); return struct.unpack_from('<IIII', b, 0)
def rows(w, h, cc, stride, ah):
    """(offset, bytes) of every row in the driver's layout"""
    cw, ch, inter = CHROMA[cc]; o = [(y * stride, w) for y in range(h)]
    if cw:
        cs = stride // cw * (2 if inter else 1); cb = (w + cw - 1) // cw * (2 if inter else 1); cr = (h + ch - 1) // ch
        for p in range(1 if inter else 2): o += [(stride * ah + p * cs * (ah // ch) + y * cs, cb) for y in range(cr)]
    return o
def run(f, m_out, m_cap, inputs, put, take):
    for t in (2, 1): fcntl.ioctl(f, STREAMON, struct.pack('<i', t))
    t0 = time.time(); times = []
    for d in inputs:
        n = put(m_out[0], d); t = time.time(); q(f, 1, 0, 0); q(f, 2, 0, n)
        if not select.select([f], [], [], 5)[0]: sys.exit('STOP: no answer in 5 s')
        r = dq(f, 1); dq(f, 2); times.append(time.time() - t)
        if r[3] & 0x40 or not r[2]: sys.exit(f'STOP: picture {len(times)}: the unit reports an error')
        take(m_cap[0], r[2])
    print(f'{len(times)} pictures, {sum(times) / len(times) * 1000:.1f} ms each in the unit')
if len(sys.argv) < 5: sys.exit(__doc__)
if sys.argv[1] == 'enc':
    src, w, h, cc, out = sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), sys.argv[5], sys.argv[6]; f = os.open(device('rtd1295-jpeg-encoder'), os.O_RDWR)
    for k, v in zip((0x009d0903, 0x009d0902), sys.argv[7:]): fcntl.ioctl(f, S_CTRL, struct.pack('<Ii', k, int(v)))
    _, _, _, _, stride, size = fmt(f, 2, w, h, cc); fmt(f, 1, w, h, 'JPEG', w * h * 2 + 8192); a = 16 if CHROMA[cc][1] == 2 else 8; layout = rows(w, h, cc, stride, -(-h // a) * a); n = sum(x[1] for x in layout)
    d = open(src, 'rb').read(); g = open(out, 'wb')
    def put(m, x):
        p = 0
        for off, l in layout: m[off:off + l] = x[p:p + l]; p += l
        return size
    run(f, bufs(f, 2, 1), bufs(f, 1, 1), [d[i:i + n] for i in range(0, len(d) - n + 1, n)], put, lambda m, l: g.write(m[:l]))
else:
    d = open(sys.argv[2], 'rb').read(); cc = sys.argv[3]; g = open(sys.argv[4], 'wb'); f = os.open(device('rtd1295-jpeg-decoder'), os.O_RDWR)
    p = [i for i in range(len(d) - 3) if d[i:i + 3] == b'\xff\xd8\xff' and (i == 0 or d[max(0, i - 64):i].rstrip(b'\0').endswith(b'\xff\xd9'))] + [len(d)]; pics = [d[a:b] for a, b in zip(p, p[1:])]; i = 2
    while d[i + 1] not in (0xc0, 0xc1, 0xc2): i += 2 + struct.unpack_from('>H', d, i + 2)[0]
    h, w = struct.unpack_from('>HH', d, i + 5); fmt(f, 2, w, h, 'JPEG', max(map(len, pics)) + 4096); m_out = bufs(f, 2, 1)
    m_out[0][:len(pics[0])] = pics[0]; q(f, 2, 0, len(pics[0])); fcntl.ioctl(f, STREAMON, struct.pack('<i', 2)); fcntl.ioctl(f, 0x40045613, struct.pack('<i', 2))   # the driver reads the header
    _, _, got, _, stride, size = fmt(f, 1, w, h, cc); assert struct.pack('<I', got).decode() == cc, 'the picture has other colours'
    a = 16 if CHROMA[cc][1] == 2 else 8; layout = rows(w, h, cc, stride, -(-h // a) * a)
    def put(m, x): m[:len(x)] = x; return len(x)
    run(f, m_out, bufs(f, 1, 1), pics, put, lambda m, l: g.write(b''.join(m[o:o + n] for o, n in layout)))
