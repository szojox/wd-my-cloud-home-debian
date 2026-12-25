# System

As a diagram: [13. A disk that can sleep](00-how-it-works.md#13-a-disk-that-can-sleep), [14. Web panel](00-how-it-works.md#14-web-panel).

`debian/build.sh` builds Debian 13 (trixie, arm64) with `debootstrap` and adds the files from `debian/overlay`. Values such as `@ADDRESS@` come from `settings.sh`. The [installation wizard](04-installation.md) can change all of them for the system on the disk.

| Part | Setting |
|---|---|
| Login | SSH key only, `root` account, password locked |
| Network | static address, `systemd-networkd` |
| Firewall | nftables: full access from the home network, everything else dropped |
| Samba | `data` share, SMB2 and newer. Set the password yourself: `smbpasswd -a <account>` |
| Data | `/srv/data`, **read-only** at first. `data-writable` makes it writable permanently |
| Memory | swap in compressed RAM (zram). [A swap file](12-permanent-debian.md#optional-a-swap-file) is optional |
| Space | package cache, Chromium, `/opt` and `/home` are on the data partition once that is writable: [`big-dirs`](12-permanent-debian.md#more-space-without-removing-android) |
| Updates | automatic, during the day, so that the disk is not woken at night |

Files on the data partition are owned by Android accounts. The Samba account needs access to them: check the numbers with `ls -ln /srv/data` and, if needed, change the account's number (`usermod -u`) instead of changing the owner of every file.

The server's SSH keys and `machine-id` are created at the first start, so they are not in the image.

## Disk spin-down

The system is on the same platters as the data, so it has to be quiet:

- `hd-idle` stops the disk after 20 idle minutes,
- the system journal is in RAM, `noatime` is on, writes are collected for up to 10 minutes,
- every minute `flush-writes` flushes pending writes, but only if the disk is spinning anyway,
- `smartd` does not wake a sleeping disk,
- small files that are written all the time are in RAM: Samba's logs and list of computers, the time synchronisation stamp and, when you install Tailscale, its log.

A computer that has the share mapped as a drive looks at it from time to time. As long as the directory is in the NAS memory this does not wake the disk, so directories are kept there longer (`vfs_cache_pressure`). Opening files and folders not seen before wakes it, of course.

After a crash, look at the journal of the previous start. A copy goes to the disk when the disk has just woken up, and then every 3 hours while it keeps spinning, never more often: each copy is disk activity too and would put off the spin-down. So the last hours before the crash can be missing. The last five starts are kept:

```
ls -t /var/log/ram-journal; journalctl -D /var/log/ram-journal/<directory> -e
```

If the disk still wakes up, `/run/disk-sleep.log` shows when. To see who does it:

```
cd /sys/kernel/tracing; echo 1 > events/block/block_rq_issue/enable; echo 1 > events/ext4/ext4_mark_inode_dirty/enable
hdparm -y /dev/sda; sleep 1200; cat trace            # process name in the first column; "ino" is the file number
find / -xdev -inum <number>                          # which file it is
echo 0 > events/enable
```

The side effect: a sudden power cut can lose the latest changes, usually from the last minute. Shut down with `poweroff`.

## LED

`led <mode>` changes the light at once. The mode at start is in `/etc/default/led`, for example `MODE="platter"`.

| Mode | What you see |
|---|---|
| `platter` (default) | up to half brightness: the disk is stopped, spinning up or spinning. Flashes on top: bright for reads, dimmer for writes. `platter 120` sets the maximum brightness |
| `disk` | flash on disk activity |
| `breathe`, `heartbeat`, `double`, `spark` | breathing, heartbeat, double flash, short spark every 5 s |
| `slow`, `fast`, `sos` | slow blinking, fast blinking, SOS |
| `temp` | number of flashes: 1 = below 60 °C, 2 = 60–69, 3 = 70–79, 4 = 80 and above |
| `vpn <address>` | dim light when the address answers a ping, double flash when it does not |
| `auto` | off from 22:00 to 7:00, dim during the day, SOS from 80 °C |
| `on 0-255`, `dim`, `night`, `off` | steady at a given brightness, dim, barely visible, off |

During boot the LED blinks fast once the kernel runs. SOS from the initramfs means that Debian did not start and the small rescue system is waiting.

## Web panel (optional)

Cockpit with a file browser, Samba shares and extra cards on the Overview page: disk (state, health, spin-down time, "Spin down now"), space, system, LED (mode and brightness), Samba connections, and VPN when Tailscale is installed.

```
bash /root/panel/install-panel      # on the NAS, once Debian runs from the disk; needs internet access
passwd <account>                     # ACCOUNT from settings.sh; Cockpit does not let root in
```

Then open `https://<ADDRESS>:9090`. The browser warns about a self-signed certificate. Only the home network has access. The installer gives that account administrator rights (`sudo`) and moves the Samba shares to Samba's registry, where the panel edits them. The NFS packages come as a dependency and stay disabled.

Cockpit has no place for foreign cards, so `nas-overview` creates a copy of the Overview page in `/usr/local` made of links. The original stays untouched, and with an unknown page layout the ordinary Overview comes back.
