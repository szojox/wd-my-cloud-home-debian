# Making Debian permanent

After the installation next to Android, slot A still holds Android. That is a way back, but also a trap:

- Every start from slot B first selects slot A, and slot B is selected again only about a minute later, when Debian is fully up. **One power cut in that minute is enough to start Android.**
- Android runs `mkswap` on partition 23 at every start. That is the partition Debian lives on, so **Debian is damaged at once**, and more of it is overwritten as the swap fills. ([How to repair it](05-recovery.md#android-started-and-debian-is-gone).)

`reclaim-android` removes the trap. Slot A becomes a spare copy of Debian's boot files, and the system partition grows from 2 to 6.3 GB, because Android's partitions 19–22 are no longer needed.

Use Debian for a few days first. **Afterwards there is no way back to Android from the disk.** Your data partition is not written, but have a backup of important files anyway.

## In short

On the NAS, in Debian started from the disk:

```
reclaim-android          # checks only, says what comes next
reclaim-android --yes    # step 1: slot A
reclaim-android --yes    # step 2: moves the system, then restarts the NAS by itself
reclaim-android --yes    # step 3, after the restart: the system partition grows
```

You can stop after any step and go on days later. Step 1 alone already removes the trap. After an error or a power cut, run the same command again: it finds out by itself what is done.

If you start the NAS from the USB stick, a single `reclaim-android --yes` does all three steps. In `nas-install` the same thing is the choice **For good**, which asks for the last characters of the disk's serial number. The default is **Try it first**.

## What each step does

| Step | What is written | If the power goes off |
|---|---|---|
| 1. Slot A | partitions 2, 5, 3 (kernel, hardware description, initramfs: a copy of slot B, which has just proved that it works), then the boot table, then the file `no-android` on partition 18 | slot B is not touched and starts |
| 2. Move | a new file system over partitions 19–22, the system copied into it file by file and compared, then the new partition table | before the table is written the old system starts, afterwards the copy |
| 3. Grow | the file system takes the space of the old partition 23 | ext4 finishes or repeats it |

The switch in step 2 is one write. The old and the new partition table differ only in the first 4096 bytes of the disk, which is one physical sector on disks with 4096-byte sectors, such as the factory one. Partitions 1–18 and 24 stay exactly where they were.

Step 2 stops Samba, the web panel, cron and updates for the last pass of the copy. A lost SSH connection does not interrupt anything; the log is in `/run/reclaim-android.log`.

The tool refuses to start when something is not as expected: Debian runs from the spare slot, slot B has a kernel that has not been started yet, an Android partition is mounted or in `/etc/fstab`, packages are being installed, SMART reports a problem, or the partition table is unknown.

## The disk afterwards

| No. | Before | After |
|---|---|---|
| 2, 3, 5 | Android's kernel, initramfs, hardware description | spare copy for Debian |
| 7, 9–17 | Android's audio firmware and GOLD copies | unchanged, not used |
| 19–22 | Android system and data, 4.3 GB | gone |
| 23 | Debian, 2 GB, from sector 9609216 | Debian, 6.3 GB, from sector 499712 |
| 24 | your data | unchanged |

There is **one** Debian. The two slots only hold two sets of boot files for it, so nothing has to be kept in step.

## Power cuts

| What happens | What starts next |
|---|---|
| Debian starts from slot B and gets fully up | slot B |
| The power goes off during that start | the same Debian through slot A. Once it is up, it selects slot B again |
| Slot B fails three times in a row | Debian stays on slot A and says so: `systemctl status boot-ok`. [Update the kernel](04-installation.md#3-kernel-update) to repair slot B |

To try the spare slot once:

```
. /usr/local/lib/nas/common.sh; find_disk; boot '2:A:1:;'; reboot
cat /dev/.nas-slot       # after the restart: A. After one more restart: B
```

## Things to know

- **Kernel updates** still go into slot B. There is no Android any more, so write `-` instead of the backup directory: `./update-kernel - --yes`.
- **Keep the USB stick.** If the boot loader ever finds neither a boot table nor a stick, it writes the factory partition table to the disk. Your data survives that, because partition 24 does not move, but Debian is not found: the LED blinks SOS. Start from the stick and run `reclaim-android --yes`; it puts the right table back.
- **Reinstalling** from the stick (`nas-install`, "Reinstall Debian") keeps the new layout and your data.
- **Disks made by `install-empty`** have Debian in both slots already, but the 4.3 GB are unused there too. The same command does steps 2 and 3 on them.

## An installation from before this tool

Copy the files from the repository to the NAS and run them from there. The kernel package has to be from this repository as well, because the initramfs must know disks without Android; otherwise step 1 stops before it writes anything.

```
scp installer/{reclaim-android,common.sh,slotb.py,gpt.py} root@<ADDRESS>:/root/installer/
ssh root@<ADDRESS> 'chmod 755 /root/installer/reclaim-android; /root/installer/reclaim-android'
```

Also copy `installer/keep-debian` to `/usr/local/bin/`, so that the spare slot goes back to slot B by itself.

## More space without removing Android

Large directories that Debian can start without are kept on the data partition, in `/srv/data/system/debian`, as soon as that partition is writable (`data-writable`): the package cache and lists, Chromium for `nas-film`, `/opt` and `/home`. So what a user installs for themselves (`pip`, `npm` and the like) does not fill the system partition. Without the data partition these directories are empty; `root` has its home in `/root` and can always log in.

```
big-dirs                 # shows what is where
big-dirs back            # moves everything back
```

Add your own to `/etc/default/big-dirs`. Only directories that are not needed for starting are accepted. A service that uses such a directory needs `After=big-dirs.service`. Docker is not among them, it has its own setting for this (`data-root`). A directory that a running program uses is moved at the next start. The programs themselves (`/usr`) stay on the system partition on purpose: Debian has to come up even when the data partition does not.

## Optional: a swap file

Debian swaps to compressed RAM (zram), which is enough for normal use. For heavy work such as rendering films you can add a file as a reserve. It is used only when zram is full, and using it keeps the disk awake. Do this after step 3:

```
fallocate -l 1G /swapfile && chmod 600 /swapfile && mkswap /swapfile
echo '/swapfile none swap sw,pri=1 0 0' >> /etc/fstab && swapon -a
```
