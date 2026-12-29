/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host verification suite for package/services/Bootstrap (L4 bootstrap glue).
 *
 * Compiled with -std=c++20 -fno-exceptions -fno-rtti -Wall -Wextra -Werror
 * -Wframe-larger-than=2048 -DPIANO_KERNEL_BUILD=1 -DPIANO_BOARD_INIT_HOST_TEST=1
 * against scripts/piano/mock_xnu (XNU/IOKit shim) and the real Contracts.c,
 * BoardInit.cpp, InitTable.cpp, BootLog.cpp, ArchTimer.cpp and DebugUtil.cpp.
 *
 * Covers:
 *   1. the 7 string-only L3 DT personalities (classes, compatibles, bundles, scores);
 *   2. end-to-end PianoBootstrapService::start(): legacy boot-args + /chosen OSData
 *      piano-boot-args, DebugUtil TAG_CORE masks, feature stage switches, telemetry
 *      identity, all 7 personalities in gIOCatalogue, early/storage/late hook order,
 *      and idempotency on a second start()/run();
 *   3. direct piano_bootstrap_run()/run_late()/reset() with a caller BootLog: checkpoint
 *      tag/value, no-op repeat, too-small boot-log buffer left untouched, oversized
 *      merged boot-args falling back to INERT;
 *   4. the /chosen OSString path (no trailing NUL) and OSData truncation at 4096 chars.
 */
#include "types.h"

#include <cstdio>
#include <cstring>

#include "BootstrapService.h"
#include "BootArgsContract.h"
#include "PowerTelemetryContract.h"
#include "BoardInit.h"
#include "BoardIdentity.h"
#include "bootlog/BootLog.h"
#include "debug/DebugUtil.h"

#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOCatalogue.h>
#include <libkern/c++/OSContainers.h>

/* Strong XNU seams provided by xnu/BootstrapXnu.cpp. */
extern "C" BOOL piano_bootarg_u64(const CHAR8 *key, UINT64 *outValue);
extern "C" VOID piano_console_log_write(const CHAR8 *str);

/* Defined in xnu/BootstrapXnu.cpp (OSDefineMetaClassAndStructors + start). */
class PianoBootstrapService : public IOService {
    OSDeclareDefaultStructors(PianoBootstrapService)
public:
    bool start(IOService *provider) override;
};

