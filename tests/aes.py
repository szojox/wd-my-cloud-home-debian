# aes.py: hardware AES (rtd1295-mcp) against the processor: same results, and the speed
import os, socket, time
def alg(name, key, op, iv, data, step=65536):
    a = socket.socket(socket.AF_ALG, socket.SOCK_SEQPACKET, 0); a.bind(('skcipher', name)); a.setsockopt(socket.SOL_ALG, socket.ALG_SET_KEY, key)
    c, _ = a.accept(); out = bytearray(); kw = {'iv': iv} if iv else {}
    for i in range(0, len(data), step):
        p = data[i:i + step]; more = socket.MSG_MORE if i + step < len(data) else 0
        if i == 0: c.sendmsg_afalg([p], op=op, flags=more, **kw)
        else: c.sendall(p, more)
        n = len(p)
        while n: b = c.recv(n); out += b; n -= len(b)
    c.close(); a.close(); return bytes(out)
E_, D_ = socket.ALG_OP_ENCRYPT, socket.ALG_OP_DECRYPT; bad = 0; k = 0
for size in (16, 32, 48, 4096, 4112, 65520, 65536, 65552, 200000 // 16 * 16, 1 << 20):
    for i in range(6):
        key, iv, d = os.urandom(16), os.urandom(16), os.urandom(size)
        for hw, sw, v in (('rtd1295-ecb-aes', 'ecb(aes)', None), ('rtd1295-cbc-aes', 'cbc(aes)', iv)):
            x = alg(sw, key, E_, v, d); k += 2
            bad += alg(hw, key, E_, v, d) != x; bad += alg(hw, key, D_, v, x) != d
print(f'{k} comparisons, {bad} wrong')
d = os.urandom(32 << 20); key = iv = bytes(range(16))
for n in ('rtd1295-cbc-aes', 'cbc(aes)'):
    t = time.time(); c0 = time.process_time(); alg(n, key, E_, iv, d); print(n, f'{32 / (time.time() - t):.0f} MB/s, processor {time.process_time() - c0:.2f} s')
