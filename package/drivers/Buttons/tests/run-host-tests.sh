#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run-host-tests.sh — host tests for package/drivers/Buttons (L3 read-only SPMI0 buttons).
# Probes, freestanding production/archive gate (0 ctors, 12 exports, no weak_import), and
# ASan/UBSan binaries (driver + adapter + XNU wrapper against scripts/piano/mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "ButtonsDriver.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(PIANO_BTN_POWER == 0x01u && PIANO_BTN_VOLUME_UP == 0x02u &&
               PIANO_BTN_VOLUME_DOWN == 0x04u, "key bits");
_Static_assert(PIANO_BUTTONS_HID_REPORT_BYTES == 1u &&
               PIANO_BUTTONS_HID_DESC_BYTES == 27u, "HID sizes");
int piano_buttons_c11_probe(void) {
    ButtonsBusOps ops = { 0, 0, 0, 0 };
    return (int)(sizeof(ops) + (size_t)FEATURE_SW_BUTTONS +
                 (size_t)FEATURE_PARAM_BUTTONS_IDLE_MS);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "ButtonsDriver.h"
#include "ButtonsProtocol.h"
#include "ButtonsHwAdapter.h"
using namespace piano_buttons;
static_assert(kPonPpid == 0x013u && kVolUpGpioPpid == 0x18Du, "PMK8550 PON / PM8550 GPIO6");
static_assert(kArbiterOwnerTag == QCOM_ARBITER_TAG('B', 'T', 'N', 'S'), "arbiter owner tag");
static_assert(kDebounceMs == 32u && kActivePollMs == 10u && kActiveHoldMs == 1000u,
              "timing constants");
static_assert(sizeof(Controller) < 2048u && sizeof(HwAdapter) < 2048u,
              "small static objects");
int piano_buttons_cxx_probe(void) {
    return (int)(kPonPpid + kVolUpGpioPpid);
}
PROBE
HOST_TEST_BINS=(
    "buttons_test:buttons_test.cpp"
    "buttons_xnu_test:buttons_xnu_test.cpp:kernel"
)
piano_run_host_tests
