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
IMG_DIR="$OBJ/releasedir/images"

if [ ! -d "$SRC" ]; then
    echo "Error: NetBSD source tree not found at $SRC" >&2
    exit 1
fi

echo "==> Building GENERIC_CORVETTE and NetBSD/i386 ISO image..."
mkdir -p "$IMG_DIR"
rm -f "$IMG_DIR"/NetBSD-*-i386.iso

cd "$SRC"
./build.sh -U -u -m i386 -j "$(nproc)" \
    -O "$OBJ" -T "$TOOLS" \
    kernel=GENERIC_CORVETTE iso-image

if [ ! -f "$KERNEL" ]; then
    echo "Error: expected kernel not produced at $KERNEL" >&2
    exit 1
fi

ISO_BUILT="$(find "$IMG_DIR" -maxdepth 1 -name 'NetBSD-*-i386.iso' | head -n 1 || true)"
if [ -z "$ISO_BUILT" ] || [ ! -f "$ISO_BUILT" ]; then
    echo "Error: iso-image did not produce a NetBSD-*-i386.iso in $IMG_DIR" >&2
    exit 1
fi

cp "$ISO_BUILT" "$OUT"
echo "==> Created: $OUT"
