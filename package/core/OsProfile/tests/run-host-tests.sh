#!/usr/bin/env bash
# run-host-tests.sh — host build + run for package/core/OsProfile (L0.5, libOsProfile.a).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
OS_DIR="$(cd "$HERE/.." && pwd -P)"
COMMON="$(cd "$OS_DIR/../Common" && pwd -P)"
PKG="$(cd "$OS_DIR/../.." && pwd -P)"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
PROFILE="macos-27.3-26C5035r"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-osprofile-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

echo "== OsProfile C11/C++20 header probes"
"$CC" -std=c11 -Wall -Wextra -Werror -I "$PKG" -I "$COMMON" -x c -fsyntax-only - <<'PROBE'
#include "types.h"
#include "core/OsProfile/OsIdentity.h"
#include "core/OsProfile/PacCompat.h"
#include "core/OsProfile/OsAbiOffsets.h"
_Static_assert(sizeof(UINT32) == 4, "UINT32");
_Static_assert(OS_ABI_OFFSETS_VERIFIED == 0, "ABI slots are TODO sentinels");
_Static_assert(OS_ABI_DEV_PAGE_SIZE == 4096u, "4 KiB device/SMMU page size");
_Static_assert(sizeof(PianoKcAbiFixture) > 0, "KC ABI fixture struct");
int piano_os_profile_c11_probe(void)
{
    return (int)(PIANO_OS_SOC_CHIP_ID + OS_ABI_CPU_PAGE_SIZE + PIANO_PAC_ENABLED);
}
PROBE
"$CXX" -std=c++20 -Wall -Wextra -Werror -I "$PKG" -I "$COMMON" -x c++ -fsyntax-only - <<'PROBE'
#include "types.h"
#include "core/OsProfile/OsIdentity.h"
#include "core/OsProfile/PacCompat.h"
#include "core/OsProfile/OsAbiOffsets.h"
static_assert(OS_ABI_OFFSETS_VERIFIED == 0, "ABI slots are TODO sentinels");
static_assert(sizeof(PianoOsIdentity) >= 7 * sizeof(VOID *), "identity layout");
PROBE
echo "   ok headers compile as C11 and C++20"

if [ -n "$SAN_FLAGS" ]; then
    # shellcheck disable=SC2206
    SAN_ARRAY=($SAN_FLAGS)
else
    SAN_ARRAY=()
fi
CXXFLAGS=(-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti
          -I "$PKG" -I "$COMMON" -I "$OS_DIR")

CFLAGS=(-std=c11 -O1 -g -Wall -Wextra -Werror
        -I "$PKG" -I "$COMMON" -I "$OS_DIR")

echo "== compiling active profile $PROFILE"
"$CXX" "${CXXFLAGS[@]}" "${SAN_ARRAY[@]}" \
    -c "$OS_DIR/profiles/$PROFILE/OsProfileImpl.cpp" -o "$WORK/OsProfileImpl.o"
"$CC" "${CFLAGS[@]}" "${SAN_ARRAY[@]}" \
    -c "$OS_DIR/PianoMacGlue.c" -o "$WORK/PianoMacGlue.o"
"$CXX" "${CXXFLAGS[@]}" "${SAN_ARRAY[@]}" \
    -c "$HERE/test_os_profile.cpp" -o "$WORK/test_os_profile.o"
"$CXX" "${CXXFLAGS[@]}" "${SAN_ARRAY[@]}" \
    "$WORK/test_os_profile.o" "$WORK/OsProfileImpl.o" "$WORK/PianoMacGlue.o" -o "$WORK/os_profile_test"
echo "== running os_profile_test"
"$WORK/os_profile_test"
