# The NAS disk is the one on SATA. The letter (sda/sdb) depends on whether a USB stick is plugged in, so it is not used.
find_disk() { D=; for d in /sys/block/sd*; do case "$(readlink -f "$d")" in */ata[0-9]*) D=/dev/$(basename "$d"); return 0;; esac; done; return 1; }