namespace {

UINT32 gChecks = 0u;
UINT32 gFailures = 0u;

void Check(bool cond, const char *expr, int line)
{
    ++gChecks;
    if (!cond) {
        ++gFailures;
        std::printf("FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

/* Hook injection for BoardInit.cpp compiled with PIANO_BOARD_INIT_HOST_TEST. */
UINT32 gHookOrder[8];
UINT32 gHookOrderCount = 0u;

void RecordHook(UINT32 id)
{
    if (gHookOrderCount < ARRAY_SIZE(gHookOrder)) {
        gHookOrder[gHookOrderCount++] = id;
    }
}

VOID HookHwmon(VOID)
{
    RecordHook(1u);
    piano_board_hwmon_init();
}

VOID HookAppsSmmu(VOID)
{
    RecordHook(2u);
}

VOID HookUfs(VOID)
{
    RecordHook(3u);
}

VOID HookLate(VOID)
{
    RecordHook(4u);
}

PianoBoardInitHooks MakeHooks()
{
    PianoBoardInitHooks hooks = {
        HookHwmon, HookAppsSmmu, HookUfs, HookLate,
    };
    return hooks;
}

/* Clear bootstrap flags, Contracts boot-args store, the InitTable and re-install hooks. */
void ResetAll(void)
{
    PianoBoardInitHooks hooks = MakeHooks();
    piano_bootstrap_reset();
    piano_init_reset_for_test();
    gHookOrderCount = 0u;
    piano_board_init_set_hooks_for_test(&hooks);
}

/* .bss test buffers (never on the 2048-byte-budgeted stack). */
BootLog gTestBootLog;
UINT8 gBigAdtData[PIANO_EXTENDED_BOOTARGS_MAX + 100u];
CHAR8 gBigBootArgs[PIANO_EXTENDED_BOOTARGS_MAX + 64u];

struct PersonalityExpect {
    const char *ioClass;
    const char *ionameMatch;
    const char *bundleId;
};

const PersonalityExpect kPersonalityExpect[7] = {
    { "PianoUfsStorageService", "xiaomi,piano-ufs", "org.unixnu.piano.UfsStorage" },
    { "PianoUfsStorageService", "qcom,sm8750-ufshc", "org.unixnu.piano.UfsStorage" },
    { "PianoUfsStorageService", "qcom,ufshc", "org.unixnu.piano.UfsStorage" },
    { "PianoBacklightService", "xiaomi,piano-backlight", "org.unixnu.piano.Backlight" },
    { "PianoBacklightService", "kinetic,ktz8866", "org.unixnu.piano.Backlight" },
    { "PianoTouchService", "xiaomi,piano-touch", "org.unixnu.piano.Touch" },
    { "PianoTouchService", "novatek,nt36532e", "org.unixnu.piano.Touch" },
};

void TestPersonalities(void)
{
    UINT32 count = 0u;
    const PianoDtPersonality *table = piano_bootstrap_personalities(&count);

    CHECK(table != nullptr);
    CHECK(count == PIANO_BOOTSTRAP_PERSONALITY_COUNT);
    CHECK(count == 7u);
    CHECK(piano_bootstrap_personalities(nullptr) == table);
    if (table == nullptr) {
        return;
    }
    for (UINT32 i = 0u; i < 7u; ++i) {
        CHECK(table[i].ioClass != nullptr);
        CHECK(table[i].providerClass != nullptr);
        CHECK(table[i].ionameMatch != nullptr);
        CHECK(table[i].bundleId != nullptr);
        CHECK(table[i].probeScore == 1000u);
        if ((table[i].ioClass != nullptr) && (table[i].ionameMatch != nullptr) &&
            (table[i].bundleId != nullptr) && (table[i].providerClass != nullptr)) {
            CHECK(std::strcmp(table[i].ioClass, kPersonalityExpect[i].ioClass) == 0);
            CHECK(std::strcmp(table[i].providerClass, "IOPlatformDevice") == 0);
            CHECK(std::strcmp(table[i].ionameMatch, kPersonalityExpect[i].ionameMatch) == 0);
            CHECK(std::strcmp(table[i].bundleId, kPersonalityExpect[i].bundleId) == 0);
        }
    }
}

void CheckCatalogueEntry(OSDictionary *dict, const PersonalityExpect &expect)
{
    OSString *str;
    OSNumber *number;

    CHECK(dict != nullptr);
    if (dict == nullptr) {
        return;
    }
    str = OSDynamicCast(OSString, dict->getObject("IOClass"));
    CHECK(str != nullptr);
    if (str != nullptr) {
        CHECK(std::strcmp(str->getCStringNoCopy(), expect.ioClass) == 0);
    }
    str = OSDynamicCast(OSString, dict->getObject("IOProviderClass"));
    CHECK(str != nullptr);
    if (str != nullptr) {
        CHECK(std::strcmp(str->getCStringNoCopy(), "IOPlatformDevice") == 0);
    }
    str = OSDynamicCast(OSString, dict->getObject("IONameMatch"));
    CHECK(str != nullptr);
    if (str != nullptr) {
        CHECK(std::strcmp(str->getCStringNoCopy(), expect.ionameMatch) == 0);
    }
    str = OSDynamicCast(OSString, dict->getObject("CFBundleIdentifier"));
    CHECK(str != nullptr);
    if (str != nullptr) {
        CHECK(std::strcmp(str->getCStringNoCopy(), expect.bundleId) == 0);
    }
    number = OSDynamicCast(OSNumber, dict->getObject("IOProbeScore"));
    CHECK(number != nullptr);
    if (number != nullptr) {
        CHECK(number->unsigned32BitValue() == 1000u);
    }
}

void TestServiceStart(void)
{
    static const char kAdtArgs[] = "piano-touch=2 piano-log-core-d=0x1";
    IORegistryEntry *chosen = new IORegistryEntry();
    OSData *adtData;
    IOService *provider;
    PianoBootstrapService *service;
    PianoTelemetrySnapshot snapshot;
    UINT64 value = 0u;

    ResetAll();
    gIOCatalogue->mockReset();
    IORegistryEntry::mockClearPaths();

    CHECK(chosen != nullptr);
    adtData = OSData::withBytes(kAdtArgs, (unsigned int)sizeof(kAdtArgs)); /* includes NUL */
    CHECK(adtData != nullptr);
    CHECK(chosen->setProperty(PIANO_ADT_BOOTARGS_PROP, adtData) != false);
    adtData->release();
    IORegistryEntry::mockSetPathEntry("/chosen", chosen, gIODTPlane);

    mock_pe_set_boot_args("serial=3 piano-backlight=1");

    provider = new IOService();
    service = new PianoBootstrapService();
    CHECK(provider != nullptr);
    CHECK(service != nullptr);
    CHECK(service->start(provider) == true);
    CHECK(service->mockRegistered());
    CHECK(piano_bootstrap_is_done() != FALSE);
    CHECK(piano_bootstrap_is_late_done() != FALSE);

    /* Early: hwmon + apps_smmu; storage: ufs; late: late_init. */
    CHECK(gHookOrderCount == 4u);
    CHECK(gHookOrder[0] == 1u);
    CHECK(gHookOrder[1] == 2u);
    CHECK(gHookOrder[2] == 3u);
    CHECK(gHookOrder[3] == 4u);
    CHECK(piano_init_has_run("hwmon") != FALSE);
    CHECK(piano_init_has_run("apps_smmu_adopt") != FALSE);
    CHECK(piano_init_has_run("ufs_storage") != FALSE);
    CHECK(piano_init_has_run("late_init") != FALSE);

    /* legacy piano-backlight=1 -> SURVEY; ADT piano-touch=2 -> INIT. */
    CHECK(pianoFeatureGetStage(PIANO_SW_BACKLIGHT) == PIANO_DRV_STAGE_SURVEY);
    CHECK(pianoFeatureGetStage(PIANO_SW_TOUCH) == PIANO_DRV_STAGE_INIT);

    /* TAG_CORE defaults I|W|E = all submodules, then piano-log-core-d=0x1 overrides D. */
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_D) == 0x1ULL);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_V) == 0x0ULL);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_I) == MASK_SUB_ALL);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_W) == MASK_SUB_ALL);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_E) == MASK_SUB_ALL);

    /* hwmon hook reset the SeqLock slot and populated platform identity. */
    CHECK(pianoTelemetryReadSnapshot(&snapshot) != FALSE);
    CHECK(snapshot.identityValid == TRUE);
    CHECK(std::strcmp(snapshot.board, "piano") == 0);
    CHECK(std::strcmp(snapshot.soc, "SM8750") == 0);
    CHECK(snapshot.cpuCount == 8u);

    /* Strong XNU seams: DebugUtil's lookup resolves through the merged Contracts store. */
    CHECK(piano_bootarg_u64("piano-touch", &value) != FALSE);
    CHECK(value == 2ULL);
    CHECK(piano_bootarg_u64("piano-log-core-d", &value) != FALSE);
    CHECK(value == 0x1ULL);
    piano_console_log_write(nullptr);
    piano_console_log_write("bootstrap seam test\n");

    /* All 7 L3 personalities submitted to gIOCatalogue. */
    CHECK(gIOCatalogue->mockPersonalityCount() == 7u);
    for (UINT32 i = 0u; i < 7u; ++i) {
        CheckCatalogueEntry(gIOCatalogue->mockPersonalityAt(i), kPersonalityExpect[i]);
    }

    /* Idempotency: second start() and second run() neither re-register nor re-merge. */
    CHECK(service->start(provider) == true);
    CHECK(gIOCatalogue->mockPersonalityCount() == 7u);
    CHECK(gHookOrderCount == 4u);
    CHECK(piano_bootstrap_run("piano-touch=3 piano-backlight=3", "piano-touch=3",
                              nullptr, 0u) != FALSE);
    CHECK(pianoFeatureGetStage(PIANO_SW_TOUCH) == PIANO_DRV_STAGE_INIT);
    CHECK(pianoFeatureGetStage(PIANO_SW_BACKLIGHT) == PIANO_DRV_STAGE_SURVEY);
    CHECK(gHookOrderCount == 4u);

    service->release();
    provider->release();
    IORegistryEntry::mockClearPaths();
    chosen->release();
}

