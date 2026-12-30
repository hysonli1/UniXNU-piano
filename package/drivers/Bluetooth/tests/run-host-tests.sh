#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run-host-tests.sh — host tests for package/drivers/Bluetooth (L3 WCN7860 Bluetooth).
# Probes, freestanding production/archive gate (0 ctors, 11 exports, no weak_import), and
# ASan/UBSan binaries (protocol + driver + XNU wrapper against scripts/piano/mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "BtDriver.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_SURVEY == 1 &&
               DRV_STAGE_INIT == 2 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(sizeof(BtOps) > 0 && sizeof(BtSurvey) > 0 && sizeof(BtStatus) > 0,
               "C ABI structs");
_Static_assert(sizeof(((BtSurvey *)0)->btEnReadMask) == 2, "survey read mask");
int bt_c11_probe(void) {
    BtOps ops = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    BtStatus st = { 0 };
    return (int)(sizeof(ops) + sizeof(st) + (size_t)FEATURE_SW_BT +
                 (size_t)FEATURE_PARAM_BT_BAUD + (size_t)BT_SURVEY_TYPE);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "BtDriver.h"
#include "BtProtocol.h"
#include "BtHardware.h"
using namespace bt;
static_assert(kWindowCount == 11u, "BoardNub 11 windows");
static_assert(kGccQup2VoteReg == 0x52010u && kGccQup2VoteBits == 0x40Fu, "QUP2 vote word");
static_assert(kBranchCount == 5u, "five branches");
static_assert(kBranches[0].cbcr == 0x23298u && kBranches[1].cbcr == 0x2329Cu &&
              kBranches[2].cbcr == 0x232A0u && kBranches[3].cbcr == 0x232B4u &&
              kBranches[4].cbcr == 0x1E76Cu, "branch CBCRs");
static_assert(kGccS6Rcg == 0x1E77Cu && kS6RateCount == 16u, "SE6 RCG/DFS table");
static_assert(kS6Table[0].hz == 7372800u && kS6Table[6].hz == 51200000u,
              "115200 / 3.2 Mbaud source rates");
static_assert(kBtEnPpid == 0x58Au && kPgWriteRegCount == 5u, "BT_EN PPID / PGPIO allowlist");
static_assert(kSmmuSid == 0x423u && kUart14Spi == 461u && kUart14Intid == 493u,
              "SMMU 0x423 / SPI 461 / INTID 493");
static_assert(kH4MaxFrame == 2068u && kQcaSegmentMax == 243u, "protocol bounds");
static_assert(kMaxBaud == 3200000u && kMinBaud == 115200u, "baud range");
int bt_cxx_probe(void) {
    return (int)(kWindowCount + kH4MaxFrame + kS6RateCount);
}
PROBE
HOST_TEST_BINS=(
    "bt_test:bt_test.cpp"
    "bt_xnu_test:bt_xnu_test.cpp:kernel"
)
piano_run_host_tests
