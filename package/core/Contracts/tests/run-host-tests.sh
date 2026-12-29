#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/core/Contracts (L2.5).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
CONTRACTS="$(cd "$HERE/.." && pwd -P)"
COMMON="$(cd "$CONTRACTS/../Common" && pwd -P)"
PKG="$(cd "$CONTRACTS/../.." && pwd -P)"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-contracts-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

echo "== Contracts C11/C++20 header probes"
"$CC" -std=c11 -Wall -Wextra -Werror -I "$PKG" -I "$COMMON" -I "$CONTRACTS" -x c -fsyntax-only - <<'PROBE'
#include "types.h"
#include "DmaContract.h"
#include "TimeContract.h"
#include "BootArgsContract.h"
#include "CallerPrivilegeContract.h"
#include "CrossDriverContract.h"
#include "ObserveSysctlContract.h"
#include "HidSensorContract.h"
#include "SmcBridgeContract.h"
#include "PowerTelemetryContract.h"
_Static_assert(PIANO_CPU_PAGE_SIZE == 16384u, "16K CPU page");
_Static_assert(PIANO_DEV_PAGE_SIZE == 4096u, "4K DEV page");
int piano_contracts_c11_probe(void) { return (int)PIANO_CONTRACTS_ABI_VERSION; }
PROBE
"$CXX" -std=c++20 -Wall -Wextra -Werror -I "$PKG" -I "$COMMON" -I "$CONTRACTS" -x c++ -fsyntax-only - <<'PROBE'
#include "types.h"
#include "DmaContract.h"
#include "TimeContract.h"
#include "BootArgsContract.h"
#include "CallerPrivilegeContract.h"
#include "CrossDriverContract.h"
#include "ObserveSysctlContract.h"
#include "HidSensorContract.h"
#include "SmcBridgeContract.h"
#include "PowerTelemetryContract.h"
static_assert(PIANO_DEV_PAGES_PER_CPU_PAGE == 4u, "hybrid ratio");
PROBE
echo "   ok 9 contract headers compile as C11 and C++20"

if [ -n "$SAN_FLAGS" ]; then
    # shellcheck disable=SC2206
    SAN_ARRAY=($SAN_FLAGS)
else
    SAN_ARRAY=()
fi

"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 "${SAN_ARRAY[@]}" \
    -I "$PKG" -I "$COMMON" -I "$CONTRACTS" \
    -c "$CONTRACTS/PianoContracts.c" -o "$WORK/PianoContracts.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti "${SAN_ARRAY[@]}" \
    -I "$PKG" -I "$COMMON" -I "$CONTRACTS" \
    -c "$HERE/contracts_test.cpp" -o "$WORK/contracts_test.o"
"$CXX" -std=c++20 -O1 -g "${SAN_ARRAY[@]}" \
    "$WORK/contracts_test.o" "$WORK/PianoContracts.o" -o "$WORK/contracts_test"
"$WORK/contracts_test"

echo "== Contracts production TU compile + archive gate (0 ctors, exported symbols)"
DEVICE="$(cd "$PKG/.." && pwd -P)"
"$CC" -std=c11 -O2 -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048 \
    -I "$PKG" -I "$COMMON" -I "$CONTRACTS" \
    -c "$CONTRACTS/PianoContracts.c" -o "$WORK/prod_PianoContracts.o"
"${AR:-ar}" rcs "$WORK/libContracts.a" "$WORK/prod_PianoContracts.o"
if [ -x "$DEVICE/scripts/piano/archive-gate.sh" ]; then
    "$DEVICE/scripts/piano/archive-gate.sh" "$WORK/libContracts.a" "${NM:-nm}" "${OTOOL:-otool}" \
        piano_contracts_abi_version
fi
