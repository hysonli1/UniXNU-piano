#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run-host-tests.sh — host tests for package/services/NullEthernet (L4 null Ethernet).
# Header probes, production/archive gate (0 ctors, 15 exports, no weak_import), and
# ASan/UBSan binaries (portable core + XNU wrapper against scripts/piano/mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "NullEthernetService.h"
_Static_assert(PIANO_NULLETH_MAC_LENGTH == 6u, "MAC length");
_Static_assert(PIANO_NULLETH_LINK_SPEED == 1000000000ULL, "1 Gbps link speed");
_Static_assert(PIANO_NULLETH_FEATURE_NO_BSD_WAIT == 0x001u, "NoBSDWait feature flag");
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
int piano_nulleth_c11_probe(void) {
    UINT8 mac[PIANO_NULLETH_MAC_LENGTH];
    return (int)(sizeof(mac) + (size_t)FEATURE_SW_NULL_ETH +
                 (size_t)PIANO_NULLETH_FEATURE_NO_BSD_WAIT);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "NullEthernetService.h"
static_assert(PIANO_NULLETH_MAC_LENGTH == 6u, "MAC length");
static_assert(PIANO_NULLETH_LINK_SPEED == 1000000000ULL, "1 Gbps link speed");
static_assert(PIANO_NULLETH_FEATURE_NO_BSD_WAIT == 0x001u, "NoBSDWait feature flag");
static_assert(PIANO_NULLETH_LINK_STATUS_VALID == 0x1u &&
              PIANO_NULLETH_LINK_STATUS_ACTIVE == 0x2u, "link status bits");
int piano_nulleth_cxx_probe(void) {
    UINT8 mac[PIANO_NULLETH_MAC_LENGTH] = { 0 };
    return (int)(sizeof(mac) + (size_t)FEATURE_SW_NULL_ETH);
}
PROBE
HOST_TEST_BINS=(
    "nulleth_test:nulleth_test.cpp"
    "nulleth_xnu_test:nulleth_xnu_test.cpp:kernel"
)
piano_run_host_tests
