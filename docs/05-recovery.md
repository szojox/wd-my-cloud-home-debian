# Recovery

As a diagram: [6. Starting from the disk, and the safety net](00-how-it-works.md#6-starting-from-the-disk-and-the-safety-net).

| What happened | What to do |
|---|---|
| Debian did not start, but the initramfs did | Unplug and replug the power. Android starts, because the initramfs selected it at the very beginning, **and overwrites Debian**, see [below](#android-started-and-debian-is-gone). On a disk without Android, the spare copy in slot A starts |
| No network, and the LED blinks SOS | The small rescue system is running: `ssh root@<RESCUE_ADDRESS>` |
| The NAS is silent after a kernel update | Boot from the USB stick with Reset (the boot loader is on the board, so this does not depend on the disk). Then [put the previous kernel back](#putting-the-previous-kernel-back-from-the-usb-stick). On a disk without Android use the [spare slot](#starting-the-spare-slot-from-the-usb-stick) instead |
| You want Android back | `back-to-android --yes` and `reboot`. Debian is lost, Android makes its swap over it. Impossible on a disk without Android |
| The LED blinks SOS on a disk without Android, and `reclaim-android` on the stick says that the partition table is the factory one again | the boot loader wrote it back. `reclaim-android --yes` repairs it |
| The installation on an empty disk, or "Reinstall Debian", was interrupted | Leave the stick in and switch the power on. Run `nas-install` again |
| The system is damaged, the disk was installed with `install-empty` | Start from the stick and run `nas-install`. It reinstalls the system and keeps the data |
| You have no USB stick | Connect the disk to a computer and write exactly `0:F:0:;` plus a newline to `bootConfig` on partition 18 |

**Keep the boot stick at hand**, especially when updating the kernel.

## Android started and Debian is gone

Android makes swap on partition 23 at every start. That destroys the first block of Debian's file system, and more as the swap fills. If Android has not run for long, most of it can be saved, because ext4 keeps copies of that first block. The sooner Android is stopped, the better.

Start from the stick and look first:

```
cd /root/installer; . ./common.sh; find_disk; check_layout; echo $D      # check that this is the NAS disk!
dd if=${D}23 of=/media/usb-stick/p23.img bs=1M                           # a copy, needs 2 GB free on the stick
e2fsck -fn -b 32768 -B 4096 ${D}23                                       # looks only
```

Then repair, check the files of all packages, and select slot B:

```
e2fsck -fy -b 32768 -B 4096 ${D}23; blkid ${D}23                         # the label has to be nas-root again
mount ${D}23 /mnt; cd /mnt; cat var/lib/dpkg/info/*.md5sums | md5sum -c --quiet; ls lost+found; cd /
systemctl --root=/mnt enable boot-ok; umount /mnt                         # back-to-android had switched it off
cd /root/installer; boot '2:B:1:;'; reboot
```

The same repair, done on a copy of the partition that was then written back, saved a real NAS: every package file was intact. If files are damaged, install again: first [put the backup of the boot partitions back](#restoring-partitions-from-the-usb-stick), because the installer wants an empty slot B, then run `nas-install`. Your data stays. Afterwards [remove Android](12-permanent-debian.md), so that it cannot happen again.

## Restoring partitions from the USB stick

This empties slot B and makes Android start next, **which overwrites Debian**. Use it to go back to Android or before a new installation, not after a failed kernel update.

**Only for a disk that still has Android.** Without Android this would break both slots; see [the next section](#starting-the-spare-slot-from-the-usb-stick).

After starting Debian from the stick, with the backup of the boot partitions (`nas-backup`) on the stick:

```
cd /root/installer; . ./common.sh; find_disk; check_layout; echo $D      # check that this is the NAS disk!
K=/media/usb-stick/nas-backup; (cd $K && sha256sum -c SHA256SUMS)
if no_android; then echo "STOP: no Android on this disk, do not use this backup"
else for p in 8 6 4 1; do write_part $K/p$p.img $p; done; boot '0:F:0:;'; fi      # factory state of slot B, next start: Android
```

## Putting the previous kernel back from the USB stick

After a kernel update that does not start. For a disk that still has Android; without Android start [the spare slot](#starting-the-spare-slot-from-the-usb-stick). `update-kernel` keeps the previous kernel on the disk, in `/srv/data/system/previous-kernel`. If Debian still starts, `./update-kernel --rollback` is enough. Otherwise start from the stick:

```
cd /root/installer; . ./common.sh; find_disk; check_layout; echo $D      # check that this is the NAS disk!
mountpoint -q /srv/data || mount -o ro,noload ${D}24 /srv/data
K=/srv/data/system/previous-kernel; (cd $K && sha256sum -c SHA256SUMS)      # go on only if all four are OK
if no_android; then echo "STOP: no Android on this disk, start the spare slot instead"
else for p in 8 6 4 1; do write_part $K/p$p.img $p; done; boot '2:B:1:;'; fi      # next start: Debian
```

## Starting the spare slot from the USB stick

For a disk without Android: slot A holds a complete Debian kernel, which uses the same system partition.

```
cd /root/installer; . ./common.sh; find_disk; check_layout; echo $D      # check that this is the NAS disk!
boot '2:A:1:;'; reboot
```

Debian is up from the spare slot. A minute later slot B is selected again, so repair it **before the next restart**: `./update-kernel --rollback` in the directory of the kernel package, or `./update-kernel - --yes` with a good package. If the spare slot does not start either, run `nas-install` from the stick and choose "Reinstall Debian"; your data stays.

## What not to do

- Do not write to the SPI flash, and do not use `saveenv` or states `3` and `5` in `bootConfig`.
- Do not hold Reset for more than a few seconds while Android is starting.
- Do not run other people's installers that format the whole disk.
- Do not switch the NAS on with a blank disk and no stick. The boot loader then writes its own partition table to the disk.
