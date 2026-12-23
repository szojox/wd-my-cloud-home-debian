# cec.py: takes a CEC address and calls the TV. With no cable the right answer is "nobody answered" (status 0x24)
import fcntl, struct, os, time, glob
def ioc(d, n, s): return (d << 30) | (s << 16) | (ord('a') << 8) | n
f = os.open(glob.glob('/dev/cec*')[0], os.O_RDWR)
b = bytearray(76); fcntl.ioctl(f, ioc(3, 0, 76), b); print('driver', bytes(b[:32]).split(b'\0')[0].decode(), 'caps', hex(struct.unpack_from('I', b, 68)[0]))
fcntl.ioctl(f, ioc(1, 2, 2), struct.pack('H', 0x1000)); print('address set')
la = bytearray(92)
struct.pack_into('HBBII', la, 4, 0, 5, 1, 0xFFFFFFFF, 0); la[16:19] = b'nas'; la[31] = 4; la[35] = 3; la[39] = 0x10   # one playback device
t = time.time()
try: fcntl.ioctl(f, ioc(3, 4, 92), la); print('address taken:', la[0], f'after {(time.time()-t)*1000:.0f} ms')
except OSError as e: print('address:', e)
for to in (0, 5):
    m = bytearray(56); struct.pack_into('II', m, 16, 1, 0); m[32] = la[0] << 4 | to
    t = time.time()
    try: fcntl.ioctl(f, ioc(3, 5, 56), m); print('to', to, 'time', f'{(time.time()-t)*1000:.0f} ms', 'tx_status', hex(m[50]), 'arbitration/nobody/low/error', list(m[51:55]))
    except OSError as e: print(e)
