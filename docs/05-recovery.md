# Recovery

As a diagram: [6. Starting from the disk, and the safety net](00-how-it-works.md#6-starting-from-the-disk-and-the-safety-net).

| What happened | What to do |
|---|---|
| Debian did not start, but the initramfs did | Unplug and replug the power. Android starts, because the initramfs selected it at the very beginning. On a disk without Android, the spare copy in slot A starts |
| No network, and the LED blinks SOS | The small rescue system is running: `ssh root@<RESCUE_ADDRESS>` |
| The NAS is silent after a kernel update | Boot from the USB stick with Reset (the boot loader is on the board, so this does not depend on the disk). Then restore the partitions |
| You want Android back | `back-to-android` and `reboot`. Impossible on a disk installed with `install-empty` |
| The installation on an empty disk was interrupted | Leave the stick in and switch the power on. Run `nas-install` again |
| The system is damaged, the disk was installed with `install-empty` | Start from the stick and run `nas-install`. It reinstalls the system and keeps the data |
| You have no USB stick | Connect the disk to a computer and write exactly `0:F:0:;` plus a newline to `bootConfig` on partition 18 |

**Keep the boot stick at hand**, especially when updating the kernel.

## Restoring partitions from the USB stick

After starting Debian from the stick, with the backup of the boot partitions (`nas-backup`) on the stick:

```
cd /root/installer; . ./common.sh; find_disk; check_layout; echo $D      # check that this is the NAS disk!
K=/media/usb-stick/nas-backup; (cd $K && sha256sum -c SHA256SUMS)
for p in 8 6 4 1; do write_part $K/p$p.img $p; done                    # factory state of slot B
boot '0:F:0:;'                                                   # next start: Android
```

The previous kernel (after a failed update) is on the disk in `/srv/data/system/previous-kernel`. Restore it with the same loop, without changing `boot`.

## What not to do

- Do not write to the SPI flash, and do not use `saveenv` or states `3` and `5` in `bootConfig`.
- Do not hold Reset for more than a few seconds while Android is starting.
- Do not run other people's installers that format the whole disk.
- Do not switch the NAS on with a blank disk and no stick. The boot loader then writes its own partition table to the disk.
