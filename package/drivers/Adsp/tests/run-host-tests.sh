#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Adsp (L3 clean-room ADSP driver).
# Probes, freestanding production/archive gate (0 ctors, 24 exports, no weak_import), and
# ASan/UBSan binaries (portable driver/QRTR/PMIC-GLINK + XNU wrapper against mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "AdspQrtr.h"
#include "AdspPmicGlink.h"
#include "AdspDriver.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_SURVEY == 1 &&
               DRV_STAGE_INIT == 2 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(ADSP_STEP_CHANNEL_UP == 20, "20-step bring-up");
_Static_assert(QRTR_MAX_CLIENT_PORTS == 8u && QRTR_FIRST_CLIENT_PORT == 16u, "qrtr broker");
_Static_assert(BOARD_PAS_ADSP_DTB_ID == 36u && BOARD_PAS_ADSP_ID == 1u, "pas ids");
int adsp_c11_probe(void) {
    AdspHealthSnapshot h = { 0 };
    AdspSurvey s = { 0 };
    return (int)(sizeof(h) + sizeof(s) + (size_t)FEATURE_SW_ADSP +
                 (size_t)FEATURE_PARAM_ADSP_STOP);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "AdspQrtr.h"
#include "AdspPmicGlink.h"
#include "AdspDriver.h"
static_assert(ADSP_PMIC_OWNER_BATTMGR == 0x800Au &&
              ADSP_PMIC_OWNER_UCSI == 0x800Bu &&
              ADSP_PMIC_OWNER_ALTMODE == 0x800Cu, "pmic glink owners");
static_assert(ADSP_CHARGER_PD_UP == 0x1FFFFFFFu, "charger pd up");
static_assert(BOARD_PAS_ADSP_PHYS == 0xB8200000ULL &&
              BOARD_PAS_ADSP_SIZE == 0x05780000ULL, "os4.0.5.0 adsp carveout");
int adsp_cxx_probe(void) {
    return (int)(ADSP_SERVLOC_SERVICE + ADSP_SERVREG_SERVICE);
}
PROBE
HOST_TEST_BINS=(
    "adsp_test:adsp_test.cpp"
    "adsp_xnu_test:adsp_xnu_test.cpp:kernel"
)
piano_run_host_tests
