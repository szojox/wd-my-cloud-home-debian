#!/bin/bash
# Package with a new kernel for a NAS that already runs from the disk: output/new-kernel. Run it after kernel/2-build.sh, video/build.sh and usb-stick/pack.sh.
. "$(dirname "$0")/../environment.sh"
V=$(cat "$KERNEL/include/config/kernel.release"); O=$OUTPUT/new-kernel; M=$BUILD_DIR/modules-package; rm -rf "$O" "$M"; mkdir -p "$O"
cp "$OUTPUT"/slot-b/*.img "$REPO"/installer/{slotb.py,update-kernel,common.sh} "$O/"; chmod 755 "$O/update-kernel"; echo "$V" > "$O/VERSION"
make -s -C "$KERNEL" INSTALL_MOD_PATH="$M" INSTALL_MOD_STRIP=1 modules_install; rm -f "$M/lib/modules/$V/build"
[ ! -d "$OUTPUT/video" ] || install -Dm644 -t "$M/lib/modules/$V/extra/video" "$OUTPUT"/video/*.ko
/sbin/depmod -b "$M" -F "$KERNEL/System.map" "$V"; tar -C "$M" --owner=0 --group=0 -czf "$O/modules.tgz" "lib/modules/$V"; rm -rf "$M"
cp "$KERNEL/.config" "$O/config-$V"; cp "$KERNEL/System.map" "$O/System.map-$V"; (cd "$O" && sha256sum *.img modules.tgz VERSION config-* System.map-* > SHA256SUMS); echo "PACKAGE READY: $O"
