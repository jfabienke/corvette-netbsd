#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
OUT="$ROOT/build"
CC="${CC:-cc}"
CFLAGS="${CFLAGS:--O2}"
mkdir -p "$OUT"

echo "==> [1/5] Wire-protocol & erratum suite (test_corv_protocol.c) [CC=$CC]"
"$CC" -Wall -Wextra -Werror $CFLAGS \
    "$DIR/test_corv_protocol.c" -o "$OUT/test_corv_protocol"
"$OUT/test_corv_protocol"

echo "==> [2/5] Production NetBSD driver regression suite (driver/corv_mca.c) [CC=$CC]"
"$CC" -Wall -Wextra -Werror -Wno-unused-parameter $CFLAGS \
    -idirafter "$DIR/stubs" \
    "$DIR/test_corv_driver_prod.c" -o "$OUT/test_corv_driver_prod"
"$OUT/test_corv_driver_prod"

echo "==> [3/5] Production 86Box emulator regression suite (scsi_corvette.c) [CC=$CC]"
"$CC" -Wall -Wextra -Werror $CFLAGS \
    -idirafter "$DIR/stubs" \
    "$DIR/test_corv_emu_prod.c" -o "$OUT/test_corv_emu_prod"
"$OUT/test_corv_emu_prod"

echo "==> [4/5] Combined production driver <-> emulator integration suite [CC=$CC]"
"$CC" -Wall -Wextra -Werror $CFLAGS \
    -idirafter "$DIR/stubs" \
    -c "$DIR/test_corv_integration_emu.c" -o "$OUT/test_corv_integration_emu.o"
"$CC" -Wall -Wextra -Werror -Wno-unused-parameter $CFLAGS \
    -I"$ROOT/driver" -idirafter "$DIR/stubs" \
    -c "$DIR/test_corv_integration.c" -o "$OUT/test_corv_integration_drv.o"
"$CC" $CFLAGS \
    "$OUT/test_corv_integration_drv.o" "$OUT/test_corv_integration_emu.o" \
    -o "$OUT/test_corv_integration"
"$OUT/test_corv_integration"

echo "==> [5/5] corvstat(8) console monitor build & 80x24 layout check [CC=$CC]"
"$CC" -Wall -Wextra -Werror $CFLAGS \
    -I"$ROOT/driver" "$ROOT/tools/corvstat/corvstat.c" -o "$OUT/corvstat"
"$OUT/corvstat" --demo -1 -m | awk '
    { if (length($0) > 79) { printf "FAIL: line %d > 79 cols (%d)\n", NR, length($0); exit 1 } }
    END { if (NR < 15 || NR > 23) { printf "FAIL: unexpected row count %d\n", NR; exit 1 } }
'
echo "[PASS] corvstat(8) compiled cleanly & verified <= 79x23 80-col console geometry"

echo "==> ALL 5 HOST TEST SUITES PASSED."
