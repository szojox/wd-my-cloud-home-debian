#!/bin/bash
# Debian 13 arm64 for the NAS: a directory, then the nas-root.img image for the USB stick. Needs root (chroot, file ownership).
. "$(dirname "$0")/../environment.sh"; [ "$(id -u)" = 0 ] || exec sudo --preserve-env=HOME bash "$0" "$@"
need debootstrap qemu-aarch64-static mkfs.ext4 curl
R=$BUILD_DIR/debian; [ -f "$SSH_KEY" ] || die "no public key $SSH_KEY"
grep -qE '^(ssh-|ecdsa-|sk-)' "$SSH_KEY" || die "$SSH_KEY does not look like a PUBLIC key"
c() { chroot "$R" /usr/bin/env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin DEBIAN_FRONTEND=noninteractive LC_ALL=C.UTF-8 HOME=/root "$@"; }
trap 'for m in dev sys proc; do umount -l "$R/$m" 2>/dev/null || true; done' EXIT
if [ ! -e "$R/etc/debian_version" ]; then mkdir -p "$R"; debootstrap --arch=arm64 --variant=minbase --include=systemd-sysv,udev,dbus,kmod,iproute2,ca-certificates,openssh-server,python3-minimal trixie "$R" https://deb.debian.org/debian; fi
for m in proc sys dev; do mountpoint -q "$R/$m" || mount --bind /$m "$R/$m"; done
rm -f "$R/etc/resolv.conf"; cat /etc/resolv.conf > "$R/etc/resolv.conf"; printf '#!/bin/sh\nexit 101\n' > "$R/usr/sbin/policy-rc.d"; chmod 755 "$R/usr/sbin/policy-rc.d"
cat > "$R/etc/apt/sources.list" <<X
deb https://deb.debian.org/debian trixie main contrib non-free-firmware
deb https://deb.debian.org/debian trixie-updates main contrib non-free-firmware
deb https://security.debian.org/debian-security trixie-security main contrib non-free-firmware
X
echo 'APT::Install-Recommends "false";' > "$R/etc/apt/apt.conf.d/90nas"
c apt-get -q update; c apt-get -qy dist-upgrade </dev/null
c apt-get -qy install python3 samba nftables systemd-resolved systemd-timesyncd systemd-zram-generator hd-idle hdparm smartmontools unattended-upgrades v4l-utils \
  zstd nano less htop cron iputils-ping ethtool usbutils lsof curl rsync e2fsprogs dosfstools file tzdata bash-completion </dev/null
