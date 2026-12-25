# Shared installer functions. Partition layout of the single-bay WD My Cloud Home (boot loader 4.1.4), see gpt.py.
LAYOUT="1:34:2014 2:2048:65536 3:67584:65536 4:133120:65536 5:198656:2048 6:200704:2048 8:210944:65536 18:434176:65536 23:9609216:4194304 24:13803520:"
WIDE=${LAYOUT/23:9609216:4194304/23:499712:13303808}      # after reclaim-android: Debian also has the space of partitions 19-22
die() { echo "STOP: $*" >&2; exit 1; }
sata_disks() { for d in /sys/block/sd*; do case "$(readlink -f "$d")" in */ata[0-9]*) basename "$d";; esac; done; }
find_disk() { local L d # the only SATA disk with a partition 24 ("find_disk empty": the only SATA disk); TEST_DISK is only for tests on an image file
  if [ -n "${TEST_DISK:-}" ]; then D=$TEST_DISK; else
    L=$(for d in $(sata_disks); do [ "${1:-}" != empty ] && [ ! -e "/sys/block/$d/${d}24" ] || echo "/dev/$d"; done)
    [ "$(echo "$L" | wc -w)" = 1 ] || die "cannot find exactly one NAS disk"; D=$L; fi
  N=$(basename "$D"); }
sector() { cat /sys/class/block/$N$1/start; }
wide() { [ "$(sector 23)" = 499712 ]; }
check_layout() { local l=$LAYOUT x p s r; ! wide || l=$WIDE; for x in $l; do IFS=: read -r p s r <<< "$x"; [ "$(sector $p)" = "$s" ] || die "partition $p does not start where it does from the factory"
  [ -z "$r" ] || [ "$(cat /sys/class/block/$N$p/size)" = "$r" ] || die "partition $p does not have its factory size"; done; }
md() { md5sum < $D$1 | cut -d' ' -f1; }
not_mounted() { for p; do ! findmnt -rn -S $D$p >/dev/null || die "partition $p is mounted"; done; }
read_boot() { M=$(mktemp -d); mount -t vfat -o ro ${D}18 $M || die "cannot mount partition 18"; R=$(cat $M/${1:-bootConfig} 2>/dev/null || true); umount $M; rmdir $M; echo "$R"; }
no_android() { [ "$(read_boot no-android)" = yes ]; }     # Debian in both slots (install-empty or reclaim-android)
boot() { # 8 bytes in the existing bootConfig file on partition 18. Never use states 3 and 5: they write to SPI and format the disk!
  case "$1" in '2:B:1:;') ;; '0:F:0:;') ! no_android || die "there is no Android on this disk";; '2:A:1:;') no_android || die "slot A is Android, use 0:F:0:;";; *) die "bootConfig not allowed: $1";; esac
  M=$(mktemp -d); mount -t vfat -o sync ${D}18 $M || die "cannot mount partition 18"; [ "$(stat -c %s $M/bootConfig)" = 8 ] || { umount $M; die "bootConfig has a different size"; }
  printf '%s\n' "$1" | dd of=$M/bootConfig conv=notrunc,fsync status=none; umount $M; rmdir $M; [ "$(read_boot)" = "$1" ] || die "bootConfig was not written"; echo "bootConfig = $1"; }
write_part() { # file, partition: write, then verify by reading back from the disk
  dd if="$1" of=$D$2 bs=1M conv=fsync status=none; echo 3 > /proc/sys/vm/drop_caches; n=$(stat -c %s "$1"); [ "$(head -c $n $D$2 | sha256sum)" = "$(sha256sum < "$1")" ] || die "partition $2 reads back different from file $1"; echo "partition $2: written and verified ($n B)"; }
from_stick() { [ "$(findmnt -no SOURCE /)" = /dev/loop0 ] || die "run this from Debian started from the USB stick"; }
smart() { [ -n "${TEST_DISK:-}" ] || smartctl -H -d sat $D | grep -q PASSED || die "SMART reports a disk problem"; }
system_size() { U=$(df -BM --output=used / | tail -1 | tr -dc 0-9); [ $U -lt 1500 ] || die "system too large: $U MB"; }
copy_system() { # the running system -> partition 23, compared file by file (without the journal copy, which flush-writes changes meanwhile); then the wizard's answers (ANSWERS) are applied to the copy
  mkfs.ext4 -q -F -L nas-root -m 1 -O ^orphan_file ${D}23; T=$(mktemp -d); Z=$(mktemp -d); mount --bind / $Z; mount ${D}23 $T
  trap 'umount $T $Z 2>/dev/null || true' EXIT
  rsync -aHAX --numeric-ids --exclude=/var/log/ram-journal $Z/ $T/; rm -f $T/etc/machine-id; touch $T/etc/machine-id; sync
  rsync -aHAXncO --numeric-ids --delete --out-format='%n' --exclude=/lost+found --exclude=/var/log/ram-journal --exclude=/etc/machine-id --exclude=/var/lib/samba --exclude=/var/cache --exclude=/var/lib/systemd --exclude=/var/lib/smartmontools $Z/ $T/ > /tmp/differences; [ ! -s /tmp/differences ] || { head /tmp/differences; die "the copied system differs from the original"; }
  rm -f $T/etc/nas-disk-done; sed -i '\# /srv/data ext4 #d' $T/etc/fstab      # nas-disk sets the disk up again at the first start from it
  echo "system copied and compared"; [ -z "${ANSWERS:-}" ] || ./configure-system $T "$ANSWERS"
  umount $T $Z; trap - EXIT; e2fsck -fn ${D}23 >/dev/null 2>&1 || die "file system error on 23"; }
