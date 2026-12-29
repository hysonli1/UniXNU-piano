#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Backlight (L3 dual-KTZ8866 driver).
# Probes, production/archive gate (0 ctors, 10 exports, no weak_import), and ASan/UBSan
# binaries (portable driver + XNU wrapper against scripts/piano/mock_xnu) via the template.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "BacklightDriver.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(PANEL_VARIANT_UNKNOWN == 0 && PANEL_VARIANT_BOE_NT36532E == 1 && PANEL_VARIANT_CSOT == 2, "panel variants");
int piano_backlight_c11_probe(void) {
    BacklightBusOps ops = { 0, 0, 0, 0, 0 };
    return (int)(sizeof(ops) + (size_t)FEATURE_SW_BACKLIGHT + (size_t)FEATURE_PARAM_BL_MIN_CODE +
                 (size_t)FEATURE_PARAM_BL_BOOT_PCT + (size_t)FEATURE_PARAM_BL_FLAGS);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "BacklightDriver.h"
#include "Ktz8866.h"
#include "BacklightHwAdapter.h"
using namespace pianobacklight;
static_assert(kAddress == BOARD_I2C_ADDR_KTZ8866 && kPrimaryBusBase == BOARD_BUS_HUB_I2C3_BASE &&
              kSecondaryBusBase == BOARD_BUS_SE8_I2C_BASE, "KTZ8866 address / primary / secondary buses");
static_assert(kHwenGpio == BOARD_PIN_BL_HWEN_GPIO && kPanelIdGpio == BOARD_PIN_LCD_ID_GPIO, "HWEN GPIO 2 / LCD_ID GPIO 100");
static_assert(kSurveyCount == 18u && kFullScale == 2047u && kHwIcCount == 2u, "18 survey regs / 11-bit scale / two ICs");
static_assert(sizeof(Controller) < 2048u, "controller state fits a small static object");
int piano_backlight_cxx_probe(void) {
    return (int)(kAddress + (isWritableRegister(0x09u) ? 1u : 0u));
}
PROBE
HOST_TEST_BINS=(
    "backlight_test:backlight_test.cpp"
    "backlight_xnu_test:backlight_xnu_test.cpp:kernel"
)
piano_run_host_tests
