#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/services/HidSensors (L4 HID sensor service).
#
# Probes (C11 + C++20), freestanding production compile/archive gate (0 ctors, 12 exported
# symbols, no weak_import), and ASan/UBSan binaries via scripts/piano/host-test-common.sh:
#   - hidsensors_test      : portable core + real Contracts telemetry/feature switches
#   - hidsensors_xnu_test  : PianoHidSensorsService against scripts/piano/mock_xnu
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"

read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "HidSensorsService.h"
_Static_assert(HID_SENSOR_SENSOR_COUNT == 6u, "six Apple Silicon HID sensors");
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_SURVEY == 1 &&
               DRV_STAGE_INIT == 2 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(PIANO_HIDSENSORS_DEFAULT_MAX_AGE_US == 10000000ULL, "10 s freshness window");
int piano_hidsensors_c11_probe(void)
{
    HidReading reading = { FALSE, 0 };
    HidSensorDescriptor descriptor = { 0, 0u, 0u };
    HidSensorSurvey survey = { FALSE, FALSE, { 0 }, { 0 }, 0u, 0u, 0u };
    return (int)(sizeof(reading) + sizeof(descriptor) + sizeof(survey) +
                 (size_t)FEATURE_SW_HIDSENSOR + (size_t)PIANO_HIDSENSORS_ACTIVE_MASK_ALL +
                 sizeof(PIANO_HIDSENSORS_PROP_ACTIVE_MASK) +
                 sizeof(PIANO_HIDSENSORS_PROP_PRIMARY_USAGE_PAGE));
}
PROBE

read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "HidSensorsService.h"
#include "PowerTelemetryContract.h"
static_assert(HID_SENSOR_SENSOR_COUNT == 6u, "six Apple Silicon HID sensors");
static_assert(sizeof(piano_hidsensors_descriptor) == 6u * sizeof(HidSensorDescriptor),
              "descriptor table has six entries");
static_assert(PIANO_HIDSENSORS_ACTIVE_MASK_ALL == 0x3Fu, "six active bits");
int piano_hidsensors_cxx_probe(void)
{
    const HidSensorDescriptor *descriptors = piano_hidsensors_descriptors();
    return (int)((size_t)TELEMETRY_ID_MAX + sizeof(descriptors) +
                 sizeof(PIANO_HIDSENSORS_PROP_ABSENT));
}
PROBE

HOST_TEST_BINS=(
    "hidsensors_test:hidsensors_test.cpp"
    "hidsensors_xnu_test:hidsensors_xnu_test.cpp:kernel"
)
piano_run_host_tests
