#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run-host-tests.sh — host tests for package/drivers/Keyboard (L3 WN8030 keyboard cover).
# Probes, freestanding production/archive gate (0 ctors, 21 exports, no weak_import), and
# ASan/UBSan test binaries (portable driver + L1 adapter + XNU wrapper against mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"

read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "KeyboardDriver.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_SURVEY == 1 &&
               DRV_STAGE_INIT == 2 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(PIANO_KEYBOARD_SURVEY_PIN_COUNT == 8u, "8 surveyed GPIOs");
int piano_keyboard_c11_probe(void) {
    KeyboardPlatformOps ops = { 0 };
    KeyboardHallState hall = { 0 };
    KeyboardStats stats = { 0 };
    return (int)(sizeof(ops) + sizeof(hall) + sizeof(stats) +
                 (size_t)FEATURE_SW_KEYBOARD + (size_t)FEATURE_PARAM_KB_BL_TIMEOUT_S);
}
PROBE

read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "KeyboardDriver.h"
#include "Wn8030Protocol.h"
#include "KeyboardHid.h"
#include "KeyboardHwAdapter.h"
using namespace pianokeyboard;
static_assert(kI2cAddr == BOARD_I2C_ADDR_NANOSIC803 && kI2cAddr == 0x4Cu, "WN8030 0x4C");
static_assert(kPacketBytes == 66u && kCommandWireBytes == 67u && kRxWireFrameBytes == 68u,
              "WN8030 66/67/68 byte geometry");
static_assert(kRailVddioMv == 1800u && kRailDvddMv == 3296u &&
              kVrmRegVoltageOff == 0u && kVrmRegEnableOff == 4u &&
              kVrmRegModeOff == 8u && kVrmModeHpm == 7u, "ldob11/ldob14 VRM");
static_assert(kHidVendorId == 0x1AF4u && kHidProductId == 0x504Bu, "non-Apple HID ID");
static_assert(kTouchpadHidDescriptor.length > 0u, "touchpad descriptor");
static_assert(kRestY == 1708 && kTouchXMax == 3199u && kTouchYMax == 2135u, "touchpad geometry");
static_assert(sizeof(TouchpadDecoder) < 512u, "touchpad decoder fits compact storage");
int piano_keyboard_cxx_probe(void) {
    return (int)(kI2cAddr + (hallActiveFromRaw(FALSE, TRUE) ? 1u : 0u));
}
PROBE

HOST_TEST_BINS=(
    "keyboard_test:keyboard_test.cpp"
    "keyboard_xnu_test:keyboard_xnu_test.cpp:kernel"
)
piano_run_host_tests
