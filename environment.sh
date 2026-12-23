# Shared by the build scripts. Usage: . "$(dirname "$0")/../environment.sh"
set -euo pipefail
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
[ -f "$REPO/settings.sh" ] || { echo "First: cp settings.example.sh settings.sh and edit it" >&2; exit 1; }
. "$REPO/settings.sh"
VERSION=6.18.70; RELEASE=$VERSION-sb2     # RELEASE = what uname -r shows
KERNEL=$BUILD_DIR/kernel; OUTPUT=$BUILD_DIR/output; mkdir -p "$BUILD_DIR" "$OUTPUT"
export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION= KBUILD_BUILD_USER=nas KBUILD_BUILD_HOST=build
die() { echo "STOP: $*" >&2; exit 1; }
need() { for p; do command -v "$p" >/dev/null || die "missing program $p (see the package list in README)"; done; }
