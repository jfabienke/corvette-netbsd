#!/usr/bin/env bash
set -euo pipefail

# Build and verify a single-disk bootable NetBSD/i386 PS/2 floppy image
# containing the Stage 2-validated PS2_CORVETTE kernel and the patched /boot
# bootloader (sys/arch/i386/stand/lib/getextmemx.c INT 15h AH=0xC7 fix).
#
# Supports:
#   FLOPPY_KB=1440 (default): 1.44 MB 3.5" HD floppy (stripped + gzip -9 kernel;
#                             works on every PS/2 1.44 MB and 2.88 MB drive).
#   FLOPPY_KB=2880:           2.88 MB 3.5" ED floppy (PS/2 Model 90/95 native;
#                             keeps full unstripped ELF symbol table for DDB).
#
# Format: NetBSD standard ustarfs boot floppy (bootxx_ustarfs in sectors 0..15,
# followed by a POSIX ustar archive at offset 8192 containing boot, boot.cfg,
# and gzipped netbsd).

ROOT="${CORV_ROOT:-$(cd "$(dirname "$0")/../.." && pwd)}"
SRC="$ROOT/refs/netbsd-src"
OBJ="$ROOT/build/obj-i386"
TOOLS="$ROOT/build/tools-i386"
CORV_KERNEL="${CORV_KERNEL:-PS2_CORVETTE}"
CORV_KERNEL_LC="$(printf '%s' "$CORV_KERNEL" | tr '[:upper:]' '[:lower:]')"
FLOPPY_KB="${FLOPPY_KB:-1440}"
CONSOLE="${FLOPPY_CONSOLE:-pc}"
KERNEL="$OBJ/sys/arch/i386/compile/${CORV_KERNEL}/netbsd"
OBJ_BOOTXX="$OBJ/sys/arch/i386/stand/bootxx/bootxx_ustarfs/bootxx_ustarfs"
BOOTXX="${BOOTXX_USTARFS:-$ROOT/build/iso-stage-full/usr/mdec/bootxx_ustarfs}"
BOOTLOADER="$OBJ/sys/arch/i386/stand/boot/biosboot/boot"
INTREE_BOOTLOADER="$SRC/sys/arch/i386/stand/boot/biosboot/boot"
INSTALLBOOT="$TOOLS/bin/nbinstallboot"
NBMAKE="$TOOLS/bin/nbmake-i386"
STRIP="$TOOLS/bin/i486--netbsdelf-strip"
NM="$TOOLS/bin/i486--netbsdelf-nm"
NPROC="${NPROC:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)}"
OUT="${CORV_FLOPPY_OUT:-$ROOT/build/netbsd-corvette-${CORV_KERNEL_LC}-${FLOPPY_KB}k.flp}"

case "$FLOPPY_KB" in
    1440) FLOPPY_BYTES=1474560 ;;
    2880) FLOPPY_BYTES=2949120 ;;
    *)
        echo "Error: FLOPPY_KB must be 1440 or 2880 (got $FLOPPY_KB)" >&2
        exit 1
        ;;
esac

if [ -d "$SRC" ]; then
    if ! grep -q '__pad\[38\]' "$SRC/sys/arch/i386/stand/lib/getextmemx.c" 2>/dev/null; then
        echo "Error: $SRC is missing driver/netbsd-mca-tree.patch (PS/2 INT 15h AH=0xC7 fix)!" >&2
        exit 1
    fi
    NEED_KBUILD=0
    for f in corv_mca.c corvreg.h; do
        if [ ! -e "$SRC/sys/dev/mca/$f" ] || ! cmp -s "$ROOT/driver/$f" "$SRC/sys/dev/mca/$f"; then
            cp "$ROOT/driver/$f" "$SRC/sys/dev/mca/$f"
            NEED_KBUILD=1
        fi
    done
    if [ -f "$ROOT/driver/${CORV_KERNEL}" ]; then
        if [ ! -e "$SRC/sys/arch/i386/conf/${CORV_KERNEL}" ] || \
           ! cmp -s "$ROOT/driver/${CORV_KERNEL}" "$SRC/sys/arch/i386/conf/${CORV_KERNEL}"; then
            cp "$ROOT/driver/${CORV_KERNEL}" "$SRC/sys/arch/i386/conf/${CORV_KERNEL}"
            NEED_KBUILD=1
        fi
    fi
    if [ ! -f "$KERNEL" ] || [ "$ROOT/driver/corv_mca.c" -nt "$KERNEL" ] || \
       [ "$ROOT/driver/corvreg.h" -nt "$KERNEL" ]; then
        NEED_KBUILD=1
    fi
    if [ "$NEED_KBUILD" -eq 1 ]; then
        echo "==> Building ${CORV_KERNEL} kernel..."
        (
            cd "$SRC"
            ./build.sh -U -u -m i386 -j "$NPROC" \
                -O "$OBJ" -T "$TOOLS" -V MKCTF=no "kernel=${CORV_KERNEL}"
        )
    fi
fi

if [ ! -f "$KERNEL" ]; then
    echo "Error: kernel not found at $KERNEL (run build-test-iso.sh or build.sh kernel=${CORV_KERNEL} first)" >&2
    exit 1
fi

if [ -x "$NM" ]; then
    if ! "$NM" "$KERNEL" | grep -E ' [Tt] corv_mca_attach$' >/dev/null; then
        echo "Error: $KERNEL is missing corv_mca_attach symbol!" >&2
        exit 1
    fi
