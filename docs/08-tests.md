# Tests

Results from one unit, December 2026.

```mermaid
flowchart TD
    A(["change in the repository"]):::input --> B["scripts on fake disks<br/>and against the boot loader simulation"]:::step
    B --> C["complete start and installation<br/>in an emulator"]:::step
    A --> D["kernel: trial boot<br/>from memory"]:::step
    D --> E["kernel and drivers<br/>on the real NAS"]:::own
    C -. "not done yet" .-> F["wizards and a new stick<br/>on the real NAS"]:::stop
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef own fill:#dcfce7,stroke:#15803d,color:#111827
    classDef stop fill:#fee2e2,stroke:#b91c1c,color:#111827
```

Files, commands and settings had other names when the tests on the device were made. After the renaming, the compiled drivers and `nas-stream` have the same machine code as before, and the partition layout, the converted firmware and the MP4 files come out byte for byte the same. The complete image was built again, and the paths in the emulator were run with the present names.

## On the device

| Test | Result |
|---|---|
| Booting from the USB stick, installation, booting from the disk | works (kernel 6.18.70 without the bus patch) |
| Kernel `6.18.70-sb2`: trial boot from memory, then boot from the disk | works, 4 cores, all services as before |
| The same kernel and package built from this repository: trial boot (`trial-boot/`), then `update-kernel --yes` and a restart, on the device | works, slot A unchanged, 0 failed services |
| After that update: H.264, HEVC, MPEG-2, MPEG-4, VP9 and JPEG decoding, H.264, MPEG-4 and JPEG encoding, scaler, Mali, AES | the same checksums as before the update; VP9 160 of 160 frames identical to ffmpeg; 21-23 film frames per second, 16 in the first render after the restart |
| Disk reads under full video load (5.5 min) | about 1.08 million reads, **0 wrong** |
| The same on a kernel with neither the patch nor the module | 64 wrong in about 580,000 |
| H.264 and HEVC decoding during that time | 299 and 118 rounds, bit-identical to ffmpeg on a PC |
| H.264 encoding and scaling during that time | 399 and 1849 rounds, the same result every time |
| Streaming raw frames from ffmpeg to the encoder, horizontal and rotated vertical | 150 of 150 frames each, SSIM 0.999 against the source |
| Disk sleep on the device, 50 minutes recorded, a PC with a mapped drive connected | asleep by itself after 10 idle minutes and until the end of the recording. Before the noisy files went to RAM it had not slept once in 6 hours |

### Graphics, JPEG and films

Same unit, kernel `6.18.70-sb2` with 384 MiB of CMA and the Banana Pi firmware (CODA980 revision 164022).

| Test | Result |
|---|---|
| Codec firmware 164022 against 150089 and the factory's 108359 | the same decoded pictures and the same encoder output |
| HEVC 3840×2160, 8 and 10 bit: right after the start, with a full disk cache, with 300 MB of memory taken | decodes, bit-identical to ffmpeg. With the old 128 MiB reserve it failed after some hours of running |
| Mali: drawn patterns read back (`tests/gles.py`) | 0 wrong bytes of 8,294,400 |
| All codecs, GPU and disk reads together, about 200 s | 0 errors, 70-73 °C |
| JPEG, six pixel formats at 1920×1080 and 1366×771 (`tests/jpeg.py`) | decoder within 1 level of libavcodec; 8-16 ms per picture each way |
| JPEG, 48 megapixels | decoded in 170 ms, encoded in 224 ms |
| JPEG, truncated, damaged and progressive files | refused, the next picture is correct |
| JPEG encoding and decoding next to a film render and disk reads, 50 s | 30 rounds and 2.3 GB read, 0 differences |
| Random number generator, 1 MB sample | not compressible, about 7.9 bits of min-entropy per byte. The kernel is told to trust a quarter of that |
| Fuse memory | readable. The chip number is all zeros on this unit |
| `nas-film`, a HyperFrames project through `render.sh`, 1920×1080 | 20-23 frames per second, SSIM 0.993 against the render on a PC |
| `nas-film`, 60 seconds with large blurs | 1800 of 1800 frames in the right place, 15.8 frames per second, 184 MB of memory at most, 69 °C |
| `nas-film`, a 65-second Three.js film with moving waste, shadows and outlines | 1950 of 1950 frames, 2.7 frames per second |
| `nas-stream` as installed, 90 frames of 1920×1080 from a PC | 90 frames, SSIM 0.999 |
| Restart | all blocks loaded, no failed services, decoder output as before |

