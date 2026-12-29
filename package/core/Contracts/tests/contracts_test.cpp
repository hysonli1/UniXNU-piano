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
#include "debug/DebugUtil.h"

#include <cstdio>
#include <cstring>
#include <string>

extern "C" UINT32 piano_contracts_abi_version(VOID);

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
    CHECK(PIANO_CPU_PAGE_SIZE == 16384u);
    CHECK(PIANO_DEV_PAGE_SIZE == 4096u);
    CHECK(PIANO_DEV_PAGES_PER_CPU_PAGE == 4u);
    CHECK(pianoDmaCpuAlignUp(1u) == 16384u);
    CHECK(pianoDmaDevAlignUp(1u) == 4096u);
    CHECK(pianoDmaDevPageCount(4097u) == 2u);
    PianoDmaSpan sp = { 0x10000u, 0x20000u, 0x4000u, PIANO_DMA_COHERENT_SMMU };
    CHECK(pianoDmaSpanValid(&sp) != 0);
    sp.physAddr = 0x10001u;
    CHECK(pianoDmaSpanValid(&sp) == 0);
    CHECK(pianoDmaSpanValid(nullptr) == 0);
}

static void TestTimeAndContext(void)
{
    CHECK(pianoTimeIsFresh(100u, 150u, 60u) != 0);
    CHECK(pianoTimeIsFresh(100u, 170u, 60u) == 0);
    CHECK(pianoTimeIsFresh(200u, 100u, 60u) == 0);
    CHECK(pianoExecMayBlock(PIANO_CTX_NORMAL) != 0);
    CHECK(pianoExecMayBlock(PIANO_CTX_IRQ) == 0);
    CHECK(pianoExecMayBlock(PIANO_CTX_PANIC) == 0);
    CHECK(pianoExecMayAlloc(PIANO_CTX_PANIC) == 0);
}

static void TestBootArgs(void)
{
    CHAR8 buf[64];
    CHECK(PIANO_LEGACY_BOOTARGS_CAP == 896u);
    CHECK(PIANO_LEGACY_BOOTARGS_HARD_MAX == 1023u);
    CHECK(PIANO_EXTENDED_BOOTARGS_MAX == 4096u);
    CHECK(pianoBootArgsMerge("-v serial=3", "piano-ufs=2", buf, sizeof(buf)) != 0);
    CHECK(std::strcmp(buf, "-v serial=3 piano-ufs=2") == 0);
    CHECK(pianoBootArgsMerge("abcdef", "ghijkl", buf, 10u) == 0);
    CHECK(pianoBootArgsParseU32(buf, "piano-ufs", 99u) == 2u);
    CHECK(pianoBootArgsParseU32("xpiano-ufs=5 piano-ufs=3", "piano-ufs", 0u) == 3u);
    CHECK(pianoBootArgsParseU32("piano-ufs=abc", "piano-ufs", 7u) == 7u);
    CHECK(pianoDriverDefaultStage("Touch") == PIANO_DRV_STAGE_INERT);
}

/* ==========================================================================================
 * Plan A switch foundation: merged 4 KiB store, pure-decimal U32 switches, decimal/hex U64
 * log masks, and the end-to-end DebugUtil ApplyAllBootArgs path.
 * ========================================================================================== */
struct ExpectedStageSwitch {
    PianoFeatureSwitchId id;
    const CHAR8         *key;
    const CHAR8         *moduleName;
    UINT32               defaultStage;
};

static const ExpectedStageSwitch kExpectedStageSwitches[] = {
#define PIANO_STAGE_SWITCH(enum_id, bootarg_key, module_name, default_stage) \
    { enum_id, bootarg_key, module_name, default_stage },
#include "PianoFeatureSwitches.def"
#undef PIANO_STAGE_SWITCH
};

struct ExpectedParamSwitch {
    PianoFeatureParamId id;
    const CHAR8        *key;
    UINT32              defaultVal;
    UINT32              minVal;
    UINT32              maxVal;
};

static const ExpectedParamSwitch kExpectedParamSwitches[] = {
#define PIANO_PARAM_SWITCH(enum_id, bootarg_key, default_u32, min_u32, max_u32) \
    { enum_id, bootarg_key, default_u32, min_u32, max_u32 },
#include "PianoFeatureSwitches.def"
#undef PIANO_PARAM_SWITCH
};

