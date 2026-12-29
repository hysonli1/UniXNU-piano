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
_Static_assert(PIANO_SW_COUNT == 14, "14 stage switches from FeatureSwitches.def");
_Static_assert(PIANO_PARAM_COUNT == 7, "7 param switches from FeatureSwitches.def");
_Static_assert(PIANO_SW_UFS == 0 && PIANO_SW_MAILBOX == PIANO_SW_COUNT - 1, "stage enum order");
_Static_assert(PIANO_PARAM_UFS_MODE == 0 && PIANO_PARAM_TOUCH_FLIP == PIANO_PARAM_COUNT - 1,
               "param enum order");
_Static_assert(PIANO_TELEMETRY_ID_MAX == 16u, "telemetry identity bound");
_Static_assert(sizeof(PianoTelemetrySnapshot) <= 192u, "telemetry slot budget");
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
static_assert(PIANO_SW_COUNT == 14, "14 stage switches from FeatureSwitches.def");
static_assert(PIANO_PARAM_COUNT == 7, "7 param switches from FeatureSwitches.def");
static_assert(PIANO_TELEMETRY_ID_MAX == 16u, "telemetry identity bound");
static_assert(sizeof(PianoTelemetrySnapshot) <= 192u, "telemetry slot budget");
PROBE
echo "   ok 9 contract headers + FeatureSwitches.def compile as C11 and C++20"

if [ -n "$SAN_FLAGS" ]; then
    # shellcheck disable=SC2206
    SAN_ARRAY=($SAN_FLAGS)
else
    SAN_ARRAY=()
fi

"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 "${SAN_ARRAY[@]}" \
    -I "$PKG" -I "$COMMON" -I "$CONTRACTS" \
    -c "$CONTRACTS/Contracts.c" -o "$WORK/Contracts.o"
# DebugUtil.cpp must compile after PianoCoreBootArgs.h was deleted: the boot-arg format
# constants now live in debug/DebugUtil.h itself.
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti "${SAN_ARRAY[@]}" \
    -DDEBUGUTIL_HOSTED -I "$COMMON" \
    -c "$COMMON/debug/DebugUtil.cpp" -o "$WORK/DebugUtil.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti -pthread "${SAN_ARRAY[@]}" \
    -I "$PKG" -I "$COMMON" -I "$CONTRACTS" \
    -c "$HERE/contracts_test.cpp" -o "$WORK/contracts_test.o"
"$CXX" -std=c++20 -O1 -g -pthread "${SAN_ARRAY[@]}" \
    "$WORK/contracts_test.o" "$WORK/Contracts.o" "$WORK/DebugUtil.o" -o "$WORK/contracts_test"
"$WORK/contracts_test"

echo "== Contracts production TU compile + archive gate (0 ctors, 13 exports)"
DEVICE="$(cd "$PKG/.." && pwd -P)"
"$CC" -std=c11 -O2 -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048 \
    -I "$PKG" -I "$COMMON" -I "$CONTRACTS" \
    -c "$CONTRACTS/Contracts.c" -o "$WORK/prod_Contracts.o"
"${AR:-ar}" rcs "$WORK/libContracts.a" "$WORK/prod_Contracts.o"
members="$("${AR:-ar}" t "$WORK/libContracts.a" | grep -v '^__\.SYMDEF' || true)"
if [ "$members" != "prod_Contracts.o" ]; then
    echo "  GATE FAIL: libContracts.a must contain only prod_Contracts.o (got: $members)" >&2
    exit 1
fi
if [ -x "$DEVICE/scripts/piano/archive-gate.sh" ]; then
    "$DEVICE/scripts/piano/archive-gate.sh" "$WORK/libContracts.a" "${NM:-nm}" "${OTOOL:-otool}" \
        piano_contracts_abi_version pianoBootArgsStoreInit pianoBootArgsLookupU64 \
        pianoFeatureGetStage pianoFeatureGetParam \
        pianoTelemetryReset pianoTelemetryInitIdentity pianoTelemetryPublishThermal \
        pianoTelemetryPublishGpuFreq pianoTelemetryPublishDarkIdle \
        pianoTelemetryPublishPower pianoTelemetryReadSnapshot \
        pianoTelemetryFormatObserveKv
    echo "   ok archive gate: sole member prod_Contracts.o, 0 static constructors, 13 exports"
else
    echo "   -- archive-gate.sh not present; skipped export/ctor gate"
fi
