#!/bin/bash
# 23 hardware modules (video, JPEG, GPU, random numbers, fuses, and the ones that nothing loads by itself) for the kernel from this repository
. "$(dirname "$0")/../environment.sh"
Z=$BUILD_DIR/video; rm -rf "$Z"; cp -r "$REPO/video/drivers" "$Z"; cd "$Z"
for x in ve g2 w4 se gpu jpu; do
	"$KERNEL/scripts/dtc/dtc" -q -I dts -O dtb -o glue/$x.dtbo glue/$x.dtso
	printf '\t.section .rodata\n\t.balign 8\n\t.global %s_dtbo, %s_dtbo_end\n%s_dtbo:\n\t.incbin "%s"\n%s_dtbo_end:\n\t.section .note.GNU-stack,"",%%progbits\n' $x $x $x "$PWD/glue/$x.dtbo" $x > glue/$x-blob.S
done
nice make -s -j"$JOBS" -C "$KERNEL" M="$PWD" modules
rm -rf "$OUTPUT/video"; mkdir -p "$OUTPUT/video"; find . -name '*.ko' -exec cp {} "$OUTPUT/video/" \;
[ "$(ls "$OUTPUT/video" | wc -l)" = 23 ] || die "some modules were not built: $(ls "$OUTPUT/video")"; echo "VIDEO MODULES READY"
# programs for the NAS: the receiver of raw frames, and the library that takes finished pictures from Chromium to the encoder
N=$OUTPUT/tools; rm -rf "$N"; mkdir -p "$N"; G="aarch64-linux-gnu-gcc -O2 -Wall"
$G -static -pthread -o "$N/nas-stream" "$REPO/video/tools/nas-stream.c"
$G -Wno-misleading-indentation -Wno-builtin-declaration-mismatch -shared -fPIC -Wl,-soname,libEGL.so.1 -o "$N/libEGL.so.1" "$REPO/video/film/film-egl.c" -ldl -lpthread
aarch64-linux-gnu-strip "$N"/*; echo "VIDEO PROGRAMS READY"
