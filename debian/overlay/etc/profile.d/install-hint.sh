# Debian runs from the USB stick: say how to install it
case $- in *i*) [ "$(findmnt -no SOURCE / 2>/dev/null)" != /dev/loop0 ] || printf '\nThis Debian runs from the USB stick. To install it on the disk, type:  \033[1mnas-install\033[0m\n\n';; esac
