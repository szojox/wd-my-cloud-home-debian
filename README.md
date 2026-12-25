# Debian 13 and Linux 6.18 on the WD My Cloud Home (Realtek RTD1295)

Free tools and notes that turn the stock Android firmware of the **single-bay WD My Cloud Home** into a normal Debian system: one disk, 1 GB of RAM, four Cortex-A53 cores, and a video chip that the factory system hardly uses.

You do not open the device, your data stays where it is and the boot loader is never touched. Debian starts from a USB stick first. Only when it works do you install it, into a boot slot that Android leaves empty.

```mermaid
flowchart LR
    A(["your computer<br/>usb-wizard.sh"]):::input --> B["USB stick<br/>with Debian"]:::store
    B -- "power on<br/>with Reset" --> C["Debian from the stick<br/>nothing written yet"]:::step
    C -- "nas-install" --> D(["Debian on the disk<br/>slot B"]):::out
    D -- "way back: Android<br/>overwrites Debian" --> E["Android<br/>slot A, unchanged"]:::store
    D -- "reclaim-android<br/>after a few days" --> P(["Debian for good<br/>both slots, 6.3 GB"]):::out
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
```

## What works

| | State |
|---|---|
| Start from a USB stick and from the disk, boot loader 4.1.4 | works on a real NAS |
| SATA, gigabit Ethernet, USB, clock, LED, CPU clocks 600–1400 MHz, watchdog | works |
| Disk reads while the video hardware is busy | 0 wrong of 1,080,000. Other 6.x kernels return wrong sectors, [see why](docs/00-how-it-works.md#10-the-bus-bug) |
| H.264 and MPEG-4 encoding and decoding, MPEG-2 decoding | works, H.264 decoding bit-identical to ffmpeg |
| HEVC 8- and 10-bit decoding up to 4K, VP9 8-bit decoding | works, bit-identical to ffmpeg |
| JPEG encoding and decoding | works, a 48-megapixel photo in 0.2 s |
| Scaling and cropping, Mali-T820 GPU (OpenGL ES), random number generator | works |
| Films from HTML (HyperFrames), drawn and encoded on the NAS alone | 20 to 23 frames per second at 1920×1080, without sound |
| Raw frames from another computer into the encoder | about 29 frames per second at 1920×1080 |
| Disk that stops when nobody uses it, LED with 16 modes | works |
| Web panel (optional): Cockpit with cards for this NAS, files, shares | works |
| Removing Android for good, Debian in both slots and 6.3 GB for the system | see [tests](docs/08-tests.md#removing-android) |
| Wizards for the stick and for the installation, also on an empty disk | **emulator only**, not yet used on a real NAS |
| HDMI-CEC, infrared, analogue inputs, fan speed, AES: for other boards with this chip | drivers load, but were tried without the parts connected |
| HDMI and sound | no, they need a closed program, and the board has no sockets for them |
| HEVC and VP9 encoding | the chip cannot do it |

How each of these was tested: [docs/08-tests.md](docs/08-tests.md).

## Start here

1. [How it all works](docs/00-how-it-works.md): **the whole project in diagrams**: start-up, slots, the safety net, installation, the bus bug, video, films, the sleeping disk.
2. [Installation with the wizards](docs/04-installation.md), or [everything by hand](docs/09-by-hand.md) with ordinary commands on Linux and WSL.
3. [Making Debian permanent](docs/12-permanent-debian.md): **do this after a few days**. Until then one power cut at the wrong moment starts Android, and Android overwrites Debian.
4. [Recovery](docs/05-recovery.md): going back to Android, starting in an emergency. Read it *before* you install.
5. [Hardware and boot](docs/01-hardware-and-boot.md): partitions, slots, boot table, memory map.
6. [Kernel](docs/02-kernel.md): sources, configuration, the bus bug and its fix.
7. [System](docs/03-debian.md): what is in Debian, disk spin-down, LED modes, web panel.
8. [Video](docs/07-video.md): codecs, streaming, films, limits and pitfalls.
9. [Trial boot](docs/06-trial-boot.md): a new kernel from memory, without writing to the disk.
10. [Chip blocks](docs/10-chip-blocks.md): every part of the chip, what works, what does not and why.
11. [Commands](docs/11-commands.md): all commands in one table.

## Quick start

You need a FAT32 USB stick of at least 4 GB, an Ethernet cable, and a computer with Debian 13 or similar (WSL2 on Windows works) with about 12 GB of free space.

```
sudo apt install build-essential gcc-aarch64-linux-gnu bc bison flex libssl-dev libelf-dev python3 cpio kmod git curl \
  xz-utils bzip2 patch debootstrap qemu-user-static binfmt-support e2fsprogs dosfstools rsync openssh-client
bash usb-wizard.sh
```

The wizard asks for the settings, builds everything, makes the stick, waits until the NAS starts from it and opens the installer there. It also copies the backup of the boot partitions to your computer. Steps that are already done are skipped.

When it asks you to start the NAS: plug the stick in, press **Reset**, switch the power on and release Reset after about 5 seconds.

There are no ready-made images here, because each one contains its owner's settings and SSH key. Do not share yours either. The kernel takes most of the build: about an hour on an idle 8-thread laptop, several hours on a busy one.

## Folders

- `kernel/` download and build of the kernel, its configuration and two patches
- `video/` drivers and firmware for the video hardware, `nas-stream`, films
- `usb-stick/` start-up files for the stick and for the disk
- `debian/` build of the Debian image and the files added to it
- `installer/` the wizard and the scripts behind it, kernel update, removing Android, way back to Android
- `trial-boot/` start of a new kernel from memory
- `panel/` cards for the web panel
- `tests/` boot loader simulation, disk, sleep and video tests
- `docs/` the documentation

## Before you start

- **You do this at your own risk.** A mistake can brick the device or destroy data. Back up your data to another disk first.
- Tested on **one unit** (2 TB disk, WD boot loader 4.1.4). The scripts compare the disk layout and the boot table with that unit and refuse to run on any difference. Do not work around those checks.
- The two-bay model (My Cloud Home Duo) is not supported.
- Every command that writes to the disk only checks at first. It writes when you add `--yes`, or the serial number of the disk.
- Keep the USB stick after the installation. It is also the rescue disk.

## Credits and licence

Source code and documentation: GNU GPL, version 2, see [LICENSE](LICENSE), unless a file header says otherwise. No warranty. Not affiliated with Western Digital or Realtek.

- Kernel: [symops/monarch-6.18](https://github.com/symops/monarch-6.18), based among others on [Fireblossom/wd-mch-kernel](https://github.com/Fireblossom/wd-mch-kernel). The idea of starting from slot B: [vviktooor/openMonarch](https://github.com/vviktooor/openMonarch).
- `kernel/patches`, `video/drivers` and `trial-boot/trial.c` are kernel code; the file headers name the authors and the exact variant (GPL-2.0-only, GPL-2.0-or-later). `coda`, `hantro` and `lib` are modified drivers from the Linux kernel.
- CODA980 support uses patches from [BPI-W2-linux](https://github.com/JalenLin/BPI-W2-linux). The JPEG driver follows the order of register writes in the kernel's `coda-jpeg.c` (Philipp Zabel, Pengutronix). The random number and fuse drivers follow Realtek's GPL drivers.
- The web panel downloads [Cockpit](https://cockpit-project.org/) from Debian and [cockpit-file-sharing](https://github.com/45Drives/cockpit-file-sharing) from its authors. Only our own cards are in this repository.
- H.264 and HEVC are covered by patents, and nothing in this repository gives you a patent licence.
