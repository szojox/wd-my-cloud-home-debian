#!/bin/bash
# Wizard for your computer (Linux or WSL2 on Windows): settings -> build -> USB stick -> waits for the NAS -> opens the installer on it.
#   bash usb-wizard.sh                    everything, step by step; steps already done are skipped
#   bash usb-wizard.sh --connect           only connect to a NAS started from the stick
#   bash usb-wizard.sh --disk /dev/sdX    Linux: use this disk instead of choosing from the list
#   bash usb-wizard.sh --dir DIR      copy to a stick that is already mounted in DIR
set -euo pipefail; export LC_ALL=C.UTF-8
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); U=$HERE/settings.sh; WSL=; ! grep -qi microsoft /proc/version || WSL=1
if [ -t 1 ]; then G=$'\e[1m'; Z=$'\e[32m'; Y=$'\e[33m'; R=$'\e[31m'; S=$'\e[2m'; N=$'\e[0m'; else G= Z= Y= R= S= N=; fi
step() { printf '\n%s── %s ──%s\n\n' "$G" "$*" "$N"; }
ok() { printf '%s√%s %s\n' "$Z" "$N" "$*"; }
warn() { printf '%s! %s%s\n' "$Y" "$*" "$N"; }
stop() { printf '\n%sSTOP: %s%s\n' "$R" "$*" "$N" >&2; exit 1; }
ask() { # variable question default [check function]
  local o; while :; do IFS= read -r -p "$2${3:+ $S[$3]$N}: " o || stop "no answer"; o=${o:-$3}; if [ -z "${4:-}" ] || "$4" "$o"; then printf -v "$1" %s "$o"; return; fi; done; }
confirm() { local o; IFS= read -r -p "$1 $S[${2:-y}]$N: " o || stop "no answer"; case ${o:-${2:-y}} in [yY]*) ;; *) return 1;; esac; }

