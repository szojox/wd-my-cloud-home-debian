#!/bin/bash
# Boot files: USB stick (output/usb-stick) and disk slot B (output/slot-b)
. "$(dirname "$0")/../environment.sh"; need aarch64-linux-gnu-gcc cpio gzip python3 curl make
[ -f "$SSH_KEY" ] && grep -qE '^(ssh-|ecdsa-|sk-)' "$SSH_KEY" || die "$SSH_KEY: a PUBLIC key is needed"
P=$OUTPUT/usb-stick; B=$OUTPUT/slot-b; R=$BUILD_DIR/initramfs; DB=dropbear-2025.89; rm -rf "$P" "$B" "$R" "$R-disk"; mkdir -p "$P" "$B"
if [ ! -x "$BUILD_DIR/$DB/dropbearmulti" ]; then ( cd "$BUILD_DIR"
  curl -fsSLo $DB.tar.bz2 https://matt.ucc.asn.au/dropbear/releases/$DB.tar.bz2; echo "0d1f7ca711cfc336dc8a85e672cab9cfd8223a02fe2da0a4a7aeb58c9e113634  $DB.tar.bz2" | sha256sum -c --quiet
  tar xjf $DB.tar.bz2; cd $DB; cp "$REPO/usb-stick/dropbear-localoptions.h" localoptions.h
  ./configure -q --host=aarch64-linux-gnu --enable-static --disable-zlib --enable-bundled-libtom --disable-lastlog --disable-utmp --disable-utmpx --disable-wtmp --disable-wtmpx --disable-harden
  make -s -j"$JOBS" PROGRAMS="dropbear dropbearkey scp" MULTI=1 STATIC=1 >/dev/null; aarch64-linux-gnu-strip dropbearmulti ); fi
# common base: busybox from the symops tree, key-only SSH, LED, disk and USB modules
cp -a "$KERNEL/initramfs" "$R"; rm -f "$R/sbin/mdadm" "$R"/lib/aarch64-linux-gnu/libudev*
mkdir -p "$R"/{etc/dropbear,root/.ssh,lib/modules,bin,sbin}
install -m755 "$BUILD_DIR/$DB/dropbearmulti" "$R/sbin/dropbearmulti"; ln -sf dropbearmulti "$R/sbin/dropbear"; ln -sf /sbin/dropbearmulti "$R/bin/dropbearkey"; ln -sf /sbin/dropbearmulti "$R/bin/scp"
echo 'root:*:0:0:root:/root:/bin/sh' > "$R/etc/passwd"; echo 'root:x:0:' > "$R/etc/group"; echo /bin/sh > "$R/etc/shells"; cp "$SSH_KEY" "$R/root/.ssh/authorized_keys"
echo "RESCUE_ADDRESS=$RESCUE_ADDRESS" > "$R/etc/rescue"
for m in drivers/usb/storage/usb-storage.ko drivers/usb/storage/uas.ko drivers/phy/realtek/phy-rtk-sata.ko; do cp "$KERNEL/$m" "$R/lib/modules/"; aarch64-linux-gnu-strip --strip-debug "$R/lib/modules/$(basename $m)"; done
install -m755 "$REPO/debian/overlay/usr/local/bin/led" "$R/bin/led"; install -m755 "$REPO/usb-stick/disk-on" "$R/bin/disk-on"; printf '#!/bin/sh\nsync; echo b > /proc/sysrq-trigger\n' > "$R/bin/reboot-now"; chmod 755 "$R/bin/reboot-now"
cp -a "$R" "$R-disk"; install -m755 "$REPO/usb-stick/init" "$R/init"; install -m755 "$REPO/installer/init-disk" "$R-disk/init"
pack() { (cd "$1" && find . -print0 | sort -z | cpio --null -o -H newc -R 0:0 --quiet | gzip -9n) > "$2"; s=$(stat -c %s "$2"); [ "$s" -le 4194304 ] || die "initramfs too large: $s B"; truncate -s 4194304 "$2"; }
pack "$R" "$P/rescue.root.sata.cpio.gz_pad.img"; pack "$R-disk" "$B/initramfs-disk.img"
echo A > "$R-disk/etc/slot"; pack "$R-disk" "$B/initramfs-a.img"     # spare slot, only for disks without Android
cp "$KERNEL/arch/arm64/boot/dts/realtek/rtd1295-wd-mycloud-home.dtb" "$P/rescue.sata.dtb"; cp "$P/rescue.sata.dtb" "$B/dtb-b.img"
python3 - "$KERNEL/arch/arm64/boot/Image" "$BUILD_DIR/Image.p" <<'X'
import sys,struct
d=bytearray(open(sys.argv[1],'rb').read()); assert d[56:60]==b'ARMd'
struct.pack_into('<Q',d,8,0x200000); size=struct.unpack_from('<Q',d,16)[0]
assert 0x200000+size<0x1b00000, 'the kernel overlaps other data in RAM'; assert len(d)<0x1400000, 'too large for the boot loader to unpack'
open(sys.argv[2],'wb').write(d); print('the kernel in RAM ends at',hex(0x200000+size),'(limit 0x1b00000)')
X
gzip -9nc "$BUILD_DIR/Image.p" > "$P/sata.uImage"; rm "$BUILD_DIR/Image.p"; cp "$P/sata.uImage" "$B/kernel-b.img"
(cd "$P" && sha256sum * > SHA256SUMS); (cd "$B" && sha256sum *.img > SHA256SUMS); ls -l "$P" "$B"; echo "BOOT FILES READY"
