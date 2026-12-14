#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
OUT="$ROOT/build"
CC="${CC:-cc}"
CFLAGS="${CFLAGS:--O2}"
mkdir -p "$OUT"

echo "==> [1/4] Wire-protocol & erratum suite (test_corv_protocol.c) [CC=$CC]"
"$CC" -Wall -Wextra -Werror $CFLAGS \
    "$DIR/test_corv_protocol.c" -o "$OUT/test_corv_protocol"
"$OUT/test_corv_protocol"

echo "==> [2/4] Production NetBSD driver regression suite (driver/corv_mca.c) [CC=$CC]"
"$CC" -Wall -Wextra -Werror -Wno-unused-parameter $CFLAGS \
    -idirafter "$DIR/stubs" \
    "$DIR/test_corv_driver_prod.c" -o "$OUT/test_corv_driver_prod"
"$OUT/test_corv_driver_prod"

echo "==> [3/4] Production 86Box emulator regression suite (scsi_corvette.c) [CC=$CC]"
"$CC" -Wall -Wextra -Werror $CFLAGS \
    -idirafter "$DIR/stubs" \
    "$DIR/test_corv_emu_prod.c" -o "$OUT/test_corv_emu_prod"
"$OUT/test_corv_emu_prod"

echo "==> [4/4] Combined production driver <-> emulator integration suite [CC=$CC]"
"$CC" -Wall -Wextra -Werror $CFLAGS \
    -idirafter "$DIR/stubs" \
    -c "$DIR/test_corv_integration_emu.c" -o "$OUT/test_corv_integration_emu.o"
"$CC" -Wall -Wextra -Werror -Wno-unused-parameter $CFLAGS \
    -idirafter "$DIR/stubs" \
    -c "$DIR/test_corv_integration.c" -o "$OUT/test_corv_integration_drv.o"
"$CC" $CFLAGS \
    "$OUT/test_corv_integration_drv.o" "$OUT/test_corv_integration_emu.o" \
    -o "$OUT/test_corv_integration"
"$OUT/test_corv_integration"

echo "==> ALL 4 HOST TEST SUITES PASSED."