`firmware.py` was run against the real address, a wrong checksum, no network, a local directory, the factory files and damaged files. The complete image was built from this repository. The installer's settings step was run on it twice, with and without the film programs.

The encoder's firmware leaves some of its scratch bytes behind each MPEG-4 header. The driver cuts them off. Films in four sizes (176×144 to 1920×1088) decode to the same pictures as before the cut, and two runs give the same file.

Once, two runs in a row gave an H.264 and an MPEG-4 file about 1 % larger than usual for the same input. The pictures were correct. Repeating the same script, and encoding after each decoder, after a driver restart, after an interrupted encoder and from cut input files did not bring it back, so the cause is unknown.

**Not tested:** HDMI, sound output and the other blocks listed as missing in [chip blocks](10-chip-blocks.md). The board has no connectors for them. The drivers for CEC, infrared, analogue inputs, fan and AES are there but not loaded; the same page says what was checked in each.

### Removing Android on the device

The real NAS ran an older version of this repository, in which files and commands had other names. `reclaim-android` was adapted to those names, rehearsed on a copy of that NAS, and then run on it.

| Test | Result |
|---|---|
| Step 1, slot A becomes a spare Debian | written and read back, slot B unchanged |
| Start from slot A with the real boot loader | Debian is up in under a minute, says "spare slot A" and selects slot B again. The next start is from slot B |
| Step 2, system moved (1.6 GB) and automatic restart | about 3 minutes, starts from the new place |
| Step 3, growing while running | 6.2 GB, 26 % used (before: 2.0 GB, 83 %). No failed services, data partition mounted as before |
| All video blocks together with random disk reads afterwards, 120 s | 466,006 reads and 970 codec rounds, **0 wrong**; HEVC bit-identical to ffmpeg on a PC; 71 °C |
| `nas-film` 1920×1080 and 1080×1920, Mali patterns, JPEG both ways | every frame there, 14-20 frames per second; 0 wrong bytes; SSIM 0.995 |

### Disk sleep with a noisy program

A test program replaced one file, truncated and rewrote another and appended to a third, every 3 to 5 seconds and without `fsync`. In the emulator a stand-in for `hdparm` pretended that the disk was asleep.

| Test | Result |
|---|---|
| `tests/quiet_disk.py`: whole days with different programs, spin-down after 5 to 60 minutes | at most 4 starts a day for a program that only writes, asleep 80 to 98 % of the day; its writes wait 6 hours at most, files from the share 11 minutes at most |
| Emulator, noisy program, disk "asleep", 100 s | 0 requests to the disk |
| Emulator: a program reads a file that is not in RAM, another one forces a write | both named in the log, with the right file |
| Emulator: logins that only look, `cp`, `mv` and `mkdir` from a login, a service that appends to a file made by a login | only `cp`, `mv` and `mkdir` count as yours |
| Emulator: a job that looks through a directory, reads a configuration file and runs three programs; files, directories and inodes thrown out of RAM before each run | 23 reads the first time, then 1, 0 and 0; 2 MB kept in RAM |
| Emulator: service killed and stopped | the limits from `/etc/sysctl.d` and `commit=600` are back |
| On the device, noisy program, spin-down after 10 minutes, a PC with a mapped drive connected | asleep by itself, 0 requests to the disk until somebody logged in, in two recordings of 9 and 21 minutes |
| On the device: file written by a process named like Samba while the disk slept | on the disk after 9 minutes, when an hourly job woke it |
| On the device: a directory thrown out of RAM and then searched while the disk slept, three times | wakes the disk the first time, 0 requests the second and third time |

**Not tested:** a whole day on the device with other people's programs installed.

## The scripts in this repository

The versions here are generalised from the scripts that installed the real device.

| What | How it was checked |
|---|---|
| `kernel/1-download.sh` | result identical to the source tree of the running kernel (91,244 files, 0 differences) |
| `kernel/2-build.sh`, `video/build.sh`, `usb-stick/pack.sh`, `debian/build.sh` | full build from scratch; same kernel configuration, same DTB and same number of modules as on the running device |
| `installer/1-backup`, `2-prepare`, `3-install`, restoring partitions | full run on a fake disk with the factory layout. The boot table came out byte for byte the same as the one the real NAS boots from. Data and slot A unchanged |
| Repeated installation, missing backup, forbidden `bootConfig` | the scripts refuse |
| Layout from `gpt.py` | for the size of the factory disk, byte for byte identical to it |
| `install-empty` on fake disks of 120 GB (with old data) and 15 TB | installs, refuses a wrong serial number, a foreign and a mounted disk; `--system` keeps the data |
| `usb-wizard.sh` on a fake stick | erases, keeps existing files, refuses system disks, disks in use and damaged files. The Windows part was checked with stand-ins, except for the queries |
| Section 4 of [by hand](09-by-hand.md), and most of the table in section 8 | run command by command |

