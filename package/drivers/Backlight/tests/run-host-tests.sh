#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Backlight (L3 dual-KTZ8866 driver).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
BACKLIGHT="$(cd "$HERE/.." && pwd -P)"
PKG="$(cd "$BACKLIGHT/../.." && pwd -P)"   # <device>/package
DEVICE="$(cd "$PKG/.." && pwd -P)"
COMMON="$PKG/core/Common"
CONTRACTS="$PKG/core/Contracts"
BOARD="$PKG/core/Board"
QCOM="$PKG/soc/Qcom"
MOCK_XNU="$DEVICE/scripts/piano/mock_xnu"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
AR="${AR:-ar}"
NM="${NM:-nm}"
OTOOL="${OTOOL:-otool}"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/piano-backlight-tests.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM

INC=(-I "$PKG" -I "$PKG/core" -I "$PKG/soc" -I "$COMMON" -I "$CONTRACTS" -I "$BOARD" -I "$QCOM" -I "$BACKLIGHT")
XNU_INC=(-I "$MOCK_XNU" "${INC[@]}")

echo "== Backlight C11 probe (BacklightDriver.h)"
"$CC" -std=c11 -Wall -Wextra -Werror "${INC[@]}" -x c -fsyntax-only - <<'PROBE'
#include "types.h"
#include "BacklightDriver.h"
_Static_assert(PIANO_DRV_STAGE_INERT == 0 && PIANO_DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(PIANO_PANEL_UNKNOWN == 0 && PIANO_PANEL_BOE_NT36532E == 1 &&
               PIANO_PANEL_CSOT == 2, "panel variants");
int piano_backlight_c11_probe(void)
{
    BacklightBusOps ops = { 0, 0, 0, 0, 0 };
    return (int)(sizeof(ops) + (size_t)PIANO_SW_BACKLIGHT + (size_t)PIANO_PARAM_BL_MIN_CODE +
                 (size_t)PIANO_PARAM_BL_BOOT_PCT + (size_t)PIANO_PARAM_BL_FLAGS);
}
PROBE

echo "== Backlight C++20 probe (BacklightDriver.h + Ktz8866.h + BacklightHwAdapter.h)"
"$CXX" -std=c++20 -Wall -Wextra -Werror "${INC[@]}" -x c++ -fsyntax-only - <<'PROBE'
#include "types.h"
#include "BacklightDriver.h"
#include "Ktz8866.h"
#include "BacklightHwAdapter.h"
using namespace pianobacklight;
static_assert(kAddress == PIANO_BOARD_I2C_ADDR_KTZ8866, "KTZ8866 address 0x11");
static_assert(kPrimaryBusBase == PIANO_BOARD_BUS_HUB_I2C3_BASE, "primary on hub i2c3");
static_assert(kSecondaryBusBase == PIANO_BOARD_BUS_SE8_I2C_BASE, "secondary on se8 i2c");
static_assert(kHwenGpio == PIANO_BOARD_PIN_BL_HWEN_GPIO, "HWEN GPIO 2 is a read-only fact");
static_assert(kPanelIdGpio == PIANO_BOARD_PIN_LCD_ID_GPIO, "LCD_ID GPIO 100");
static_assert(kSurveyCount == 18u, "18 safe survey registers");
static_assert(kFullScale == 2047u, "11-bit full scale");
static_assert(sizeof(Controller) < 2048u, "controller state fits a small static object");
static_assert(kHwIcCount == 2u, "two KTZ8866 ICs");
int piano_backlight_cxx_probe(void)
{
    return (int)(kAddress + (isWritableRegister(0x09u) ? 1u : 0u));
}
PROBE

echo "== Backlight production compile (-Wframe-larger-than=2048, general-regs-only if supported)"
GENREGS=()
if printf 'int piano_genregs_probe;\n' | "$CXX" -x c++ -std=c++20 -mgeneral-regs-only -fsyntax-only - >/dev/null 2>&1; then
    GENREGS=(-mgeneral-regs-only)
    echo "   ok -mgeneral-regs-only supported by host clang"
else
    echo "   note -mgeneral-regs-only not supported by host clang; skipped"
fi

PROD_FLAGS=(-O2 -fno-common -Wall -Wextra -Werror -Wframe-larger-than=2048 "${GENREGS[@]}")
"$CXX" -std=c++20 "${PROD_FLAGS[@]}" -fno-exceptions -fno-rtti "${INC[@]}" \
    -c "$BACKLIGHT/BacklightDriver.cpp" -o "$WORK/BacklightDriver.o"
"$CXX" -std=c++20 "${PROD_FLAGS[@]}" -fno-exceptions -fno-rtti "${INC[@]}" \
    -c "$BACKLIGHT/BacklightHwAdapter.cpp" -o "$WORK/BacklightHwAdapter.o"
"$CC" -std=c11 "${PROD_FLAGS[@]}" "${INC[@]}" \
    -c "$CONTRACTS/Contracts.c" -o "$WORK/Contracts.o"
echo "   ok production objects compiled"

# Static-constructor and weak_import gates on the production SRCS objects.
for obj in BacklightDriver.o BacklightHwAdapter.o; do
    if "$NM" -a "$WORK/$obj" 2>/dev/null | grep -q '__GLOBAL__sub_I_'; then
        echo "  GATE FAIL: $obj has a static constructor" >&2
        exit 1
    fi
    if "$OTOOL" -l "$WORK/$obj" 2>/dev/null | grep -Eq 'sectname (__mod_init_func|__init_offsets)'; then
        echo "  GATE FAIL: $obj has a static initializer section" >&2
        exit 1
    fi
done
if grep -nE '__attribute__[[:space:]]*\(\([^)]*weak_import' \
    "$BACKLIGHT/BacklightDriver.cpp" "$BACKLIGHT/BacklightDriver.h" \
    "$BACKLIGHT/BacklightHwAdapter.cpp" "$BACKLIGHT/BacklightHwAdapter.h" "$BACKLIGHT/Ktz8866.h"; then
    echo "  GATE FAIL: weak_import found in Backlight production sources" >&2
    exit 1
fi

echo "== Backlight archive gate (0 ctors, 10 exported symbols)"
"$AR" rcs "$WORK/libBacklight.a" "$WORK/BacklightDriver.o" "$WORK/BacklightHwAdapter.o"
"$DEVICE/scripts/piano/archive-gate.sh" "$WORK/libBacklight.a" "$NM" "$OTOOL" \
    piano_backlight_init piano_backlight_reset piano_backlight_bind_ops piano_backlight_stage \
    piano_backlight_set_percent piano_backlight_set_code piano_backlight_set_power \
    piano_backlight_get_code piano_backlight_is_lit piano_backlight_panel_variant

if [ -n "$SAN_FLAGS" ]; then
    # shellcheck disable=SC2206
    SAN_ARRAY=($SAN_FLAGS)
else
    SAN_ARRAY=()
fi

echo "== Backlight host tests (ASan/UBSan, driver + hardware adapter)"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 -fno-exceptions -fno-rtti \
    "${SAN_ARRAY[@]}" "${INC[@]}" -c "$BACKLIGHT/BacklightDriver.cpp" -o "$WORK/san_BacklightDriver.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 -fno-exceptions -fno-rtti \
    "${SAN_ARRAY[@]}" "${INC[@]}" -c "$BACKLIGHT/BacklightHwAdapter.cpp" -o "$WORK/san_BacklightHwAdapter.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -fno-common "${SAN_ARRAY[@]}" "${INC[@]}" \
    -c "$CONTRACTS/Contracts.c" -o "$WORK/san_Contracts.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -fno-common "${SAN_ARRAY[@]}" "${INC[@]}" \
    -c "$QCOM/geni/QcomGeniSe.c" -o "$WORK/san_QcomGeniSe.o"
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -fno-common "${SAN_ARRAY[@]}" "${INC[@]}" \
    -c "$QCOM/geni/QcomGeniI2c.c" -o "$WORK/san_QcomGeniI2c.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 -fno-exceptions -fno-rtti \
    "${SAN_ARRAY[@]}" "${INC[@]}" -c "$QCOM/pinctrl/QcomTlmm.cpp" -o "$WORK/san_QcomTlmm.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 -fno-exceptions -fno-rtti \
    "${SAN_ARRAY[@]}" "${INC[@]}" -c "$HERE/backlight_test.cpp" -o "$WORK/backlight_test.o"
"$CXX" "${SAN_ARRAY[@]}" -o "$WORK/backlight_test" \
    "$WORK/backlight_test.o" "$WORK/san_BacklightDriver.o" "$WORK/san_BacklightHwAdapter.o" \
    "$WORK/san_Contracts.o" "$WORK/san_QcomGeniSe.o" "$WORK/san_QcomGeniI2c.o" \
    "$WORK/san_QcomTlmm.o"
"$WORK/backlight_test" | tee "$WORK/backlight_test.out"

echo "== Backlight XNU wrapper host test (ASan/UBSan, mock_xnu + fake GENI SE)"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 -fno-exceptions -fno-rtti \
    -DPIANO_KERNEL_BUILD=1 "${SAN_ARRAY[@]}" "${XNU_INC[@]}" \
    -c "$BACKLIGHT/xnu/BacklightXnu.cpp" -o "$WORK/san_BacklightXnu.o"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -Wframe-larger-than=2048 -fno-exceptions -fno-rtti \
    -DPIANO_KERNEL_BUILD=1 "${SAN_ARRAY[@]}" "${XNU_INC[@]}" \
    -c "$HERE/backlight_xnu_test.cpp" -o "$WORK/backlight_xnu_test.o"
"$CXX" "${SAN_ARRAY[@]}" -o "$WORK/backlight_xnu_test" \
    "$WORK/backlight_xnu_test.o" "$WORK/san_BacklightXnu.o" "$WORK/san_BacklightDriver.o" \
    "$WORK/san_BacklightHwAdapter.o" "$WORK/san_Contracts.o" "$WORK/san_QcomGeniSe.o" \
    "$WORK/san_QcomGeniI2c.o" "$WORK/san_QcomTlmm.o"
"$WORK/backlight_xnu_test" | tee "$WORK/backlight_xnu_test.out"

count="$(grep -Eo '[0-9]+ checks' "$WORK/backlight_test.out" | tail -n 1 | awk '{print $1}')"
xnu_count="$(grep -Eo '[0-9]+ checks' "$WORK/backlight_xnu_test.out" | tail -n 1 | awk '{print $1}')"
[ -n "$count" ] || { echo "run-host-tests: could not read the driver check count" >&2; exit 1; }
[ -n "$xnu_count" ] || { echo "run-host-tests: could not read the XNU check count" >&2; exit 1; }
total=$((count + xnu_count))
echo "PASS: ${total} checks (driver+hw ${count}, xnu ${xnu_count})"
