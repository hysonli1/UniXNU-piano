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
#include "bootlog/BootLog.h"
#include "debug/DebugUtil.h"

namespace {

BOOL gBootstrapDone = FALSE;
BOOL gBootstrapLateDone = FALSE;

/* Static const table: string literals only (no L3 driver symbol or include). */
constexpr PianoDtPersonality kPersonalities[PIANO_BOOTSTRAP_PERSONALITY_COUNT] = {
    { "PianoUfsStorageService", "IOPlatformDevice", "xiaomi,piano-ufs",
      "org.unixnu.piano.UfsStorage", 1000u },
    { "PianoUfsStorageService", "IOPlatformDevice", "qcom,sm8750-ufshc",
      "org.unixnu.piano.UfsStorage", 1000u },
    { "PianoUfsStorageService", "IOPlatformDevice", "qcom,ufshc",
      "org.unixnu.piano.UfsStorage", 1000u },
    { "PianoBacklightService", "IOPlatformDevice", "xiaomi,piano-backlight",
      "org.unixnu.piano.Backlight", 1000u },
    { "PianoBacklightService", "IOPlatformDevice", "kinetic,ktz8866",
      "org.unixnu.piano.Backlight", 1000u },
    { "PianoTouchService", "IOPlatformDevice", "xiaomi,piano-touch",
      "org.unixnu.piano.Touch", 1000u },
    { "PianoTouchService", "IOPlatformDevice", "novatek,nt36532e",
      "org.unixnu.piano.Touch", 1000u },
};

static_assert(sizeof(kPersonalities) / sizeof(kPersonalities[0]) ==
                  PIANO_BOOTSTRAP_PERSONALITY_COUNT,
              "PianoDtPersonality table count mismatch");

/* DebugUtil::BootArgLookupFn wrapper over the Contracts merged 4 KiB store. */
BOOL BootstrapBootArgLookup(const CHAR8 *key, UINT64 *outValue)
{
    return pianoBootArgsLookupU64(key, outValue);
}

} /* namespace */

extern "C" const PianoDtPersonality *piano_bootstrap_personalities(UINT32 *outCount)
{
    if (outCount != nullptr) {
        *outCount = PIANO_BOOTSTRAP_PERSONALITY_COUNT;
    }
    return kPersonalities;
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
    bootArgsOk = pianoBootArgsStoreInit(legacyBootArgs, adtPianoBootArgs);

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

    piano_board_init_run_early();
    piano_board_init_run_storage();

    gBootstrapDone = TRUE;
    return TRUE;
}

extern "C" VOID piano_bootstrap_run_late(VOID)
{
    if (gBootstrapLateDone != FALSE) {
        return;
    }
    piano_board_init_run_late();
    gBootstrapLateDone = TRUE;
}

extern "C" VOID piano_bootstrap_reset(VOID)
{
    gBootstrapDone = FALSE;
    gBootstrapLateDone = FALSE;
    pianoBootArgsStoreReset();
}

extern "C" BOOL piano_bootstrap_is_done(VOID)
{
    return gBootstrapDone;
}

extern "C" BOOL piano_bootstrap_is_late_done(VOID)
{
    return gBootstrapLateDone;
}
