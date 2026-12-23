#!/usr/bin/env python3
"""Codec firmware for the video drivers. debian/build.sh puts the files from video/firmware into the image.

firmware.py <directory with ve1.bin and ve2.bin> <output directory>     from the factory system of YOUR NAS
firmware.py --download <output directory>                                newer versions, downloaded from Banana Pi

The factory files are on partition 19 (the factory /system), in vendor/modules. On running Debian:
  mount -o ro /dev/sdX19 /mnt; ./firmware.py /mnt/vendor/modules /usr/lib/firmware; umount /mnt
Without mounting, from a partition backup: debugfs -R "dump /vendor/modules/ve1.bin ve1.bin" p19.img

--download takes the files from the public Android 7 source tree of the Banana Pi BPI-W2, a board with the sister chip RTD1296:
  https://github.com/BPI-SINOVOIP/BPI-1296-Android7   (the exact commit is in URL below, the checksums in DOWNLOADS)
"""
import hashlib, os, pathlib, struct, sys, urllib.request
URL = os.environ.get('FIRMWARE_URL', 'https://raw.githubusercontent.com/BPI-SINOVOIP/BPI-1296-Android7/d377aa6e73ed42f125603961da0f009604c0754e/android/device/realtek/kylin/common/prebuilt/vendor/modules/')
DOWNLOADS = {'ve1.bin': 'aa467528e3d3bfb9527d3bdd48974a54057ce9459403afdcfd0ef39b86bca143', 've2.bin': '8f8dfa5e7d38dbf86a6de197f956ec3ecf78cc11c30e2a0bb77c2447baa083f2'}
TESTED = {'16fa93397e917899': 'factory version', '8caa0f1aaa8f1546': 'Banana Pi Android 7 version', '83c88f8ee857d1c6': 'Banana Pi Android 6 version', '1685dfe972cf9348': 'factory version', '8f8dfa5e7d38dbf8': 'Banana Pi version'}

if len(sys.argv) != 3: sys.exit(__doc__)
out = pathlib.Path(sys.argv[2])
if not out.is_dir(): sys.exit(f'STOP: no directory {out}')
if sys.argv[1] == '--download':
    files = {}
    for name, checksum in DOWNLOADS.items():
        try:
            with urllib.request.urlopen(URL + name, timeout=30) as r: files[name] = r.read(4 << 20)
        except OSError as e: sys.exit(f'STOP: cannot download {name}: {e}')
        if hashlib.sha256(files[name]).hexdigest() != checksum: sys.exit(f'STOP: {name}: wrong checksum, nothing was written')
else:
    z = pathlib.Path(sys.argv[1])
    try: files = {n: (z / n).read_bytes() for n in DOWNLOADS}
    except OSError as e: sys.exit(f'STOP: {e}')
# ve1.bin is text: 16-bit words in hexadecimal. The coda driver wants them in binary, little endian.
try: ve1 = b''.join(struct.pack('<H', int(w, 16)) for w in files['ve1.bin'].split())
except (ValueError, struct.error): sys.exit('STOP: ve1.bin is not the text file that was expected')
for name, data in (('v4l-coda980-rtd1295.bin', ve1), ('wave410-rtd1295.bin', files['ve2.bin'])):
    about = TESTED.get(hashlib.sha256(data).hexdigest()[:16])
    if not about: print(f'WARNING: {name}: not one of the firmware versions that were tested')
    tmp = out / (name + '.new'); tmp.write_bytes(data); tmp.replace(out / name); print(name, len(data), 'B', about or '')
