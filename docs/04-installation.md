# Installation with the wizards

As a diagram: [7. Next to Android](00-how-it-works.md#7-installation-next-to-android), [8. On an empty disk](00-how-it-works.md#8-installation-on-an-empty-disk), [9. Changing the kernel](00-how-it-works.md#9-changing-the-kernel).

You do not have to use them: [Everything by hand](09-by-hand.md) leads through the same steps on Linux and WSL with ordinary commands.

## 1. USB stick

`bash usb-wizard.sh` on the computer does all of this and then opens the installer from section 2. What to know about it:

- **Linux:** it lists USB disks only. A stick that is already FAT32 can keep its files; otherwise you confirm the erasing by typing the serial number.
- **WSL2:** it uses the drive letters Windows gives to removable disks. Windows formats at most 32 GB as FAT32, so on a larger stick first make a smaller partition in Disk Management.
- `--dir <directory>` copies to a stick that is already mounted, for example when the wizard does not see it.
- It reads every file back from the stick and compares checksums.
- Hardware video needs nothing extra, on a disk without Android too: the [codec firmware](07-video.md#firmware) is already in the image. To use other versions, put your `ve1.bin` and `ve2.bin` in `<build directory>/firmware` first, and the wizard copies them to the stick.

Then start the NAS from the stick:

1. Switch the NAS off, plug the stick in and connect the Ethernet cable.
2. Press **Reset**, switch the power on, release after about 5 seconds. Do not hold it longer: if Android happens to start, a long press restores factory settings.
3. The LED blinks fast once the kernel runs. Debian answers after 1–2 minutes.

A small rescue system answers at `RESCUE_ADDRESS`. You stay in it if Debian does not start, or if the stick has an empty file named `no-debian`. It does not touch the NAS disk until you run `disk-on` (read-only).

Nothing has changed on the disk so far. Check that everything works: `systemctl --failed`, `ls /srv/data`, `ip a`.

## 2. The wizard

This wizard runs on the NAS, started from the stick. `usb-wizard.sh` opens it for you. By hand, use SSH:

```
ssh -t root@<ADDRESS> nas-install
```

It recognises the disk and asks about everything else: name, address (fixed or automatic) and MTU, SSH keys, the Samba account and password, the web panel, read-only or writable data, spin-down time, LED mode (shown live on the device), time zone, updates and hardware video. Nothing is written before the summary screen.

| Disk | What the wizard does |
|---|---|
| with the factory Android | asks **Try it first** or **For good**. Makes the backup, then installs into slot B. With `usb-wizard.sh` a checked copy of the backup lands on your computer before anything is written. Your data stays. Android stays only with "Try it first"; "For good" [removes it](12-permanent-debian.md) at once, after you type the last characters of the serial number |
| empty, or with other contents | erases the **whole disk**. You have to type its serial number |
| made earlier by this installer | reinstalls the system and keeps the data partition |

A lost connection does not interrupt the writing. Run `nas-install` again to see how it went; the log is in `/run/installer/log.txt`. `nas-install --demo` is a demonstration that writes nothing, and `nas-install --answers <file.json>` installs without questions.

The same steps with separate commands are in [Everything by hand](09-by-hand.md).

After "Try it first", use Debian for a few days and then [make it permanent](12-permanent-debian.md). Do not leave it half way: with Android still in slot A, a power cut during a start is enough to lose Debian.

## 3. Kernel update

On the computer, after a build: `bash installer/kernel-package.sh`. Copy `output/new-kernel` and the `nas-backup` directory to the NAS, for example to `/srv/data/system`. Then, in the `new-kernel` directory:

```
./update-kernel /srv/data/system/nas-backup          # checks only
./update-kernel /srv/data/system/nas-backup --yes
reboot
```

On a disk without Android there is no `nas-backup` to give; write `-` in its place. Slot A keeps the kernel it has. While slot B is being written, slot A is selected, so a power cut leaves a NAS that starts; Debian then stays on slot A until you repeat the update or roll it back.

To roll back: `./update-kernel --rollback`. This also works with a kernel saved before Android was removed; slot A stays as it is. Do a [trial boot](06-trial-boot.md) first: a kernel that hangs before the initramfs keeps slot B in a loop, and then only the USB stick helps.