void TestDirectRunAndReset(void)
{
    static const char kLegacy[] = "piano-ufs=2 piano-touch=1";
    static const char kAdt[] = "piano-log-core-d=0x3";
    BootLogCheckpoint checkpoint;

    ResetAll();
    CHECK(piano_bootstrap_is_done() == FALSE);
    CHECK(piano_bootstrap_is_late_done() == FALSE);

    std::memset(&gTestBootLog, 0xAA, sizeof(gTestBootLog));
    CHECK(piano_bootstrap_run(kLegacy, kAdt, &gTestBootLog,
                              (UINT32)sizeof(gTestBootLog)) != FALSE);
    CHECK(boot_log_get_checkpoint(&gTestBootLog, 0u, &checkpoint) != FALSE);
    CHECK(checkpoint.tag == PIANO_BOOTLOG_TAG_EARLY_BOOTSTRAP);
    CHECK(checkpoint.value == PIANO_BOOTLOG_VALUE_EARLY_BOOTSTRAP);
    CHECK(checkpoint.seq == 1u);
    CHECK(boot_log_get_checkpoint(&gTestBootLog, 1u, &checkpoint) != FALSE);
    CHECK(boot_log_get_checkpoint(&gTestBootLog, 2u, &checkpoint) == FALSE);

    CHECK(piano_bootstrap_is_done() != FALSE);
    CHECK(piano_bootstrap_is_late_done() == FALSE);
    CHECK(gHookOrderCount == 3u);
    CHECK(gHookOrder[0] == 1u);
    CHECK(gHookOrder[1] == 2u);
    CHECK(gHookOrder[2] == 3u);
    CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INIT);
    CHECK(pianoFeatureGetStage(PIANO_SW_TOUCH) == PIANO_DRV_STAGE_SURVEY);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_D) == 0x3ULL);

    piano_bootstrap_run_late();
    CHECK(gHookOrderCount == 4u);
    CHECK(gHookOrder[3] == 4u);
    CHECK(piano_bootstrap_is_late_done() != FALSE);
    piano_bootstrap_run_late();
    CHECK(gHookOrderCount == 4u);

    /* A second run is a no-op: different args do not re-merge or re-run hooks. */
    CHECK(piano_bootstrap_run("piano-ufs=3", "", nullptr, 0u) != FALSE);
    CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INIT);
    CHECK(gHookOrderCount == 4u);

    /* reset() clears the flags and the merged boot-args store. */
    piano_bootstrap_reset();
    CHECK(piano_bootstrap_is_done() == FALSE);
    CHECK(piano_bootstrap_is_late_done() == FALSE);
    CHECK(std::strcmp(pianoBootArgsStoreLine(), "") == 0);
    CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INERT);

    /* A boot-log buffer smaller than sizeof(BootLog) is ignored and left untouched. */
    ResetAll();
    {
        UINT8 small[32];
        UINT32 i;
        std::memset(small, 0xCC, sizeof(small));
        CHECK(piano_bootstrap_run("piano-touch=2", "", small, (UINT32)sizeof(small)) != FALSE);
        for (i = 0u; i < (UINT32)sizeof(small); ++i) {
            CHECK(small[i] == 0xCCu);
        }
    }
    CHECK(piano_bootstrap_is_done() != FALSE);
    CHECK(gHookOrderCount == 3u);

    /* Oversized merged boot-args: store clears, switches fall back to INERT, still done. */
    ResetAll();
    {
        UINT32 i;
        for (i = 0u; i < (UINT32)sizeof(gBigBootArgs) - 1u; ++i) {
            gBigBootArgs[i] = 'x';
        }
        gBigBootArgs[sizeof(gBigBootArgs) - 1u] = '\0';
        CHECK(piano_bootstrap_run(gBigBootArgs, "", nullptr, 0u) != FALSE);
        CHECK(piano_bootstrap_is_done() != FALSE);
        CHECK(pianoFeatureGetStage(PIANO_SW_UFS) == PIANO_DRV_STAGE_INERT);
        CHECK(pianoFeatureGetStage(PIANO_SW_TOUCH) == PIANO_DRV_STAGE_INERT);
    }
}

