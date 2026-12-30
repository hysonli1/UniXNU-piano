#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Wifi (L3 WCN7860 Wi-Fi driver).
# Probes, freestanding production/archive gate (0 ctors, 15 exports, no weak_import), and
# ASan/UBSan binaries (portable driver + link model + XNU wrapper against mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "WifiDriver.h"
_Static_assert(DRV_STAGE_INERT == 0 && DRV_STAGE_SURVEY == 1 &&
               DRV_STAGE_INIT == 2 && DRV_STAGE_ACTIVE == 3, "stage ladder 0..3");
_Static_assert(WIFI_WIN_COUNT == 16u && WIFI_WIN_PARF == 0u && WIFI_WIN_SPMI_OBS == 15u,
               "16 BoardNub windows in Bootstrap order");
_Static_assert(WIFI_RAIL_COUNT == 8u && WIFI_VOTED_RAIL_COUNT == 6u,
               "6 voted PMU rails + 2 read-only PHY LDOs");
_Static_assert(WIFI_PIN_WLAN_EN == 16u && WIFI_PIN_SW_CTRL == 18u &&
               WIFI_PIN_PERST == 102u && WIFI_PIN_CLKREQ == 103u && WIFI_PIN_WAKE == 104u,
               "TLMM pins");
_Static_assert(WIFI_SMMU_STREAM_ROOT == 0x1400u && WIFI_SMMU_STREAM_ENDPOINT == 0x1401u,
               "apps SMMU streams");
_Static_assert(WIFI_GCC_PCIE0_GDSC == 0x6B004u && WIFI_GCC_PCIE0_PHY_GDSC == 0x6C000u &&
               WIFI_GCC_COLLAPSE == 0x5214Cu, "GCC GDSCs/collapse");
_Static_assert(WIFI_ENDPOINT_ID == 0x110E17CBu, "WCN7860 17cb:110e");
_Static_assert(WIFI_FW_SBL_BYTES == 512u * 1024u && WIFI_LINK_SCAN_MAX == 16u,
               "firmware SBL size / scan table");
int wifi_c11_probe(void) {
    WifiStatus st = { 0 };
    WifiOps ops = { 0 };
    return (int)(sizeof(st) + sizeof(ops) + (size_t)FEATURE_SW_WIFI +
                 (size_t)FEATURE_PARAM_WIFI_GEN);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "WifiDriver.h"
#include "WifiLinkModel.h"
static_assert(WIFI_WINDOW_COUNT == 16u && WIFI_WIN_COUNT == 16u, "window tables");
static_assert(kWifiWindows[0].base == BOARD_PCIE0_PARF_BASE &&
              kWifiWindows[15].base == QCOM_SOC_SPMI_OBSRVR_BASE, "window bases");
static_assert(WIFI_GCC_PCIE0_BCR == 0x6B000u && WIFI_GCC_PCIE0_PHY_BCR == 0x6C01Cu &&
              WIFI_GCC_BCR_ASSERT == 1u, "GCC BCRs");
static_assert(WIFI_GCC_VOTE8 == 0x52008u && WIFI_GCC_VOTE0 == 0x52000u &&
              WIFI_GCC_VOTE8_BITS == 0x7Fu && WIFI_GCC_VOTE0_BITS == 0x00581800u,
              "GCC vote bits");
static_assert(WIFI_GCC_PCIE0_AUX_RCG == 0x6B084u && WIFI_GCC_PCIE0_RCHNG_RCG == 0x6B068u &&
              WIFI_GCC_PCIE0_PIPE_MUX == 0x6B080u, "GCC RCGs");
static_assert(WIFI_TCSR_PCIE0_CLKREF_ADDR == 0x0F204008ULL &&
              WIFI_TCSR_PCIE0_CLKREF_OFF == 0x8u, "TCSR refclk");
static_assert(kWifiRails[0].voteMv == 1800u && kWifiRails[1].voteMv == 1200u &&
              kWifiRails[2].minMv == 876u && kWifiRails[2].maxMv == 1000u &&
              kWifiRails[3].minMv == 876u && kWifiRails[3].maxMv == 1036u &&
              kWifiRails[4].minMv == 1312u && kWifiRails[4].maxMv == 1340u &&
              kWifiRails[5].minMv == 1864u && kWifiRails[5].maxMv == 2000u,
              "rail ranges");
static_assert(kWifiRails[6].voted == FALSE && kWifiRails[7].voted == FALSE &&
              kWifiRails[6].voteMv == 880u && kWifiRails[7].voteMv == 1200u,
              "read-only PHY LDOs");
static_assert(WIFI_MHI_CTRL == 0x38u && WIFI_MHI_STATUS == 0x48u &&
              WIFI_BHI_STATUS == 0x2Cu && WIFI_BHIE_TX_VEC_STATUS == 0x44u,
              "MHI/BHI register facts");
static_assert(WIFI_LINK_PHASE_ASSOCIATED == 6u && WIFI_MHI_PHASE_DONE == 8u,
              "link/MHI phase ladders");
int wifi_cxx_probe(void) {
    WifiFirmwareImage img = {};
    WifiLinkModel link = {};
    WifiMhiModel mhi = {};
    return (int)(sizeof(img) + sizeof(link) + sizeof(mhi) + (size_t)WIFI_FW_NAME[0]);
}
PROBE
HOST_TEST_BINS=(
    "wifi_test:wifi_test.cpp"
    "wifi_xnu_test:wifi_xnu_test.cpp:kernel"
)
piano_run_host_tests