static void TestPlanASwitchFoundation(void)
{
    UINT32 u32 = 0u;
    UINT64 u64 = 0u;
    UINTN i;

    CHECK(PIANO_SW_COUNT == 14);
    CHECK(PIANO_PARAM_COUNT == 7);
    CHECK(ARRAY_SIZE(kExpectedStageSwitches) == (UINTN)PIANO_SW_COUNT);
    CHECK(ARRAY_SIZE(kExpectedParamSwitches) == (UINTN)PIANO_PARAM_COUNT);

    /* Reset store: every stage switch defaults to INERT and every param to its default. */
    pianoBootArgsStoreReset();
    CHECK(pianoBootArgsStoreLine() != nullptr);
    CHECK(pianoBootArgsStoreLine()[0] == '\0');
    for (i = 0u; i < ARRAY_SIZE(kExpectedStageSwitches); ++i) {
        CHECK((UINT32)kExpectedStageSwitches[i].id == (UINT32)i);
        CHECK(kExpectedStageSwitches[i].key != nullptr && kExpectedStageSwitches[i].key[0] != '\0');
        CHECK(kExpectedStageSwitches[i].moduleName != nullptr &&
              kExpectedStageSwitches[i].moduleName[0] != '\0');
        CHECK(std::strcmp(pianoFeatureSwitchKey(kExpectedStageSwitches[i].id),
                          kExpectedStageSwitches[i].key) == 0);
        CHECK(pianoFeatureGetStage(kExpectedStageSwitches[i].id) == PIANO_DRV_STAGE_INERT);
        CHECK(kExpectedStageSwitches[i].defaultStage == 0u);
    }
    for (i = 0u; i < ARRAY_SIZE(kExpectedParamSwitches); ++i) {
        CHECK((UINT32)kExpectedParamSwitches[i].id == (UINT32)i);
        CHECK(kExpectedParamSwitches[i].key != nullptr && kExpectedParamSwitches[i].key[0] != '\0');
        CHECK(std::strcmp(pianoFeatureParamKey(kExpectedParamSwitches[i].id),
                          kExpectedParamSwitches[i].key) == 0);
        CHECK(pianoFeatureGetParam(kExpectedParamSwitches[i].id) ==
              kExpectedParamSwitches[i].defaultVal);
    }

    /* Invalid ids never index the tables and return safe fallbacks / "". */
    CHECK(pianoFeatureGetStage(static_cast<PianoFeatureSwitchId>(PIANO_SW_COUNT)) ==
          PIANO_DRV_STAGE_INERT);
    CHECK(pianoFeatureGetParam(static_cast<PianoFeatureParamId>(PIANO_PARAM_COUNT)) == 0u);
    CHECK(std::strcmp(pianoFeatureSwitchKey(static_cast<PianoFeatureSwitchId>(PIANO_SW_COUNT)),
                      "") == 0);
    CHECK(std::strcmp(pianoFeatureParamKey(static_cast<PianoFeatureParamId>(PIANO_PARAM_COUNT)),
                      "") == 0);

    /* U32 parsing is pure decimal: hex, bare key=, trailing junk, overflow, and a key
     * embedded as a suffix of another token are all rejected. */
    CHECK(pianoBootArgsParseU32Found("piano-ufs=2", "piano-ufs", &u32) != FALSE && u32 == 2u);
    u32 = 99u;
    CHECK(pianoBootArgsParseU32Found("piano-ufs=0x2", "piano-ufs", &u32) == FALSE && u32 == 99u);
    CHECK(pianoBootArgsParseU32("piano-ufs=0x2", "piano-ufs", 77u) == 77u);
    CHECK(pianoBootArgsParseU32Found("piano-ufs=", "piano-ufs", &u32) == FALSE);
    CHECK(pianoBootArgsParseU32Found("piano-ufs=2x", "piano-ufs", &u32) == FALSE);
    CHECK(pianoBootArgsParseU32Found("piano-ufs=4294967296", "piano-ufs", &u32) == FALSE);
    CHECK(pianoBootArgsParseU32Found("xpiano-ufs=5", "piano-ufs", &u32) == FALSE);
    CHECK(pianoBootArgsParseU32Found("xpiano-ufs=5 piano-ufs=3", "piano-ufs", &u32) != FALSE &&
          u32 == 3u);
    CHECK(pianoBootArgsParseU32Found("piano-ufs=4294967295", "piano-ufs", &u32) != FALSE &&
          u32 == 0xFFFFFFFFu);
    CHECK(pianoBootArgsParseU32Found("piano-ufs=1 piano-ufs=2", "piano-ufs", &u32) != FALSE &&
          u32 == 1u);
    CHECK(pianoBootArgsParseU32Found("piano-ufs=0x2 piano-ufs=2", "piano-ufs", &u32) != FALSE &&
          u32 == 2u);
    CHECK(pianoBootArgsParseU32Found(nullptr, "piano-ufs", &u32) == FALSE);
    CHECK(pianoBootArgsParseU32Found("piano-ufs=2", nullptr, &u32) == FALSE);
    CHECK(pianoBootArgsParseU32Found("piano-ufs=2", "piano-ufs", nullptr) == FALSE);
    CHECK(pianoBootArgsParseU32(nullptr, "piano-ufs", 5u) == 5u);

    /* piano-ufs=0x2 is rejected by the pure-decimal U32 path and stays INERT. */
    CHECK(pianoBootArgsStoreInit("piano-ufs=0x2", "") != FALSE);
    CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INERT);
    CHECK(pianoBootArgsStoreInit("piano-ufs=2", "") != FALSE);
    CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INIT);
    CHECK(pianoBootArgsStoreInit("piano-ufs=9", "") != FALSE);
    CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INERT);
    /* An invalid legacy token is skipped, so a later valid ADT token still applies. */
    CHECK(pianoBootArgsStoreInit("piano-ufs=0x2", "piano-ufs=2") != FALSE);
    CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INIT);

    /* legacyArgs precedes adtTail: the ESP (unixnu.toml) value overrides the ADT default. */
    CHECK(pianoBootArgsStoreInit("piano-touch=0 piano-log-gpu-d=0x10",
                                 "piano-touch=3 piano-log-gpu-d=0x220") != FALSE);
    CHECK(pianoFeatureGetStage(PIANO_SW_TOUCH) == PIANO_DRV_STAGE_INERT);
    CHECK(pianoBootArgsLookupU64("piano-log-gpu-d", &u64) != FALSE);
    CHECK(u64 == 0x10ull);
    CHECK(pianoBootArgsLookupU64("piano-log-gpu-i", &u64) == FALSE);

    /* Plan A U64 parser: decimal or 0x/0X hex, overflow checked, first valid token wins. */
    u64 = 0xDEADBEEFull;
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=0x", "piano-log-ufs-d", &u64) == FALSE);
    CHECK(u64 == 0xDEADBEEFull); /* rejected lookup leaves the output untouched */
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=0x10000000000000000",
                                     "piano-log-ufs-d", &u64) == FALSE);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=0x12g",
                                     "piano-log-ufs-d", &u64) == FALSE);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=18446744073709551616",
                                     "piano-log-ufs-d", &u64) == FALSE);
    CHECK(pianoBootArgsParseU64Found("xpiano-log-ufs-d=7",
                                     "piano-log-ufs-d", &u64) == FALSE);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=", "piano-log-ufs-d", &u64) == FALSE);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=0xFFFFFFFFFFFFFFFF",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 0xFFFFFFFFFFFFFFFFull);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=18446744073709551615",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 0xFFFFFFFFFFFFFFFFull);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=0X2a",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 0x2aull);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=544",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 544ull);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=0x220 piano-log-ufs-d=0x10",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 0x220ull);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=0x12g piano-log-ufs-d=7",
                                     "piano-log-ufs-d", &u64) != FALSE);
    CHECK(u64 == 7ull);
    CHECK(pianoBootArgsParseU64Found(nullptr, "piano-log-ufs-d", &u64) == FALSE);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=7", nullptr, &u64) == FALSE);
    CHECK(pianoBootArgsParseU64Found("piano-log-ufs-d=7", "piano-log-ufs-d", nullptr) == FALSE);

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
        const size_t touchPos = merged.find("piano-log-touch-i=");
        const size_t ufsPos = merged.find("piano-log-ufs-d=");

        CHECK(merged.size() > 1200u);
        CHECK(touchPos != std::string::npos && touchPos > 1024u);
        CHECK(ufsPos != std::string::npos && ufsPos > 1024u);
        CHECK(pianoBootArgsStoreInit(legacy.c_str(), adt.c_str()) != FALSE);
        CHECK(std::strcmp(pianoBootArgsStoreLine(), merged.c_str()) == 0);
        CHECK(std::strlen(pianoBootArgsStoreLine()) > 1200u);

        for (UINT32 m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
            DebugUtil::SetMasks(static_cast<ModuleTag>(m), MASK_ALL, 0u);
        }
        DebugUtil::SetBootArgLookup(&pianoBootArgsLookupU64);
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
        const std::string maxLine(static_cast<UINTN>(PIANO_EXTENDED_BOOTARGS_MAX), 'a');
        const std::string tooLong(static_cast<UINTN>(PIANO_EXTENDED_BOOTARGS_MAX) + 1u, 'a');
        const std::string halfA(2048u, 'b');
        const std::string halfB(2048u, 'c');

        CHECK(pianoBootArgsStoreInit(maxLine.c_str(), "") != FALSE);
        CHECK(std::strlen(pianoBootArgsStoreLine()) == 4096u);
        CHECK(pianoBootArgsStoreInit(tooLong.c_str(), "") == FALSE);
        CHECK(pianoBootArgsStoreLine()[0] == '\0');
        /* 2048 + 1 separator + 2048 = 4097 merged bytes is rejected too. */
        CHECK(pianoBootArgsStoreInit(halfA.c_str(), halfB.c_str()) == FALSE);
        CHECK(pianoBootArgsStoreLine()[0] == '\0');
        /* NULL arguments are treated as empty strings. */
        CHECK(pianoBootArgsStoreInit(nullptr, nullptr) != FALSE);
        CHECK(pianoBootArgsStoreLine()[0] == '\0');
        CHECK(pianoBootArgsStoreInit(nullptr, "piano-ufs=2") != FALSE);
        CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INIT);
    }

    /* Reset clears the merged line and makes every switch fall back to its default. */
    CHECK(pianoBootArgsStoreInit("piano-ufs=2", "") != FALSE);
    CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INIT);
    pianoBootArgsStoreReset();
    CHECK(pianoBootArgsStoreLine()[0] == '\0');
    CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INERT);
    CHECK(pianoBootArgsLookupU64("piano-log-touch-i", &u64) == FALSE);

    /* Param switches validate [min,max] and fall back to the default outside the range. */
    CHECK(pianoBootArgsStoreInit("piano-backlight-min=0", "") != FALSE);
    CHECK(pianoFeatureGetParam(PIANO_PARAM_BL_MIN_CODE) == 32u);
    CHECK(pianoBootArgsStoreInit("piano-backlight-min=2048", "") != FALSE);
    CHECK(pianoFeatureGetParam(PIANO_PARAM_BL_MIN_CODE) == 32u);
    CHECK(pianoBootArgsStoreInit("piano-backlight-min=128", "") != FALSE);
    CHECK(pianoFeatureGetParam(PIANO_PARAM_BL_MIN_CODE) == 128u);
    CHECK(pianoBootArgsStoreInit("piano-backlight-min=1", "") != FALSE);
    CHECK(pianoFeatureGetParam(PIANO_PARAM_BL_MIN_CODE) == 1u);
    CHECK(pianoBootArgsStoreInit("piano-backlight-min=2047", "") != FALSE);
    CHECK(pianoFeatureGetParam(PIANO_PARAM_BL_MIN_CODE) == 2047u);
    CHECK(pianoBootArgsStoreInit("piano-ufs-mode=2 piano-ufs-mode=3", "") != FALSE);
    CHECK(pianoFeatureGetParam(PIANO_PARAM_UFS_MODE) == 2u);
    CHECK(pianoBootArgsStoreInit("piano-ufs-mode=0x1", "") != FALSE);
    CHECK(pianoFeatureGetParam(PIANO_PARAM_UFS_MODE) == 0u);
    CHECK(pianoBootArgsStoreInit("piano-backlight-boot=100", "") != FALSE);
    CHECK(pianoFeatureGetParam(PIANO_PARAM_BL_BOOT_PCT) == 100u);
    CHECK(pianoBootArgsStoreInit("piano-backlight-boot=101", "") != FALSE);
    CHECK(pianoFeatureGetParam(PIANO_PARAM_BL_BOOT_PCT) == 0u);

    pianoBootArgsStoreReset();
    CHECK(pianoBootArgsStoreLine()[0] == '\0');
}

