/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* contracts_test.cpp — host unit tests covering all 9 L2.5 contract headers. */
#include "types.h"
#include "DmaContract.h"
#include "TimeContract.h"
#include "BootArgsContract.h"
#include "CallerPrivilegeContract.h"
#include "CrossDriverContract.h"
#include "ObserveSysctlContract.h"
#include "HidSensorContract.h"
#include "SmcBridgeContract.h"
#include "PowerTelemetryContract.h"
#include "AdspContract.h"
#include "debug/DebugUtil.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

extern "C" UINT32 contracts_abi_version(VOID);

static int gChecks = 0;
static int gFailures = 0;

static VOID Check(BOOL ok, const CHAR8 *expr)
{
    ++gChecks;
    if (!ok) {
        ++gFailures;
        std::fprintf(stderr, "FAIL: %s\n", expr);
    }
}

#define CHECK(e) Check((e) ? (BOOL)1 : (BOOL)0, #e)

static void TestDma(void)
{
    CHECK(DMA_CPU_PAGE_SIZE == 16384u);
    CHECK(DMA_DEV_PAGE_SIZE == 4096u);
    CHECK(DMA_DEV_PAGES_PER_CPU_PAGE == 4u);
    CHECK(dmaContractCpuAlignUp(1u) == 16384u);
    CHECK(dmaContractDevAlignUp(1u) == 4096u);
    CHECK(dmaContractDevPageCount(4097u) == 2u);
    DmaSpan sp = { 0x10000u, 0x20000u, 0x4000u, DMA_CONTRACT_COHERENT_SMMU };
    CHECK(dmaContractSpanValid(&sp) != 0);
    sp.physAddr = 0x10001u;
    CHECK(dmaContractSpanValid(&sp) == 0);
    CHECK(dmaContractSpanValid(nullptr) == 0);
}

static void TestTimeAndContext(void)
{
    CHECK(timeContractIsFresh(100u, 150u, 60u) != 0);
    CHECK(timeContractIsFresh(100u, 170u, 60u) == 0);
    CHECK(timeContractIsFresh(200u, 100u, 60u) == 0);
    CHECK(execCtxMayBlock(EXEC_CTX_NORMAL) != 0);
    CHECK(execCtxMayBlock(EXEC_CTX_IRQ) == 0);
    CHECK(execCtxMayBlock(EXEC_CTX_PANIC) == 0);
    CHECK(execCtxMayAlloc(EXEC_CTX_PANIC) == 0);
}

static void TestBootArgs(void)
{
    CHAR8 buf[64];
    CHECK(BOOTARGS_LEGACY_CAP == 896u);
    CHECK(BOOTARGS_LEGACY_HARD_MAX == 1023u);
    CHECK(BOOTARGS_EXTENDED_MAX == 4096u);
    CHECK(bootArgsMerge("-v serial=3", "piano-ufs=2", buf, sizeof(buf)) != 0);
    CHECK(std::strcmp(buf, "-v serial=3 piano-ufs=2") == 0);
    CHECK(bootArgsMerge("abcdef", "ghijkl", buf, 10u) == 0);
    CHECK(bootArgsParseU32(buf, "piano-ufs", 99u) == 2u);
    CHECK(bootArgsParseU32("xpiano-ufs=5 piano-ufs=3", "piano-ufs", 0u) == 3u);
    CHECK(bootArgsParseU32("piano-ufs=abc", "piano-ufs", 7u) == 7u);
    CHECK(driverDefaultStage("Touch") == DRV_STAGE_INERT);
}

/* ==========================================================================================
 * Plan A switch foundation: merged 4 KiB store, pure-decimal U32 switches, decimal/hex U64
 * log masks, and the end-to-end DebugUtil ApplyAllBootArgs path.
 * ========================================================================================== */
struct ExpectedStageSwitch {
    FeatureSwitchId id;
    const CHAR8         *key;
    const CHAR8         *moduleName;
    UINT32               defaultStage;
};

static const ExpectedStageSwitch kExpectedStageSwitches[] = {
#define FEATURE_STAGE_SWITCH(enum_id, bootarg_key, module_name, default_stage) \
    { enum_id, bootarg_key, module_name, default_stage },
#include "FeatureSwitches.def"
#undef FEATURE_STAGE_SWITCH
};

struct ExpectedParamSwitch {
    FeatureParamId id;
    const CHAR8        *key;
    UINT32              defaultVal;
    UINT32              minVal;
    UINT32              maxVal;
};

static const ExpectedParamSwitch kExpectedParamSwitches[] = {
#define FEATURE_PARAM_SWITCH(enum_id, bootarg_key, default_u32, min_u32, max_u32) \
    { enum_id, bootarg_key, default_u32, min_u32, max_u32 },
#include "FeatureSwitches.def"
#undef FEATURE_PARAM_SWITCH
};

