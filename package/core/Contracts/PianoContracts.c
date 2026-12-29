/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PianoContracts.c — L2.5 ABI version stamp for pure cross-driver contracts and the
 * Plan A unified merged 4 KiB boot-args store (legacy ESP args + ADT tail).
 *
 * Zero heap, zero static constructors: the merged line lives in a zero-initialised
 * .bss buffer and the switch metadata tables are constant .rodata.
 */
#include "types.h"
#include "CrossDriverContract.h"
#include "BootArgsContract.h"

UINT32 piano_contracts_abi_version(VOID)
{
    return PIANO_CONTRACTS_ABI_VERSION;
}

/* ==========================================================================================
 * Plan A unified merged 4 KiB boot-args store
 * ========================================================================================== */

static CHAR8 gBootArgsBuf[PIANO_EXTENDED_BOOTARGS_MAX + 1u];

BOOL pianoBootArgsStoreInit(const CHAR8 *legacyArgs, const CHAR8 *adtTail)
{
    if (pianoBootArgsMerge(legacyArgs, adtTail, gBootArgsBuf,
                           (UINT32)sizeof(gBootArgsBuf)) == (BOOL)0) {
        /* Safe INERT fallback: never leave a partial line behind. */
        gBootArgsBuf[0] = 0;
        return (BOOL)0;
    }
    return (BOOL)1;
}

VOID pianoBootArgsStoreReset(VOID)
{
    gBootArgsBuf[0] = 0;
}

const CHAR8 *pianoBootArgsStoreLine(VOID)
{
    return gBootArgsBuf;
}

BOOL pianoBootArgsLookupU64(const CHAR8 *key, UINT64 *outVal)
{
    return pianoBootArgsParseU64Found(gBootArgsBuf, key, outVal);
}

/* ==========================================================================================
 * Feature switch metadata (single source of truth: PianoFeatureSwitches.def)
 * ========================================================================================== */

typedef struct PianoStageSwitchMeta {
    const CHAR8 *key;
    const CHAR8 *moduleName;
    UINT32       defaultStage;
} PianoStageSwitchMeta;

typedef struct PianoParamSwitchMeta {
    const CHAR8 *key;
    UINT32       defaultVal;
    UINT32       minVal;
    UINT32       maxVal;
} PianoParamSwitchMeta;

static const PianoStageSwitchMeta kStageSwitches[PIANO_SW_COUNT] = {
#define PIANO_STAGE_SWITCH(enum_id, bootarg_key, module_name, default_stage) \
    { (bootarg_key), (module_name), (UINT32)(default_stage) },
#include "PianoFeatureSwitches.def"
#undef PIANO_STAGE_SWITCH
};

static const PianoParamSwitchMeta kParamSwitches[PIANO_PARAM_COUNT] = {
#define PIANO_PARAM_SWITCH(enum_id, bootarg_key, default_u32, min_u32, max_u32) \
    { (bootarg_key), (UINT32)(default_u32), (UINT32)(min_u32), (UINT32)(max_u32) },
#include "PianoFeatureSwitches.def"
#undef PIANO_PARAM_SWITCH
};

PianoDriverStage pianoFeatureGetStage(PianoFeatureSwitchId id)
{
    UINT32 value = 0u;
    const UINT32 idx = (UINT32)id;

    if (idx >= (UINT32)PIANO_SW_COUNT) {
        return PIANO_DRV_STAGE_INERT;
    }
    if (pianoBootArgsParseU32Found(gBootArgsBuf, kStageSwitches[idx].key, &value) == (BOOL)0) {
        return (PianoDriverStage)kStageSwitches[idx].defaultStage;
    }
    /* Pure decimal U32 parsing already rejected hex/junk/overflow. Clamp the stage ladder:
     * anything above ACTIVE is a malformed request and safely falls back to INERT. */
    if (value > (UINT32)PIANO_DRV_STAGE_ACTIVE) {
        return PIANO_DRV_STAGE_INERT;
    }
    return (PianoDriverStage)value;
}

UINT32 pianoFeatureGetParam(PianoFeatureParamId id)
{
    UINT32 value = 0u;
    const PianoParamSwitchMeta *meta;
    const UINT32 idx = (UINT32)id;

    if (idx >= (UINT32)PIANO_PARAM_COUNT) {
        return 0u;
    }
    meta = &kParamSwitches[idx];
    if (pianoBootArgsParseU32Found(gBootArgsBuf, meta->key, &value) == (BOOL)0) {
        return meta->defaultVal;
    }
    /* Out-of-range values fall back to the documented default rather than clamping. */
    if (value < meta->minVal || value > meta->maxVal) {
        return meta->defaultVal;
    }
    return value;
}

const CHAR8 *pianoFeatureSwitchKey(PianoFeatureSwitchId id)
{
    const UINT32 idx = (UINT32)id;

    if (idx >= (UINT32)PIANO_SW_COUNT) {
        return "";
    }
    return kStageSwitches[idx].key;
}

const CHAR8 *pianoFeatureParamKey(PianoFeatureParamId id)
{
    const UINT32 idx = (UINT32)id;

    if (idx >= (UINT32)PIANO_PARAM_COUNT) {
        return "";
    }
    return kParamSwitches[idx].key;
}
