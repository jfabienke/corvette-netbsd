#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
OUT="$ROOT/build"
CC="${CC:-cc}"
CFLAGS="${CFLAGS:--O2}"
mkdir -p "$OUT"

echo "==> [1/3] Wire-protocol & erratum suite (test_corv_protocol.c) [CC=$CC]"
"$CC" -Wall -Wextra -Werror $CFLAGS \
    "$DIR/test_corv_protocol.c" -o "$OUT/test_corv_protocol"
"$OUT/test_corv_protocol"

echo "==> [2/3] Production NetBSD driver regression suite (driver/corv_mca.c) [CC=$CC]"
"$CC" -Wall -Wextra -Werror -Wno-unused-parameter $CFLAGS \
    -idirafter "$DIR/stubs" \
    "$DIR/test_corv_driver_prod.c" -o "$OUT/test_corv_driver_prod"
"$OUT/test_corv_driver_prod"

echo "==> [3/3] Production 86Box emulator regression suite (scsi_corvette.c) [CC=$CC]"
"$CC" -Wall -Wextra -Werror $CFLAGS \
    -idirafter "$DIR/stubs" -I"$ROOT/harness/stage2-corvette" \
    "$DIR/test_corv_emu_prod.c" -o "$OUT/test_corv_emu_prod"
"$OUT/test_corv_emu_prod"

echo "==> ALL HOST TEST SUITES PASSED."
