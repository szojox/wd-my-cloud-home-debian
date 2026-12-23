# Kernel

As a diagram: [2. From sources to the USB stick](00-how-it-works.md#2-from-sources-to-the-usb-stick), [10. The bus bug](00-how-it-works.md#10-the-bus-bug).

`6.18.70-sb2` = the [symops/monarch-6.18](https://github.com/symops/monarch-6.18) port (6.18.59 with support for this board) + official stable patches from kernel.org + two patches from `kernel/patches` (the bus bug below, and 384 MiB of memory that the video blocks can claim). `kernel/1-download.sh` downloads exactly these versions and checks their checksums.

## Configuration

`kernel/config-6.18.70` has about 2500 modules. The rule: everything is a module, and only what must be built in is built in, because the boot loader limits the kernel size. It includes nftables, WireGuard, policy routing, containers, USB LTE modems, NTFS, zram, HDMI-CEC and infrared remote controls. There is no KVM.

These must stay **modules**: `PHY_RTK_RTD_SATAPHY` (loaded by the initramfs), `USB_STORAGE`, `USB_UAS`, `PINCTRL_SINGLE`, `MFD_G2227_I2C`, `REGULATOR_G2227`, `I2C_RTK`.

Built in for the video drivers: CMA, DMA-BUF heaps and device tree overlays.

## The SB2 bus bug: the disk returned the wrong sector

This is the most important difference from other 6.x kernels for this device.

- **Symptom:** while the video blocks work, the SATA controller sometimes runs a stale command and returns a **different sector**, with no error at all. A write would land in the wrong place. In the test: 64 wrong reads in about 580,000. We caught none without video work (about 400,000 reads), but the mechanism does not depend on video.
- **Cause:** the SB2 bridge can hold back CPU writes to memory after a later register write has already reached the device. An ordinary barrier (`dsb`) does not flush it.
- **The vendor's solution:** the 4.9 kernel writes `0x1234` to register `0x9801a020` in every `wmb()` (`CONFIG_RTK_RBUS_BARRIER`).
- **Our patch** does the same in 6.18, in `mb()`, `wmb()` and `writel()`. Changing `wmb()` alone is not enough, because `writel()` in 6.18 uses the weaker `dma_wmb()`.
- **Result:** over a million reads under full video load, no errors.

For a kernel without this patch there is the `rtd1295-bus-sync` module, which does it for the disk only. `video-start` does not enable video when neither the patch nor the module is there.

To check a running system: `dmesg | grep SB2`.

## Changing the version

1. Add the next `incr` patches to `kernel-org-patches.sha256` and change `VERSION` in `environment.sh`.
2. Rename the configuration file and change the version condition in `video/video.service`.
3. Always rebuild the video modules for the new kernel.
4. Before installing it, do a [trial boot without writing to the disk](06-trial-boot.md).
