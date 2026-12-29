#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# run-host-tests.sh — host tests for package/services/Policy (L4 Policy + BootMailbox + observe).
# Probes, freestanding production/archive gate (0 ctors, 17 exports, no weak_import), and
# ASan/UBSan binaries (portable core + adapter + XNU wrapper against scripts/piano/mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "PolicyService.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(BOOT_TARGET_NONE == 0 && BOOT_TARGET_ANDROID == 1 &&
               BOOT_TARGET_MACOS == 2 && BOOT_TARGET_MENU == 4 &&
               BOOT_TARGET_FASTBOOT == 5, "dual-boot target IDs");
_Static_assert(BOOT_OS_DUAL_MASK == (BIT(1) | BIT(2)), "Android + macOS mask only");
_Static_assert(OBSERVE_TEXT_MAX_BYTES == 65536u, "64 KiB observe snapshot cap");
int policy_c11_probe(void) {
    PolicyPlatformOps ops = { 0, 0, 0, 0, 0, 0, 0, 0 };
    return (int)(sizeof(ops) + (size_t)FEATURE_SW_POLICY + (size_t)FEATURE_SW_MAILBOX);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "PolicyService.h"
#include "PolicyEngine.h"
#include "BootMailbox.h"
#include "PolicyHwAdapter.h"
using namespace policy_svc;
static_assert(kSdam2Ppid == 0x071u && kSdamDefaultOffset == 0x50u, "PMK8550 SDAM2 defaults");
static_assert(isSdam2OffsetValid(0x47u) == FALSE && isSdam2OffsetValid(0x48u) == FALSE,
              "restart_reason collision rejected");
static_assert(isSdam2OffsetValid(0x50u) == TRUE, "default offset 0x50 valid");
static_assert(isTargetValidForDualBoot(3u) == FALSE && isTargetValidForDualBoot(6u) == FALSE,
              "non-dual-boot targets rejected");
static_assert(kMailboxArbiterTag == QCOM_ARBITER_TAG('M', 'B', 'O', 'X'), "arbiter tag");
static_assert(sizeof(PolicyEngine) < 2048u && sizeof(BootMailbox) < 2048u &&
              sizeof(HwAdapter) < 2048u, "compact static objects");
int policy_cxx_probe(void) {
    return (int)(kSdam2Ppid + kSdamDefaultOffset);
}
PROBE
HOST_TEST_BINS=(
    "policy_test:policy_test.cpp"
    "policy_xnu_test:policy_xnu_test.cpp:kernel"
)
piano_run_host_tests
