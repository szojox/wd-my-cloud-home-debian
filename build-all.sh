#!/bin/bash
# Everything in order: sources, kernel, video, boot files, Debian. Result: $BUILD_DIR/output/usb-stick
. "$(dirname "$0")/environment.sh"
[ -d "$KERNEL" ] || bash "$REPO/kernel/1-download.sh"
bash "$REPO/kernel/2-build.sh"; bash "$REPO/video/build.sh"; bash "$REPO/usb-stick/pack.sh"; bash "$REPO/debian/build.sh"
cp "$OUTPUT/nas-root.img" "$OUTPUT/usb-stick/"; (cd "$OUTPUT/usb-stick" && sha256sum *.img *.dtb sata.uImage > SHA256SUMS); echo; echo "Copy everything to the USB stick (FAT32) from: $OUTPUT/usb-stick"; ls -l "$OUTPUT/usb-stick"
