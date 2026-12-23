# Copy to settings.sh and edit. settings.sh is ignored by git.
HOST_NAME=nas                     # host name
ADDRESS=192.168.1.50/24           # static address of Debian
GATEWAY=192.168.1.1               # gateway
DNS=192.168.1.1
LAN=192.168.1.0/24                # who may reach the NAS (firewall)
RESCUE_ADDRESS=192.168.1.222/24   # address of the small rescue system, must be free in your network
SSH_KEY=~/.ssh/id_ed25519.pub     # PUBLIC key, the only way to log in
ACCOUNT=nas                       # Samba account (set the password on the NAS: smbpasswd -a <account>)
TIME_ZONE=Europe/Warsaw           # time zone
BUILD_DIR=~/mch-build             # build directory, about 12 GB, on a Linux disk (not /mnt/c)
JOBS=$(nproc)                     # build threads
