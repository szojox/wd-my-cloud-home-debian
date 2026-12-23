# Hardware video

As a diagram: [11. Video hardware](00-how-it-works.md#11-video-hardware), [12. Films and streaming](00-how-it-works.md#12-films-and-streaming).

| Block | Device | Modules | What it does |
|---|---|---|---|
| CODA980 (VE1) | video0 encoder, video1 decoder | `coda-vpu`, `rtd1295-ve` | encodes H.264 and MPEG-4, decodes H.264, MPEG-2, MPEG-4 |
| Hantro G2 (VE3) | video2 | `hantro-vpu`, `rtd1295-g2` | decodes VP9 8-bit |
| WAVE410 (VE2) | video3 | `wave410-dec`, `rtd1295-w4` | decodes HEVC 8- and 10-bit up to 4K |
| SE | video4 | `rtd1295-se`, `rtd1295-se-dt` | scales and crops: NV12/21/16/61, I420, YV12, 422P, GREY, RGB565, RGB32 |
| JPEG | video5 encoder, video6 decoder | `rtd1295-jpu`, `rtd1295-jpu-dt` | baseline JPEG, 16 to 8192 pixels a side: NV12, YU12, NV16, 422P, NV24, GREY |
| Mali-T820 | `/dev/dri/renderD128` | `panfrost`, `rtd1295-gpu` | OpenGL ES 3.1 with Mesa |

`video/build.sh` builds the modules. On the NAS `video-start` (the `video` service) loads them one block at a time. If a block hangs the device, only that block is skipped at the next start (marker in `/var/lib/video`).

## Firmware

CODA980 and WAVE410 need firmware. `debian/build.sh` puts it into the Debian image, so there is nothing to do. To use another version, there is `nas-firmware` (`video/firmware.py`):

| Command | Version |
|---|---|
| `nas-firmware --download /usr/lib/firmware` | the same as in the image, the newest one we found: CODA980 revision 164022 |
| `nas-firmware <directory with ve1.bin and ve2.bin> /usr/lib/firmware` | factory partition 19, `vendor/modules` (CODA980 revision 150089 or older) |

The wizard offers the download too. All versions gave bit-identical results in our tests, so the newer one is a precaution, not a speed-up.

`ve1.bin` is hexadecimal text, and the script converts it to binary.

## Streaming raw frames to the encoder

Another computer draws the frames, the NAS encodes them. `video/tools/nas-stream.c` receives raw NV12 frames over TCP straight into the encoder's buffers. It is already in the system as `nas-stream`. On the NAS, start the receiver. It waits 40 seconds for one connection:

```
nas-stream <NAS address> 9700 <sender address> 1920 1080 30 -20 60 out.h264
```

The arguments after the addresses are: width, height, frames per second, quality, key frame interval and output file. A negative quality such as `-20` means constant quality (QP 20), a positive one means kbit/s.

On the computer, anything that sends raw NV12 will do, for example ffmpeg:

```
ffmpeg -i in.mp4 -vf scale=1920:1080,fps=30 -f rawvideo -pix_fmt nv12 "tcp://<NAS>:9700?send_buffer_size=4194304&tcp_nodelay=1"
```

Without the two TCP options it was about twice as slow. When the receiver finishes, wrap the stream in MP4 and add the sound:

```
ffmpeg -r 30 -i out.h264 -i in.mp4 -map 0:v -map 1:a? -c copy out.mp4
```

**The connection is not encrypted.** Use it in a trusted network only. The receiver accepts only the sender address you give it.

### Vertical video

The encoder takes at most 1088 lines, so it refuses 1080×1920. Send the picture rotated and mark the rotation in the file:

```
ffmpeg -i in.mp4 -vf scale=1080:1920,fps=30,transpose=clock -f rawvideo -pix_fmt nv12 "tcp://<NAS>:9700?send_buffer_size=4194304&tcp_nodelay=1"
ffmpeg -display_rotation 90 -r 30 -i out.h264 -c copy out.mp4
```

Players that honour the rotation mark show it upright. We have not checked how video sites treat such files.

### Speed at 1920×1080

| Setup | Frames per second |
|---|---|
| Encoder alone, no network | about 36 |
| `video/tools/send.py` (network benchmark, loops over a raw file) | about 29, limited by gigabit Ethernet |
| ffmpeg as above, on a busy laptop | about 24 |

## Films

`nas-film` draws a web page frame by frame and encodes it, all on the NAS. Chromium draws on the Mali GPU, and the finished picture goes straight into the encoder's memory without passing through the CPU. It was made for [HyperFrames](https://github.com/heygen-com/hyperframes) projects, but any page works that has `window.__hf = {duration, seek(time)}`.

Once, on the NAS: `install-film` (Chromium and the GPU driver, about 0.6 GB). Then on the computer, where Node.js and HyperFrames are:

```
bash video/film/render.sh <project directory> film.mp4 root@<NAS>
```

It joins the project with its fonts and scripts into one page, sends it, renders it and fetches the MP4. The two halves also work by themselves: `node hf-page.mjs <project> page.html` on the computer, `nas-film page.html film.mp4` on the NAS. Options of `nas-film`: `--size 1080x1920`, `--fps 30`, `--duration`, `--start`, `--q -20` (as in `nas-stream`), `--gop 60`.

- **No sound.** Add it afterwards on the computer: `ffmpeg -i film.mp4 -i sound.wav -map 0:v -map 1:a -c:v copy -c:a aac out.mp4`.
- Projects with `<video>` elements are refused, because Chromium cannot step through them reliably here. Render those on a computer.
- A vertical film is encoded lying down and marked as rotated. Players show it upright.
- A real 10-second project at 1920×1080 rendered at 23 frames per second with about 200 MB of memory. Large blurs are the slowest thing for this GPU.
- 3D works too (WebGL, for example Three.js). A scene with flat shading, outlines and shadows ran at 11 frames per second, one with hundreds of moving objects and drawing at 1.5 times the size at about 3. The GPU keeps every processed vertex in the NAS's memory, so share vertices between triangles. Repeated ones made the same scene three times slower.
- The page is treated as trusted: Chromium runs without its sandbox. Render your own projects only.

## Other examples

A photo or a raw picture through the JPEG block (`tests/jpeg.py`, standard Python):

```
python3 jpeg.py dec photo.jpg NV12 photo.raw
python3 jpeg.py enc photo.raw 4000 3000 NV12 small.jpg 85
```

Raw YUV420 file to H.264:

```
v4l2-ctl -d /dev/video0 --set-fmt-video-out=width=1280,height=720,pixelformat=YU12 --set-fmt-video=pixelformat=H264 \
  --stream-mmap=4 --stream-out-mmap=4 --stream-from=film.yuv --stream-to=film.h264
```

A whole GStreamer chain (HEVC to smaller H.264, no copying by the CPU):

```
gst-launch-1.0 filesrc location=film.hevc ! h265parse ! v4l2h265dec capture-io-mode=dmabuf ! video/x-raw,format=NV12 \
 ! v4l2convert output-io-mode=dmabuf-import capture-io-mode=dmabuf ! video/x-raw,format=NV12,width=1280,height=720,colorimetry=bt709 \
 ! v4l2h264enc output-io-mode=dmabuf-import extra-controls="controls,video_bitrate=6000000" ! "video/x-h264,level=(string)4" \
 ! h264parse ! mp4mux ! filesink location=out.mp4
```

You must state `colorimetry` after `v4l2convert`.

## Limits

- Encoder: Baseline profile, 1920×1088 at most.
- Files are larger than from `libx264` at similar quality, roughly twice as large in a test on a screen recording.
- 4K 10-bit HEVC needs about 360 MB of memory at once. The device tree reserves 384 MiB for this. Programs and the disk cache use it as ordinary memory until a video block asks for it. With a smaller reserve 4K stops working after some hours of running.
- JPEG: progressive files are refused, as are arithmetic coding and 12-bit colour. The colours of the output format must match the file (4:2:0 to NV12 or YU12, 4:2:2 to NV16 or 422P, 4:4:4 to NV24). A cut-off file takes 2 seconds to be reported as an error.
- With a 10-bit stream GStreamer 1.26.2 picks NV12 but announces P010. Workaround: `echo 1 > /sys/module/wave410_dec/parameters/out8`.
- `cma: alloc failed ... ret: -16` messages under load are retried allocations. They did not affect the results.

## Pitfalls for developers

- `rtd1295-ve` must load first, because it provides the clock node for the other blocks.
- The scaler is in the display domain: besides the block's own clock and reset you must release reset `0x98000050` bit 15. Otherwise the registers read as `0xdeadbeef`.
- WAVE410: after a restart the SRAM power register (CRT `0x3d0`) reads 0 although the memory is **already** on. Writing `0xf00` in that state breaks the memory bridge until the next restart.
- WAVE410: never gate the clock or reset the block during a write, because the whole chip hangs. `w4_hw_reset` is the safe way.
- `videobuf2-dma-contig` is modified: when CMA is too small, it takes a contiguous range from ordinary memory and leaves at least 128 MiB to the system.
