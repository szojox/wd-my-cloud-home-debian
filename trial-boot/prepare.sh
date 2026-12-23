#!/bin/bash
# Files for a trial boot of a new kernel without writing to the disk: output/trial-boot. See docs/06-trial-boot.md
# prepare.sh <tree of the kernel running on the NAS NOW>   (default: the same as the new one)
. "$(dirname "$0")/../environment.sh"; RUNNING=${1:-$KERNEL}; O=$OUTPUT/trial-boot; M=$BUILD_DIR/trial-boot; R=$BUILD_DIR/initramfs-trial-boot; rm -rf "$O" "$M" "$R"; mkdir -p "$O" "$M"
cp "$REPO"/trial-boot/{trial.c,Makefile} "$M/"; make -s -C "$RUNNING" M="$M" modules; cp "$M/trial.ko" "$O/"
for p in load wdt; do aarch64-linux-gnu-gcc -O2 -static -o "$O/$p" "$REPO/trial-boot/$p.c"; done
gzip -dc "$OUTPUT/slot-b/kernel-b.img" > "$O/Image"
# the disk's initramfs, but it leaves bootConfig alone and starts the watchdog for 150 s
cp -a "$BUILD_DIR/initramfs-disk" "$R"; echo B > "$R/etc/slot"; cp "$O/wdt" "$R/bin/wdt"
python3 - "$R/init" <<'P'
import sys
p=sys.argv[1]; d=open(p).read()
def r(a,b):
    global d; assert d.count(a)==1,a; d=d.replace(a,b)
r("""if [ -f /mnt/bootConfig ]; then printf '%s\\n' "$W" | dd of=/mnt/bootConfig conv=notrunc 2>/dev/null; sync; say "bootConfig: $(cat /mnt/bootConfig)"; fi;""",'say "TRIAL, bootConfig unchanged: $(cat /mnt/bootConfig)";')
r('mount -t vfat -o sync','mount -t vfat -o ro'); r('insmod /lib/modules/phy-rtk-sata.ko','say "$(/bin/wdt 150 2>&1)"\ninsmod /lib/modules/phy-rtk-sata.ko'); open(p,'w').write(d)
P
(cd "$R" && find . -print0 | sort -z | cpio --null -o -H newc -R 0:0 --quiet | gzip -9n) > "$O/initrd"; [ "$(stat -c %s "$O/initrd")" -le 4194304 ] || die "initramfs too large"; truncate -s 4194304 "$O/initrd"
echo "cpu_ops: 0x$(awk '$3=="cpu_ops"{print $1}' "$RUNNING/System.map")   get_cpu_ops: $(awk '$3=="get_cpu_ops"{print $1}' "$RUNNING/System.map")" | tee "$O/ADDRESSES"; ls -l "$O"
