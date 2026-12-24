# Everything by hand, without the wizards

As a diagram: [5. Starting from the USB stick](00-how-it-works.md#5-starting-from-the-usb-stick), [7. Next to Android](00-how-it-works.md#7-installation-next-to-android).

From an empty computer to Debian on the NAS disk, with ordinary commands. For Linux (Debian 13 or similar) and for WSL2 on Windows. The commands are the same unless a heading says otherwise. Replace what is in `<angle brackets>`.

`PC$` in a heading means the terminal on your computer, `NAS#` means an SSH session on the NAS.

## 1. PC$ Programs and the SSH key

```
sudo apt update
sudo apt install build-essential gcc-aarch64-linux-gnu bc bison flex libssl-dev libelf-dev python3 cpio kmod git curl \
  xz-utils bzip2 patch debootstrap qemu-user-static binfmt-support e2fsprogs dosfstools fdisk rsync openssh-client
ls ~/.ssh/*.pub || ssh-keygen -t ed25519        # the key is the only way to log in to the NAS
```

In WSL keep the repository and the build directory on the Linux disk (`~`), not in `/mnt/c`. If your key is in Windows, copy the pair, because SSH does not accept a private key from `/mnt/c`:

```
mkdir -p -m 700 ~/.ssh; cp /mnt/c/Users/<you>/.ssh/id_ed25519 /mnt/c/Users/<you>/.ssh/id_ed25519.pub ~/.ssh/; chmod 600 ~/.ssh/id_ed25519
```

## 2. PC$ Settings

First your network. On Linux:

```
ip -4 route show default; ip -4 -brief address
```

In WSL (its own address is internal, so ask Windows):

```
powershell.exe -NoProfile -Command "Get-NetIPConfiguration | Where-Object IPv4DefaultGateway | Format-List InterfaceAlias,IPv4Address,IPv4DefaultGateway"
```

Choose two free addresses in the same network, best outside the range the router gives out by itself. No answer to a ping means that nothing uses them now:

```
ping -c 2 192.168.1.50; ping -c 2 192.168.1.222
cp settings.example.sh settings.sh
nano settings.sh
```

| Setting | What to put there |
|---|---|
| `ADDRESS` | address of the NAS with the network prefix, for example `192.168.1.50/24` |
| `RESCUE_ADDRESS` | the second free address, for the small rescue system |
| `GATEWAY`, `DNS` | address of the router |
| `LAN` | your network, for example `192.168.1.0/24`. Only it can reach the NAS |
| `SSH_KEY` | the **public** key, `~/.ssh/id_ed25519.pub` |
| `HOST_NAME`, `ACCOUNT`, `TIME_ZONE` | name of the NAS, account for the shares, time zone |

These settings go into the image. After a change run step 3 again; it takes minutes, not hours.

## 3. PC$ Build

```
bash build-all.sh
ls -l ~/mch-build/output/usb-stick
```

There should be five files: `sata.uImage`, `rescue.sata.dtb`, `rescue.root.sata.cpio.gz_pad.img`, `nas-root.img`, `SHA256SUMS`.

## 4. PC$ USB stick on Linux

Plug it in and find its name. **Check the size and the model twice: the next commands erase the whole disk.**

```
lsblk -o NAME,TRAN,SIZE,MODEL,MOUNTPOINTS
```

With `/dev/sdX` replaced by the name of the stick:

```
sudo umount /dev/sdX?*                                    # "not mounted" is fine
sudo wipefs -a /dev/sdX
echo ',,c' | sudo sfdisk --label dos /dev/sdX
sudo mkfs.vfat -F 32 -n NAS /dev/sdX1
sudo mkdir -p /mnt/nas-stick
sudo mount -o uid=$(id -u) /dev/sdX1 /mnt/nas-stick
cp ~/mch-build/output/usb-stick/* /mnt/nas-stick/
sudo umount /mnt/nas-stick                                # waits until everything is written
sudo mount -o ro /dev/sdX1 /mnt/nas-stick                 # read it back
(cd /mnt/nas-stick && sha256sum -c SHA256SUMS)
sudo umount /mnt/nas-stick
```

## 5. PC$ USB stick in WSL

WSL does not see USB disks, but it can use the drive letter from Windows.

1. In Windows Explorer right-click the stick, *Format*, file system **FAT32**. Windows formats at most 32 GB this way. On a larger stick, delete the partition in Disk Management and create one of 16000 MB.
2. Check the letter:

```
powershell.exe -NoProfile -Command "Get-Volume | Where-Object DriveType -eq Removable"
```

3. Copy and check, here with the letter `E:`:

```
sudo mkdir -p /mnt/nas-stick
sudo mount -t drvfs E: /mnt/nas-stick -o uid=$(id -u),gid=$(id -g)
cp ~/mch-build/output/usb-stick/* /mnt/nas-stick/ && sync
(cd /mnt/nas-stick && sha256sum -c SHA256SUMS)
sudo umount /mnt/nas-stick
```

4. In Windows use *Safely remove hardware*.

## 6. Starting the NAS from the stick

1. Switch the NAS off. Put the stick in and connect the Ethernet cable.
2. Hold **Reset**, switch the power on, release after about 5 seconds. Not longer: if Android happens to start, a long press restores factory settings.
3. The LED blinks fast once the kernel runs. Debian answers after 1–2 minutes.

```
ssh root@192.168.1.50                           # PC$, ADDRESS from the settings
```

If SSH says that the host key has changed, because you have built a new image: `ssh-keygen -R 192.168.1.50`. If only `RESCUE_ADDRESS` answers, Debian did not start; see [recovery](05-recovery.md).

Check that you are on the stick and that everything works. The first command must print `/dev/loop0`:

```
findmnt -no SOURCE /                            # NAS#
systemctl --failed; ip -4 -brief address; lsblk
```

Nothing has been written to the NAS disk so far.

## 7a. Disk with the factory Android

Your data and Android stay. First the backup of the boot partitions:

```
cd /root/installer                              # NAS#
./1-backup
```

Copy it to your computer. You need it to undo everything and for every kernel update:

```
scp -r root@192.168.1.50:/media/usb-stick/nas-backup ~/          # PC$
(cd ~/nas-backup && sha256sum -c SHA256SUMS)
```

Then the installation. Read what the second command prints before you run the third:

```
./2-prepare                                     # NAS#   calculates the boot table and simulates the boot loader
./3-install                                     # only checks, and lists what it would write
./3-install --yes
reboot                                          # without Reset
```

`3-install` writes partitions 23, 8, 6, 4 and 1, and `bootConfig` last. It reads every image back. If it is interrupted before the last step, the NAS still starts Android, because Debian sits in the unused slot.

To remove Android at once, instead of [a few days later](12-permanent-debian.md), add this before `reboot`. **There is no way back to Android afterwards:**

```
./reclaim-android                               # only checks
./reclaim-android --yes                         # Debian in both slots, 6.3 GB for the system
```

## 7b. Empty disk

**This erases the whole disk.** It has to be at least 16 GB and use 512-byte logical sectors (4Kn disks are refused).

```
cd /root/installer                              # NAS#
./install-empty                                 # only checks, and prints the serial number
./install-empty --erase <serial>               # new partition table, Debian in both slots, empty data partition
reboot                                          # without Reset
```

The boot table is written last. If the installation is interrupted, the NAS starts from the stick again and you can repeat it. `--erase` refuses a disk with the factory Android: to give one up, wipe it on a computer first. There is no way back to Android on such a disk.

Later, to replace a damaged system and keep the data: start from the stick and run `./install-empty --system <serial>`.

## 8. NAS# First steps on the disk

The first start takes about 2 minutes. Take the stick out when the NAS answers, and keep it: it is also the rescue disk.

```
findmnt -no SOURCE /                            # now /dev/sda23
smbpasswd -a nas                                # password for the shares, the account is ACCOUNT
ls -l /srv/data                                 # the data
data-writable                                   # old data is read-only at first; this makes it writable. Not needed after 7b
```

The share is `\\192.168.1.50\data` in Windows and `smb://192.168.1.50/data` in Linux.

What the wizard would ask about, by hand:

| What | Commands |
|---|---|
| Name | `hostnamectl set-hostname <name>`, the same name in `/etc/hosts` and in `netbios name` in `/etc/samba/smb.conf` |
| Address | `/etc/systemd/network/10-eth0.network`. For an automatic one replace the `Address`, `Gateway` and `DNS` lines with `DHCP=yes` |
| Another home network | also the `saddr` line in `/etc/nftables.conf` and `LAN` in `/etc/nas.conf` |
| Another SSH key | add the public key to `/root/.ssh/authorized_keys` |
| Spin-down after 30 minutes (1800 s) | `sed -i -E 's/(-a [^ ]+ -i )[0-9]+/\11800/' /etc/default/hd-idle` |
| LED | `led breathe` tries a mode, `/etc/default/led` keeps it. [List of modes](03-debian.md) |
| Time zone | `timedatectl set-timezone Europe/Warsaw` |
| No automatic updates | `systemctl disable --now apt-daily.timer apt-daily-upgrade.timer` |
| Web panel | `bash /root/panel/install-panel`, then `passwd <account>` and `https://192.168.1.50:9090` |

Run `reboot` after the changes. All of them are read at the start.

Hardware codecs:

```
systemctl enable --now video
```

The [firmware](07-video.md#firmware) is already in the image. To use the factory version instead, on a disk that still has Android: `mount -o ro /dev/sda19 /mnt && nas-firmware /mnt/vendor/modules /usr/lib/firmware; umount /mnt`.

Rendering films needs Chromium, about 0.6 GB on the system partition: `install-film`. Then see [Films](07-video.md#films).