static void TestPrivilegeAndCrossDriver(void)
{
    PianoCallerCreds c = { (BOOL)0, (BOOL)1, (BOOL)1, (BOOL)1, (BOOL)0 };
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_ANY) != 0);
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_CONSOLE) != 0);
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_ROOT) == 0);
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_PLATFORM_ENTITLED) == 0);
    c.hasSmcAccessEnt = (BOOL)1;
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_PLATFORM_ENTITLED) != 0);

    CHECK(piano_contracts_abi_version() == PIANO_CONTRACTS_ABI_VERSION);
    PianoCeilingArbiter arb;
    pianoCeilingInit(&arb, 1100000u);
    CHECK(pianoCeilingEffective(&arb) == 1100000u);
    CHECK(pianoCeilingSet(&arb, PIANO_CEILING_SLOT_THERMAL, 600000u) != 0);
    CHECK(pianoCeilingSet(&arb, PIANO_CEILING_SLOT_POLICY_LPM, 342000u) != 0);
    CHECK(pianoCeilingEffective(&arb) == 342000u);
    CHECK(pianoCeilingSet(&arb, PIANO_CEILING_SLOT_POLICY_LPM, 0u) != 0);
    CHECK(pianoCeilingEffective(&arb) == 600000u);
    CHECK(pianoCeilingSet(&arb, PIANO_CEILING_SLOTS, 1u) == 0);

    CHECK(pianoPanelFromGpio100(1) == PIANO_PANEL_BOE_NT36532E);
    CHECK(pianoPanelFromGpio100(0) == PIANO_PANEL_CSOT);
    CHECK(pianoPanelFromGpio100(-1) == PIANO_PANEL_UNKNOWN);
    CHECK(PIANO_STORAGE_SINGLE_APFS_CONTAINER == 2);
}

