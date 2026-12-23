#!/bin/bash
# On the NAS: all video blocks at once + random uncached disk reads. Every result is compared.
# video-and-disk.sh <seconds> <directory on the disk, about 220 MB>   needs read-check, enc30.yuv, h.hdr, g.y in the current directory (see docs/08-tests.md)
set -u; S=$1; P=$2; [ -f $P/small.bin ] || { ./read-check $P/small.bin make 16; ./read-check $P/large.bin make 200; }
W="width=1280,height=720"
e() { timeout 30 v4l2-ctl -d /dev/video0 --set-fmt-video-out=$W,pixelformat=YU12 --set-fmt-video=$W,pixelformat=H264 --stream-mmap=4 --stream-out-mmap=4 --stream-from=enc30.yuv ${1:---stream-to=-} --stream-count=30 2>/dev/null; }
h() { timeout 30 v4l2-ctl -d /dev/video1 --set-fmt-video-out=$W,pixelformat=H264 --set-fmt-video=$W,pixelformat=NV12 --stream-mmap=3 --stream-out-mmap=3 --stream-from-hdr=a.hdr --stream-to=- 2>/dev/null; }
v() { timeout 30 v4l2-ctl -d /dev/video3 --set-fmt-video-out=$W,pixelformat=HEVC --set-fmt-video=$W,pixelformat=NV12 --stream-mmap=4 --stream-out-mmap=4 --stream-from-hdr=h.hdr --stream-to=- 2>/dev/null; }
s() { timeout 30 v4l2-ctl -d /dev/video4 --set-fmt-video-out=$W,pixelformat=GREY --set-fmt-video=width=640,height=360,pixelformat=GREY --stream-mmap=2 --stream-out-mmap=2 --stream-from=g.y --stream-to=- --stream-count=1 2>/dev/null; sleep 0.1; }
e --stream-to-hdr=a.hdr >/dev/null
for f in e h v s; do eval "r$f=\$($f | md5sum)"; eval "echo reference $f \$r$f"; done
E=$((SECONDS+S)); pg() { local ok=0 bad=0 r; eval "r=\$r$1"; while [ $SECONDS -lt $E ]; do [ "$($1 | md5sum)" = "$r" ] && ok=$((ok+1)) || bad=$((bad+1)); done; echo "$1: same $ok, WRONG $bad"; }
for f in e h v s; do pg $f & done; q=$((S/4))
for x in "small.bin 1" "small.bin 4" "large.bin 8" "large.bin 24"; do set -- $x; echo "$1, threads: $2: $(./read-check $P/$1 $q $2 | tail -3 | paste -sd'|')"; done; wait
