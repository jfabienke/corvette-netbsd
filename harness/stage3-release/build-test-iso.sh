#!/usr/bin/env bash
set -euo pipefail

# Build and verify a bootable NetBSD/i386 test ISO containing PS2_CORVETTE
# (default, ~3 MB lean PS/2 MCA kernel validated in Stage 2) or GENERIC_CORVETTE
# (via CORV_KERNEL=GENERIC_CORVETTE), plus the patched /boot bootloader
# (sys/arch/i386/stand/lib/getextmemx.c INT 15h AH=0xC7 fix).
#
# Unlike NetBSD's upstream distrib/i386/cdroms/Makefile.cdrom (which packages
# netbsd-GENERIC.gz), this script explicitly stages the newly linked Corvette
# kernel and patched /boot into the ISO root and verifies BOTH byte-for-byte.

ROOT="${CORV_ROOT:-$(cd "$(dirname "$0")/../.." && pwd)}"
SRC="$ROOT/refs/netbsd-src"
OBJ="$ROOT/build/obj-i386"
TOOLS="$ROOT/build/tools-i386"
CORV_KERNEL="${CORV_KERNEL:-PS2_CORVETTE}"
CORV_KERNEL_LC="$(printf '%s' "$CORV_KERNEL" | tr '[:upper:]' '[:lower:]')"
KERNEL="$OBJ/sys/arch/i386/compile/${CORV_KERNEL}/netbsd"
BOOTXX="$OBJ/sys/arch/i386/stand/cdboot/bootxx_cd9660"
BOOTLOADER="$OBJ/sys/arch/i386/stand/boot/biosboot/boot"
INTREE_BOOTLOADER="$SRC/sys/arch/i386/stand/boot/biosboot/boot"
STAGE="${CORV_ISO_STAGE:-$ROOT/build/iso-stage-full}"
OUT="${CORV_ISO_OUT:-$ROOT/build/netbsd-corvette-${CORV_KERNEL_LC}-i386.iso}"
MAKEFS="$TOOLS/bin/nbmakefs"
NBMAKE="$TOOLS/bin/nbmake-i386"
NM="$TOOLS/bin/i486--netbsdelf-nm"
NPROC="${NPROC:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)}"

if [ ! -d "$SRC" ]; then
    echo "Error: NetBSD source tree not found at $SRC" >&2
    exit 1
fi

if ! grep -q '__pad\[38\]' "$SRC/sys/arch/i386/stand/lib/getextmemx.c" 2>/dev/null; then
    echo "Error: $SRC is missing driver/netbsd-mca-tree.patch (PS/2 INT 15h AH=0xC7 fix)!" >&2
    echo "Apply with: git -C \"$SRC\" apply \"$ROOT/driver/netbsd-mca-tree.patch\"" >&2
    exit 1
fi

# Sync tracked driver sources and kernel config into NetBSD tree when not symlinked
for f in corv_mca.c corvreg.h; do
    if [ ! -e "$SRC/sys/dev/mca/$f" ] || ! cmp -s "$ROOT/driver/$f" "$SRC/sys/dev/mca/$f"; then
        cp "$ROOT/driver/$f" "$SRC/sys/dev/mca/$f"
    fi
done
if [ -f "$ROOT/driver/${CORV_KERNEL}" ]; then
    if [ ! -e "$SRC/sys/arch/i386/conf/${CORV_KERNEL}" ] || \
       ! cmp -s "$ROOT/driver/${CORV_KERNEL}" "$SRC/sys/arch/i386/conf/${CORV_KERNEL}"; then
        cp "$ROOT/driver/${CORV_KERNEL}" "$SRC/sys/arch/i386/conf/${CORV_KERNEL}"
    fi
fi

echo "==> Building ${CORV_KERNEL} kernel..."
(
    cd "$SRC"
    ./build.sh -U -u -m i386 -j "$NPROC" \
        -O "$OBJ" -T "$TOOLS" \
        -V MKCTF=no \
        "kernel=${CORV_KERNEL}"
)

if [ ! -f "$KERNEL" ]; then
    echo "Error: expected kernel not produced at $KERNEL" >&2
    exit 1
fi

if [ -x "$NM" ]; then
    if ! "$NM" "$KERNEL" | grep -E ' [Tt] corv_mca_attach$' >/dev/null; then
        echo "Error: $KERNEL is missing corv_mca_attach symbol!" >&2
        exit 1
    fi
fi

if [ ! -x "$MAKEFS" ]; then
    echo "Error: nbmakefs not found at $MAKEFS (build NetBSD tools first)" >&2
    exit 1
fi

if [ -x "$NBMAKE" ]; then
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

if [ ! -f "$BOOTXX" ]; then
    if [ -f "$STAGE/usr/mdec/bootxx_cd9660" ]; then
        BOOTXX="$STAGE/usr/mdec/bootxx_cd9660"
    else
        echo "Error: bootxx_cd9660 not found at $BOOTXX" >&2
        exit 1
    fi
