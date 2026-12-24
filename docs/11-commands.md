# Commands

Everything that writes to the disk only checks at first. It writes when you add `--yes`, or `--erase` or `--system` with the serial number of the disk.

## On your computer

| Command | What it does |
|---|---|
| `usb-wizard.sh` | settings, build, USB stick, connection to the installer. `--connect`: only the connection, `--dir <directory>`: copy to a stick that is already mounted |
| `build-all.sh` | only the build |
| `installer/kernel-package.sh` | package with a new kernel for `update-kernel` |
| `trial-boot/prepare.sh` | files for a [trial boot](06-trial-boot.md) |
| `video/film/render.sh` | renders a HyperFrames project on the NAS and fetches the film |

## On the NAS, started from the stick

| Command | What it does |
|---|---|
| `nas-install` | the installation wizard. `--demo` shows it without a disk, `--answers <file.json>` installs without questions |
| `1-backup`, `2-prepare`, `3-install` | the same by hand, on a disk with the factory system |
| `install-empty` | the same by hand, on an empty disk. `--erase` wipes it, `--system` keeps the data partition |
| `reclaim-android` | after `3-install`: [removes Android](12-permanent-debian.md), all steps in one go. Also repairs the partition table of a disk without Android |
| `disk-on` | small rescue system only: switches the disk on, read-only |

The numbered scripts and `install-empty` are in `/root/installer`.

## On the NAS, started from the disk

| Command | What it does |
|---|---|
| `data-writable` | makes the data partition writable |
| `led <mode>` | [LED mode](03-debian.md#led) |
| `bash /root/panel/install-panel` | installs the [web panel](03-debian.md#web-panel-optional) |
| `nas-firmware` | fetches or converts the [codec firmware](07-video.md#firmware) |
| `install-film`, `nas-film` | packages for rendering [films](07-video.md#films), and the renderer |
| `nas-stream` | takes [raw frames](07-video.md#streaming-raw-frames-to-the-encoder) from the network into the encoder |
| `update-kernel` | in the package directory: puts a [new kernel](04-installation.md#3-kernel-update) into slot B. `--rollback` brings the previous one back |
| `reclaim-android` | removes Android step by step: [Debian in both slots, 6.3 GB for the system](12-permanent-debian.md) |
| `big-dirs` | shows which large directories are [on the data partition](12-permanent-debian.md#more-space-without-removing-android). `back` moves them back |
| `back-to-android --yes` | starts Android next time. Android overwrites Debian |
