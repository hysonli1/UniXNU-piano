/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BootstrapService.cpp — L4 piano bootstrap orchestration (freestanding, no IOKit).
 *
 * Merges the legacy ESP boot-args with the ADT piano-boot-args tail, installs the
 * DebugUtil boot-arg lookup, applies the per-module log masks, initialises the early
 * BootLog checkpoint, and drives the L2 board early/storage/late stages.
 *
 * Zero heap, zero static constructors, no floating point, zero L3 includes.  All state is
 * zero-initialised .bss. */
#include "types.h"
#include "BootstrapService.h"

#include "BootArgsContract.h"
#include "BoardInit.h"
#include "BusMap.h"
#include "PinMap.h"
#include "QcomSocConfig.h"
#include "bootlog/BootLog.h"
#include "debug/DebugUtil.h"

namespace {

BOOL gBootstrapDone = FALSE;
BOOL gBootstrapLateDone = FALSE;

/* Static const tables expanded from BootstrapDevices.def (string literals + verified
 * SoC/Board constants only; no L3 driver symbol or include). */
constexpr PianoDtPersonality kPersonalities[] = {
#define PIANO_DT_PERSONALITY(ioClass, providerClass, ionameMatch, bundleId, probeScore) \
    { (ioClass), (providerClass), (ionameMatch), (bundleId), (probeScore) },
#include "BootstrapDevices.def"
#undef PIANO_DT_PERSONALITY
};

static_assert(ARRAY_SIZE(kPersonalities) > 0u,
              "PianoDtPersonality table must not be empty");

#define PIANO_NUB_WINDOWS(...) { __VA_ARGS__ }
#define PIANO_NUB_PROPS(...)   { __VA_ARGS__ }

constexpr PianoBoardNubDesc kBoardNubs[] = {
#define PIANO_BOARD_NUB(var_tag, nub_name, compatible_str, gic_intid, \
                        win_count, win_init_list, prop_count, prop_init_list) \
    { (nub_name), (compatible_str), (gic_intid), (win_count), win_init_list, \
      (prop_count), prop_init_list },
#include "BootstrapDevices.def"
#undef PIANO_BOARD_NUB
};

#undef PIANO_NUB_WINDOWS
#undef PIANO_NUB_PROPS

static_assert(ARRAY_SIZE(kBoardNubs) > 0u,
              "PianoBoardNubDesc table must not be empty");

/* DebugUtil::BootArgLookupFn wrapper over the Contracts merged 4 KiB store. */
BOOL BootstrapBootArgLookup(const CHAR8 *key, UINT64 *outValue)
{
    return bootArgsLookupU64(key, outValue);
}

} /* namespace */

extern "C" const PianoDtPersonality *piano_bootstrap_personalities(UINT32 *outCount)
{
    if (outCount != nullptr) {
        *outCount = (UINT32)ARRAY_SIZE(kPersonalities);
    }
    return kPersonalities;
}

extern "C" const PianoBoardNubDesc *piano_bootstrap_board_nubs(UINT32 *outCount)
{
    if (outCount != nullptr) {
        *outCount = (UINT32)ARRAY_SIZE(kBoardNubs);
    }
    return kBoardNubs;
}

extern "C" BOOL piano_bootstrap_run(const CHAR8 *legacyBootArgs, const CHAR8 *adtPianoBootArgs,
                                    VOID *bootLogBuf, UINT32 bootLogBytes)
{
    BOOL bootArgsOk;

    if (gBootstrapDone != FALSE) {
        return TRUE;
    }

    /* On overflow pianoBootArgsStoreInit() clears the store; every switch then falls back
     * to its default (INERT), so this is safe to continue from. */
    bootArgsOk = bootArgsStoreInit(legacyBootArgs, adtPianoBootArgs);

    DebugUtil::SetBootArgLookup(&BootstrapBootArgLookup);
    DebugUtil::SetMasks(TAG_CORE, MASK_I | MASK_W | MASK_E, MASK_SUB_ALL);
    DebugUtil::ApplyAllBootArgs();

    if ((bootLogBuf != nullptr) && (bootLogBytes >= (UINT32)sizeof(BootLog))) {
        BootLog *log = static_cast<BootLog *>(bootLogBuf);
        boot_log_init(log, 0u);
        (VOID)boot_log_checkpoint(log, PIANO_BOOTLOG_TAG_EARLY_BOOTSTRAP,
                                  PIANO_BOOTLOG_VALUE_EARLY_BOOTSTRAP);
    }

    if (bootArgsOk == FALSE) {
        LOG_WARN(TAG_CORE, CORE_INIT,
                 "boot-args merge overflow; feature switches fall back to defaults\n");
    }

    board_init_run_early();
    board_init_run_storage();

    gBootstrapDone = TRUE;
    return TRUE;
}

extern "C" VOID piano_bootstrap_run_late(VOID)
{
    if (gBootstrapLateDone != FALSE) {
        return;
    }
    board_init_run_late();
    gBootstrapLateDone = TRUE;
}

extern "C" VOID piano_bootstrap_reset(VOID)
{
    gBootstrapDone = FALSE;
    gBootstrapLateDone = FALSE;
    bootArgsStoreReset();
}

extern "C" BOOL piano_bootstrap_is_done(VOID)
{
    return gBootstrapDone;
}

extern "C" BOOL piano_bootstrap_is_late_done(VOID)
{
    return gBootstrapLateDone;
}