fi

mkdir -p "$STAGE"
BOOT_SRC=""
if [ -f "$BOOTLOADER" ]; then
    BOOT_SRC="$BOOTLOADER"
elif [ -f "$INTREE_BOOTLOADER" ]; then
    BOOT_SRC="$INTREE_BOOTLOADER"
else
    echo "Error: patched NetBSD /boot bootloader not found at $BOOTLOADER or $INTREE_BOOTLOADER" >&2
    exit 1
fi

echo "==> Staging patched /boot bootloader from $BOOT_SRC..."
rm -f "$STAGE/boot"
cp "$BOOT_SRC" "$STAGE/boot"

cat > "$STAGE/boot.cfg" <<EOF
banner=NetBSD/i386 IBM Corvette (0x8EFC) Test ISO (${CORV_KERNEL})
menu=Boot ${CORV_KERNEL} (Serial com0 9600):consdev com0;boot netbsd -v
menu=Boot ${CORV_KERNEL} (VGA console):consdev pc;boot netbsd -v
menu=Boot ${CORV_KERNEL} (VGA, disable fdc for Model 95):consdev pc;userconf disable fdc;boot netbsd -v
menu=Boot ${CORV_KERNEL} (Single-user + DDB):consdev pc;boot netbsd -sv
default=1
timeout=3
EOF

echo "==> Staging ${CORV_KERNEL} kernel into $STAGE/netbsd..."
rm -f "$STAGE/netbsd"
cp "$KERNEL" "$STAGE/netbsd"

CORVSTAT_BIN=""
if [ -x "$TOOLS/bin/i486--netbsdelf-gcc" ] && [ -f "$ROOT/tools/corvstat/corvstat.c" ]; then
    echo "==> Cross-compiling standalone NetBSD/i386 corvstat(8) monitor..."
    CORVSTAT_BIN="$ROOT/build/corvstat-i386"
    "$TOOLS/bin/i486--netbsdelf-gcc" -O2 -Wall -Wextra -Werror \
        -static -nostdlib -fno-builtin -DCORV_STANDALONE_I386 \
        -I"$ROOT/driver" -e _start \
        "$ROOT/tools/corvstat/corvstat.c" -o "$CORVSTAT_BIN"
    if [ -x "$TOOLS/bin/i486--netbsdelf-strip" ]; then
        "$TOOLS/bin/i486--netbsdelf-strip" -s "$CORVSTAT_BIN"
    fi
    mkdir -p "$STAGE/usr/sbin" "$STAGE/usr/local/bin"
    install -m 0755 "$CORVSTAT_BIN" "$STAGE/usr/sbin/corvstat"
    install -m 0755 "$CORVSTAT_BIN" "$STAGE/usr/local/bin/corvstat"
fi

echo "==> Packaging bootable ISO with nbmakefs..."
rm -f "$OUT"
"$MAKEFS" -t cd9660 \
    -o "rockridge,bootimage=i386;${BOOTXX},no-emul-boot" \
    "$OUT" "$STAGE"

echo "==> Verifying packaged ISO /netbsd, /boot, and /usr/sbin/corvstat byte-for-byte..."
if command -v bsdtar >/dev/null 2>&1; then
    if ! bsdtar -xOf "$OUT" netbsd | cmp -s - "$KERNEL"; then
        echo "Error: packaged ISO /netbsd does not match $KERNEL!" >&2
        exit 1
    fi
    if ! bsdtar -xOf "$OUT" boot | cmp -s - "$BOOT_SRC"; then
        echo "Error: packaged ISO /boot does not match $BOOT_SRC!" >&2
        exit 1
    fi
    if [ -n "$CORVSTAT_BIN" ] && ! bsdtar -xOf "$OUT" usr/sbin/corvstat | cmp -s - "$CORVSTAT_BIN"; then
        echo "Error: packaged ISO /usr/sbin/corvstat does not match $CORVSTAT_BIN!" >&2
        exit 1
    fi
elif command -v isoinfo >/dev/null 2>&1; then
    if ! isoinfo -R -i "$OUT" -x /netbsd | cmp -s - "$KERNEL"; then
        echo "Error: packaged ISO /netbsd does not match $KERNEL!" >&2
        exit 1
    fi
    if ! isoinfo -R -i "$OUT" -x /boot | cmp -s - "$BOOT_SRC"; then
        echo "Error: packaged ISO /boot does not match $BOOT_SRC!" >&2
        exit 1
    fi
    if [ -n "$CORVSTAT_BIN" ] && ! isoinfo -R -i "$OUT" -x /usr/sbin/corvstat | cmp -s - "$CORVSTAT_BIN"; then
        echo "Error: packaged ISO /usr/sbin/corvstat does not match $CORVSTAT_BIN!" >&2
        exit 1
    fi
else
    echo "Error: neither bsdtar nor isoinfo is available to verify $OUT" >&2
    exit 1
fi

echo "==> Verified & Created: $OUT ($(du -h "$OUT" | cut -f1))"
