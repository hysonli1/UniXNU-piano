#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Touch (L3, NT36532E touch).
#
# Compiles the production sources (driver + hardware adapter) freestanding, runs the
# archive gate on libTouch.a, then builds the ASan/UBSan host test binary.  The XNU
# IOService wrapper is compiled against scripts/piano/mock_xnu with PIANO_KERNEL_BUILD.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
TOUCH="$(cd "$HERE/.." && pwd -P)"
PKG="$(cd "$TOUCH/../.." && pwd -P)"
DEVICE="$(cd "$PKG/.." && pwd -P)"
COMMON="$PKG/core/Common"
CONTRACTS="$PKG/core/Contracts"
BOARD="$PKG/core/Board"
QCOM="$PKG/soc/Qcom"
MOCK_XNU="$DEVICE/scripts/piano/mock_xnu"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-touch-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

INCS=(-I "$TOUCH" -I "$COMMON" -I "$CONTRACTS" -I "$BOARD" -I "$QCOM")
KERNEL_INCS=(-I "$MOCK_XNU" -I "$TOUCH" -I "$COMMON" -I "$CONTRACTS" -I "$BOARD" -I "$QCOM")

echo "== Touch C11/C++20 header probes"
"$CC" -std=c11 -Wall -Wextra -Werror "${INCS[@]}" -x c -fsyntax-only - <<'PROBE'
#include "types.h"
#include "TouchDriver.h"
#include "TouchHwAdapter.h"
_Static_assert(sizeof(TouchPlatformOps) > 0, "ops struct");
_Static_assert(sizeof(TouchHwAdapter) > 0, "hw adapter struct");
int piano_touch_c11_probe(void) { return (int)FEATURE_SW_TOUCH; }
PROBE
"$CXX" -std=c++20 -Wall -Wextra -Werror "${INCS[@]}" -x c++ -fsyntax-only - <<'PROBE'
#include "types.h"
#include "Nt36532Protocol.h"
#include "TouchMatrix.h"
#include "TouchTracker.h"
#include "TouchScreenHid.h"
#include "TouchDriver.h"
#include "TouchHwAdapter.h"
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
"$CXX" -std=c++20 -O2 -fno-common -fno-exceptions -fno-rtti -Wall -Wextra -Werror \
    -Wframe-larger-than=2048 "${GENREGS[@]}" -DDEBUGUTIL_HOSTED "${INCS[@]}" \
    -c "$TOUCH/TouchHwAdapter.cpp" -o "$WORK/TouchHwAdapter.o"

echo "== Touch archive gate (0 static ctors, 9 exported C symbols)"
"${AR:-ar}" rcs "$WORK/libTouch.a" "$WORK/TouchDriver.o" "$WORK/TouchHwAdapter.o"
if [ -x "$DEVICE/scripts/piano/archive-gate.sh" ]; then
    "$DEVICE/scripts/piano/archive-gate.sh" "$WORK/libTouch.a" "${NM:-nm}" "${OTOOL:-otool}" \
        piano_touch_init piano_touch_reset piano_touch_bind_ops piano_touch_stage \
        piano_touch_native_mode piano_touch_flip_mask piano_touch_panel_variant \
        piano_touch_process_frame piano_touch_latest_hid_report
fi

echo "== Touch host tests (ASan/UBSan, XNU wrapper against scripts/piano/mock_xnu)"
CFLAGS_C=(-std=c11 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 "${SAN_ARRAY[@]}" "${INCS[@]}")
CFLAGS_CXX=(-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
    -Wframe-larger-than=2048 "${SAN_ARRAY[@]}" "${INCS[@]}")
CFLAGS_KERNEL=(-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
    -Wframe-larger-than=2048 "${SAN_ARRAY[@]}" "${KERNEL_INCS[@]}" -DPIANO_KERNEL_BUILD=1)

"$CC" "${CFLAGS_C[@]}" -c "$CONTRACTS/Contracts.c" -o "$WORK/Contracts.o"
"$CC" "${CFLAGS_C[@]}" -c "$QCOM/geni/QcomGeniSe.c" -o "$WORK/QcomGeniSe.o"
"$CC" "${CFLAGS_C[@]}" -c "$QCOM/geni/QcomGeniSpi.c" -o "$WORK/QcomGeniSpi.o"
"$CC" "${CFLAGS_C[@]}" -c "$COMMON/fs/FatFs.c" -o "$WORK/FatFs.o"
"$CC" "${CFLAGS_C[@]}" -c "$COMMON/fs/Sha256.c" -o "$WORK/Sha256.o"
"$CXX" "${CFLAGS_CXX[@]}" -c "$QCOM/pinctrl/QcomTlmm.cpp" -o "$WORK/QcomTlmm.o"
"$CXX" "${CFLAGS_CXX[@]}" -c "$TOUCH/TouchDriver.cpp" -o "$WORK/TouchDriverSan.o"
"$CXX" "${CFLAGS_CXX[@]}" -c "$TOUCH/TouchHwAdapter.cpp" -o "$WORK/TouchHwAdapterSan.o"
"$CXX" "${CFLAGS_KERNEL[@]}" -c "$TOUCH/xnu/TouchXnu.cpp" -o "$WORK/TouchXnuSan.o"
"$CXX" "${CFLAGS_KERNEL[@]}" -c "$HERE/touch_test.cpp" -o "$WORK/touch_test.o"

"$CXX" -std=c++20 -O1 -g "${SAN_ARRAY[@]}" \
    "$WORK/touch_test.o" "$WORK/TouchXnuSan.o" "$WORK/TouchHwAdapterSan.o" \
    "$WORK/TouchDriverSan.o" "$WORK/QcomTlmm.o" "$WORK/QcomGeniSpi.o" \
    "$WORK/QcomGeniSe.o" "$WORK/FatFs.o" "$WORK/Sha256.o" "$WORK/Contracts.o" \
    -o "$WORK/touch_test"
OUT="$("$WORK/touch_test")"
printf '%s\n' "$OUT"
COUNT="$(printf '%s\n' "$OUT" | sed -n 's/.*PASS: \([0-9][0-9]*\) checks.*/\1/p' | tail -n 1)"
if [ -z "$COUNT" ]; then
    echo "run-host-tests.sh: test binary did not report a PASS count" >&2
    exit 1
fi
echo "PASS: $COUNT checks"
