#!/bin/bash
# Kernel, hardware description (DTB) and all modules. About an hour on 8 idle threads.
. "$(dirname "$0")/../environment.sh"; need aarch64-linux-gnu-gcc make bc flex bison openssl
cd "$KERNEL"; cp "$REPO/kernel/config-$VERSION" .config; make -s olddefconfig
for s in PHY_RTK_RTD_SATAPHY USB_STORAGE USB_UAS PINCTRL_SINGLE MFD_G2227_I2C REGULATOR_G2227 I2C_RTK; do grep -q "^CONFIG_$s=m" .config || die "CONFIG_$s must be a module"; done
grep -q '^CONFIG_RTK_RBUS_BARRIER=y' .config || die "the SB2 bus barrier is missing; without it the disk can return wrong data"
nice make -s -j"$JOBS" Image dtbs; echo "kernel ready $(date +%T)"
nice make -s -j"$JOBS" modules; echo "modules ready $(date +%T)"
[ "$(cat include/config/kernel.release)" = $RELEASE ] || die "unexpected version: $(cat include/config/kernel.release)"
