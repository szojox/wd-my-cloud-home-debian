#!/usr/bin/env python3
"""The partition table that this boot loader creates itself (its "rtkgpt gen V3"), byte for byte.

gpt.py <disk size in 512-byte sectors> <output directory>      writes gpt-start.bin (sectors 0-33) and gpt-end.bin (last sector)

It must be exactly this one: when the boot loader finds neither a boot table nor a USB stick, it writes this layout to the
disk without asking. With an identical layout that changes nothing. All values, including the identifiers, are constants
from its code, so every factory disk has the same ones. The backup header points at sector 2, just like the factory one.
"""
import pathlib, struct, sys, uuid, zlib
TYPE = uuid.UUID('ebd0a0a2-b9e5-4433-87c0-68b6b72699c7').bytes_le
PART = bytes.fromhex('4ea9e43a590b75a6fbb11e1a925051')        # + partition index = identifier of the partition
DISK = bytes.fromhex('77af4b9d6642b43d36fb5053740139e2')
LAYOUT = [('FW_TABLE', 34), ('KERNEL_A', 2048), ('ROOTFS_A', 67584), ('ROOTFS_B', 133120), ('FDT_A', 198656), ('FDT_B', 200704),
         ('AFW_A', 202752), ('KERNEL_B', 210944), ('ROOTFS_GOLD', 276480), ('FDT_GOLD', 342016), ('AFW_B', 344064), ('BOOTCODE32', 352256),
         ('BOOTCODE64', 354304), ('BL31', 356352), ('BL32', 358400), ('KERNEL_GOLD', 360448), ('AFW_GOLD', 425984), ('CONFIG', 434176),
         ('SYSTEM_A', 499712), ('SYSTEM_B', 2138112), ('CACHE', 3776512), ('DATA', 5414912), ('SWAP', 9609216), ('DISKVOLUME1', 13803520)]
MBR = bytes(440) + bytes.fromhex('05dd8206' '0000' '00000200eeffffff01000000ffffffff') + bytes(48) + b'\x55\xaa'

def gpt(sectors):
    last = sectors - 5
    if last <= LAYOUT[-1][1]: raise ValueError('the disk is too small')
    entries = b''
    for i, (name, start) in enumerate(LAYOUT):
        end = LAYOUT[i + 1][1] - 1 if i + 1 < len(LAYOUT) else last
        entries += struct.pack('<16s15sBQQQ72s', TYPE, PART, i, start, end, 0, name.encode('utf-16le'))
    entries = entries.ljust(128 * 128, b'\0')
    def header(here, other):
        h = lambda crc: struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, crc, 0, here, other, 34, last, DISK, 2, 128, 128, zlib.crc32(entries))
        return h(zlib.crc32(h(0))).ljust(512, b'\0')
    return MBR + header(1, sectors - 1) + entries, header(sectors - 1, 1)

if __name__ == '__main__':
    if len(sys.argv) != 3: sys.exit(__doc__)
    p, k = gpt(int(sys.argv[1])); out = pathlib.Path(sys.argv[2])
    (out / 'gpt-start.bin').write_bytes(p); (out / 'gpt-end.bin').write_bytes(k)