static void TestObserve(void)
{
    CHECK(pianoObserveAccessAllowed((BOOL)1, (BOOL)0) != 0);
    CHECK(pianoObserveAccessAllowed((BOOL)0, (BOOL)0) == 0);
    CHECK(pianoObserveAccessAllowed((BOOL)1, (BOOL)1) == 0);
    CHAR8 small[16];
    PianoObserveText t;
    pianoObserveInit(&t, small, sizeof(small));
    pianoObserveAppendKv(&t, "temp", -12);
    CHECK(std::strcmp(small, "temp=-12\n") == 0 && !pianoObserveOverflowed(&t));
    pianoObserveAppendStr(&t, "overflow-text");
    CHECK(pianoObserveOverflowed(&t) != 0);
}

static void TestHidAndSmc(void)
{
    CHECK(pianoTsensRawValid(0xFFFFFFFFu) == 0);
    CHECK(pianoTsensRawValid(BIT(21) | 450u) != 0);
    CHECK(pianoTsensRawValid(450u) == 0);
    PianoHidReading r;
    pianoHidReadFresh((BOOL)1, 455, 10, 100u, 110u, 50u, &r);
    CHECK(r.valid && r.fixed16_16 == 2981888); /* round(45.5 * 65536) */
    pianoHidReadFresh((BOOL)1, 455, 10, 100u, 200u, 50u, &r);
    CHECK(!r.valid);

    CHECK(pianoSmcShouldPublish((BOOL)1) == 0);
    CHECK(pianoSmcShouldPublish((BOOL)0) != 0);
    PianoCallerCreds ent = { (BOOL)1, (BOOL)0, (BOOL)1, (BOOL)1, (BOOL)1 };
    CHECK(pianoSmcClientAllowed(1u, &ent, (BOOL)0) != 0);
    CHECK(pianoSmcClientAllowed(0u, &ent, (BOOL)0) == 0);
    CHECK(pianoSmcClientAllowed(0u, &ent, (BOOL)1) != 0);

    PianoSmcState st = { (BOOL)0, 80u, 0u, 1u, 0u };
    UINT8 out[8] = { 0 };
    UINT32 outLen = 0u;
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_GET_KEY_FROM_INDEX, 0u, nullptr, 0u, out, &outLen)
          == PIANO_SMC_RES_INDEX_OUT_OF_BOUNDS);
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_READ_BYTES, PIANO_SMC_KEY_MSHP, nullptr, 0u, out, &outLen)
          == PIANO_SMC_RES_NOT_FOUND);
    st.hpmEnabled = (BOOL)1;
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_READ_BYTES, PIANO_SMC_KEY_MSHP, nullptr, 0u, out, &outLen)
          == PIANO_SMC_RES_OK && out[0] == 1u);
    UINT8 badPct = 40u;
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_WRITE_BYTES, PIANO_SMC_KEY_CHLS, &badPct, 1u, out, &outLen)
          == PIANO_SMC_RES_BAD_PARAM);
    UINT8 goodPct[2] = { 85u, 3u };
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_WRITE_BYTES, PIANO_SMC_KEY_BSCL, goodPct, 2u, out, &outLen)
          == PIANO_SMC_RES_OK);
    CHECK(st.chargeLimit == 85u && st.chargeFlags == 3u);
}

