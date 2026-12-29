#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run-host-tests.sh — host tests for package/drivers/Thermal (L3 SM8750 thermal driver).
# Probes, production/archive gate (0 ctors, 11 exports, no weak_import), and ASan/UBSan
# binaries (portable driver + XNU wrapper against scripts/piano/mock_xnu) via the template.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "ThermalDriver.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(THERMAL_PRESSURE_NORMAL == 0 && THERMAL_PRESSURE_CRITICAL == 3, "pressure 0..3");
_Static_assert(THERMAL_PROFILE_BALANCED == 0 && THERMAL_PROFILE_PERFORMANCE == 2, "profile 0..2");
_Static_assert(BOARD_ADC_CORE_THERM_COUNT == 11u, "11 core thermistors");
int piano_thermal_c11_probe(void) {
    ThermalOps ops = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    ThermalSnapshot snap = { 0 };
    return (int)(sizeof(ops) + sizeof(snap) + (size_t)FEATURE_SW_THERMAL +
                 (size_t)FEATURE_PARAM_THERMAL_POLL_MS);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "ThermalDriver.h"
#include "ThermalPolicy.h"
#include "ThermalHwAdapter.h"
using namespace pianothermal;
static_assert(kTsensControllers[0].sensorCount == 15u &&
              kTsensControllers[1].sensorCount == 7u &&
              kTsensControllers[2].sensorCount == 16u &&
              kTsensControllers[3].sensorCount == 9u, "SM8750 Sun v2 TSENS counts");
static_assert(kTsensControllers[0].zoneFirst == 1u && kTsensControllers[0].zoneLast == 12u,
              "eACC CPU0..5");
static_assert(kTsensControllers[1].zoneFirst == 1u && kTsensControllers[1].zoneLast == 4u,
              "pACC CPU6..7");
static_assert(kTsensControllers[2].zoneFirst == 1u && kTsensControllers[2].zoneLast == 8u,
              "GPU gpuss0..7");
static_assert(kThermalArbiterTag == QCOM_ARBITER_TAG('T', 'H', 'R', 'M'), "THRM tag");
static_assert(kCpucpDoorbellOffset == 0x104u, "CPUCP channel 0 doorbell offset");
static_assert(sizeof(Controller) < 8192u && sizeof(HwAdapter) < 8192u, "compact static objects");
int piano_thermal_cxx_probe(void) {
    return (int)(kTsensTotalSensors + (isAdcChannelGen4(0x744u) ? 1u : 0u));
}
PROBE
HOST_TEST_BINS=(
    "thermal_test:thermal_test.cpp"
    "thermal_xnu_test:thermal_xnu_test.cpp:kernel"
)
piano_run_host_tests