static void TestPlanASwitchFoundation(void)
{
    UINT32 u32 = 0u;
    UINT64 u64 = 0u;
    UINTN i;

    CHECK(FEATURE_SW_COUNT == 21);
    CHECK(FEATURE_PARAM_COUNT == 20);
    CHECK(ARRAY_SIZE(kExpectedStageSwitches) == (UINTN)FEATURE_SW_COUNT);
    CHECK(ARRAY_SIZE(kExpectedParamSwitches) == (UINTN)FEATURE_PARAM_COUNT);

    /* Reset store: every stage switch defaults to INERT and every param to its default. */
    bootArgsStoreReset();
    CHECK(bootArgsStoreLine() != nullptr);
    CHECK(bootArgsStoreLine()[0] == '\0');
    for (i = 0u; i < ARRAY_SIZE(kExpectedStageSwitches); ++i) {
        CHECK((UINT32)kExpectedStageSwitches[i].id == (UINT32)i);
        CHECK(kExpectedStageSwitches[i].key != nullptr && kExpectedStageSwitches[i].key[0] != '\0');
        CHECK(kExpectedStageSwitches[i].moduleName != nullptr &&
              kExpectedStageSwitches[i].moduleName[0] != '\0');
        CHECK(std::strcmp(featureSwitchKey(kExpectedStageSwitches[i].id),
                          kExpectedStageSwitches[i].key) == 0);
        CHECK(featureGetStage(kExpectedStageSwitches[i].id) == DRV_STAGE_INERT);
        CHECK(kExpectedStageSwitches[i].defaultStage == 0u);
    }
    for (i = 0u; i < ARRAY_SIZE(kExpectedParamSwitches); ++i) {
        CHECK((UINT32)kExpectedParamSwitches[i].id == (UINT32)i);
        CHECK(kExpectedParamSwitches[i].key != nullptr && kExpectedParamSwitches[i].key[0] != '\0');
        CHECK(std::strcmp(featureParamKey(kExpectedParamSwitches[i].id),
                          kExpectedParamSwitches[i].key) == 0);
        CHECK(featureGetParam(kExpectedParamSwitches[i].id) ==
              kExpectedParamSwitches[i].defaultVal);
    }

    /* Invalid ids never index the tables and return safe fallbacks / "". */
    CHECK(featureGetStage(static_cast<FeatureSwitchId>(FEATURE_SW_COUNT)) ==
          DRV_STAGE_INERT);
    CHECK(featureGetParam(static_cast<FeatureParamId>(FEATURE_PARAM_COUNT)) == 0u);
    CHECK(std::strcmp(featureSwitchKey(static_cast<FeatureSwitchId>(FEATURE_SW_COUNT)),
                      "") == 0);
    CHECK(std::strcmp(featureParamKey(static_cast<FeatureParamId>(FEATURE_PARAM_COUNT)),
                      "") == 0);

    /* U32 parsing is pure decimal: hex, bare key=, trailing junk, overflow, and a key
     * embedded as a suffix of another token are all rejected. */
    CHECK(bootArgsParseU32Found("piano-ufs=2", "piano-ufs", &u32) != FALSE && u32 == 2u);
    u32 = 99u;
    CHECK(bootArgsParseU32Found("piano-ufs=0x2", "piano-ufs", &u32) == FALSE && u32 == 99u);
    CHECK(bootArgsParseU32("piano-ufs=0x2", "piano-ufs", 77u) == 77u);
    CHECK(bootArgsParseU32Found("piano-ufs=", "piano-ufs", &u32) == FALSE);
    CHECK(bootArgsParseU32Found("piano-ufs=2x", "piano-ufs", &u32) == FALSE);
    CHECK(bootArgsParseU32Found("piano-ufs=4294967296", "piano-ufs", &u32) == FALSE);
    CHECK(bootArgsParseU32Found("xpiano-ufs=5", "piano-ufs", &u32) == FALSE);
    CHECK(bootArgsParseU32Found("xpiano-ufs=5 piano-ufs=3", "piano-ufs", &u32) != FALSE &&
          u32 == 3u);
    CHECK(bootArgsParseU32Found("piano-ufs=4294967295", "piano-ufs", &u32) != FALSE &&
          u32 == 0xFFFFFFFFu);
    CHECK(bootArgsParseU32Found("piano-ufs=1 piano-ufs=2", "piano-ufs", &u32) != FALSE &&
          u32 == 1u);
    CHECK(bootArgsParseU32Found("piano-ufs=0x2 piano-ufs=2", "piano-ufs", &u32) != FALSE &&
          u32 == 2u);
    CHECK(bootArgsParseU32Found(nullptr, "piano-ufs", &u32) == FALSE);
    CHECK(bootArgsParseU32Found("piano-ufs=2", nullptr, &u32) == FALSE);
    CHECK(bootArgsParseU32Found("piano-ufs=2", "piano-ufs", nullptr) == FALSE);
    CHECK(bootArgsParseU32(nullptr, "piano-ufs", 5u) == 5u);

    /* piano-ufs=0x2 is rejected by the pure-decimal U32 path and stays INERT. */
    CHECK(bootArgsStoreInit("piano-ufs=0x2", "") != FALSE);
    CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INERT);
    CHECK(bootArgsStoreInit("piano-ufs=2", "") != FALSE);
    CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INIT);
    CHECK(bootArgsStoreInit("piano-ufs=9", "") != FALSE);
    CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INERT);
    /* An invalid legacy token is skipped, so a later valid ADT token still applies. */
    CHECK(bootArgsStoreInit("piano-ufs=0x2", "piano-ufs=2") != FALSE);
    CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INIT);

    /* legacyArgs precedes adtTail: the ESP (unixnu.toml) value overrides the ADT default. */
    CHECK(bootArgsStoreInit("piano-touch=0 piano-log-gpu-d=0x10",
                                 "piano-touch=3 piano-log-gpu-d=0x220") != FALSE);
    CHECK(featureGetStage(FEATURE_SW_TOUCH) == DRV_STAGE_INERT);
    CHECK(bootArgsLookupU64("piano-log-gpu-d", &u64) != FALSE);
    CHECK(u64 == 0x10ull);
    CHECK(bootArgsLookupU64("piano-log-gpu-i", &u64) == FALSE);

    /* Plan A U64 parser: decimal or 0x/0X hex, overflow checked, first valid token wins. */
    u64 = 0xDEADBEEFull;
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=0x", "piano-log-ufs-d", &u64) == FALSE);
    CHECK(u64 == 0xDEADBEEFull); /* rejected lookup leaves the output untouched */
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=0x10000000000000000",
                                     "piano-log-ufs-d", &u64) == FALSE);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=0x12g",
                                     "piano-log-ufs-d", &u64) == FALSE);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=18446744073709551616",
                                     "piano-log-ufs-d", &u64) == FALSE);
    CHECK(bootArgsParseU64Found("xpiano-log-ufs-d=7",
                                     "piano-log-ufs-d", &u64) == FALSE);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=", "piano-log-ufs-d", &u64) == FALSE);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=0xFFFFFFFFFFFFFFFF",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 0xFFFFFFFFFFFFFFFFull);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=18446744073709551615",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 0xFFFFFFFFFFFFFFFFull);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=0X2a",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 0x2aull);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=544",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 544ull);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=0x220 piano-log-ufs-d=0x10",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 0x220ull);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=0x12g piano-log-ufs-d=7",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 7ull);
    CHECK(bootArgsParseU64Found(nullptr, "piano-log-ufs-d", &u64) == FALSE);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=7", nullptr, &u64) == FALSE);
    CHECK(bootArgsParseU64Found("piano-log-ufs-d=7", "piano-log-ufs-d", nullptr) == FALSE);

    /* End-to-end merged >1200-byte line: both masks live strictly past byte 1024. */
    {
        std::string legacy;
        std::string adt;
        CHAR8 tok[64];
        UINT32 padIndex = 0u;

        while (legacy.size() < 900u) {
            if (!legacy.empty()) {
                legacy += ' ';
            }
            std::snprintf(tok, sizeof(tok), "pad-%u=xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx",
                          static_cast<unsigned>(padIndex++));
            legacy += tok;
        }
        while (legacy.size() + 1u + adt.size() <= 1024u) {
            if (!adt.empty()) {
                adt += ' ';
            }
            std::snprintf(tok, sizeof(tok), "tail-%u=yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy",
                          static_cast<unsigned>(padIndex++));
            adt += tok;
        }
        adt += " piano-log-touch-i=0x7 piano-log-ufs-d=544";
        while (legacy.size() + 1u + adt.size() < 1201u) {
            adt += ' ';
            std::snprintf(tok, sizeof(tok), "end-%u=zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz",
                          static_cast<unsigned>(padIndex++));
            adt += tok;
        }
        const std::string merged = legacy + " " + adt;
        const UINTN touchPos = merged.find("piano-log-touch-i=");
        const UINTN ufsPos = merged.find("piano-log-ufs-d=");

        CHECK(merged.size() > 1200u);
        CHECK(touchPos != std::string::npos && touchPos > 1024u);
        CHECK(ufsPos != std::string::npos && ufsPos > 1024u);
        CHECK(bootArgsStoreInit(legacy.c_str(), adt.c_str()) != FALSE);
        CHECK(std::strcmp(bootArgsStoreLine(), merged.c_str()) == 0);
        CHECK(std::strlen(bootArgsStoreLine()) > 1200u);

        for (UINT32 m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
            DebugUtil::SetMasks(static_cast<ModuleTag>(m), MASK_ALL, 0u);
        }
        DebugUtil::SetBootArgLookup(&bootArgsLookupU64);
        DebugUtil::ApplyAllBootArgs();
        CHECK(DebugUtil::GetMask(TAG_TOUCH, LVL_I) == 0x7ull);
        CHECK(DebugUtil::GetMask(TAG_UFS, LVL_D) == 544ull);
        /* Precise masks must not leak into sibling levels. */
        CHECK(DebugUtil::GetMask(TAG_TOUCH, LVL_D) == 0u);
        CHECK(DebugUtil::GetMask(TAG_UFS, LVL_I) == 0u);
        DebugUtil::SetBootArgLookup(nullptr);
        for (UINT32 m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
            DebugUtil::SetMasks(static_cast<ModuleTag>(m), MASK_ALL, 0u);
        }
    }

    /* Store length gate: 4096 bytes fits, 4097 bytes is rejected and leaves the store empty. */
    {
        const std::string maxLine(static_cast<UINTN>(BOOTARGS_EXTENDED_MAX), 'a');
        const std::string tooLong(static_cast<UINTN>(BOOTARGS_EXTENDED_MAX) + 1u, 'a');
        const std::string halfA(2048u, 'b');
        const std::string halfB(2048u, 'c');

        CHECK(bootArgsStoreInit(maxLine.c_str(), "") != FALSE);
        CHECK(std::strlen(bootArgsStoreLine()) == 4096u);
        CHECK(bootArgsStoreInit(tooLong.c_str(), "") == FALSE);
        CHECK(bootArgsStoreLine()[0] == '\0');
        /* 2048 + 1 separator + 2048 = 4097 merged bytes is rejected too. */
        CHECK(bootArgsStoreInit(halfA.c_str(), halfB.c_str()) == FALSE);
        CHECK(bootArgsStoreLine()[0] == '\0');
        /* NULL arguments are treated as empty strings. */
        CHECK(bootArgsStoreInit(nullptr, nullptr) != FALSE);
        CHECK(bootArgsStoreLine()[0] == '\0');
        CHECK(bootArgsStoreInit(nullptr, "piano-ufs=2") != FALSE);
        CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INIT);
    }

    /* Reset clears the merged line and makes every switch fall back to its default. */
    CHECK(bootArgsStoreInit("piano-ufs=2", "") != FALSE);
    CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INIT);
    bootArgsStoreReset();
    CHECK(bootArgsStoreLine()[0] == '\0');
    CHECK(featureGetStage(FEATURE_SW_UFS) == DRV_STAGE_INERT);
    CHECK(bootArgsLookupU64("piano-log-touch-i", &u64) == FALSE);

    /* Param switches validate [min,max] and fall back to the default outside the range. */
    CHECK(bootArgsStoreInit("piano-backlight-min=0", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BL_MIN_CODE) == 32u);
    CHECK(bootArgsStoreInit("piano-backlight-min=2048", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BL_MIN_CODE) == 32u);
    CHECK(bootArgsStoreInit("piano-backlight-min=128", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BL_MIN_CODE) == 128u);
    CHECK(bootArgsStoreInit("piano-backlight-min=1", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BL_MIN_CODE) == 1u);
    CHECK(bootArgsStoreInit("piano-backlight-min=2047", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BL_MIN_CODE) == 2047u);
    CHECK(bootArgsStoreInit("piano-ufs-mode=2 piano-ufs-mode=3", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_UFS_MODE) == 2u);
    CHECK(bootArgsStoreInit("piano-ufs-mode=0x1", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_UFS_MODE) == 0u);
    CHECK(bootArgsStoreInit("piano-backlight-boot=100", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BL_BOOT_PCT) == 100u);
    CHECK(bootArgsStoreInit("piano-backlight-boot=101", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BL_BOOT_PCT) == 0u);
    CHECK(bootArgsStoreInit("piano-buttons-idle=10", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BUTTONS_IDLE_MS) == 10u);
    CHECK(bootArgsStoreInit("piano-buttons-idle=9", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BUTTONS_IDLE_MS) == 40u);
    CHECK(bootArgsStoreInit("piano-buttons-idle=200", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BUTTONS_IDLE_MS) == 200u);
    CHECK(bootArgsStoreInit("piano-buttons-idle=201", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_BUTTONS_IDLE_MS) == 40u);
    CHECK(bootArgsStoreInit("piano-charge-limit=80", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_POWER_CHARGE_LIMIT) == 80u);
    CHECK(bootArgsStoreInit("piano-charge-limit=49", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_POWER_CHARGE_LIMIT) == 100u);
    CHECK(bootArgsStoreInit("piano-thermal-poll=250", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_THERMAL_POLL_MS) == 250u);
    CHECK(bootArgsStoreInit("piano-thermal-poll=5001", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_THERMAL_POLL_MS) == 1000u);
    CHECK(bootArgsStoreInit("piano-kb-bl-timeout=0", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_KB_BL_TIMEOUT_S) == 0u);
    CHECK(bootArgsStoreInit("piano-kb-bl-timeout=600", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_KB_BL_TIMEOUT_S) == 600u);
    CHECK(bootArgsStoreInit("piano-kb-bl-timeout=601", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_KB_BL_TIMEOUT_S) == 30u);
    CHECK(bootArgsStoreInit("piano-usb-mode=2 piano-usb-handoff=1 piano-adsp-stop=12", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_USB_MODE) == 2u);
    CHECK(featureGetParam(FEATURE_PARAM_USB_HANDOFF) == 1u);
    CHECK(featureGetParam(FEATURE_PARAM_ADSP_STOP) == 12u);
    CHECK(bootArgsStoreInit("piano-usb-mode=3 piano-usb-handoff=2 piano-adsp-stop=21", "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_USB_MODE) == 0u);
    CHECK(featureGetParam(FEATURE_PARAM_USB_HANDOFF) == 0u);
    CHECK(featureGetParam(FEATURE_PARAM_ADSP_STOP) == 0u);
    CHECK(bootArgsStoreInit("piano-wifi-gen=3 piano-bt-baud=115200 piano-audio-gain=192 "
                            "piano-audio-ceiling=1 piano-audio-tone=1 piano-sensors-rate=100",
                            "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_WIFI_GEN) == 3u);
    CHECK(featureGetParam(FEATURE_PARAM_BT_BAUD) == 115200u);
    CHECK(featureGetParam(FEATURE_PARAM_AUDIO_GAIN) == 192u);
    CHECK(featureGetParam(FEATURE_PARAM_AUDIO_CEILING) == 1u);
    CHECK(featureGetParam(FEATURE_PARAM_AUDIO_TONE) == 1u);
    CHECK(featureGetParam(FEATURE_PARAM_SENSORS_RATE) == 100u);
    CHECK(bootArgsStoreInit("piano-wifi-gen=4 piano-bt-baud=9600 piano-audio-gain=193 "
                            "piano-audio-ceiling=0 piano-audio-tone=2 piano-sensors-rate=101",
                            "") != FALSE);
    CHECK(featureGetParam(FEATURE_PARAM_WIFI_GEN) == 2u);
    CHECK(featureGetParam(FEATURE_PARAM_BT_BAUD) == 3200000u);
    CHECK(featureGetParam(FEATURE_PARAM_AUDIO_GAIN) == 160u);
    CHECK(featureGetParam(FEATURE_PARAM_AUDIO_CEILING) == 20u);
    CHECK(featureGetParam(FEATURE_PARAM_AUDIO_TONE) == 0u);
    CHECK(featureGetParam(FEATURE_PARAM_SENSORS_RATE) == 10u);

    bootArgsStoreReset();
    CHECK(bootArgsStoreLine()[0] == '\0');
}

static void TestPrivilegeAndCrossDriver(void)
{
    CallerCreds c = { (BOOL)0, (BOOL)1, (BOOL)1, (BOOL)1, (BOOL)0 };
    CHECK(callerPrivAllowed(&c, CALLER_PRIV_ANY) != 0);
    CHECK(callerPrivAllowed(&c, CALLER_PRIV_CONSOLE) != 0);
    CHECK(callerPrivAllowed(&c, CALLER_PRIV_ROOT) == 0);
    CHECK(callerPrivAllowed(&c, CALLER_PRIV_PLATFORM_ENTITLED) == 0);
    c.hasSmcAccessEnt = (BOOL)1;
    CHECK(callerPrivAllowed(&c, CALLER_PRIV_PLATFORM_ENTITLED) != 0);

    CHECK(contracts_abi_version() == CONTRACTS_ABI_VERSION);
    CeilingArbiter arb;
    ceilingArbiterInit(&arb, 1100000u);
    CHECK(ceilingArbiterEffective(&arb) == 1100000u);
    CHECK(ceilingArbiterSet(&arb, CEILING_SLOT_THERMAL, 600000u) != 0);
    CHECK(ceilingArbiterSet(&arb, CEILING_SLOT_POLICY_LPM, 342000u) != 0);
    CHECK(ceilingArbiterEffective(&arb) == 342000u);
    CHECK(ceilingArbiterSet(&arb, CEILING_SLOT_POLICY_LPM, 0u) != 0);
    CHECK(ceilingArbiterEffective(&arb) == 600000u);
    CHECK(ceilingArbiterSet(&arb, CEILING_SLOTS, 1u) == 0);

    CHECK(panelVariantFromGpio100(1) == PANEL_VARIANT_BOE_NT36532E);
    CHECK(panelVariantFromGpio100(0) == PANEL_VARIANT_CSOT);
    CHECK(panelVariantFromGpio100(-1) == PANEL_VARIANT_UNKNOWN);
    CHECK(STORAGE_MODE_SINGLE_APFS_CONTAINER == 2);
    CHECK(std::strcmp(CROSS_PFN_ADSP_HEALTH, "piano-adsp-health") == 0);
    CHECK(std::strcmp(CROSS_PFN_ADSP_PORT_EVENT, "piano-adsp-port-event") == 0);
    CHECK(std::strcmp(CROSS_PFN_USB_HANDOFF, "piano-usb-handoff") == 0);
    CHECK(std::strcmp(CROSS_PFN_USBC_SNAPSHOT, "piano-usbc-snapshot") == 0);
    CHECK(std::strcmp(CROSS_PFN_NULLETH_STAND_DOWN, "PianoNullEthernetStandDown") == 0);
    CHECK(std::strcmp(CROSS_PFN_ALS_LIGHT_TARGET, "piano-als-light-target") == 0);
    CHECK(std::strcmp(CROSS_PFN_DISPLAY_ROTATION, "piano-display-rotation") == 0);
    CHECK(std::strcmp(CROSS_PROP_SENSORS_LUX, "piano-sensors-lux") == 0);
    CHECK(std::strcmp(CROSS_PROP_SENSORS_LIGHT_TARGET, "piano-sensors-light-target") == 0);
    CHECK(std::strcmp(CROSS_PROP_SENSORS_EDGE, "piano-sensors-edge") == 0);
    CHECK(std::strcmp(CROSS_PROP_SENSORS_SEQ, "piano-sensors-seq") == 0);
    CHECK(std::strcmp(CROSS_PROP_WIFI_ASSOCIATED, "piano-wifi-associated") == 0);
    CHECK(std::strcmp(CROSS_PROP_BT_READY, "piano-bt-ready") == 0);
    CHECK(std::strcmp(CROSS_PROP_AUDIO_ACTIVE, "piano-audio-active") == 0);

    CHECK(ADSP_MAX_MESSAGE == 1056u && ADSP_MAX_CHANNELS == 6u);
    CHECK(QRTR_PORT_ANY == 0xFFFFFFFFu && QRTR_FIRST_CLIENT_PORT == 16u);
    CHECK(QRTR_MAX_PAYLOAD == 1024u && ADSP_HEALTH_CRASH_MAX == 80u);
    CHECK(ADSP_QUIET_SLEEP == BIT(0) && ADSP_QUIET_THERMAL == BIT(1));
    CHECK(std::strcmp(ADSP_CH_AUDIO_GPR, "adsp_apps") == 0);
    CHECK(std::strcmp(ADSP_CH_FASTRPC_SNS, "fastrpcglink-apps-dsp") == 0);
    CHECK(ADSP_QRTR_SVC_SNS == 0x190u && ADSP_FASTRPC_PD_SENSORS == 2u);
    CHECK(ADSP_DSP_MEM_SENSORS_BASE == ADSP_DSP_MEM_BASE);
    CHECK(ADSP_DSP_MEM_SENSORS_BASE + ADSP_DSP_MEM_SENSORS_SIZE == ADSP_DSP_MEM_AUDIO_BASE);
    CHECK(ADSP_DSP_MEM_AUDIO_BASE + ADSP_DSP_MEM_AUDIO_SIZE == ADSP_DSP_MEM_CDSP_BASE);
    CHECK(ADSP_DSP_MEM_CDSP_BASE + ADSP_DSP_MEM_CDSP_SIZE ==
          ADSP_DSP_MEM_BASE + ADSP_DSP_MEM_SIZE);
    CHECK(adspDspRangeInSlice(ADSP_DSP_MEM_SENSORS_BASE, 0x1000ULL,
                              ADSP_DSP_MEM_SENSORS_BASE, ADSP_DSP_MEM_SENSORS_SIZE) != FALSE);
    CHECK(adspDspRangeInSlice(ADSP_DSP_MEM_SENSORS_BASE, ADSP_DSP_MEM_SENSORS_SIZE + 1ULL,
                              ADSP_DSP_MEM_SENSORS_BASE, ADSP_DSP_MEM_SENSORS_SIZE) == FALSE);
    CHECK(adspDspRangeInSlice(0xFFFFFFFFFFFFF000ULL, 0x2000ULL,
                              ADSP_DSP_MEM_SENSORS_BASE, ADSP_DSP_MEM_SENSORS_SIZE) == FALSE);
    CHECK(adspDspRangeInSlice(ADSP_DSP_MEM_AUDIO_BASE, 0ULL,
                              ADSP_DSP_MEM_AUDIO_BASE, ADSP_DSP_MEM_AUDIO_SIZE) == FALSE);
    CHECK(USBC_ORIENT_UNKNOWN == 0 && USBC_ORIENT_NORMAL == 1 && USBC_ORIENT_REVERSE == 2);
    CHECK(USBC_ROLE_NONE == 0 && USBC_ROLE_DEVICE == 1 && USBC_ROLE_HOST == 2);
    CHECK(USBC_MUX_SAFE == 0 && USBC_MUX_USB_ONLY == 1 &&
          USBC_MUX_DP_4LANE == 2 && USBC_MUX_USB_DP_2LANE == 3);
    CHECK(adspHealthIsUsable(nullptr) == FALSE);
    AdspHealthSnapshot h = {};
    CHECK(adspHealthIsUsable(&h) == FALSE);
    h.version = ADSP_CONTRACT_VERSION;
    h.dspUp = TRUE;
    CHECK(adspHealthIsUsable(&h) != FALSE);
    h.fatal = TRUE;
    CHECK(adspHealthIsUsable(&h) == FALSE);
    h.fatal = FALSE;
    h.fatalReports = 1u;
    CHECK(adspHealthIsUsable(&h) == FALSE);
    h.fatalReports = 0u;
    h.crashReason[0] = 'x';
    CHECK(adspHealthIsUsable(&h) == FALSE);
}

static void TestObserve(void)
{
    CHECK(observeTextAccessAllowed((BOOL)1, (BOOL)0) != 0);
    CHECK(observeTextAccessAllowed((BOOL)0, (BOOL)0) == 0);
    CHECK(observeTextAccessAllowed((BOOL)1, (BOOL)1) == 0);
    CHAR8 small[16];
    ObserveText t;
    observeTextInit(&t, small, sizeof(small));
    observeTextAppendKv(&t, "temp", -12);
    CHECK(std::strcmp(small, "temp=-12\n") == 0 && !observeTextOverflowed(&t));
    observeTextAppendStr(&t, "overflow-text");
    CHECK(observeTextOverflowed(&t) != 0);
}

static void TestHidAndSmc(void)
{
    CHECK(hidTsensRawValid(0xFFFFFFFFu) == 0);
    CHECK(hidTsensRawValid(BIT(21) | 450u) != 0);
    CHECK(hidTsensRawValid(450u) == 0);
    HidReading r;
    hidSensorReadFresh((BOOL)1, 455, 10, 100u, 110u, 50u, &r);
    CHECK(r.valid && r.fixed16_16 == 2981888); /* round(45.5 * 65536) */
    hidSensorReadFresh((BOOL)1, 455, 10, 100u, 200u, 50u, &r);
    CHECK(!r.valid);

    CHECK(smcBridgeShouldPublish((BOOL)1) == 0);
    CHECK(smcBridgeShouldPublish((BOOL)0) != 0);
    CallerCreds ent = { (BOOL)1, (BOOL)0, (BOOL)1, (BOOL)1, (BOOL)1 };
    CHECK(smcBridgeClientAllowed(1u, &ent, (BOOL)0) != 0);
    CHECK(smcBridgeClientAllowed(0u, &ent, (BOOL)0) == 0);
    CHECK(smcBridgeClientAllowed(0u, &ent, (BOOL)1) != 0);

    SmcState st = { (BOOL)0, 80u, 0u, 1u, 0u };
    UINT8 out[8] = { 0 };
    UINT32 outLen = 0u;
    CHECK(smcBridgeHandleCall(&st, SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX, 0u, nullptr, 0u, out, &outLen)
          == SMC_BRIDGE_RES_INDEX_OUT_OF_BOUNDS);
    CHECK(smcBridgeHandleCall(&st, SMC_BRIDGE_CMD_READ_BYTES, SMC_BRIDGE_KEY_MSHP, nullptr, 0u, out, &outLen)
          == SMC_BRIDGE_RES_NOT_FOUND);
    st.hpmEnabled = (BOOL)1;
    CHECK(smcBridgeHandleCall(&st, SMC_BRIDGE_CMD_READ_BYTES, SMC_BRIDGE_KEY_MSHP, nullptr, 0u, out, &outLen)
          == SMC_BRIDGE_RES_OK && out[0] == 1u);
    UINT8 badPct = 40u;
    CHECK(smcBridgeHandleCall(&st, SMC_BRIDGE_CMD_WRITE_BYTES, SMC_BRIDGE_KEY_CHLS, &badPct, 1u, out, &outLen)
          == SMC_BRIDGE_RES_BAD_PARAM);
    UINT8 goodPct[2] = { 85u, 3u };
    CHECK(smcBridgeHandleCall(&st, SMC_BRIDGE_CMD_WRITE_BYTES, SMC_BRIDGE_KEY_BSCL, goodPct, 2u, out, &outLen)
          == SMC_BRIDGE_RES_OK);
    CHECK(st.chargeLimit == 85u && st.chargeFlags == 3u);
}

static void TestPowerTelemetry(void)
{
    PowerDisplay d;
    PowerSample s = {};
    /* Completely unknown: never fabricates 0 W. */
    powerSampleCompute(&s, &d);
    CHECK(!d.batteryKnown && d.primarySource == POWER_SRC_UNKNOWN && !d.showSystemLoad);

    /* Online without measured IBUS: shows contract separately, hides load. */
    s.sourceKnown = (BOOL)1;
    s.online = (BOOL)1;
    s.pack0Valid = (BOOL)1; s.pack0Mv = 4000; s.pack0Ma = -1000;
    s.pack1Valid = (BOOL)1; s.pack1Mv = 4000; s.pack1Ma = -500;
    s.contractMv = 9000u; s.contractMa = 3000u;
    powerSampleCompute(&s, &d);
    CHECK(d.batteryKnown && d.batteryPowerMw == -6000);
    CHECK(d.systemPowerInMw == 0u && !d.showSystemLoad && d.showContract);
    CHECK(d.primarySource == POWER_SRC_NET && d.primaryMw == -6000);

    /* Online with measured IBUS: computes true load = input - battery. */
    s.inputMeasured = (BOOL)1; s.inputMv = 9000u; s.inputMa = 2000u;
    s.pack0Ma = 1000; s.pack1Ma = 1000;
    powerSampleCompute(&s, &d);
    CHECK(d.systemPowerInMw == 18000u && d.batteryPowerMw == 8000);
    CHECK(d.showSystemLoad && d.systemLoadMw == 10000u && !d.showContract);
    CHECK(d.primarySource == POWER_SRC_INPUT && d.primaryMw == 18000);

    /* Offline battery discharge: computes load directly from pack discharge. */
    PowerSample off = {};
    off.sourceKnown = (BOOL)1;
    off.online = (BOOL)0;
    off.inputMeasured = (BOOL)0;
    off.pack0Valid = (BOOL)1; off.pack0Mv = 4000; off.pack0Ma = -1500;
    off.pack1Valid = (BOOL)1; off.pack1Mv = 4000; off.pack1Ma = -500;
    powerSampleCompute(&off, &d);
    CHECK(d.batteryKnown && d.batteryPowerMw == -8000);
    CHECK(d.showSystemLoad && d.systemLoadMw == 8000u && !d.showContract);
    CHECK(d.primarySource == POWER_SRC_LOAD && d.primaryMw == 8000);
    CHECK(powerSampleConsistent(5u, 5u, (BOOL)1, 200u, 250u, 100u, 100u) != 0);
    CHECK(powerSampleConsistent(5u, 6u, (BOOL)1, 200u, 250u, 100u, 100u) == 0);
    CHECK(powerSampleConsistent(5u, 5u, (BOOL)1, 90u, 250u, 100u, 500u) == 0);
}

/* ==========================================================================================
 * Lightweight fixed-struct SeqLock telemetry slot (replaces the retired L0 HwMonitor)
 * ========================================================================================== */
struct TelemetryRace {
    std::atomic<BOOL>   stop;
    std::atomic<BOOL>   started;         /* reader completed at least one read */
    std::atomic<BOOL>   writerActive;    /* main is inside the publish loop */
    std::atomic<UINT32> torn;
    std::atomic<UINT32> reads;
    std::atomic<UINT32> readsDuringWrites;
    std::atomic<UINT32> failedReads;
};

static VOID TelemetryReaderThread(TelemetryRace *race)
{
    for (;;) {
        TelemetrySnapshot snap;
        if (telemetryReadSnapshot(&snap) == FALSE) {
            race->failedReads.fetch_add(1u, std::memory_order_relaxed);
        } else {
            race->reads.fetch_add(1u, std::memory_order_relaxed);
            race->started.store(TRUE, std::memory_order_release);
            if (race->writerActive.load(std::memory_order_acquire) != FALSE) {
                race->readsDuringWrites.fetch_add(1u, std::memory_order_relaxed);
            }
            /* The writer publishes eacc/pacc as an equal pair; an accepted snapshot must
             * never contain a torn pair or an odd (write-in-progress) sequence. */
            if ((snap.seq & 1u) != 0u ||
                snap.hasEaccTemp == FALSE || snap.hasPaccTemp == FALSE ||
                snap.tempEaccMc != snap.tempPaccMc) {
                race->torn.fetch_add(1u, std::memory_order_relaxed);
            }
        }
        /* Never exit before at least one read, even if stop races with thread startup. */
        if (race->stop.load(std::memory_order_acquire) != FALSE &&
            race->reads.load(std::memory_order_relaxed) > 0u) {
            break;
        }
    }
}

static void TestTelemetrySlot(void)
{
    TelemetrySnapshot snap;
    PowerSample ps;
    CHAR8 buf[1024];
    BOOL ovf = FALSE;

    /* Layout budget: the whole slot plus the 1-byte TAS lock stays under 192 bytes .bss. */
    CHECK(sizeof(TelemetrySnapshot) + sizeof(UINT8) <= 192u);
    CHECK(TELEMETRY_ID_MAX == 16u);

    /* Reset: everything unknown, sequence even. */
    telemetryReset();
    CHECK(telemetryReadSnapshot(&snap) != FALSE);
    CHECK((snap.seq & 1u) == 0u);
    CHECK(snap.identityValid == FALSE);
    CHECK(snap.board[0] == '\0' && snap.soc[0] == '\0');
    CHECK(snap.cpuCount == 0u);
    CHECK(snap.hasEaccTemp == FALSE && snap.hasPaccTemp == FALSE &&
          snap.hasGpuTemp == FALSE && snap.hasBattTemp == FALSE);
    CHECK(snap.tempEaccMc == 0 && snap.tempPaccMc == 0 &&
          snap.tempGpuMc == 0 && snap.tempBattMc == 0);
    CHECK(snap.hasGpuFreq == FALSE && snap.freqGpuKhz == 0u);
    CHECK(snap.darkIdleMask == 0u);
    CHECK(snap.power.sourceKnown == FALSE && snap.power.online == FALSE &&
          snap.power.pack0Valid == FALSE && snap.power.pack1Valid == FALSE &&
          snap.power.inputMeasured == FALSE);
    CHECK(snap.power.pack0Mv == 0 && snap.power.pack0Ma == 0 &&
          snap.power.inputMv == 0u && snap.power.inputMa == 0u &&
          snap.power.contractMv == 0u && snap.power.contractMa == 0u);
    CHECK(snap.updatedContinuousUs == 0u);
    CHECK(telemetryReadSnapshot(nullptr) == FALSE);

    /* Identity: bounded copy, truncation, NUL termination, fail-closed validity. */
    telemetryInitIdentity("piano", "SM8750", 8u);
    CHECK(telemetryReadSnapshot(&snap) != FALSE);
    CHECK(snap.identityValid != FALSE);
    CHECK(std::strcmp(snap.board, "piano") == 0);
    CHECK(std::strcmp(snap.soc, "SM8750") == 0);
    CHECK(snap.cpuCount == 8u);
    telemetryInitIdentity("0123456789abcdefghij", "SOC-0123456789abcdef", 12u);
    CHECK(telemetryReadSnapshot(&snap) != FALSE);
    CHECK(std::strlen(snap.board) == TELEMETRY_ID_MAX - 1u);
    CHECK(std::strlen(snap.soc) == TELEMETRY_ID_MAX - 1u);
    CHECK(std::strcmp(snap.board, "0123456789abcde") == 0);
    CHECK(std::strcmp(snap.soc, "SOC-0123456789a") == 0);
    CHECK(snap.cpuCount == 12u);
    telemetryInitIdentity(nullptr, "SM8750", 8u);
    CHECK(telemetryReadSnapshot(&snap) != FALSE);
    CHECK(snap.identityValid == FALSE && snap.board[0] == '\0');
    telemetryInitIdentity("piano", "", 8u);
    CHECK(telemetryReadSnapshot(&snap) != FALSE);
    CHECK(snap.identityValid == FALSE && snap.soc[0] == '\0');
    telemetryInitIdentity("piano", "SM8750", 8u);
    CHECK(telemetryReadSnapshot(&snap) != FALSE);
    CHECK(snap.identityValid != FALSE);

    /* Every writer bumps the sequence by exactly 2 (odd publish, then even stable). */
    {
        UINT32 seqBefore = snap.seq;
        telemetryPublishThermal(41000, TRUE, 44500, TRUE, 39000, TRUE, 31200, TRUE, 12345u);
        CHECK(telemetryReadSnapshot(&snap) != FALSE);
        CHECK(snap.seq == seqBefore + 2u);
        CHECK((snap.seq & 1u) == 0u);
        CHECK(snap.hasEaccTemp && snap.tempEaccMc == 41000);
        CHECK(snap.hasPaccTemp && snap.tempPaccMc == 44500);
        CHECK(snap.hasGpuTemp && snap.tempGpuMc == 39000);
        CHECK(snap.hasBattTemp && snap.tempBattMc == 31200);
        CHECK(snap.updatedContinuousUs == 12345u);

        /* Invalid channels clear both the has flag and the stale value. */
        seqBefore = snap.seq;
        telemetryPublishThermal(999, FALSE, 44500, TRUE, 999, FALSE, 999, FALSE, 22222u);
        CHECK(telemetryReadSnapshot(&snap) != FALSE);
        CHECK(snap.seq == seqBefore + 2u);
        CHECK(snap.hasEaccTemp == FALSE && snap.tempEaccMc == 0);
        CHECK(snap.hasPaccTemp != FALSE && snap.tempPaccMc == 44500);
        CHECK(snap.hasGpuTemp == FALSE && snap.tempGpuMc == 0);
        CHECK(snap.hasBattTemp == FALSE && snap.tempBattMc == 0);
        CHECK(snap.updatedContinuousUs == 22222u);

        /* GPU frequency: valid publish then explicit invalidation clears the value. */
        telemetryPublishGpuFreq(600000u, TRUE, 33333u);
        CHECK(telemetryReadSnapshot(&snap) != FALSE);
        CHECK(snap.hasGpuFreq && snap.freqGpuKhz == 600000u);
        CHECK(snap.updatedContinuousUs == 33333u);
        telemetryPublishGpuFreq(600000u, FALSE, 44444u);
        CHECK(telemetryReadSnapshot(&snap) != FALSE);
        CHECK(snap.hasGpuFreq == FALSE && snap.freqGpuKhz == 0u);
        CHECK(snap.updatedContinuousUs == 44444u);

        telemetryPublishDarkIdle(0x5u, 55555u);
        CHECK(telemetryReadSnapshot(&snap) != FALSE);
        CHECK(snap.darkIdleMask == 0x5u && snap.updatedContinuousUs == 55555u);
    }

    /* Power sample publish and NULL clear. */
    ps = {};
    ps.sourceKnown = TRUE;
    ps.online = TRUE;
    ps.pack0Valid = TRUE; ps.pack0Mv = 4000; ps.pack0Ma = 1000;
    ps.pack1Valid = TRUE; ps.pack1Mv = 4000; ps.pack1Ma = 1000;
    ps.inputMeasured = TRUE; ps.inputMv = 9000u; ps.inputMa = 2000u;
    ps.contractMv = 9000u; ps.contractMa = 3000u;
    telemetryPublishPower(&ps, 66666u);
    CHECK(telemetryReadSnapshot(&snap) != FALSE);
    CHECK(snap.power.sourceKnown && snap.power.online);
    CHECK(snap.power.pack0Valid && snap.power.pack0Mv == 4000 && snap.power.pack0Ma == 1000);
    CHECK(snap.power.pack1Valid && snap.power.pack1Mv == 4000 && snap.power.pack1Ma == 1000);
    CHECK(snap.power.inputMeasured && snap.power.inputMv == 9000u && snap.power.inputMa == 2000u);
    CHECK(snap.power.contractMv == 9000u && snap.power.contractMa == 3000u);
    CHECK(snap.updatedContinuousUs == 66666u);
    telemetryPublishPower(nullptr, 77777u);
    CHECK(telemetryReadSnapshot(&snap) != FALSE);
    CHECK(snap.power.sourceKnown == FALSE && snap.power.online == FALSE);
    CHECK(snap.power.pack0Valid == FALSE && snap.power.pack1Valid == FALSE);
    CHECK(snap.power.pack0Mv == 0 && snap.power.pack0Ma == 0);
    CHECK(snap.power.inputMeasured == FALSE && snap.power.inputMv == 0u && snap.power.inputMa == 0u);
    CHECK(snap.power.contractMv == 0u && snap.power.contractMa == 0u);
    CHECK(snap.updatedContinuousUs == 77777u);

    /* Full snapshot: exact piano-top key=value schema, byte for byte. */
    telemetryReset();
    telemetryInitIdentity("piano", "SM8750", 8u);
    telemetryPublishThermal(41000, TRUE, 44500, TRUE, 39000, TRUE, 31200, TRUE, 12345u);
    telemetryPublishGpuFreq(600000u, TRUE, 23456u);
    telemetryPublishDarkIdle(0x5u, 34567u);
    telemetryPublishPower(&ps, 45678u);
    static const CHAR8 kFullExpected[] =
        "board=piano\n"
        "soc=SM8750\n"
        "temp.eacc_mc=41000\n"
        "temp.pacc_mc=44500\n"
        "temp.gpu_mc=39000\n"
        "temp.batt_mc=31200\n"
        "freq.gpu_khz=600000\n"
        "dark_idle.mask=5\n"
        "batt.source_known=1\n"
        "batt.online=1\n"
        "batt.pack0_mv=4000\n"
        "batt.pack0_ma=1000\n"
        "batt.pack1_mv=4000\n"
        "batt.pack1_ma=1000\n"
        "power.input_measured=1\n"
        "power.input_mv=9000\n"
        "power.input_ma=2000\n"
        "power.contract_mv=9000\n"
        "power.contract_ma=3000\n";
    ovf = TRUE;
    UINT32 n = telemetryFormatObserveKv(buf, (UINT32)sizeof(buf), &ovf);
    CHECK(n == (UINT32)std::strlen(kFullExpected));
    CHECK(ovf == FALSE);
    CHECK(std::strcmp(buf, kFullExpected) == 0);

    /* Negative temperatures are emitted as signed decimal. */
    telemetryPublishThermal(-5000, TRUE, -1, TRUE, 0, TRUE, 12345, TRUE, 1u);
    n = telemetryFormatObserveKv(buf, (UINT32)sizeof(buf), &ovf);
    CHECK(ovf == FALSE && n > 0u);
    CHECK(std::strstr(buf, "temp.eacc_mc=-5000\n") != nullptr);
    CHECK(std::strstr(buf, "temp.pacc_mc=-1\n") != nullptr);
    CHECK(std::strstr(buf, "temp.gpu_mc=0\n") != nullptr);
    CHECK(std::strstr(buf, "temp.batt_mc=12345\n") != nullptr);

    /* Truthfulness: unknown channels are omitted, never fabricated as 0. */
    telemetryReset();
    telemetryInitIdentity("piano", "SM8750", 8u);
    telemetryPublishThermal(0, FALSE, 0, FALSE, 0, FALSE, 0, FALSE, 100u);
    telemetryPublishGpuFreq(600000u, FALSE, 200u);
    ps = {};
    ps.sourceKnown = TRUE;
    ps.online = FALSE;
    ps.pack0Valid = TRUE; ps.pack0Mv = 4000; ps.pack0Ma = -1500;
    ps.pack1Valid = FALSE; ps.pack1Mv = 4100; ps.pack1Ma = -500; /* stale values must not leak */
    ps.inputMeasured = FALSE; ps.inputMv = 9000u; ps.inputMa = 2000u;
    ps.contractMv = 0u; ps.contractMa = 0u;
    telemetryPublishPower(&ps, 300u);
    ovf = TRUE;
    n = telemetryFormatObserveKv(buf, (UINT32)sizeof(buf), &ovf);
    static const CHAR8 kOmittedExpected[] =
        "board=piano\n"
        "soc=SM8750\n"
        "dark_idle.mask=0\n"
        "batt.source_known=1\n"
        "batt.online=0\n"
        "batt.pack0_mv=4000\n"
        "batt.pack0_ma=-1500\n"
        "power.input_measured=0\n"
        "power.contract_mv=0\n"
        "power.contract_ma=0\n";
    CHECK(ovf == FALSE);
    CHECK(n == (UINT32)std::strlen(kOmittedExpected));
    CHECK(std::strcmp(buf, kOmittedExpected) == 0);
    CHECK(std::strstr(buf, "temp.") == nullptr);
    CHECK(std::strstr(buf, "freq.gpu_khz") == nullptr);
    CHECK(std::strstr(buf, "batt.pack1_") == nullptr);
    CHECK(std::strstr(buf, "power.input_mv") == nullptr);
    CHECK(std::strstr(buf, "power.input_ma") == nullptr);

    /* Unknown snapshot: no identity, no pack/input keys, only truthful zero defaults. */
    telemetryReset();
    n = telemetryFormatObserveKv(buf, (UINT32)sizeof(buf), &ovf);
    static const CHAR8 kUnknownExpected[] =
        "dark_idle.mask=0\n"
        "batt.source_known=0\n"
        "batt.online=0\n"
        "power.input_measured=0\n"
        "power.contract_mv=0\n"
        "power.contract_ma=0\n";
    CHECK(ovf == FALSE);
    CHECK(n == (UINT32)std::strlen(kUnknownExpected));
    CHECK(std::strcmp(buf, kUnknownExpected) == 0);
    CHECK(std::strstr(buf, "board=") == nullptr);
    CHECK(std::strstr(buf, "soc=") == nullptr);

    /* Exact-capacity boundary and overflow reporting. */
    telemetryInitIdentity("piano", "SM8750", 8u);
    telemetryPublishThermal(41000, TRUE, 44500, TRUE, 39000, TRUE, 31200, TRUE, 1u);
    telemetryPublishGpuFreq(600000u, TRUE, 2u);
    telemetryPublishDarkIdle(0x5u, 3u);
    telemetryPublishPower(&ps, 4u);
    n = telemetryFormatObserveKv(buf, (UINT32)sizeof(buf), nullptr); /* NULL outOverflow ok */
    const UINT32 need = n + 1u;
    CHECK(need < (UINT32)sizeof(buf));
    {
        CHAR8 exact[1024];
        ovf = TRUE;
        CHECK(telemetryFormatObserveKv(exact, need, &ovf) == n);
        CHECK(ovf == FALSE);
        CHECK(std::strcmp(exact, buf) == 0);
        CHAR8 shortBuf[1024];
        ovf = FALSE;
        CHECK(telemetryFormatObserveKv(shortBuf, need - 1u, &ovf) == n - 1u);
        CHECK(ovf != FALSE);
        CHECK(shortBuf[n - 1u] == '\0');
        CHECK(shortBuf[need - 2u] == '\0');
    }
    {
        CHAR8 tiny[8];
        ovf = FALSE;
        UINT32 tn = telemetryFormatObserveKv(tiny, (UINT32)sizeof(tiny), &ovf);
        CHECK(ovf != FALSE);
        CHECK(tn == (UINT32)std::strlen(tiny));
        CHECK(tn == sizeof(tiny) - 1u);
        CHECK(tiny[sizeof(tiny) - 1u] == '\0');
        ovf = FALSE;
        CHECK(telemetryFormatObserveKv(buf, 0u, &ovf) == 0u);
        CHECK(ovf != FALSE);
        ovf = FALSE;
        CHECK(telemetryFormatObserveKv(nullptr, (UINT32)sizeof(buf), &ovf) == 0u);
        CHECK(ovf != FALSE);
    }

    /* Concurrent writer/reader stress: accepted snapshots never tear. */
    {
        TelemetryRace race;
        race.stop.store(FALSE, std::memory_order_relaxed);
        race.started.store(FALSE, std::memory_order_relaxed);
        race.writerActive.store(FALSE, std::memory_order_relaxed);
        race.torn.store(0u, std::memory_order_relaxed);
        race.reads.store(0u, std::memory_order_relaxed);
        race.readsDuringWrites.store(0u, std::memory_order_relaxed);
        race.failedReads.store(0u, std::memory_order_relaxed);
        telemetryReset();
        telemetryPublishThermal(0, TRUE, 0, TRUE, 0, TRUE, 0, TRUE, 0u);
        std::thread reader(TelemetryReaderThread, &race);
        /* Deterministic startup handshake: do not start the writer (and never set stop)
         * until the reader has actually completed its first snapshot read. */
        while (race.started.load(std::memory_order_acquire) == FALSE) {
            std::this_thread::yield();
        }
        race.writerActive.store(TRUE, std::memory_order_release);
        for (UINT32 i = 1u; i <= 20000u; ++i) {
            const INT32 v = (INT32)(i * 37u);
            telemetryPublishThermal(v, TRUE, v, TRUE, -v, TRUE, v, TRUE, (UINT64)i);
        }
        /* Require at least one accepted read while the writer phase is active, so the
         * reader is genuinely overlapping the 20,000 writes, not just starting after them. */
        while (race.readsDuringWrites.load(std::memory_order_relaxed) == 0u) {
            std::this_thread::yield();
        }
        race.writerActive.store(FALSE, std::memory_order_release);
        race.stop.store(TRUE, std::memory_order_release);
        reader.join();
        CHECK(race.torn.load(std::memory_order_relaxed) == 0u);
        CHECK(race.reads.load(std::memory_order_relaxed) > 0u);
        CHECK(race.readsDuringWrites.load(std::memory_order_relaxed) > 0u);
    }
}


int main(void)
{
    TestDma();
    TestTimeAndContext();
    TestBootArgs();
    TestPlanASwitchFoundation();
    TestPrivilegeAndCrossDriver();
    TestObserve();
    TestHidAndSmc();
    TestPowerTelemetry();
    TestTelemetrySlot();

    if (gFailures != 0) {
        std::fprintf(stderr, "contracts_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    std::printf("contracts_test: PASS: %d checks\n", gChecks);
    return 0;
}