fi

if [ ! -x "$INSTALLBOOT" ]; then
    echo "Error: nbinstallboot not found at $INSTALLBOOT" >&2
    exit 1
fi

if [ -d "$SRC/sys/arch/i386/stand" ] && [ -x "$NBMAKE" ]; then
    if { [ ! -f "$BOOTLOADER" ] && [ ! -f "$INTREE_BOOTLOADER" ]; } || \
       { [ -f "$BOOTLOADER" ] && [ "$SRC/sys/arch/i386/stand/lib/getextmemx.c" -nt "$BOOTLOADER" ]; }; then
        echo "==> Building patched /boot (biosboot with INT 15h AH=0xC7 fix)..."
        (
            cd "$SRC/sys/arch/i386/stand"
            "$NBMAKE" obj >/dev/null
            "$NBMAKE" -j "$NPROC" dependall >/dev/null
        )
    fi
fi

if [ ! -f "$BOOTXX" ] && [ -f "$OBJ_BOOTXX" ]; then
    BOOTXX="$OBJ_BOOTXX"
fi
if [ ! -f "$BOOTXX" ]; then
    echo "Error: bootxx_ustarfs not found at $BOOTXX" >&2
    exit 1
fi

BOOT_SRC=""
if [ -f "$BOOTLOADER" ]; then
    BOOT_SRC="$BOOTLOADER"
elif [ -f "$INTREE_BOOTLOADER" ]; then
    BOOT_SRC="$INTREE_BOOTLOADER"
else
    echo "Error: patched /boot not found at $BOOTLOADER or $INTREE_BOOTLOADER" >&2
    exit 1
fi

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

cp "$BOOT_SRC" "$TMPDIR/boot"

DEFAULT_OPT=1
if [ "$CONSOLE" = "com0" ]; then
    DEFAULT_OPT=4
fi

cat > "$TMPDIR/boot.cfg" <<EOF
banner=NetBSD/i386 IBM Corvette (0x8EFC) PS/2 Floppy (${CORV_KERNEL})
menu=Boot ${CORV_KERNEL} (VGA console):consdev pc;boot netbsd -v
menu=Boot ${CORV_KERNEL} (VGA, Model 95 disable fdc):consdev pc;userconf disable fdc;boot netbsd -v
menu=Boot ${CORV_KERNEL} (VGA, single-user + DDB + disable fdc):consdev pc;userconf disable fdc;boot netbsd -sv
menu=Boot ${CORV_KERNEL} (Serial com0 9600):consdev com0;boot netbsd -v
default=${DEFAULT_OPT}
timeout=5
EOF

if [ "$FLOPPY_KB" = "1440" ]; then
    echo "==> Stripping symbols and gzip-compressing ${CORV_KERNEL} for 1.44 MB floppy..."
    "$STRIP" -s -o "$TMPDIR/netbsd.raw" "$KERNEL"
else
    echo "==> Keeping full DDB symbols and gzip-compressing ${CORV_KERNEL} for 2.88 MB ED floppy..."
    cp "$KERNEL" "$TMPDIR/netbsd.raw"
fi
gzip -9 -n -c "$TMPDIR/netbsd.raw" > "$TMPDIR/netbsd"
rm -f "$TMPDIR/netbsd.raw"

echo "==> Creating ustarfs archive (boot, boot.cfg, netbsd)..."
if tar --version 2>/dev/null | grep -q 'GNU tar'; then
    tar --format=ustar -C "$TMPDIR" -cf "$TMPDIR/archive.tar" boot boot.cfg netbsd
else
    tar -C "$TMPDIR" -cf "$TMPDIR/archive.tar" boot boot.cfg netbsd
fi

ARCHIVE_SIZE="$(wc -c < "$TMPDIR/archive.tar" | tr -d ' ')"
TOTAL_USED=$((8192 + ARCHIVE_SIZE))
if [ "$TOTAL_USED" -gt "$FLOPPY_BYTES" ]; then
    echo "Error: ustarfs payload (${TOTAL_USED} bytes) exceeds ${FLOPPY_KB} KB floppy (${FLOPPY_BYTES} bytes)" >&2
    exit 1
fi

echo "==> Assembling ${FLOPPY_KB} KB bootable floppy (${TOTAL_USED}/${FLOPPY_BYTES} bytes used)..."
rm -f "$OUT"
dd if=/dev/zero of="$OUT" bs=1024 count="$FLOPPY_KB" status=none
dd if="$TMPDIR/archive.tar" of="$OUT" bs=512 seek=16 conv=notrunc status=none
"$INSTALLBOOT" -v -m i386 -o "console=${CONSOLE},speed=9600" "$OUT" "$BOOTXX"

echo "==> Verifying packaged floppy /boot and /netbsd byte-for-byte..."
dd if="$OUT" of="$TMPDIR/verify.tar" bs=512 skip=16 status=none
tar -xOf "$TMPDIR/verify.tar" boot | cmp -s - "$BOOT_SRC"
tar -xOf "$TMPDIR/verify.tar" netbsd | cmp -s - "$TMPDIR/netbsd"

echo "==> Verified & Created: $OUT (${FLOPPY_BYTES} bytes, $((FLOPPY_BYTES - TOTAL_USED)) bytes free)"
