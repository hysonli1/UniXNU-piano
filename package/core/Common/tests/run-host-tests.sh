#!/usr/bin/env bash
# run-host-tests.sh — host build + run for package/core/Common (L0, libCommon.a sources).
#
# Verifies types.h under C11 and C++20, compiles the C and C++ library units with
# -Wall -Wextra -Werror, and runs common_test. No device, no network, no repo writes.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
COMMON="$(cd "$HERE/.." && pwd -P)"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-common-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

echo "== PianoTime/types.h probes (C11, C++20)"
"$CC" -std=c11 -Wall -Wextra -Werror -I "$COMMON" -I "$COMMON/fs" -I "$COMMON/hwmonitor" -x c -fsyntax-only - <<'PROBE'
#include "types.h"
#include "fs/PianoSha256.h"
#include "fs/PianoFirmware.h"
#include "hwmonitor/HwMonitor.h"
#include "hwmonitor/PrevLog.h"
_Static_assert(sizeof(UINT8) == 1 && sizeof(UINT16) == 2 &&
               sizeof(UINT32) == 4 && sizeof(UINT64) == 8, "width types");
_Static_assert(sizeof(INT8) == 1 && sizeof(INT16) == 2 &&
               sizeof(INT32) == 4 && sizeof(INT64) == 8, "signed width types");
_Static_assert(sizeof(BOOL) >= 1, "BOOL");
_Static_assert(sizeof(CHAR8) == 1, "CHAR8");
_Static_assert(sizeof(ADDRESS) == sizeof(void *), "ADDRESS");
_Static_assert(sizeof(BYTES) == sizeof(void *), "BYTES");
_Static_assert(sizeof(OFFSET) == sizeof(void *), "OFFSET");
int piano_types_c11_probe(void)
{
    UINT32 table[4];
    return (int)(ARRAY_SIZE(table) + BIT(3) + MASK(0, 3) + AlignUp(3u, 4u));
}
PROBE
"$CXX" -std=c++20 -Wall -Wextra -Werror -I "$COMMON" -I "$COMMON/fs" -I "$COMMON/hwmonitor" -x c++ -fsyntax-only - <<'PROBE'
#include "types.h"
#include "fs/PianoSha256.h"
#include "fs/PianoFirmware.h"
#include "hwmonitor/HwMonitor.h"
#include "hwmonitor/PrevLog.h"
static_assert(sizeof(UINT8) == 1 && sizeof(UINT16) == 2 &&
              sizeof(UINT32) == 4 && sizeof(UINT64) == 8, "width types");
static_assert(sizeof(INT8) == 1 && sizeof(INT16) == 2 &&
              sizeof(INT32) == 4 && sizeof(INT64) == 8, "signed width types");
static_assert(sizeof(BOOL) >= 1, "BOOL");
static_assert(sizeof(CHAR8) == 1, "CHAR8");
static_assert(sizeof(ADDRESS) == sizeof(void *), "ADDRESS");
static_assert(sizeof(BYTES) == sizeof(void *), "BYTES");
static_assert(sizeof(OFFSET) == sizeof(void *), "OFFSET");
int piano_types_cxx20_probe()
{
    UINT32 table[4];
    return (int)(ARRAY_SIZE(table) + BIT(3) + MASK(0, 3) + AlignUp(3u, 4u));
}
PROBE
echo "   ok types.h compiles as C11 and C++20"

CFLAGS_COMMON=(-O1 -g -fno-common -Wall -Wextra -Werror -I "$COMMON" -I "$COMMON/fs" -I "$COMMON/hwmonitor")
CXXFLAGS_COMMON=(-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti
                 -DDEBUGUTIL_HOSTED -DPIANO_MMIO_HOST_TEST -DPIANO_TIME_HOST_TEST
                 -I "$COMMON" -I "$COMMON/fs" -I "$COMMON/hwmonitor")
if [ -n "$SAN_FLAGS" ]; then
    # shellcheck disable=SC2206
    SAN_ARRAY=($SAN_FLAGS)
else
    SAN_ARRAY=()
fi

echo "== compiling libCommon sources"
"$CC" -std=c11 "${CFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" \
    -c "$COMMON/fs/PianoFatFs.c" -o "$WORK/PianoFatFs.o"
"$CC" -std=c11 "${CFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" \
    -c "$COMMON/fs/PianoSha256.c" -o "$WORK/PianoSha256.o"
for src in \
    debug/DebugUtil.cpp debug/DebugTrace.cpp debug/DebugConsole.cpp \
    debug/PianoCmdRegistry.cpp mmio/PianoMmio.cpp time/PianoTime.cpp \
    init/PianoInitTable.cpp bootlog/BootLog.cpp \
    hwmonitor/HwMonitor.cpp hwmonitor/PrevLog.cpp; do
    obj="$WORK/$(basename "${src%.cpp}").o"
    "$CXX" "${CXXFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" -c "$COMMON/$src" -o "$obj"
done
echo "   ok 12 objects compiled with -Wall -Wextra -Werror"

echo "== non-ASan production stack-frame probe (-Wframe-larger-than=2048)"
"$CC" -std=c11 -O2 -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048 \
    -I "$COMMON" -I "$COMMON/fs" -I "$COMMON/hwmonitor" \
    -c "$COMMON/fs/PianoFatFs.c" -o "$WORK/prod_PianoFatFs.o"
"$CC" -std=c11 -O2 -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048 \
    -I "$COMMON" -I "$COMMON/fs" -I "$COMMON/hwmonitor" \
    -c "$COMMON/fs/PianoSha256.c" -o "$WORK/prod_PianoSha256.o"
for src in hwmonitor/HwMonitor.cpp hwmonitor/PrevLog.cpp; do
    "$CXX" -std=c++20 -O2 -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wframe-larger-than=2048 \
        -I "$COMMON" -I "$COMMON/fs" -I "$COMMON/hwmonitor" \
        -c "$COMMON/$src" -o "$WORK/prod_$(basename "${src%.cpp}").o"
done
echo "   ok 4 non-ASan production objects passed -Wframe-larger-than=2048"

echo "== compiling and running common_test"
"$CXX" "${CXXFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" -c "$HERE/common_test.cpp" -o "$WORK/common_test.o"
"$CXX" "${CXXFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" \
    "$WORK/common_test.o" "$WORK"/DebugUtil.o "$WORK"/DebugTrace.o "$WORK"/DebugConsole.o \
    "$WORK"/PianoCmdRegistry.o "$WORK"/PianoMmio.o "$WORK"/PianoTime.o \
    "$WORK"/PianoInitTable.o "$WORK"/PianoFatFs.o "$WORK"/PianoSha256.o "$WORK"/BootLog.o \
    "$WORK"/HwMonitor.o "$WORK"/PrevLog.o \
    -o "$WORK/common_test"
"$WORK/common_test"
