# Hardware and boot

As a diagram: [3. Power on](00-how-it-works.md#3-power-on-what-the-boot-loader-does), [4. The disk and its two slots](00-how-it-works.md#4-the-disk-and-its-two-slots).

Read from one unit: its disk layout, a dump of the SPI flash and an analysis of the boot loader code.

## Boot loader

- It lives in the SPI flash on the board, not on the disk: U-Boot 2012.07 (WD 4.1.4) and 2015.07.
- **Never overwrite it.** Only a hardware programmer can repair a mistake. Do not run `saveenv` or reset the environment: with an empty environment U-Boot may recreate the partition table.
- Reset pressed at power-on (checked for about 2 s) = boot from USB.
- A wrong checksum in the selected slot makes the boot loader fall back to USB boot on its own. It does **not** try the other slot.

### What it does with an empty disk

Read from the decompiled boot loader code. This matters when you put a new disk in:

| Situation | What happens |
|---|---|
| No disk at all | the SATA step fails and the LED blinks; starting from USB with Reset still works |
| A disk without a boot table | it starts from the USB stick on its own, without Reset |
| The same, but there is no USB stick either | it **writes its own GPT partition table to the disk** (layout version 3, the factory one), then tries the network |
| `bootConfig` missing or unreadable | it uses the slot remembered in the SPI flash |

Everything needed to start the board is in the SPI flash, so a new disk needs only three things: a GPT with partition 18 (FAT32, `bootConfig`), the boot table in sector 34, and the files it points to. `installer/gpt.py` creates the same layout as the boot loader. The result was compared with the factory disk and is byte for byte identical. Partition 24 takes all the space that is left, so larger disks work too.

## Disk partitions

| No. | Contents | After installation |
|---|---|---|
| 1 | boot table (`VERONA__`) | slot B entries added |
| 2, 3 | Android kernel and initramfs (slot A) | unchanged |
| 4 | slot B initramfs, 32 MB | ours |
| 5, 7 | Android DTB and audio firmware | unchanged |
| 6 | slot B hardware description (DTB), 1 MB | ours |
| 8 | slot B kernel, 32 MB, all zeros from the factory | ours |
| 9–17 | other Android files and GOLD copies | unchanged |
| 18 | FAT with the `bootConfig` file | 8 bytes |
| 19–22 | Android system and data | unchanged |
| 23 | Android swap, 2 GB, from sector 9609216. Android runs `mkswap` on it **at every start** | Debian |
| 24 | **your data**, ext4, from sector 13803520 | unchanged |

After [`reclaim-android`](12-permanent-debian.md) partitions 2, 3 and 5 hold a spare copy for Debian, 19–22 are gone and 23 starts at sector 499712.

## bootConfig

Exactly 8 bytes including the newline.

| Value | Meaning |
|---|---|
| `0:F:0:;` | slot A, Android |
| `2:B:1:;` | slot B, Debian |
| states `3` and `5` | **do not use**: they write to the SPI flash and format the disk |

U-Boot never returns to slot A by itself, because it does not decrease the attempt counter. That is why our initramfs writes `0:F:0:;` first thing, and the `boot-ok` service restores `2:B:1:;` only once Debian is up and the network and SSH work.

On a **disk without Android** both slots hold Debian. Then the initramfs writes `2:A:1:;` instead, slot A being a spare copy of the kernel, and `boot-ok` restores `2:B:1:;` after a good start, from slot A at most three times in a row. Partition 18 of such a disk has a file named `no-android`, which tells the scripts that there is no Android to return to.

The spare slot helps when the kernel starts but Debian does not come up. A kernel that hangs before the initramfs does not get as far as switching the slot, and then you need the USB stick.

## Boot table

Partition 1 starts with `VERONA__`, followed by a 32-bit sum of bytes. File entries are 32 bytes long: type, RAM address, position on the disk, length and checksum. From the factory there is no slot B kernel entry (type `0x2b`), so `installer/slotb.py` adds it, recalculates the checksums and **simulates the boot loader for both slots**. It stops on an unknown table.

The kernel's length and checksum are in the table, so every kernel change also means writing partition 1.

## Memory map at boot

| Address | What |
|---|---|
| `0x00020000` | U-Boot |
| `0x00200000` | unpacked kernel, must end before `0x01b00000` |
| `0x01b00000` | audio firmware (Android) |
| `0x01f00000` | DTB |
| `0x02200000` | initramfs, 4 MB |
| `0x03000000` | compressed kernel, below 20 MiB when unpacked |
| `0x9801aa44` | start register of cores 1–3 (32 bits, not memory) |

This is probably why large kernels (around 40 MiB) do not boot from USB. The scripts enforce these limits.

## USB boot

The boot loader reads `sata.uImage` (gzipped kernel), `rescue.sata.dtb` and `rescue.root.sata.cpio.gz_pad.img` (initramfs padded to 4 MB) from the first FAT partition. **The stick must not contain a file named `wd_uboot.bin`**, because the boot loader would run it.