void TestOsStringAdtProperty(void)
{
    IORegistryEntry *chosen = new IORegistryEntry();
    IOService *provider = new IOService();
    PianoBootstrapService *service = new PianoBootstrapService();

    ResetAll();
    CHECK(chosen != nullptr);
    CHECK(chosen->setProperty(PIANO_ADT_BOOTARGS_PROP,
                              "piano-touch=3 piano-log-core-d=0x4") != false);
    IORegistryEntry::mockClearPaths();
    IORegistryEntry::mockSetPathEntry("/chosen", chosen, gIODTPlane);
    mock_pe_set_boot_args("piano-backlight=2");

    CHECK(service->start(provider) == true);
    CHECK(pianoFeatureGetStage(PIANO_SW_TOUCH) == PIANO_DRV_STAGE_ACTIVE);
    CHECK(pianoFeatureGetStage(PIANO_SW_BACKLIGHT) == PIANO_DRV_STAGE_INIT);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_D) == 0x4ULL);
    CHECK(piano_bootstrap_is_done() != FALSE);
    CHECK(piano_bootstrap_is_late_done() != FALSE);
    CHECK(gHookOrderCount == 4u);

    service->release();
    provider->release();
    IORegistryEntry::mockClearPaths();
    chosen->release();
}

void TestOversizedAdtProperty(void)
{
    static const char kPrefix[] = "piano-touch=2 ";
    IORegistryEntry *chosen = new IORegistryEntry();
    OSData *data;
    IOService *provider = new IOService();
    PianoBootstrapService *service = new PianoBootstrapService();
    UINT32 i;

    ResetAll();
    for (i = 0u; i < (UINT32)sizeof(gBigAdtData); ++i) {
        gBigAdtData[i] = (UINT8)'a';
    }
    for (i = 0u; kPrefix[i] != '\0'; ++i) {
        gBigAdtData[i] = (UINT8)kPrefix[i];
    }
    data = OSData::withBytes(gBigAdtData, (unsigned int)sizeof(gBigAdtData));
    CHECK(data != nullptr);
    CHECK(chosen->setProperty(PIANO_ADT_BOOTARGS_PROP, data) != false);
    data->release();
    IORegistryEntry::mockClearPaths();
    IORegistryEntry::mockSetPathEntry("/chosen", chosen, gIODTPlane);
    mock_pe_set_boot_args("");

    CHECK(service->start(provider) == true);
    CHECK(std::strlen(pianoBootArgsStoreLine()) == PIANO_EXTENDED_BOOTARGS_MAX);
    CHECK(pianoFeatureGetStage(PIANO_SW_TOUCH) == PIANO_DRV_STAGE_INIT);
    CHECK(piano_bootstrap_is_done() != FALSE);

    service->release();
    provider->release();
    IORegistryEntry::mockClearPaths();
    chosen->release();
}

} /* namespace */

int main()
{
    TestPersonalities();
    TestServiceStart();
    TestDirectRunAndReset();
    TestOsStringAdtProperty();
    TestOversizedAdtProperty();

    gIOCatalogue->mockReset();
    IORegistryEntry::mockClearPaths();

    std::printf("bootstrap_test: %u checks, %u failures\n", (unsigned)gChecks,
                (unsigned)gFailures);
    return (gFailures == 0u) ? 0 : 1;
}
