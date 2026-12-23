#!/bin/bash
# Sources: symops port (6.18.59 + support for this board) + stable patches from kernel.org up to 6.18.70 + patches from kernel/patches.
. "$(dirname "$0")/../environment.sh"; need git patch curl xz sha256sum
COMMIT=395551cbe0a273dcbd19a4d989dff998af2a1eb3
[ ! -e "$KERNEL" ] || die "$KERNEL already exists (remove it to start again)"
T=$KERNEL.new; rm -rf "$T"; mkdir -p "$T" "$BUILD_DIR/patches"
git -C "$T" init -q; git -C "$T" fetch -q --depth 1 https://github.com/symops/monarch-6.18.git $COMMIT; git -C "$T" -c advice.detachedHead=false checkout -q FETCH_HEAD
cd "$BUILD_DIR/patches"
while read -r _ p; do [ -f $p ] || { curl -fsSL "https://cdn.kernel.org/pub/linux/kernel/v6.x/incr/$p.xz" | xz -d > $p.part; mv $p.part $p; }; done < "$REPO/kernel/kernel-org-patches.sha256"
sha256sum -c --quiet "$REPO/kernel/kernel-org-patches.sha256"
cd "$T"
while read -r _ p; do echo "== $p"; patch -p1 -s --no-backup-if-mismatch < "$BUILD_DIR/patches/$p" || die "$p does not apply"; done < "$REPO/kernel/kernel-org-patches.sha256"
for p in "$REPO"/kernel/patches/*.patch; do echo "== $(basename "$p")"; patch -p1 -s --no-backup-if-mismatch < "$p"; done
mv "$T" "$KERNEL"; echo "SOURCES READY: $KERNEL"
