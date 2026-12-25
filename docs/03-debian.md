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
- the system journal is in RAM and `noatime` is on,
- `flush-writes` decides when waiting writes go to the disk, see below,
- `smartd` does not wake a sleeping disk,
- files that Samba changes all the time (logs, list of computers), the time synchronisation stamp and, when you install Tailscale, its log are in RAM.

A computer that has the share mapped as a drive looks at it from time to time. As long as the directory is in the NAS memory this does not wake the disk, so directories are kept there longer (`vfs_cache_pressure`). Opening files and folders not seen before wakes it, of course.

### Programs you install

Most programs write a little all the time: logs, statistics, state files. `flush-writes` lets these writes wait in RAM, whatever the program is, so that they neither keep the disk spinning nor wake it:

| What is waiting | When it goes to the disk |
|---|---|
| anything | while somebody uses the disk anyway, and once more 2 minutes after that |
| files saved through Samba, NFS, SFTP, the web panel or a terminal | after about 10 minutes, also when the disk sleeps |
| small writes of other programs | when the disk is used the next time, at 4 MB, or after 6 hours at most |

Reading is the other half. A small file or a directory that a job needs once an hour is the first thing the kernel throws out of RAM when it needs space, and then that job wakes the disk every hour. So when reading files or directories of the system has woken the disk, `flush-writes` keeps what was read in RAM from then on: the same job wakes the disk once after a start of the NAS, not every time. This takes 64 MB at most (`KEEP_MB`); the oldest go first. These files are locked in RAM, they never go to swap.

Two things still wake the disk: a program that forces its writes (`fsync`, as databases do), and one that reads something new or something on the data partition. `flush-writes` shows which one it was:

```
flush-writes             # state, when the disk slept, who woke it, what is kept in RAM, which programs force their writes
```

Such a program needs a setting of its own: a directory in RAM for files that may be lost at a restart (see `tailscaled.service.d/ram.conf` or `var-log-samba.mount` in `debian/overlay/etc/systemd/system` as examples), a longer interval, or no log. Start programs that run all the time as a service, not from a terminal, because writes from a terminal count as yours.

**The price: after a sudden power cut the small writes of programs since the last use of the disk can be missing, up to 6 hours of them, and a file that a program was just replacing can be empty.** Your own files are about 10 minutes behind at most. `poweroff` and `reboot` lose nothing. The time, the list of programs that write your files and the space for kept files are in `/etc/default/flush-writes`; with `systemctl disable --now flush-writes` everything is written after 10 to 20 minutes, and the disk sleeps less.

After a crash, look at the journal of the previous start. A copy goes to the disk when somebody has just woken it, and then every 3 hours while it keeps spinning, never more often: each copy is disk activity too and would put off the spin-down. So the last hours before the crash can be missing. The last five starts are kept:

```
ls -t /var/log/ram-journal; journalctl -D /var/log/ram-journal/<directory> -e
```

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