c apt-get clean
# settings
cp -r --remove-destination --no-preserve=mode,ownership "$REPO/debian/overlay/." "$R/"
for f in etc/nftables.conf etc/systemd/network/10-eth0.network etc/samba/smb.conf; do sed -i "s#@LAN@#$LAN#g; s#@ADDRESS@#$ADDRESS#g; s#@GATEWAY@#$GATEWAY#g; s#@DNS@#$DNS#g; s#@HOST_NAME@#$HOST_NAME#g; s#@ACCOUNT@#$ACCOUNT#g" "$R/$f"; done
! grep -rn '@[A-Z_]*@' "$R/etc/nftables.conf" "$R/etc/systemd/network" "$R/etc/samba/smb.conf" || die "some settings were not filled in"
find "$R/usr/local/bin" "$R/usr/local/sbin" -type f -exec chmod 755 {} +; chmod 755 "$R/etc/nftables.conf"     # not the links: "nas-install" points outside this tree
echo "$HOST_NAME" > "$R/etc/hostname"; printf '127.0.0.1 localhost\n127.0.1.1 %s\n::1 localhost ip6-localhost\n' "$HOST_NAME" > "$R/etc/hosts"
ln -sf "/usr/share/zoneinfo/$TIME_ZONE" "$R/etc/localtime"; echo "$TIME_ZONE" > "$R/etc/timezone"
mkdir -p "$R/srv/data" "$R/root/.ssh"; chmod 700 "$R/root/.ssh"; cp "$SSH_KEY" "$R/root/.ssh/authorized_keys"; chmod 600 "$R/root/.ssh/authorized_keys"; chown -R 0:0 "$R/root/.ssh"
c id "$ACCOUNT" >/dev/null 2>&1 || c useradd -M -d /nonexistent -s /usr/sbin/nologin "$ACCOUNT"
# kernel modules, video drivers, installer tools
rm -rf "$R/usr/lib/modules/$RELEASE"; make -s -C "$KERNEL" INSTALL_MOD_PATH="$R/usr" INSTALL_MOD_STRIP=1 modules_install; rm -f "$R/usr/lib/modules/$RELEASE/build"
if [ -d "$OUTPUT/video" ]; then install -Dm644 -t "$R/usr/lib/modules/$RELEASE/extra/video" "$OUTPUT"/video/*.ko; install -m755 "$REPO/video/video-start" "$R/usr/local/sbin/"; install -m755 "$REPO/video/firmware.py" "$R/usr/local/sbin/nas-firmware"; install -m644 "$REPO/video/video.service" "$R/etc/systemd/system/"
  install -m755 "$OUTPUT/tools/nas-stream" "$REPO/video/film/nas-film" "$R/usr/local/bin/"; install -m755 "$REPO/video/film/install-film" "$R/usr/local/sbin/"; install -Dm644 "$OUTPUT/tools/libEGL.so.1" "$R/usr/local/lib/nas-film/libEGL.so.1"
  mkdir -p "$R/usr/lib/firmware"; [ ! -f "$REPO/video/firmware/ve1.bin" ] || python3 "$REPO/video/firmware.py" "$REPO/video/firmware" "$R/usr/lib/firmware"; fi
/sbin/depmod -b "$R/usr" -F "$KERNEL/System.map" $RELEASE 2>/dev/null || c depmod $RELEASE
mkdir -p "$R/boot"; cp "$KERNEL/.config" "$R/boot/config-$RELEASE"; cp "$KERNEL/System.map" "$R/boot/System.map-$RELEASE"
install -m644 "$REPO/installer/common.sh" "$R/usr/local/lib/nas/"; install -m755 "$REPO/installer/keep-debian" "$REPO/installer/back-to-android" "$R/usr/local/bin/"; install -m644 "$REPO/installer/boot-ok.service" "$R/etc/systemd/system/"
rm -rf "$R/root/installer"; mkdir -p "$R/root/installer"; install -m755 -t "$R/root/installer" "$REPO"/installer/{1-backup,2-prepare,3-install,install-empty,reclaim-android,wizard,configure-system,slotb.py,gpt.py}; install -m644 -t "$R/root/installer" "$REPO/installer/common.sh" "$OUTPUT"/slot-b/*
ln -sf /root/installer/wizard "$R/usr/local/bin/nas-install"; ln -sf /root/installer/reclaim-android "$R/usr/local/bin/reclaim-android"
printf 'LAN="%s"\nACCOUNT="%s"\n' "$LAN" "$ACCOUNT" > "$R/etc/nas.conf"
rm -rf "$R/root/panel"; cp -r --no-preserve=ownership "$REPO/panel" "$R/root/panel"; chmod 755 "$R"/root/panel/{install-panel,nas-panel,nas-overview}   # optional web panel, installed by hand
c systemctl -q enable systemd-networkd systemd-resolved systemd-timesyncd nftables ssh smbd nmbd hd-idle led.service flush-writes.service nas-disk.service big-dirs.service boot-ok.service var-cache-samba.mount var-log-samba.mount var-lib-systemd-timesync.mount
c systemctl -q disable samba-ad-dc 2>/dev/null || true; c systemctl -q mask samba-ad-dc 2>/dev/null || true
c passwd -q -l root; rm -f "$R/usr/sbin/policy-rc.d" "$R/etc/machine-id" "$R"/etc/ssh/ssh_host_*; touch "$R/etc/machine-id"; ln -sf ../run/systemd/resolve/stub-resolv.conf "$R/etc/resolv.conf"
mkdir -p "$R/etc/systemd/system/ssh.service.d"; printf '[Service]\nExecStartPre=\nExecStartPre=/usr/bin/ssh-keygen -A\nExecStartPre=/usr/sbin/sshd -t\n' > "$R/etc/systemd/system/ssh.service.d/host-keys.conf"
for m in dev sys proc; do umount -l "$R/$m"; done; trap - EXIT
M=$(du -sxm "$R" | cut -f1); echo "system: $M MB"; [ "$M" -lt 1400 ] || die "too large, the system partition has 2 GB"
rm -f "$OUTPUT/nas-root.img"; truncate -s $((M+450))M "$OUTPUT/nas-root.img"; mkfs.ext4 -q -F -L nas-root -m 1 -O ^orphan_file -d "$R" "$OUTPUT/nas-root.img"; [ -z "${SUDO_UID:-}" ] || chown "$SUDO_UID:$SUDO_GID" "$OUTPUT/nas-root.img"
echo "IMAGE READY: $OUTPUT/nas-root.img"