# ---------------------------------------------------------------- settings
ip_number() { local a b c d; [[ $1 =~ ^([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})$ ]] || return 1; for a in "${BASH_REMATCH[@]:1}"; do [ $((10#$a)) -le 255 ] || return 1; done; a=${BASH_REMATCH[1]} b=${BASH_REMATCH[2]} c=${BASH_REMATCH[3]} d=${BASH_REMATCH[4]}; echo $(((10#$a<<24)+(10#$b<<16)+(10#$c<<8)+10#$d)); }
ip4() { echo $(($1>>24&255)).$(($1>>16&255)).$(($1>>8&255)).$(($1&255)); }
network_of() { local a p; [[ $1 == */* ]] || return 1; p=${1#*/}; [[ $p =~ ^[0-9]+$ ]] && [ "$p" -ge 8 ] && [ "$p" -le 30 ] || return 1; a=$(ip_number "${1%/*}") || return 1; echo "$(ip4 $((a & (0xffffffff<<(32-p) & 0xffffffff))))/$p"; }
v_ip() { ip_number "$1" >/dev/null || { warn "an address looks like 192.168.1.50"; return 1; }; }
v_name() { [[ $1 =~ ^[a-z0-9]([a-z0-9-]{0,13}[a-z0-9])?$ ]] || { warn "small letters, digits and - (at most 15)"; return 1; }; }
v_account() { [[ $1 =~ ^[a-z][a-z0-9_-]{0,30}$ && $1 != root ]] || { warn "small letters and digits, not root"; return 1; }; }
v_zone() { [[ $1 =~ ^[A-Za-z0-9_+/-]+$ ]] && [ -f "/usr/share/zoneinfo/$1" ] || { warn "for example Europe/Warsaw"; return 1; }; }
v_key() { local k=${1/#\~/$HOME}; [ -f "$k" ] && grep -qE '^(ssh-|ecdsa-|sk-)' "$k" || { warn "this is not a file with a PUBLIC key"; return 1; }; }
v_free() { v_ip "$1" || return 1; [ "$(network_of "$1/$MASK")" = "$LAN" ] || { warn "it has to be in $LAN"; return 1; }; [ "$1" != "$GATEWAY" ] && [ "$1" != "${ADDRESS%/*}" ] || { warn "already used above"; return 1; }
  ! ping -c1 -W1 "$1" >/dev/null 2>&1 || { warn "$1 answers a ping now, so something uses it"; confirm "Use it anyway?" n; }; }
my_network() { # -> address prefix gateway of this computer in the home network
  if [ -n "$WSL" ]; then powershell.exe -NoProfile -Command 'Get-NetIPConfiguration | Where-Object { $_.IPv4DefaultGateway -and $_.NetAdapter.Status -eq "Up" } | Select-Object -First 1 | ForEach-Object { "$($_.IPv4Address[0].IPAddress) $($_.IPv4Address[0].PrefixLength) $($_.IPv4DefaultGateway[0].NextHop)" }' </dev/null 2>/dev/null | tr -d '\r'
  else local g i; read -r g i < <(ip -4 route show default | awk '{print $3,$5; exit}') || return 0; ip -4 -o addr show dev "$i" | awk -v g="$g" '{split($4,a,"/"); print a[1],a[2],g; exit}'; fi; }
ask_settings() {
  local mine= MASK= g= k; read -r mine MASK g < <(my_network) || true; ADDRESS=; [ -n "$MASK" ] || { MASK=24; g=192.168.1.1; mine=$g; }
  echo "Enter accepts the suggestion. The installer on the NAS lets you change everything once more."; echo
  ask HOST_NAME "Name of the NAS" nas v_name; ask GATEWAY "Address of your router" "$g" v_ip; LAN=$(network_of "$GATEWAY/$MASK"); local p; p=$(ip_number "${LAN%/*}")
  ask ADDRESS "Address for the NAS, free in your network" "$(ip4 $((p+50)))" v_free; ask RESCUE_ADDRESS "Second free address, for the rescue system" "$(ip4 $((p+222 < p+(1<<(32-MASK))-1 ? p+222 : p+51)))" v_free
  ADDRESS=$ADDRESS/$MASK; RESCUE_ADDRESS=$RESCUE_ADDRESS/$MASK; ask DNS "DNS server" "$GATEWAY" v_ip; ask ACCOUNT "Account for the shared folders" nas v_account; ask TIME_ZONE "Time zone" "$(cat /etc/timezone 2>/dev/null || echo Europe/Warsaw)" v_zone
  k=$(ls ~/.ssh/id_*.pub 2>/dev/null | head -1 || true)
  if [ -z "$k" ]; then echo; echo "You log in to the NAS with an SSH key, and you have none yet."; confirm "Create one in ~/.ssh/id_ed25519?" || stop "a key is needed"; mkdir -p -m 700 ~/.ssh; ssh-keygen -t ed25519 -f ~/.ssh/id_ed25519; k=~/.ssh/id_ed25519.pub; fi
  ask SSH_KEY "PUBLIC SSH key" "$k" v_key; SSH_KEY=${SSH_KEY/#\~/$HOME}; ask BUILD_DIR "Build directory (12 GB, not on /mnt/c)" "$HOME/mch-build"; BUILD_DIR=${BUILD_DIR/#\~/$HOME}
  { echo "# Written by usb-wizard.sh. Ignored by git."; for k in HOST_NAME ADDRESS GATEWAY DNS LAN RESCUE_ADDRESS SSH_KEY ACCOUNT TIME_ZONE BUILD_DIR; do printf '%s=%q\n' $k "${!k}"; done; echo 'JOBS=$(nproc)'; } > "$U.new"; mv "$U.new" "$U"; ok "saved in settings.sh"; }

# ---------------------------------------------------------------- the stick
MNT=; cleanup() { [ -z "$MNT" ] || { sudo umount "$MNT" 2>/dev/null || true; rmdir "$MNT" 2>/dev/null || true; }; [ -z "${SOCK:-}" ] || { [ ! -S "$SOCK/s" ] || ssh -o ControlPath="$SOCK/s" -O exit nas 2>/dev/null || true; rm -rf "$SOCK"; }; }; trap cleanup EXIT
choose() { # question, then lines "value<TAB>description" -> CHOICE
  local n=0 o q=$1; shift; for o; do n=$((n+1)); printf '  %s%d%s  %s\n' "$G" $n "$N" "${o#*$'\t'}"; done; echo
  while :; do IFS= read -r -p "$q $S[1-$n]$N: " o || stop "no answer"; [[ $o =~ ^[0-9]{1,2}$ ]] && [ "$o" -ge 1 ] && [ "$o" -le $n ] && break; done; o=${!o}; CHOICE=${o%%$'\t'*}; }
mount_stick() { MNT=$(mktemp -d); sudo mount "$@" -o "uid=$(id -u),gid=$(id -g)${OPTS:-}" "$MNT" || { rmdir "$MNT"; MNT=; stop "the stick could not be mounted"; }; }

unmount_all() { local x m; for x in $(lsblk -nrpo NAME "$1"); do for m in $(awk -v x="$x" '$1==x {print $2}' /proc/self/mounts); do sudo umount "$(printf %b "$m")"; done; done; }
stick_linux() {
  local d=${DISK:-} l=() x p keep
  for x in lsblk sfdisk wipefs blkid mkfs.vfat; do PATH=$PATH:/usr/sbin:/sbin command -v $x >/dev/null || stop "missing program $x: sudo apt install dosfstools fdisk util-linux"; done
  while [ -z "$d" ]; do l=(); while IFS= read -r x; do l+=("$x"); done < <(lsblk -dnpro NAME,TRAN,SIZE,VENDOR,MODEL | awk '$2=="usb" && $3!="0B" {gsub(/\\x20/," "); printf "%s\t%s  %s %s %s\n",$1,$1,$3,$4,$5}')
    if [ ${#l[@]} = 0 ]; then IFS= read -r -p "No USB stick found. Plug it in and press Enter: " _ || stop "no answer"; sleep 2; else choose "Which one" "${l[@]}"; d=$CHOICE; fi; done
  [ -b "$d" ] && [ "$(lsblk -dno TYPE "$d")" != part ] || stop "$d is not a whole disk"
  d=$(readlink -f "$d"); case $(lsblk -dno TRAN "$d" | tr -d ' ')/$d in usb/*|*/dev/loop*) ;; *) stop "$d is not a USB disk";; esac
  # lsblk shows one mount point per disk, so the full list comes from the kernel
  for x in $(lsblk -nrpo NAME "$d"); do ! grep -q "^$x " /proc/swaps || stop "$x is used as swap"
    awk -v x="$x" '$1==x && $2 !~ "^/(media|run/media|mnt)/" {z=1; print "  " x " is mounted in " $2} END {exit z}' /proc/self/mounts || stop "$d is in use by this system"; done
  lsblk -o NAME,SIZE,FSTYPE,LABEL,MOUNTPOINT "$d"; echo; p=$(lsblk -nrpo NAME,TYPE "$d" | awk '$2=="part"{print $1; exit}'); keep=n
  if [ -n "$p" ] && [ "$(sudo blkid -p -s VERSION -o value "$p")" = FAT32 ]; then confirm "The stick is already FAT32. Keep the files that are on it?" && keep=y; fi
  if [ $keep = n ]; then local s; s=$(lsblk -dno SERIAL "$d" | tr -d ' '); s=${s:-${d#/dev/}}
    printf '\n%sEVERYTHING on %s (%s) will be erased.%s\n' "$R" "$d" "$(lsblk -dno SIZE "$d" | xargs)" "$N"; ask x "To confirm, type $s" ""; [ "$x" = "$s" ] || stop "not confirmed, nothing was erased"
    unmount_all "$d"; sudo wipefs -qa "$d"; echo ',,c' | sudo sfdisk -q --wipe always --label dos "$d"; sudo partprobe "$d" 2>/dev/null || true; for x in 1 2 3 4 5 6 7 8 9 10; do p=$(lsblk -nrpo NAME,TYPE "$d" | awk '$2=="part"{print $1; exit}'); [ -z "$p" ] || break; sleep 0.5; done
    [ -b "$p" ] || stop "the new partition did not show up"; sudo mkfs.vfat -F 32 -n NAS "$p" >/dev/null; ok "formatted"; fi
  unmount_all "$d"; PART=$p; mount_stick "$p"; }

ps_() { powershell.exe -NoProfile -Command "$1" </dev/null 2>/dev/null | tr -d '\r'; }
stick_wsl() {
  local l letter fs size off
  while :; do l=(); while IFS= read -r x; do [ -z "$x" ] || l+=("$x"); done < <(ps_ 'Get-Volume | Where-Object { $_.DriveType -eq "Removable" -and $_.DriveLetter -and $_.Size } | ForEach-Object { "$($_.DriveLetter)`t$($_.DriveLetter):  $([math]::Round($_.Size/1GB,1)) GB  $($_.FileSystem)  $($_.FileSystemLabel)" }')
    [ ${#l[@]} = 0 ] || break; IFS= read -r -p "Windows sees no USB stick. Plug it in and press Enter: " _ || stop "no answer"; sleep 2; done
  choose "Which one" "${l[@]}"; letter=$CHOICE; [[ $letter =~ ^[A-Z]$ ]] || stop "strange drive letter"
  fs=$(ps_ "(Get-Volume -DriveLetter $letter).FileSystem"); size=$(ps_ "(Get-Volume -DriveLetter $letter).Size"); off=$(ps_ "(Get-Partition -DriveLetter $letter).Offset")
  [ "${off:-1}" != 0 ] || stop "this stick has no partition table. In Windows open Disk Management, create one partition on it and start again"
  if [ "$fs" != FAT32 ]; then
    [ "$size" -le 34359738368 ] || stop "Windows does not format more than 32 GB as FAT32. In Disk Management delete the partition on the stick, create a new one of 16000 MB with FAT32 and start again"
    printf '\n%sThe stick is %s, FAT32 is needed. EVERYTHING on %s: will be erased.%s\n' "$R" "${fs:-not formatted}" "$letter" "$N"; ask x "To confirm, type the drive letter" ""; [ "${x^^}" = "$letter" ] || stop "not confirmed, nothing was erased"
    echo "Windows asks for permission in its own window."
    ps_ "Start-Process powershell -Verb RunAs -Wait -ArgumentList '-NoProfile','-Command','if ((Get-Volume -DriveLetter $letter).DriveType -eq ''Removable'' -and (Get-Volume -DriveLetter $letter).Size -eq $size) { Format-Volume -DriveLetter $letter -FileSystem FAT32 -NewFileSystemLabel NAS }'" || true
    [ "$(ps_ "(Get-Volume -DriveLetter $letter).FileSystem")" = FAT32 ] || stop "formatting failed. Format $letter: as FAT32 in Windows Explorer and start again"; ok "formatted"; fi
  LETTER=$letter; mount_stick -t drvfs "$letter:"; }

copy_files() { # to $1
  local c=$1 z=$OUTPUT/usb-stick f w; [ -d "$c" ] && [ -w "$c" ] || stop "cannot write to $c"
  [ ! -e "$c/wd_uboot.bin" ] || stop "the stick has a file named wd_uboot.bin and the boot loader would run it. Remove it first"
  w=$(($(du -cb "$z"/* | tail -1 | cut -f1)/1048576+600)); for f in "$z"/*; do [ ! -f "$c/$(basename "$f")" ] || w=$((w-$(stat -c %s "$c/$(basename "$f")")/1048576)); done
  [ "$(df -BM --output=avail "$c" | tail -1 | tr -dc 0-9)" -ge $w ] || stop "$w MB of free space needed on the stick"
  if [ -e "$c/no-debian" ]; then confirm "The stick has a file no-debian, which stops Debian from starting. Remove it?" && rm "$c/no-debian"; fi
  for f in "$z"/*; do echo "  $(basename "$f")  $(($(stat -c %s "$f")/1048576)) MB"; cp "$f" "$c/"; done
  for f in "ve1.bin ve2.bin" "v4l-coda980-rtd1295.bin wave410-rtd1295.bin"; do set -- $f; if [ -f "$BUILD_DIR/firmware/$1" ] && [ -f "$BUILD_DIR/firmware/$2" ]; then mkdir -p "$c/firmware"; cp "$BUILD_DIR/firmware/$1" "$BUILD_DIR/firmware/$2" "$c/firmware/"; echo "  firmware  video codecs"; fi; done
  echo "  writing the rest, this can take a few minutes on a slow stick"; sync -f "$c"; }
verify() { (cd "$1" && sha256sum -c --quiet SHA256SUMS) || stop "the files on the stick are damaged. Try again or use another stick"; ok "every file read back from the stick is correct"; }

# ---------------------------------------------------------------- the NAS
ssh_open() { timeout 2 bash -c "exec 3<>/dev/tcp/$1/22 && head -c 4 <&3 | grep -q SSH-" 2>/dev/null; }
connect() {
  local a=${ADDRESS%/*} r=${RESCUE_ADDRESS%/*} t=$SECONDS why= pr i=0 code backup; SOCK=$(mktemp -d); touch "$BUILD_DIR/nas-stick-known-hosts"
  local k=${SSH_KEY%.pub}; SSH=(ssh -o ControlMaster=auto -o ControlPath="$SOCK/s" -o ControlPersist=120 -o ConnectTimeout=8 -o ServerAliveInterval=15 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$BUILD_DIR/nas-stick-known-hosts" -o PreferredAuthentications=publickey); [ ! -f "$k" ] || SSH+=(-i "$k"); SSH+=("root@$a")
  echo "Waiting for $a (Ctrl+C stops; later: bash usb-wizard.sh --connect)"
  until ssh_open "$a"; do i=$((i+1)); [ ! -t 1 ] || printf '\r  %s  %d:%02d ' "$(printf %s '|/-\' | cut -c$((i%4+1)))" $(((SECONDS-t)/60)) $(((SECONDS-t)%60))
    if [ -z "$why" ] && [ $((SECONDS-t)) -gt 240 ]; then why=1; echo; if ssh_open "$r"; then warn "Only the small rescue system answers, so Debian did not start. Look around: ssh root@$r (logs on the stick: nas-logs)"; else warn "Nothing yet. Is the cable in, does the LED blink? If not: power off, hold Reset, power on, release after 5 seconds."; fi; fi
    [ $((SECONDS-t)) -lt "${WAIT:-1800}" ] || { echo; stop "the NAS did not answer at $a"; }; sleep 2; done; [ ! -t 1 ] || echo
  # the stick has a new host key after every build, so only a key of this address in our own file is replaced
  if ! pr=$("${SSH[@]}" 'findmnt -no SOURCE /; command -v nas-install; mkdir -p -m 700 /run/installer; rm -f /run/installer/backup-ok' 2>"$SOCK/err"); then
    if grep -q 'IDENTIFICATION HAS CHANGED' "$SOCK/err"; then warn "The NAS at $a has a different SSH host key than last time. That is normal after a new image."; confirm "Accept the new key?" || stop "not accepted"; ssh-keygen -q -R "$a" -f "$BUILD_DIR/nas-stick-known-hosts" >/dev/null 2>&1; pr=$("${SSH[@]}" 'findmnt -no SOURCE /; command -v nas-install; mkdir -p -m 700 /run/installer; rm -f /run/installer/backup-ok') || stop "cannot log in"
    else cat "$SOCK/err" >&2; stop "cannot log in to root@$a with the key $SSH_KEY"; fi; fi
  case $pr in /dev/loop0*nas-install*) ok "connected to Debian on the stick";; *) stop "$a answers, but it does not run from the stick. Switch it off, hold Reset, switch it on and release after 5 seconds";; esac
  # the installer backs up the boot partitions to the stick; this fetches a second copy in the background
  backup=$BUILD_DIR/nas-backup-$(date +%Y%m%d-%H%M%S)
  ( until "${SSH[@]}" 'cat /media/usb-stick/nas-backup/SHA256SUMS' </dev/null >"$SOCK/sums" && [ -s "$SOCK/sums" ]; do sleep 3; "${SSH[@]}" -O check || exit 0; done
    for x in "$BUILD_DIR"/nas-backup-*/; do if cmp -s "$SOCK/sums" "$x/SHA256SUMS" && (cd "$x" && sha256sum -c --quiet SHA256SUMS); then echo "$x" > "$SOCK/have"; "${SSH[@]}" 'touch /run/installer/backup-ok' </dev/null; exit 0; fi; done; mkdir "$backup.part"
    "${SSH[@]}" 'tar -C /media/usb-stick/nas-backup -c .' </dev/null | tar -C "$backup.part" -x --no-same-owner && (cd "$backup.part" && sha256sum -c --quiet SHA256SUMS) && mv "$backup.part" "$backup" && "${SSH[@]}" 'touch /run/installer/backup-ok' </dev/null ) >"$SOCK/backup.log" 2>&1 & local pk=$!
  code=0; "${SSH[@]}" -tt "COMPUTER=1 TERM=${TERM:-xterm} LANG=C.UTF-8 nas-install ${INSTALL_ARGS:-}" || code=$?
  if [ -d "$backup.part" ]; then echo "Finishing the copy of the backup"; for i in $(seq 1 90); do kill -0 $pk 2>/dev/null || break; sleep 1; done; fi
  kill $pk 2>/dev/null || true; wait $pk 2>/dev/null || true; echo
  if [ -f "$SOCK/have" ]; then ok "this computer already has the same backup: $(cat "$SOCK/have")"; elif [ -d "$backup" ]; then ok "the backup of the boot partitions is on this computer: $backup"; elif [ -d "$backup.part" ]; then warn "the backup was not copied completely. It is on the stick, in nas-backup: copy it yourself"; rm -rf "$backup.part"; fi
  [ $code = 0 ] || warn "The installer ended early or the connection was lost. Work already started goes on. Come back with: bash usb-wizard.sh --connect"; return $code; }

# ---------------------------------------------------------------- the way through
case $(uname -s) in Linux) ;; *) stop "this terminal is not Linux (MobaXterm's local terminal, Git Bash, Cygwin). Open WSL, also as a WSL session in MobaXterm, and run the wizard there";; esac
MODE=all DISK= TARGET_DIR= LETTER= PART=
while [ $# -gt 0 ]; do case $1 in --connect) MODE=connect;; --disk) DISK=${2:?}; shift;; --dir) TARGET_DIR=${2:?}; shift;; *) sed -n '2,6s/^# \{0,1\}//p' "$0"; exit 1;; esac; shift; done
printf '%sDebian for WD My Cloud Home%s\nThis wizard makes the USB stick and then opens the installer on the NAS.\n' "$G" "$N"
if [ $MODE = connect ]; then [ -f "$U" ] || stop "no settings.sh, run the whole wizard first"; . "$U"; step "The installer on the NAS"; connect; exit; fi

step "1/4  Settings"
if [ -f "$U" ]; then grep -E '^[A-Z_]+=' "$U" | grep -v JOBS | sed 's/ *#.*//; s/^/  /'; echo; confirm "Use these settings?" || { cp "$U" "$U.previous"; ask_settings; }; else ask_settings; fi
. "$U"; OUTPUT=$BUILD_DIR/output

step "2/4  Files for the stick"
P=$OUTPUT/usb-stick; why=
for f in sata.uImage rescue.sata.dtb rescue.root.sata.cpio.gz_pad.img nas-root.img SHA256SUMS; do [ -s "$P/$f" ] || why="not built yet"; done
[ -n "$why" ] || [ ! "$U" -nt "$P/nas-root.img" ] || why="the settings are newer than the files"
if [ -n "$why" ]; then echo "Building is needed: $why. The first time takes from one to several hours, later only minutes."; confirm "Build now?" || stop "nothing to copy yet"; bash "$HERE/build-all.sh"; fi
(cd "$P" && sha256sum -c --quiet SHA256SUMS) || stop "the files in $P are damaged, build them again"; ok "ready: $P"

step "3/4  USB stick"
if [ -n "$TARGET_DIR" ]; then copy_files "$TARGET_DIR"; verify "$TARGET_DIR"
else if [ -n "$WSL" ] && [ -z "$DISK" ]; then stick_wsl; else stick_linux; fi
  copy_files "$MNT"; sudo umount "$MNT"; rmdir "$MNT"; MNT=     # mounted again, so that the check reads the stick and not the memory
  if [ -n "$PART" ]; then sudo blockdev --flushbufs "$PART"; OPTS=,ro mount_stick "$PART"; else OPTS=,ro mount_stick -t drvfs "$LETTER:"; fi
  verify "$MNT"; sudo umount "$MNT"; rmdir "$MNT"; MNT=; fi
if [ -n "$LETTER" ]; then ok "the stick is ready. In Windows choose \"Safely remove hardware\" and unplug it"; else ok "the stick is ready, unplug it"; fi

step "4/4  The NAS"
cat <<X
  1. Switch the NAS off and put the stick in. Connect the Ethernet cable.
  2. Hold ${G}Reset${N}, switch the power on, release after about 5 seconds.
     Not longer: if Android happens to start, a long press restores factory settings.
  3. The LED blinks fast once the kernel runs. Debian answers after 1-2 minutes.

X
IFS= read -r -p "Press Enter when the NAS is on: " _ || true; connect
