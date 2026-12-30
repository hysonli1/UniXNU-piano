#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Sensors (L3 ADSP SSC client).
# C11/C++20 probes, freestanding production/archive gate (zero ctors, 17 exports,
# no weak_import, zero floating point via -mgeneral-regs-only), and ASan/UBSan
# binaries (core wire/policy/driver + XNU wrapper against scripts/piano/mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "SensorsHardware.h"
#include "SensorsWire.h"
#include "SensorsPolicy.h"
_Static_assert(SNS_QRTR_SERVICE == 400u, "qmi service 400");
_Static_assert(SNS_FASTRPC_PD == 2u, "sensors protection domain");
_Static_assert(SNS_SMMU_STREAM_COUNT == 2u, "two FastRPC streams");
int sensors_c11_probe(void) {
    SnsQmi q = { 0 };
    SnsGovernorConfig c;
    snsGovernorDefaults(&c);
    return (int)(sizeof(q) + sizeof(c) + (size_t)FEATURE_SW_SENSORS +
                 (size_t)FEATURE_PARAM_SENSORS_RATE);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "SensorsHardware.h"
#include "SensorsWire.h"
#include "SensorsPolicy.h"
#include "SensorsDriver.h"
static_assert(SNS_QRTR_SERVICE == 400u, "qmi service 400");
static_assert(SNS_FASTRPC_PD == 2u, "sensors protection domain");
static_assert(SNS_CONTEXT_BANK == 3u, "compute-cb@3");
static_assert(SNS_ARENA_BASE == 0x9EE00000ull && SNS_ARENA_SIZE == 0x00800000ull,
              "sensors arena");
static_assert(SNS_STAGE_MAX == 3, "stage ladder 0..3");
static_assert(SNS_RATE_DEFAULT_HZ == 10u && SNS_RATE_MIN_HZ == 1u &&
              SNS_RATE_MAX_HZ == 100u, "sensors rate bounds");
int sensors_cxx_probe(void) {
    return (int)(sizeof(SensorsSurvey) + sizeof(SensorsState) + sizeof(SnsRpc));
}
PROBE
HOST_TEST_BINS=(
    "sensors_test:sensors_test.cpp"
    "sensors_xnu_test:sensors_xnu_test.cpp:kernel"
)
piano_run_host_tests
