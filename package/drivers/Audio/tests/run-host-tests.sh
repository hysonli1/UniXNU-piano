#!/usr/bin/env bash
# run-host-tests.sh — host tests for package/drivers/Audio (L3 clean-room audio driver).
# Probes, freestanding production/archive gate (0 ctors, explicit exports, no weak_import),
# and ASan/UBSan binaries (portable driver + XNU wrapper against mock_xnu).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
MOD_DIR="$(cd "$HERE/.." && pwd -P)"
REPO="$(cd "$MOD_DIR/../../.." && pwd -P)"
. "$REPO/scripts/piano/host-test-common.sh"
read -r -d '' HOST_TEST_C11_PROBE <<'PROBE' || true
#include "types.h"
#include "BootArgsContract.h"
#include "AdspContract.h"
#include "AudioHardware.h"
#include "AudioAmps.h"
#include "AudioReach.h"
#include "AudioDriver.h"
_Static_assert(AUDIO_WCD_DISABLED == 1u && AUDIO_HAS_WCD_SPEAKER_PATH == 0u,
               "OS4.0.5.0 DTBO qcom,wcd-disabled = 1: no WCD939x speaker path");
_Static_assert(AUDIO_AMP_COUNT == 4u && AUDIO_AMP_DEVID_VALUE == 0x2900u,
               "four FS19xx amplifiers, DEVID 0x2900");
_Static_assert(AUDIO_AMP_DEVID_REG == 0x03u && AUDIO_AMP_STATUS_REG == 0x00u,
               "FS19xx DEVID/STATUS registers");
_Static_assert(AUDIO_TDM_RATE_HZ == 48000u && AUDIO_TDM_SLOTS == 4u &&
               AUDIO_TDM_SLOT_BITS == 32u && AUDIO_TDM_BIT_CLOCK_HZ == 6144000u,
               "48 kHz x 4 slots x 32 bits = 6.144 MHz");
_Static_assert(AUDIO_I2C_SDA_GPIO == 64u && AUDIO_I2C_SCL_GPIO == 65u,
               "Hub I2C0 gpio64/65");
_Static_assert(AUDIO_TDM1_SCK_GPIO == 121u && AUDIO_TDM1_DATA1_GPIO == 124u,
               "TDM1 gpio121..124");
_Static_assert(AUDIO_SMMU_SID_A == 0x1001u && AUDIO_SMMU_MASK_A == 0x80u &&
               AUDIO_SMMU_SID_B == 0x1041u && AUDIO_SMMU_MASK_B == 0x20u,
               "Apps SMMU audio PCM streams");
_Static_assert(AUDIO_HW_PIN_COUNT == 14u, "14 main TLMM audio pins");
_Static_assert(AUDIO_WIN_COUNT == 4u && AUDIO_WIN_TLMM == 0u &&
               AUDIO_WIN_APPS_SMMU == 1u && AUDIO_WIN_VA_MACRO == 2u &&
               AUDIO_WIN_LPI_TLMM == 3u, "BoardNub windows [0..3]");
_Static_assert(AUDIO_REACH_GAIN_MAX == 192u && AUDIO_REACH_CEILING_MIN == 1u &&
               AUDIO_REACH_CEILING_MAX == 60u, "gain/ceiling parameter ranges");
_Static_assert(AUDIO_LEDGER_ENTRIES == 128u, "bounded 128-entry ledger");
int audio_c11_probe(void) {
    AudioDriverStatus status;
    AudioSurvey survey;
    return (int)(sizeof(status) + sizeof(survey) + (size_t)FEATURE_SW_AUDIO +
                 (size_t)FEATURE_PARAM_AUDIO_GAIN +
                 (size_t)FEATURE_PARAM_AUDIO_CEILING +
                 (size_t)FEATURE_PARAM_AUDIO_TONE +
                 (size_t)AUDIO_GPR_PORT_APM);
}
PROBE
read -r -d '' HOST_TEST_CXX_PROBE <<'PROBE' || true
#include "types.h"
#include "AudioHardware.h"
#include "AudioAmps.h"
#include "AudioReach.h"
#include "AudioDriver.h"
static_assert(AUDIO_REACH_CLK_TDM_IBIT == 0x202u, "TDM bit clock PRM id");
static_assert(AUDIO_REACH_CLK_TX_CORE_MCLK == 0x30cu && AUDIO_REACH_VA_MCLK_HZ == 19200000u,
              "VA core mclk PRM id");
static_assert(AUDIO_VA_MACRO_BASE == 0x07660000ULL && AUDIO_VA_MACRO_SIZE == 0x2000u,
              "VA macro window");
static_assert(AUDIO_LPI_TLMM_BASE == 0x07760000ULL && AUDIO_LPI_TLMM_SIZE == 0x20000u,
              "LPI TLMM window");
static_assert(sizeof(kAudioHwAmps) / sizeof(kAudioHwAmps[0]) == AUDIO_AMP_COUNT,
              "amp table size");
int audio_cxx_probe(void) {
    return (int)(AUDIO_REACH_SEQ_ERR_HEALTH + AUDIO_DRIVER_ERR_NOT_READY +
                 (int)kAudioHwPins[0].gpio + (int)AUDIO_CH_FL);
}
PROBE
HOST_TEST_BINS=(
    "audio_test:audio_test.cpp"
    "audio_xnu_test:audio_xnu_test.cpp:kernel"
)
piano_run_host_tests
