#!/usr/bin/env bash
set -euo pipefail

# Build a bootable NetBSD/i386 test ISO containing GENERIC_CORVETTE
# (with options MCAVERBOSE, SCSIDEBUG, DDB, VGA + serial console)
# for community hardware testing on PS/2 Model 90/95 and PC Server 500.

ROOT="${CORV_ROOT:-$(cd "$(dirname "$0")/../.." && pwd)}"
SRC="$ROOT/refs/netbsd-src"
OBJ="$ROOT/build/obj-i386"
TOOLS="$ROOT/build/tools-i386"
KERNEL="$OBJ/sys/arch/i386/compile/GENERIC_CORVETTE/netbsd"
OUT="$ROOT/build/netbsd-corvette-i386.iso"

if [ ! -f "$KERNEL" ]; then
    echo "Error: $KERNEL not found. Run build.sh kernel=GENERIC_CORVETTE first." >&2
    exit 1
fi

echo "==> Staging NetBSD/i386 bootable ISO with GENERIC_CORVETTE..."
cd "$SRC"
./build.sh -U -u -m i386 -j "$(nproc)" \
    -O "$OBJ" -T "$TOOLS" \
    kernel=GENERIC_CORVETTE iso-image

ISO_BUILT=$(find "$OBJ/releasedir/images" -name "NetBSD-*.iso" | head -n 1 || true)
if [ -n "$ISO_BUILT" ]; then
    cp "$ISO_BUILT" "$OUT"
    echo "==> Created: $OUT"
else
    echo "==> iso-image finished; check $OBJ/releasedir/images/"
fi
