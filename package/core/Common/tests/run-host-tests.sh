#!/usr/bin/env bash
# run-host-tests.sh — host build + run for package/core/Common (L0, libCommon.a sources).
#
# Verifies types.h under C11 and C++20, compiles the C and C++ library units with
# -Wall -Wextra -Werror, runs common_test, and gates a non-ASan production archive
# (0 static constructors, the exact 10 exported symbols, -Wframe-larger-than=2048).
# No device, no network, no repo writes.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
COMMON="$(cd "$HERE/.." && pwd -P)"
PKG="$(cd "$COMMON/../.." && pwd -P)"
DEVICE="$(cd "$PKG/.." && pwd -P)"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-common-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

echo "== types.h/header probes (C11, C++20)"
"$CC" -std=c11 -Wall -Wextra -Werror -I "$COMMON" -x c -fsyntax-only - <<'PROBE'
#include "types.h"
#include "time/ArchTimer.h"
#include "debug/CmdRegistry.h"
#include "init/InitTable.h"
#include "fs/FatFs.h"
#include "fs/FirmwareLoader.h"
#include "fs/Sha256.h"
#include "bootlog/BootLog.h"
#include "bootlog/PrevLog.h"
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
"$CXX" -std=c++20 -Wall -Wextra -Werror -I "$COMMON" -x c++ -fsyntax-only - <<'PROBE'
#include "types.h"
#include "time/ArchTimer.h"
#include "debug/DebugUtil.h"
#include "debug/DebugConsole.h"
#include "debug/CmdRegistry.h"
#include "init/InitTable.h"
#include "fs/FatFs.h"
#include "fs/FirmwareLoader.h"
#include "fs/Sha256.h"
#include "bootlog/BootLog.h"
#include "bootlog/PrevLog.h"
static_assert(sizeof(UINT8) == 1 && sizeof(UINT16) == 2 &&
              sizeof(UINT32) == 4 && sizeof(UINT64) == 8, "width types");
static_assert(sizeof(INT8) == 1 && sizeof(INT16) == 2 &&
              sizeof(INT32) == 4 && sizeof(INT64) == 8, "signed width types");
static_assert(sizeof(BOOL) >= 1, "BOOL");
static_assert(sizeof(CHAR8) == 1, "CHAR8");
static_assert(sizeof(ADDRESS) == sizeof(void *), "ADDRESS");
static_assert(sizeof(BYTES) == sizeof(void *), "BYTES");
static_assert(sizeof(OFFSET) == sizeof(void *), "OFFSET");
static_assert(PIANO_BOOTARG_LEGACY_TEXT_MAX == 1023u, "legacy boot-args budget");
static_assert(PIANO_BOOTARG_LEGACY_BUFFER_MAX == 1024u, "legacy boot-args buffer");
static_assert(PIANO_BOOTARG_KEY_MAX == 40u, "boot-arg key bound");
int piano_types_cxx20_probe(void)
{
    UINT32 table[4];
    return (int)(ARRAY_SIZE(table) + BIT(3) + MASK(0, 3) + AlignUp(3u, 4u));
}
PROBE
echo "   ok headers compile as C11 and C++20"

CFLAGS_COMMON=(-O1 -g -fno-common -Wall -Wextra -Werror -I "$COMMON")
CXXFLAGS_COMMON=(-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti
                 -DDEBUGUTIL_HOSTED -DPIANO_TIME_HOST_TEST -I "$COMMON")
if [ -n "$SAN_FLAGS" ]; then
    # shellcheck disable=SC2206
    SAN_ARRAY=($SAN_FLAGS)
else
    SAN_ARRAY=()
fi

echo "== compiling libCommon sources"
"$CC" -std=c11 "${CFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" \
    -c "$COMMON/fs/FatFs.c" -o "$WORK/FatFs.o"
"$CC" -std=c11 "${CFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" \
    -c "$COMMON/fs/Sha256.c" -o "$WORK/Sha256.o"
for src in \
    debug/DebugUtil.cpp debug/DebugConsole.cpp debug/CmdRegistry.cpp \
    time/ArchTimer.cpp init/InitTable.cpp bootlog/BootLog.cpp bootlog/PrevLog.cpp; do
    obj="$WORK/$(basename "${src%.cpp}").o"
    "$CXX" "${CXXFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" -c "$COMMON/$src" -o "$obj"
done
echo "   ok 9 objects compiled with -Wall -Wextra -Werror"

echo "== non-ASan production compile + archive gate (-Wframe-larger-than=2048)"
PROD_CFLAGS=(-std=c11 -O2 -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048
             -I "$COMMON")
PROD_CXXFLAGS=(-std=c++20 -O2 -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048
               -fno-exceptions -fno-rtti -DDEBUGUTIL_HOSTED -DPIANO_TIME_HOST_TEST
               -I "$COMMON")
PROD_OBJS=()
"$CC" "${PROD_CFLAGS[@]}" -c "$COMMON/fs/FatFs.c" -o "$WORK/prod_FatFs.o"
"$CC" "${PROD_CFLAGS[@]}" -c "$COMMON/fs/Sha256.c" -o "$WORK/prod_Sha256.o"
PROD_OBJS+=("$WORK/prod_FatFs.o" "$WORK/prod_Sha256.o")
for src in \
    debug/DebugUtil.cpp debug/DebugConsole.cpp debug/CmdRegistry.cpp \
    time/ArchTimer.cpp init/InitTable.cpp bootlog/BootLog.cpp bootlog/PrevLog.cpp; do
    obj="$WORK/prod_$(basename "${src%.cpp}").o"
    "$CXX" "${PROD_CXXFLAGS[@]}" -c "$COMMON/$src" -o "$obj"
    PROD_OBJS+=("$obj")
done
echo "   ok 9 production objects passed -Wframe-larger-than=2048"

"${AR:-ar}" rcs "$WORK/libCommon.a" "${PROD_OBJS[@]}"
if [ -x "$DEVICE/scripts/piano/archive-gate.sh" ]; then
    "$DEVICE/scripts/piano/archive-gate.sh" "$WORK/libCommon.a" "${NM:-nm}" "${OTOOL:-otool}" \
        piano_fat_mount piano_sha256_buffer piano_init_register piano_cmd_register \
        piano_console_handle_command pianoTimeNowTicks \
        boot_log_init boot_log_checkpoint \
        piano_prev_log_pack piano_prev_log_validate
    echo "   ok archive gate: 0 static constructors, exact 10 exports"
else
    echo "   -- archive-gate.sh not present; skipped export/ctor gate"
fi

echo "== compiling and running common_test"
"$CXX" "${CXXFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" -c "$HERE/common_test.cpp" -o "$WORK/common_test.o"
"$CXX" "${CXXFLAGS_COMMON[@]}" "${SAN_ARRAY[@]}" \
    "$WORK/common_test.o" "$WORK"/DebugUtil.o "$WORK"/DebugConsole.o \
    "$WORK"/CmdRegistry.o "$WORK"/ArchTimer.o \
    "$WORK"/InitTable.o "$WORK"/FatFs.o "$WORK"/Sha256.o "$WORK"/BootLog.o \
    "$WORK"/PrevLog.o \
    -o "$WORK/common_test"
"$WORK/common_test"