### In an emulator

An emulated NAS (QEMU, 1 GB of RAM, SATA disk, USB stick) with this Debian image and these initramfs scripts. It uses Debian's stock kernel, because the NAS kernel has no drivers for the emulator. `tests/bootloader.py` stands in for the boot loader: it chooses the slot and checks the files as the decompiled code does.

| Path | Result |
|---|---|
| Factory disk: `usb-wizard.sh --connect`, installer, backup copied to the computer, start from the disk | works |
| Factory disk: kernel update, rollback, `back-to-android` | works, slot A unchanged. After the rollback every partition has its old checksum |
| Empty disk: installer, first start from slot B, data partition writable | works |
| Empty disk: `bootConfig` left at slot A, as after a failed start | the spare copy starts and says so |
| Factory disk with Debian: `reclaim-android`, all three steps with their restarts, start from the spare slot A, the start after it | works: 6.2 GB for the system, `big-dirs` active, back in slot B by itself. `back-to-android` refuses |
| Web panel installed by the installer | installs; checked in a copy of the built system, not in a browser |

**Not tested:** a real USB stick made by the wizard, formatting in Windows, and installation with these files on a real device. An empty disk has never been tried on real hardware.

### Removing Android

`tests/reclaim.py` builds a small disk with the factory partitions, Android in slot A and Debian in slot B, and runs `reclaim-android` on it. After every run it starts the disk the way the boot loader and the initramfs would, compares every file of the system (content, owner, rights, links, attributes) and the whole data partition.

| Test | Result |
|---|---|
| All three steps, one after another | works, data partition byte for byte the same |
| Power cut before each command that writes, in all three steps, and in the middle of writing each boot file | Debian starts every time, the next run of the same command finishes the job. Before step 1 is complete a second power cut in a row still leads to Android, as without the tool |
| Three power cuts in a row afterwards | Debian every time |
| All steps in one go from the USB stick | works |
| Factory partition table written back by the boot loader | repaired from the stick, no file lost |
| Start from the spare slot | goes back to slot B, at most three times in a row |
| Running from slot A, slot B not selected, another kernel in slot B, Android partition mounted or in `/etc/fstab`, unknown partition table, packages being installed | refuses, nothing written |
| All three steps on a copy of a real NAS: its boot partitions, its partition table and its system, with its own ARM programs | works, no file differs from the original, data partition and slot B unchanged. The third step was finished with the PC's own `resize2fs`, because the program emulation does not know that system call |
| `update-kernel - --yes`, and `--rollback` to a kernel saved before Android was removed, with a power cut before each command that writes | Debian starts every time, from slot B or from the spare slot, and the same command finishes the job |
| "Reinstall Debian" (`install-empty --system`), with a power cut before each command that writes | the same command works again, data partition byte for byte the same |
| `big-dirs` in an isolated system: data partition missing, read-only or writable for others, interrupted copy, files written in the meantime, directory in use, start from the USB stick, dangerous entries in the list | works or refuses as it should |
| `nas-install --demo`, both choices, to the last screen | works, "For good" wants the right serial number |

Run it as root on Linux, for example in WSL: `python3 tests/reclaim.py -j 4`. It takes about ten minutes, needs about 4 GB in `/dev/shm` and uses only its own files there.

**Not tested:** a power cut in the middle of the one write that switches the partition table (one physical sector, so the disk writes it whole or not at all), and the choice "For good" on a real device. With the present file names the tool has run on the fake disks and in the emulator. On the real NAS it was an earlier version with the same steps.

## Repeating the disk and video test

On the computer:

```
aarch64-linux-gnu-gcc -O2 -static -pthread -o read-check tests/read-check.c
ffmpeg -f lavfi -i testsrc2=s=1280x720:r=30:d=1,noise=alls=8 -pix_fmt yuv420p enc30.yuv
ffmpeg -f lavfi -i testsrc2=s=1280x720:r=30:d=4 -pix_fmt yuv420p -c:v libx265 h.hevc && python3 tests/hevc-hdr.py h.hevc h.hdr
head -c 921600 enc30.yuv > g.y
```

Copy `read-check`, `enc30.yuv`, `h.hdr`, `g.y` and `tests/video-and-disk.sh` to `/dev/shm/test` on the NAS and run `bash video-and-disk.sh 280 /root`. The test writes only its own files, `small.bin` and `large.bin`. Delete them afterwards.
