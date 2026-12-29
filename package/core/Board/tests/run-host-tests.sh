#!/bin/sh
# Host verification suite for package/core/Board/ (piano, Xiaomi Pad 8 Pro, SM8750).
#
# Gates (all -Wall -Wextra -Werror):
#   1. tests/board_map_test.cpp (C++20, ASan+UBSan when the host compiler supports it) linked
#      with BoardInit.cpp / BoardCmds.cpp (-DPIANO_BOARD_INIT_HOST_TEST=1), Common's
#      InitTable.cpp + CmdRegistry.cpp and Contracts.c: exhaustive map invariants + the 4-slot
#      early/late boot manifest order/idempotency + board.* command rendering + the
#      fixed-struct telemetry identity populated by piano_board_hwmon_init().
#   2. Strict C11 probe (-std=c11 -Wall -Wextra -Werror) including all six truth-table headers
#      + BoardInit.h + BoardCmds.h.
#   3. Production C++ TU compile (without the host-test define) and the repository archive
#      gate: zero static constructors (__GLOBAL__sub_I_ / __mod_init_func) and all EXPORTS.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd -P)
BOARD=$(cd "$HERE/.." && pwd -P)
PKG=$(cd "$BOARD/../.." && pwd -P)
DEVICE=$(cd "$PKG/.." && pwd -P)
COMMON="$PKG/core/Common"
CONTRACTS="$PKG/core/Contracts"
OUT=${TMPDIR:-/tmp}/piano-board-host-tests.$$
rm -rf "$OUT"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT INT TERM

CC=${CC:-clang}
CXX=${CXX:-clang++}
AR=${AR:-ar}
NM=${NM:-nm}
OTOOL=${OTOOL:-otool}

SYSROOT_FLAG=
CODESIGN_FLAG=
if command -v xcrun >/dev/null 2>&1; then
    SDKROOT=$(xcrun --show-sdk-path)
    SYSROOT_FLAG="-isysroot $SDKROOT"
    CODESIGN_FLAG="-Wl,-adhoc_codesign"
fi

COMMON_FLAGS="-O1 -fno-exceptions -fno-rtti"
PROD_STACK_FLAG="-Wframe-larger-than=2048"
SAN_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
echo "== board/piano: map invariants + board init + board commands (C++20 + ASan/UBSan)"
# shellcheck disable=SC2086
$CC $SYSROOT_FLAG -std=c11 -O1 -Wall -Wextra -Werror \
    -I"$PKG" -I"$COMMON" -I"$CONTRACTS" \
    -c "$CONTRACTS/Contracts.c" -o "$OUT/Contracts.o"
# shellcheck disable=SC2086
$CXX $SYSROOT_FLAG $COMMON_FLAGS -std=c++20 -Wall -Wextra -Werror $CODESIGN_FLAG \
    -I"$PKG" -I"$COMMON" -I"$CONTRACTS" \
    -DPIANO_BOARD_INIT_HOST_TEST=1 \
    $SAN_FLAGS \
    "$HERE/board_map_test.cpp" \
    "$BOARD/BoardInit.cpp" \
    "$BOARD/BoardCmds.cpp" \
    "$COMMON/init/InitTable.cpp" \
    "$COMMON/debug/CmdRegistry.cpp" \
    "$OUT/Contracts.o" \
    -o "$OUT/board-host-tests"

if ! "$OUT/board-host-tests" > "$OUT/suite.log" 2>&1; then
    cat "$OUT/suite.log"
    echo "core/Board: $OUT/board-host-tests FAILED" >&2
    exit 1
fi
cat "$OUT/suite.log"
CHECKS=$(grep -o '[0-9][0-9]* checks' "$OUT/suite.log" | tail -n 1 | cut -d' ' -f1)
if [ -z "$CHECKS" ]; then
    echo "core/Board: board_map_test printed no check count" >&2
    exit 1
fi

echo "== board/piano: all truth tables + init/cmds headers compile as strict C11"
cat > "$OUT/c_probe.c" <<'PROBE'
#include "types.h"
#include "core/Board/BoardIdentity.h"
#include "core/Board/PinMap.h"
#include "core/Board/BusMap.h"
#include "core/Board/SmmuMap.h"
#include "core/Board/PasMap.h"
#include "core/Board/PowerMap.h"
#include "core/Board/BoardInit.h"
#include "core/Board/BoardCmds.h"

