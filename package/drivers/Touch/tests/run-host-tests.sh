#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Touch (L3, Stage 2 Batch 1).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
TOUCH="$(cd "$HERE/.." && pwd -P)"
PKG="$(cd "$TOUCH/../.." && pwd -P)"
DEVICE="$(cd "$PKG/.." && pwd -P)"
COMMON="$PKG/core/Common"
CONTRACTS="$PKG/core/Contracts"
BOARD="$PKG/core/Board"
QCOM="$PKG/soc/Qcom"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-touch-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

INCS=(-I "$TOUCH" -I "$COMMON" -I "$CONTRACTS" -I "$BOARD" -I "$QCOM")

echo "== Touch C11/C++20 header probes"
"$CC" -std=c11 -Wall -Wextra -Werror "${INCS[@]}" -x c -fsyntax-only - <<'PROBE'
#include "types.h"
#include "TouchDriver.h"
_Static_assert(sizeof(TouchPlatformOps) > 0, "ops struct");
int piano_touch_c11_probe(void) { return (int)PIANO_SW_TOUCH; }
PROBE
"$CXX" -std=c++20 -Wall -Wextra -Werror "${INCS[@]}" -x c++ -fsyntax-only - <<'PROBE'
#include "types.h"
#include "Nt36532Protocol.h"
#include "TouchMatrix.h"
#include "TouchTracker.h"
#include "TouchScreenHid.h"
#include "TouchDriver.h"
static_assert(piano_touch::kTouchTransportBytes == 257u, "transport block");
static_assert(piano_touch::kScreenReportBytes == 49u, "report");
static_assert(piano_touch::kScreenVendorId == 0x1AF4u, "non-Apple vendor");
static_assert(piano_touch::kTouchScreenDescriptor.length > 0u, "descriptor");
int piano_touch_cxx_probe(void) { return 0; }
PROBE
echo "   ok headers compile as C11 and C++20"

if [ -n "$SAN_FLAGS" ]; then
    # shellcheck disable=SC2206
    SAN_ARRAY=($SAN_FLAGS)
else
    SAN_ARRAY=()
fi

echo "== Touch production compile check (freestanding C++20, -mgeneral-regs-only if supported)"
GENREGS=()
if printf 'int piano_genregs_probe(int x){return x+1;}\n' | \
        "$CXX" -std=c++20 -mgeneral-regs-only -x c++ -fsyntax-only - 2>/dev/null; then
    GENREGS=(-mgeneral-regs-only)
fi
"$CXX" -std=c++20 -O2 -fno-common -fno-exceptions -fno-rtti -Wall -Wextra -Werror \
    -Wframe-larger-than=2048 "${GENREGS[@]}" -DDEBUGUTIL_HOSTED "${INCS[@]}" \
    -c "$TOUCH/TouchDriver.cpp" -o "$WORK/TouchDriver.o"

echo "== Touch archive gate (0 static ctors, 9 exported C symbols)"
"${AR:-ar}" rcs "$WORK/libTouch.a" "$WORK/TouchDriver.o"
if [ -x "$DEVICE/scripts/piano/archive-gate.sh" ]; then
    "$DEVICE/scripts/piano/archive-gate.sh" "$WORK/libTouch.a" "${NM:-nm}" "${OTOOL:-otool}" \
        piano_touch_init piano_touch_reset piano_touch_bind_ops piano_touch_stage \
        piano_touch_native_mode piano_touch_flip_mask piano_touch_panel_variant \
        piano_touch_process_frame piano_touch_latest_hid_report
fi

echo "== Touch host tests (ASan/UBSan)"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 "${SAN_ARRAY[@]}" \
    "${INCS[@]}" -c "$CONTRACTS/PianoContracts.c" -o "$WORK/PianoContracts.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
    -Wframe-larger-than=2048 "${SAN_ARRAY[@]}" "${INCS[@]}" \
    -c "$TOUCH/TouchDriver.cpp" -o "$WORK/TouchDriverSan.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
    -Wframe-larger-than=2048 "${SAN_ARRAY[@]}" "${INCS[@]}" \
    -c "$HERE/touch_test.cpp" -o "$WORK/touch_test.o"
"$CXX" -std=c++20 -O1 -g "${SAN_ARRAY[@]}" \
    "$WORK/touch_test.o" "$WORK/TouchDriverSan.o" "$WORK/PianoContracts.o" -o "$WORK/touch_test"
OUT="$("$WORK/touch_test")"
printf '%s\n' "$OUT"
COUNT="$(printf '%s\n' "$OUT" | sed -n 's/.*PASS: \([0-9][0-9]*\) checks.*/\1/p' | tail -n 1)"
if [ -z "$COUNT" ]; then
    echo "run-host-tests.sh: test binary did not report a PASS count" >&2
    exit 1
fi
echo "PASS: $COUNT checks"