static void TestPowerTelemetry(void)
{
    PianoPowerDisplay d;
    PianoPowerSample s = {};
    /* Completely unknown: never fabricates 0 W. */
    pianoPowerCompute(&s, &d);
    CHECK(!d.batteryKnown && d.primarySource == PIANO_POWER_SRC_UNKNOWN && !d.showSystemLoad);

    /* Online without measured IBUS: shows contract separately, hides load. */
    s.sourceKnown = (BOOL)1;
    s.online = (BOOL)1;
    s.pack0Valid = (BOOL)1; s.pack0Mv = 4000; s.pack0Ma = -1000;
    s.pack1Valid = (BOOL)1; s.pack1Mv = 4000; s.pack1Ma = -500;
    s.contractMv = 9000u; s.contractMa = 3000u;
    pianoPowerCompute(&s, &d);
    CHECK(d.batteryKnown && d.batteryPowerMw == -6000);
    CHECK(d.systemPowerInMw == 0u && !d.showSystemLoad && d.showContract);
    CHECK(d.primarySource == PIANO_POWER_SRC_NET && d.primaryMw == -6000);

    /* Online with measured IBUS: computes true load = input - battery. */
    s.inputMeasured = (BOOL)1; s.inputMv = 9000u; s.inputMa = 2000u;
    s.pack0Ma = 1000; s.pack1Ma = 1000;
    pianoPowerCompute(&s, &d);
    CHECK(d.systemPowerInMw == 18000u && d.batteryPowerMw == 8000);
    CHECK(d.showSystemLoad && d.systemLoadMw == 10000u && !d.showContract);
    CHECK(d.primarySource == PIANO_POWER_SRC_INPUT && d.primaryMw == 18000);

    /* Offline battery discharge: computes load directly from pack discharge. */
    PianoPowerSample off = {};
    off.sourceKnown = (BOOL)1;
    off.online = (BOOL)0;
    off.inputMeasured = (BOOL)0;
    off.pack0Valid = (BOOL)1; off.pack0Mv = 4000; off.pack0Ma = -1500;
    off.pack1Valid = (BOOL)1; off.pack1Mv = 4000; off.pack1Ma = -500;
    pianoPowerCompute(&off, &d);
    CHECK(d.batteryKnown && d.batteryPowerMw == -8000);
    CHECK(d.showSystemLoad && d.systemLoadMw == 8000u && !d.showContract);
    CHECK(d.primarySource == PIANO_POWER_SRC_LOAD && d.primaryMw == 8000);
    CHECK(pianoPowerSnapshotConsistent(5u, 5u, (BOOL)1, 200u, 250u, 100u, 100u) != 0);
    CHECK(pianoPowerSnapshotConsistent(5u, 6u, (BOOL)1, 200u, 250u, 100u, 100u) == 0);
    CHECK(pianoPowerSnapshotConsistent(5u, 5u, (BOOL)1, 90u, 250u, 100u, 500u) == 0);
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

    if (gFailures != 0) {
        std::fprintf(stderr, "contracts_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    std::printf("contracts_test: PASS: %d checks\n", gChecks);
    return 0;
}
