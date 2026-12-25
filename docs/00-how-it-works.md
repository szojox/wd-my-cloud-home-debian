# How it all works

This page explains the whole project with diagrams: what happens after you press the power button, why a failed start does not brick the NAS, what the installer writes and in which order, and how the video hardware is used. The boot loader part was read from its decompiled code, the rest from the scripts in this repository. The commands themselves are in the other chapters.

- [Reading the diagrams](#reading-the-diagrams)
- [1. Overview](#1-overview)
- [2. From sources to the USB stick](#2-from-sources-to-the-usb-stick)
- [3. Power on: what the boot loader does](#3-power-on-what-the-boot-loader-does)
- [4. The disk and its two slots](#4-the-disk-and-its-two-slots)
- [5. Starting from the USB stick](#5-starting-from-the-usb-stick)
- [6. Starting from the disk, and the safety net](#6-starting-from-the-disk-and-the-safety-net)
- [7. Installation next to Android](#7-installation-next-to-android)
- [8. Installation on an empty disk](#8-installation-on-an-empty-disk)
- [9. Changing the kernel](#9-changing-the-kernel)
- [10. The bus bug](#10-the-bus-bug)
- [11. Video hardware](#11-video-hardware)
- [12. Films and streaming](#12-films-and-streaming)
- [13. A disk that can sleep](#13-a-disk-that-can-sleep)
- [14. Web panel](#14-web-panel)
- [What is simplified or unknown](#what-is-simplified-or-unknown)

## Reading the diagrams

```mermaid
flowchart LR
    I(["what starts it:<br/>a person, a device, a file"]):::input --> S["stored data:<br/>disk, stick, flash, memory"]:::store --> P["a step of a program"]:::step --> O(["result"]):::out
    P --> X(["stops or goes back,<br/>nothing is lost"]):::stop
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
    classDef stop fill:#fee2e2,stroke:#b91c1c,color:#111827
```

Numbers such as "partition 8" are partitions of the NAS disk, listed in [Hardware and boot](01-hardware-and-boot.md#disk-partitions). Addresses that start with `0x98` are registers of the chip. Names in `this font` are files or commands you can look up in the repository.

## 1. Overview

```mermaid
flowchart TD
    REPO(["this repository"]):::input --> PC["your computer<br/>builds everything"]:::step --> STICK["USB stick"]:::store
    subgraph NAS["My Cloud Home"]
        SPI["flash on the board:<br/>boot loader, never touched"]:::store
        SPI -- "Reset held" --> LIVE["Debian from the stick<br/>changes nothing on the disk"]:::step
        SPI -- "normal start" --> SLOT{"which slot?"}:::step
        SLOT -- "slot A" --> AND["Android from the factory"]:::store
        SLOT -- "slot B" --> DEB["Debian on the disk"]:::store
        LIVE -- "nas-install" --> DEB
        DATA["your data, partition 24"]:::store
        DEB --- DATA
    end
    STICK --> LIVE
    DEB --> OUT(["shares, video encoder, films,<br/>web panel, your own services"]):::out
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
```

Three ideas explain most of the design:

1. **The boot loader stays as it is.** It lives in a flash chip on the board and can always start from a USB stick. A system on the disk that no longer starts can be repaired from there.
2. **Debian uses the slot that Android leaves empty.** Android keeps its own files and stays as a way back.
3. **Every start first prepares for its own failure.** The first thing our start-up code does is to select the *other* slot. Only a Debian that is fully up selects itself again.

## 2. From sources to the USB stick

```mermaid
flowchart TD
    SYM(["symops/monarch-6.18<br/>6.18.59 for this board"]):::input --> DL
    KORG(["11 stable patches<br/>from kernel.org"]):::input --> DL
    OWN(["2 own patches:<br/>bus bug, 384 MiB for video"]):::input --> DL
    DL["kernel/1-download.sh<br/>fixed commit and checksums"]:::step --> BK["kernel/2-build.sh"]:::step
    BK --> IMG["kernel, hardware description,<br/>about 2500 modules"]:::store
    IMG --> VID["video/build.sh<br/>23 modules"]:::step
    IMG --> PACK["usb-stick/pack.sh<br/>checks the size limits"]:::step
    SET(["settings.sh<br/>addresses, SSH key"]):::input --> PACK
    SET --> DEB
    PACK --> BOOT["boot files:<br/>for the stick, for slot B,<br/>for the spare slot A"]:::store
    VID --> DEB["debian/build.sh<br/>debootstrap + debian/overlay"]:::step
    IMG --> DEB
    BOOT --> DEB
    DEB --> ROOT["nas-root.img<br/>Debian with the installer inside"]:::store
    ROOT --> OUT(["output/usb-stick<br/>5 files to copy"]):::out
    BOOT --> OUT
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
```

`build-all.sh` runs the five scripts in this order, and `usb-wizard.sh` runs `build-all.sh` for you.

`pack.sh` refuses files that the boot loader could not start:

| Limit | Why |
|---|---|
| initramfs 4 MiB at most | the file for the stick is padded to exactly this size |
| unpacked kernel below 20 MiB | the boot loader does not unpack more |
| kernel in memory ends before `0x01b00000` | Android's audio firmware is loaded there |

## 3. Power on: what the boot loader does

```mermaid
flowchart TD
    P(["power on"]):::input --> R{"Reset pressed?<br/>checked for about 2 s"}:::step
    R -- "yes" --> USB["USB stick"]:::store
    R -- "no" --> D{"disk with a<br/>boot table?"}:::step
    D -- "no" --> U2{"USB stick<br/>plugged in?"}:::step
    U2 -- "yes" --> USB
    U2 -- "no" --> GPT(["writes its own partition<br/>table to the disk"]):::stop
    D -- "yes" --> BC["bootConfig<br/>8 bytes on partition 18"]:::store
    BC -- "0:F:0:;" --> A["entries of slot A"]:::store
    BC -- "2:B:1:;" --> B["entries of slot B"]:::store
    A --> C{"checksums<br/>correct?"}:::step
    B --> C
    C -- "yes" --> RUN(["kernel starts"]):::out
    C -- "no: does not try the other slot" --> USB
    USB --> F["sata.uImage<br/>rescue.sata.dtb<br/>rescue.root.sata.cpio.gz_pad.img"]:::store --> RUN
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
    classDef stop fill:#fee2e2,stroke:#b91c1c,color:#111827
```

The boot table in partition 1 lists every file with its place on the disk, its length, its checksum and its address in memory. One changed byte in the kernel therefore needs a new boot table too. `installer/slotb.py` calculates the table and then **plays the boot loader**: it reads the table back the way the boot loader does and checks both slots before anything is written.

A blank disk without the stick is the one case in which the boot loader writes something by itself. That is why a new disk goes in together with the stick. The details are in [What it does with an empty disk](01-hardware-and-boot.md#what-it-does-with-an-empty-disk).

## 4. The disk and its two slots

```mermaid
flowchart TD
    subgraph T["partition 1: boot table"]
        TA["entries of slot A"]:::store
        TB["entries of slot B<br/>added by the installer"]:::own
    end
    subgraph SA["slot A: Android"]
        direction TB
        A2["2: kernel"]:::store
        A5["5: hardware description"]:::store
        A3["3: initramfs"]:::store
        A2 ~~~ A5 ~~~ A3
    end
    subgraph SB["slot B: ours"]
        direction TB
        B8["8: kernel"]:::own
        B6["6: hardware description"]:::own
        B4["4: initramfs"]:::own
        B8 ~~~ B6 ~~~ B4
    end
    CFG["18: bootConfig"]:::own --> T
    TA --> SA --> AND["19 to 22: Android system<br/>and its data"]:::store
    TB --> SB --> DEB["23: Debian<br/>used to be Android's swap"]:::own
    DEB --> DATA["24: your data"]:::store
    AND --> DATA
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef own fill:#dcfce7,stroke:#15803d,color:#111827
```

Green parts are written by the installer, yellow ones stay as they were. Slot B was never used by the factory system: its kernel partition contains only zeros, and the installer refuses to go on if yours does not.

Kernel, hardware description, initramfs and boot table belong together, because the table holds their lengths and checksums. All scripts write partitions 8, 6, 4 and 1 as one set, with the table last.

## 5. Starting from the USB stick

```mermaid
flowchart TD
    K(["kernel from the stick"]):::input --> L["LED blinks fast<br/>network and SSH at RESCUE_ADDRESS"]:::step
    L --> P["power for the USB port,<br/>find the stick by sata.uImage"]:::step
    P --> S{"stick found?"}:::step
    S -- "no" --> RES(["small rescue system in RAM<br/>key-only SSH"]):::stop
    S -- "yes" --> LOG["saves a log in nas-logs"]:::step --> N{"nas-root.img there and<br/>no file no-debian?"}:::step
    N -- "no" --> RES
    N -- "yes" --> M{"Debian image<br/>mounts?"}:::step
    M -- "no" --> RES
    M -- "yes" --> DEB(["full Debian from the image<br/>SSH at ADDRESS"]):::out
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
    classDef stop fill:#fee2e2,stroke:#b91c1c,color:#111827
```

Code: [`usb-stick/init`](../usb-stick/init). The driver that powers the disk is loaded only by Debian or by `disk-on`. In the small rescue system the NAS disk is not even switched on.

The SSH key of the rescue system is made at every start, so its fingerprint changes each time. That is expected.

## 6. Starting from the disk, and the safety net

```mermaid
sequenceDiagram
    participant BL as boot loader
    participant CF as bootConfig
    participant IN as initramfs
    participant DE as Debian
    BL->>CF: read
    CF-->>BL: "2:B:1"
    BL->>IN: start slot B
    IN->>CF: write "0:F:0" = slot A next
    Note over IN,CF: from here on any crash or power cut<br/>leads to a slot that works
    IN->>DE: mount partition 23, start systemd
    Note over DE: boot-ok waits 20 s,<br/>checks SSH and the network
    DE->>CF: write "2:B:1" = slot B next
```

The boot loader has an attempt counter in `bootConfig`, but it never decreases it. Without this trick a Debian that does not come up would be started again and again.

What the next start will be:

```mermaid
stateDiagram-v2
    B: bootConfig = slot B
    A: bootConfig = slot A
    R: rescue system, LED blinks SOS
    O: Android, or the spare Debian
    [*] --> B: installation
    B --> A: initramfs, the first thing it does
    A --> B: boot-ok, Debian is up
    A --> R: Debian does not mount
    A --> O: restart before boot-ok
    O --> B: spare Debian is up (3 times at most)
    R --> O: restart
```

| Disk | Value for slot A | What starts then |
|---|---|---|
| with Android | `0:F:0:;` | Android |
| without Android (`install-empty`, `reclaim-android`) | `2:A:1:;` | the same Debian, with the spare kernel from slot A |

**With Android in slot A this net has a hole.** A power cut before `boot-ok` starts Android, and Android makes swap on partition 23 at every start, over Debian. [`reclaim-android`](12-permanent-debian.md) closes it.

The spare slot of a disk without Android keeps the kernel from the installation, or from the day Android was removed. If Debian starts from it, `boot-ok` selects slot B again, because usually only the power has failed. After three such starts in a row it stays on slot A and says so in the log.

One gap remains: a kernel that hangs **before** the initramfs has no chance to select the other slot. Then the USB stick helps, and a [trial boot](06-trial-boot.md) avoids the problem. Code: [`installer/init-disk`](../installer/init-disk), [`installer/keep-debian`](../installer/keep-debian).

## 7. Installation next to Android

```mermaid
flowchart TD
    ST(["Debian runs from the stick"]):::input --> CK{"disk layout as<br/>from the factory?"}:::step
    CK -- "no" --> STOP(["STOP<br/>nothing written"]):::stop
    CK -- "yes" --> BA["1-backup<br/>partitions 1 to 18 to the stick,<br/>compared with the disk"]:::step
    BA --> CP(["copy on your computer"]):::out
    BA --> PR["2-prepare<br/>new boot table, simulation<br/>of both slots"]:::step
    PR --> CH{"3-install: slot B empty?<br/>backup matches? SMART good?"}:::step
    CH -- "no" --> STOP
    CH -- "yes, with --yes" --> W1["23: Debian, copied file by file<br/>and compared"]:::own
    W1 --> W2["8, 6, 4: kernel, hardware<br/>description, initramfs"]:::own
    W2 --> W3["1: boot table"]:::own
    W3 --> W4["18: bootConfig = slot B"]:::own
    W4 --> RB(["reboot into Debian"]):::out
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef own fill:#dcfce7,stroke:#15803d,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
    classDef stop fill:#fee2e2,stroke:#b91c1c,color:#111827
```

Until the last box the NAS still starts Android, because `bootConfig` points to slot A. (Android started after the first box makes its swap there again; the installation then starts from the beginning. If slot B has already been written, [put the backup back](05-recovery.md#restoring-partitions-from-the-usb-stick) first.) A power cut in the middle costs you nothing but time.

Every image is read back from the disk after writing. The disk cache is dropped first, so the comparison is with the platters, not with memory.

`nas-install` runs these same three scripts and adds the questions. With `usb-wizard.sh` the wizard waits until your computer has a checked copy of the backup.

## 8. Installation on an empty disk

```mermaid
flowchart TD
    ST(["install-empty --erase SERIAL"]):::input --> CK{"right serial number?<br/>no Android on it?<br/>not mounted, at least 16 GB?"}:::step
    CK -- "no" --> STOP(["STOP<br/>nothing written"]):::stop
    CK -- "yes" --> Z["old boot table wiped"]:::own
    Z --> G["factory partition layout,<br/>partition 24 takes the rest"]:::own
    G --> C["18: bootConfig = slot B<br/>and the file no-android"]:::own
    C --> S["23: Debian"]:::own
    S --> K["both slots: kernel, hardware<br/>description, initramfs"]:::own
    K --> T["1: boot table"]:::own
    T --> OK(["reboot into Debian"]):::out
    Z -. "interrupted anywhere here" .-> U(["the boot loader finds no table<br/>and starts from the stick again"]):::stop
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef own fill:#dcfce7,stroke:#15803d,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
    classDef stop fill:#fee2e2,stroke:#b91c1c,color:#111827
```

Here the order is turned around: the boot table goes first *and* last. Without a table the boot loader starts from the stick by itself, so an interrupted installation can simply be repeated.

`--system` skips the partitioning and keeps partition 24 with your data.

## 9. Changing the kernel

```mermaid
flowchart TD
    N(["new-kernel package<br/>from your computer"]):::input --> TB["trial boot from memory<br/>trial-boot/"]:::step
    TB -- "hangs: the watchdog restarts<br/>into the old kernel" --> OLD(["old kernel, unchanged"]):::stop
    TB -- "works" --> UK{"update-kernel: files, backup<br/>and layout correct?"}:::step
    UK -- "no" --> OLD
    UK -- "yes, with --yes" --> PK["old partitions 8, 6, 4, 1<br/>saved to previous-kernel"]:::store
    PK --> MO["new modules to /lib/modules"]:::own --> WR["partitions 8, 6, 4, 1"]:::own --> RB(["reboot"]):::out
    RB -. "update-kernel --rollback" .-> PK
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef own fill:#dcfce7,stroke:#15803d,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
    classDef stop fill:#fee2e2,stroke:#b91c1c,color:#111827
```

The trial boot is the interesting part. Cores 1 to 3 of this chip cannot be stopped by Linux, so an ordinary `kexec` refuses to work. The module `trial.ko` teaches it:

```mermaid
sequenceDiagram
    participant C0 as core 0
    participant C as cores 1 to 3
    participant W as watchdog
    participant K as new kernel
    C0->>C: go to a small loop in reserved memory
    Note over C: waiting for register 0x9801aa44,<br/>exactly as after the boot loader
    C0->>W: restart the NAS in 100 s
    C0->>K: jump to the new kernel
    K->>C: write the address to 0x9801aa44, wake up
    K->>W: 150 s more
    Note over W,K: no login within 150 s:<br/>the NAS restarts
```

If the new kernel works, you log in and stop the watchdog with `wdt 0`. If you cannot log in, the NAS restarts by itself into the kernel on the disk.

Code: [`trial-boot/trial.c`](../trial-boot/trial.c). Steps: [Trial boot](06-trial-boot.md).

## 10. The bus bug

Other 6.x kernels for this device can read the **wrong sector** from the disk, without any error message, while the video hardware is busy. This is what happens:

```mermaid
sequenceDiagram
    participant CPU
    participant SB2 as SB2 bridge
    participant RAM
    participant SATA as SATA controller
    CPU->>SB2: new disk command
    Note over SB2: the bridge is busy<br/>and holds the write back
    CPU->>SATA: start! (register write)
    SATA->>RAM: read the command
    RAM-->>SATA: the PREVIOUS command
    Note over SATA: transfers the wrong sector,<br/>reports success
    SB2->>RAM: new command, too late
```

The cure is one more write. Register `0x9801a020` empties the bridge:

```mermaid
sequenceDiagram
    participant CPU
    participant SB2 as SB2 bridge
    participant RAM
    participant SATA as SATA controller
    CPU->>SB2: new disk command
    CPU->>SB2: 0x1234 to 0x9801a020
    SB2->>RAM: new command
    CPU->>SATA: start! (register write)
    SATA->>RAM: read the command
    RAM-->>SATA: the NEW command
```

| Kernel | Reads under video load | Wrong |
|---|---|---|
| without the patch | about 580,000 | **64** |
| with the patch | about 1,080,000 | **0** |

The patch puts this into every memory barrier and every register write of the kernel (`mb()`, `wmb()`, `writel()`), so it protects all devices, not just the disk. For kernels without it there is the module `rtd1295-bus-sync`, which guards only the disk. More in [Kernel](02-kernel.md#the-sb2-bus-bug-the-disk-returned-the-wrong-sector).

## 11. Video hardware

```mermaid
flowchart TD
    H264(["H.264, MPEG-2, MPEG-4"]):::input --> CODA["CODA980<br/>video1"]:::step
    VP9(["VP9, 8 bit"]):::input --> G2["Hantro G2<br/>video2"]:::step
    HEVC(["HEVC, 8 and 10 bit,<br/>up to 4K"]):::input --> W4["WAVE410<br/>video3"]:::step
    JPG(["JPEG"]):::input --> JD["JPEG block<br/>video6"]:::step
    CODA --> MEM["pictures in memory<br/>shared as dma-buf"]:::store
    G2 --> MEM
    W4 --> MEM
    JD --> MEM
    MALI["Mali-T820<br/>renderD128"]:::step --> MEM
    MEM --> SE["SE: scaling, cropping<br/>video4"]:::step --> MEM
    MEM --> ENC["CODA980 encoder<br/>video0"]:::step --> OH(["H.264, MPEG-4"]):::out
    MEM --> JE["JPEG encoder<br/>video5"]:::step --> OJ(["JPEG"]):::out
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
```

The blocks pass pictures to each other in memory. The processor only says which buffer is next, so a whole chain "HEVC in, smaller H.264 out" hardly loads it. An example is in [Other examples](07-video.md#other-examples).

A wrong register can freeze this chip completely. `video-start` therefore loads one block at a time and leaves a marker on the disk first:

```mermaid
flowchart TD
    S(["service video"]):::input --> B{"bus bug fixed in the kernel,<br/>or by the module?"}:::step
    B -- "no" --> OFF(["video stays off"]):::stop
    B -- "yes" --> M{"marker of this block left<br/>from the last start?"}:::step
    M -- "yes: it froze the NAS" --> SK(["skip this block only"]):::stop
    M -- "no" --> W["write the marker"]:::store --> L["load the driver, wait 2 s"]:::step --> D["remove the marker"]:::store
    D -- "next: CODA980, G2, WAVE410, SE,<br/>JPEG, random numbers, Mali" --> M
    SK --> M
    D --> R(["all blocks ready"]):::out
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
    classDef stop fill:#fee2e2,stroke:#b91c1c,color:#111827
```

**Memory.** One 4K 10-bit HEVC film needs about 360 MB in large continuous pieces, and the NAS has 1 GB. The hardware description marks 384 MiB as a shared area: programs and the disk cache use it like any other memory, and Linux moves them out when a video block asks.

## 12. Films and streaming

### A film drawn on the NAS

```mermaid
flowchart TD
    PRJ(["HyperFrames project"]):::input --> HP["hf-page.mjs<br/>on your computer"]:::step --> PAGE["one HTML file<br/>with fonts and scripts"]:::store
    PAGE --> NF["nas-film"]:::step
    NF -- "seek(time)" --> CH["Chromium<br/>without a window"]:::step
    CH -- "OpenGL ES" --> GPU["Mali draws<br/>the frame"]:::step
    GPU --> EGL["own libEGL.so.1:<br/>the GPU converts it to NV12"]:::step
    EGL -- "directly into its buffer" --> ENC["CODA980<br/>encoder"]:::step --> MP4(["film.mp4<br/>without sound"]):::out
    ENC -. "next frame" .-> NF
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
```

The usual way, a screenshot of every frame, takes about 350 ms at 1920×1080, because the picture is copied to the processor three times and compressed. Here it never leaves the graphics memory. A real project renders at 20 to 23 frames per second.

The library `libEGL.so.1` in `/usr/local/lib/nas-film` is a thin layer over the system one. Only `nas-film` uses it. Code: [`video/film/`](../video/film).

### Frames drawn on another computer

```mermaid
flowchart LR
    SRC(["ffmpeg or any program<br/>raw NV12 frames"]):::input -- "TCP, up to 29 frames/s<br/>on gigabit Ethernet" --> NS["nas-stream<br/>one allowed sender"]:::step
    NS -- "received into<br/>the encoder's buffers" --> ENC["CODA980<br/>encoder"]:::step --> F(["out.h264"]):::out
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
```

A raw frame of 1920×1080 has 3.1 MB, so the network is the limit here, not the encoder, which manages about 36 frames per second. Commands: [Streaming raw frames](07-video.md#streaming-raw-frames-to-the-encoder).

## 13. A disk that can sleep

Debian lives on the same disk as the data. Any program that writes a log line would wake it, so the writes are caught on the way:

```mermaid
flowchart TD
    LOG(["system journal, Samba logs,<br/>time stamps"]):::input --> RAM["files in RAM<br/>on the disk only as<br/>a rare journal copy"]:::store
    OTHER(["other small writes"]):::input --> CACHE["waiting in memory<br/>your files 10 minutes,<br/>others 6 hours at most"]:::store
    CACHE --> FW{"flush-writes, every minute:<br/>does somebody use the disk,<br/>or is it time?"}:::step
    FW -- "yes" --> DISK["written now"]:::own
    FW -- "no" --> WAIT["keep waiting"]:::step --> CACHE
    PCS(["a computer looks at<br/>a mapped drive"]):::input --> DIR["directories kept<br/>in memory longer"]:::store
    DISK --> IDLE["hd-idle: 20 minutes<br/>without disk activity"]:::step --> SL(["disk stops"]):::out
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef own fill:#dcfce7,stroke:#15803d,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
```

The price: a sudden power cut can lose the last changes, see [Programs you install](03-debian.md#programs-you-install). `flush-writes` shows when the disk fell asleep, when it woke up and which program woke it.

The LED shows the state without waking the disk. In the default mode `platter` its brightness follows the platters, and a sleeping disk is never asked anything.

## 14. Web panel

```mermaid
flowchart TD
    BR(["browser in your<br/>home network"]):::input -- "https, port 9090" --> CO["Cockpit"]:::step
    CO --> OV["Overview page:<br/>original + nas.js"]:::step
    OV -- "nas-panel state" --> NP["nas-panel"]:::step
    OV -- "led, spindown, sleep<br/>needs administrator rights" --> NP
    NP --> R(["disk, health, LED,<br/>Samba, VPN"]):::out
    NP --> SET["/etc/default/led<br/>/etc/default/hd-idle"]:::store
    CO --> FS["file browser,<br/>Samba shares"]:::step
    classDef input fill:#dbeafe,stroke:#1d4ed8,color:#111827
    classDef store fill:#fef3c7,stroke:#b45309,color:#111827
    classDef step fill:#f3f4f6,stroke:#4b5563,color:#111827
    classDef out fill:#dcfce7,stroke:#15803d,color:#111827
```

Cockpit has no place for cards of others. `nas-overview` makes a second copy of its Overview page out of links, adds two lines to it and leaves the original alone. After a Cockpit update it runs again. If the page no longer looks as expected, the panel falls back to the plain Overview. How to install it: [Web panel](03-debian.md#web-panel-optional).

## What is simplified or unknown

- **The boot loader** was read from its decompiled code and watched on one unit. What it does with a blank disk is known from the code only.
- **The bus bug**: the wrong reads, the vendor's extra write and the effect of the patch are facts. The exact timing inside the bridge is our explanation; nobody has measured the bus itself.
- **The first seconds of a start** cannot be seen without soldering a serial cable. The fast blinking LED is the first sign of life.
- **Error branches** such as time limits and repeated tries are left out of the diagrams where they do not change the main path.
- **Display and sound** need a closed program that this system does not start: [Chip blocks](10-chip-blocks.md#does-not-work-the-display-and-the-sound).
- What was tested on the device, what only in an emulator and what not at all is in [Tests](08-tests.md).
