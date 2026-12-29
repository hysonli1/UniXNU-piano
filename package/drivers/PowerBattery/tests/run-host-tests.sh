#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/PowerBattery (L3 Phase 1 driver).
# Probes, freestanding production/archive gate (0 ctors, 12 exports, no weak_import), and
# ASan/UBSan binaries (portable driver + hw adapter + XNU wrapper against mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "PowerBatteryDriver.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(PIANO_POWER_PACK_COUNT == 2u, "dual-pack battery");
int piano_power_c11_probe(void) {
    PowerBatteryBusOps ops = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    return (int)(sizeof(ops) + (size_t)FEATURE_SW_POWER +
                 (size_t)FEATURE_PARAM_POWER_CHARGE_LIMIT);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "PowerBatteryDriver.h"
#include "Bq27z561Protocol.h"
#include "Sc8541Safety.h"
#include "PowerBatteryHwAdapter.h"
using namespace pianopower;
static_assert(kBq27I2cAddr == BOARD_I2C_ADDR_BQ27Z561 &&
              kSc8541I2cAddr == BOARD_I2C_ADDR_SC8541, "I2C addresses");
static_assert(kPackDesignCapMah == 4620u && kCombinedDesignCapMah == 9240u,
              "dual-pack design capacity");
static_assert(kThermalColdGuardDeciC == 150 && kThermalHotGuardDeciC == 450,
              "thermal guard thresholds");
static_assert(kPowerArbiterOwnerTag == QCOM_ARBITER_TAG('P', 'W', 'R', 'B'),
              "arbiter owner tag");
int piano_power_cxx_probe(void) {
    return (int)(kBq27I2cAddr + kSc8541I2cAddr + (isReadOnlyGaugeCommand(0x08u) ? 1u : 0u));
}
PROBE
HOST_TEST_BINS=(
    "power_battery_test:power_battery_test.cpp"
    "power_battery_xnu_test:power_battery_xnu_test.cpp:kernel"
)
piano_run_host_tests
