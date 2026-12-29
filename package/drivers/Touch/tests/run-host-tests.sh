#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Touch (L3, NT36532E touch).
# Probes, freestanding production/archive gate, and the ASan/UBSan host binary (driver,
# hardware adapter, and XNU IOService wrapper against scripts/piano/mock_xnu) run via
# the shared template scripts/piano/host-test-common.sh.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "TouchDriver.h"
#include "TouchHwAdapter.h"
_Static_assert(sizeof(TouchPlatformOps) > 0, "ops struct");
_Static_assert(sizeof(TouchHwAdapter) > 0, "hw adapter struct");
int piano_touch_c11_probe(void) { return (int)FEATURE_SW_TOUCH; }
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "Nt36532Protocol.h"
#include "TouchMatrix.h"
#include "TouchTracker.h"
#include "TouchScreenHid.h"
#include "TouchDriver.h"
#include "TouchHwAdapter.h"
static_assert(piano_touch::kTouchTransportBytes == 257u && piano_touch::kScreenReportBytes == 49u &&
              piano_touch::kScreenVendorId == 0x1AF4u && piano_touch::kTouchScreenDescriptor.length > 0u,
              "transport block / report / non-Apple vendor / descriptor");
int piano_touch_cxx_probe(void) { return 0; }
PROBE
HOST_TEST_BINS=(
    "touch_test:touch_test.cpp:kernel"
)
piano_run_host_tests