int main(void)
{
    if (ARRAY_SIZE(kPianoBoardPins) != PIANO_BOARD_PIN_COUNT) return 1;
    if (ARRAY_SIZE(kPianoBoardQupSe) != PIANO_BOARD_QUP_SE_COUNT) return 2;
    if (ARRAY_SIZE(kPianoBoardI2cDevices) != PIANO_BOARD_I2C_DEVICE_COUNT) return 3;
    if (ARRAY_SIZE(kPianoAppsSmmuStreams) != PIANO_BOARD_APPS_SMMU_STREAM_COUNT) return 4;
    if (ARRAY_SIZE(kPianoKgslSmmuStreams) != PIANO_BOARD_KGSL_SMMU_STREAM_COUNT) return 5;
    if (ARRAY_SIZE(kPianoPasRegions) != PIANO_BOARD_PAS_REGION_COUNT) return 6;
    if (ARRAY_SIZE(kPianoSpmiPmics) != PIANO_BOARD_SPMI_PMIC_COUNT) return 7;
    if (ARRAY_SIZE(kPianoBoardAdcChannels) != PIANO_BOARD_ADC_CHANNEL_COUNT) return 8;
    if (ARRAY_SIZE(kPianoRpmhResources) != PIANO_BOARD_RPMH_RESOURCE_COUNT) return 9;
    if (ARRAY_SIZE(kPianoReservedMemory) != PIANO_BOARD_RESERVED_MEM_COUNT) return 10;
    if (pianoBoardPinPhys(0) != 0x0F100000ULL) return 11;
    if (pianoBoardPinPhys(98) != (0x0F100000ULL + 98ULL * 0x1000ULL)) return 12;
    if (pianoBoardGpioIsReserved(36) != TRUE) return 13;
    if (pianoBoardGpioIsReserved(35) != FALSE) return 14;
    if (pianoBoardSmmuStreamsOverlap(0x0800, 0x0002, 0x0801, 0) != FALSE) return 15;
    if (pianoBoardSmmuStreamsOverlap(0x0800, 0x0002, 0x0802, 0) != TRUE) return 16;
    if (pianoBoardBusRangesOverlap(0x1000, 0x1000, 0x2000, 0x1000) != FALSE) return 17;
    if (pianoBoardMemRangesOverlap(0x1000, 0x1000, 0x1FFF, 2) != TRUE) return 18;
    if (pianoBoardMemContains(0x1000, 0x1000, 0x1800, 0x800) != TRUE) return 19;
    if (PIANO_BOARD_CPU_COUNT != 8u) return 20;
    if (PIANO_BOARD_CPU_E_COUNT != 6u || PIANO_BOARD_CPU_P_COUNT != 2u) return 21;
    if (PIANO_BOARD_DDR_TOP != 0xB00000000ULL) return 22;
    if (PIANO_BOARD_XNU_WINDOW_BASE != 0x8C0000000ULL) return 23;
    if (PIANO_BOARD_XNU_WINDOW_SIZE != 0x240000000ULL) return 24;
    if (PIANO_BOARD_PRAM_BASE != 0xAFFE00000ULL) return 25;
    if (PIANO_BOARD_INIT_HOOK_COUNT != 4u) return 26;
    if (sizeof(PianoBoardInitHooks) != 4u * sizeof(PianoInitFn)) return 27;
    if (PIANO_BOARD_PIN_COUNT != 30u) return 28;
    if (PIANO_BOARD_QUP_SE_COUNT != 14u) return 29;
    if (PIANO_BOARD_I2C_DEVICE_COUNT != 15u) return 30;
    if (PIANO_BOARD_APPS_SMMU_STREAM_COUNT != 22u) return 31;
    if (PIANO_BOARD_KGSL_SMMU_STREAM_COUNT != 4u) return 32;
    if (PIANO_BOARD_PAS_REGION_COUNT != 7u) return 33;
    if (PIANO_BOARD_RESERVED_MEM_COUNT != 39u) return 34;
    if (PIANO_BOARD_SPMI_PMIC_COUNT != 17u) return 35;
    if (PIANO_BOARD_ADC_CHANNEL_COUNT != 21u) return 36;
    if (PIANO_BOARD_RPMH_RESOURCE_COUNT != 6u) return 37;
    return 0;
}
PROBE
# shellcheck disable=SC2086
$CC $SYSROOT_FLAG -std=c11 -Wall -Wextra -Werror -O1 $CODESIGN_FLAG \
    -I"$PKG" -I"$COMMON" -I"$CONTRACTS" \
    "$OUT/c_probe.c" -o "$OUT/c-probe"
"$OUT/c-probe"
echo "   C11 probe: PASS"

echo "== board/piano: production TU compile + archive gate (0 ctors, exported symbols)"
$CXX $SYSROOT_FLAG $COMMON_FLAGS $PROD_STACK_FLAG -std=c++20 -Wall -Wextra -Werror \
    -I"$PKG" -I"$COMMON" -I"$CONTRACTS" \
    -c "$BOARD/BoardInit.cpp" -o "$OUT/BoardInit.o"
$CXX $SYSROOT_FLAG $COMMON_FLAGS $PROD_STACK_FLAG -std=c++20 -Wall -Wextra -Werror \
    -I"$PKG" -I"$COMMON" -I"$CONTRACTS" \
    -c "$BOARD/BoardCmds.cpp" -o "$OUT/BoardCmds.o"
"$AR" rcs "$OUT/libBoard.a" "$OUT/BoardInit.o" "$OUT/BoardCmds.o"

GATE="$DEVICE/scripts/piano/archive-gate.sh"
if [ -x "$GATE" ]; then
    "$GATE" "$OUT/libBoard.a" "$NM" "$OTOOL" \
        piano_board_hwmon_init piano_board_init_register_all piano_board_init_run_early \
        piano_board_init_run_storage piano_board_init_run_late \
        piano_board_init_run_all piano_board_cmds_register_all \
        piano_board_handle_command
else
    if "$NM" -a "$OUT/libBoard.a" 2>/dev/null | grep -Eq '__GLOBAL__sub_I|_GLOBAL__I_'; then
        echo "core/Board: production TU defines a static constructor; it must not" >&2
        exit 1
    fi
fi
echo "   production TU gate: PASS"

echo "== core/Board: all host suites PASS ($CHECKS checks)"
