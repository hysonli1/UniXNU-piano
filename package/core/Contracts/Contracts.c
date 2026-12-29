/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Contracts.c — L2.5 ABI version stamp for pure cross-driver contracts and the
 * Plan A unified merged 4 KiB boot-args store (legacy ESP args + ADT tail).
 *
 * Zero heap, zero static constructors: the merged line lives in a zero-initialised
 * .bss buffer, the fixed-struct SeqLock telemetry slot lives in zero-initialised
 * .bss, and the switch metadata tables are constant .rodata.
 */
#include "types.h"
#include "CrossDriverContract.h"
#include "BootArgsContract.h"
#include "PowerTelemetryContract.h"
#include "ObserveSysctlContract.h"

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
 * Feature switch metadata (single source of truth: FeatureSwitches.def)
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
#include "FeatureSwitches.def"
#undef PIANO_STAGE_SWITCH
};

static const PianoParamSwitchMeta kParamSwitches[PIANO_PARAM_COUNT] = {
#define PIANO_PARAM_SWITCH(enum_id, bootarg_key, default_u32, min_u32, max_u32) \
    { (bootarg_key), (UINT32)(default_u32), (UINT32)(min_u32), (UINT32)(max_u32) },
#include "FeatureSwitches.def"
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

/* ==========================================================================================
 * Lightweight fixed-struct SeqLock telemetry slot (L2.5, replaces retired L0 HwMonitor)
 *
 * Zero heap, zero static constructors: the single snapshot and the 1-byte TAS spinlock live
 * in zero-initialised .bss.  Writers serialise through the lock and publish an odd/even
 * sequence with RELEASE stores; readers copy without the lock and accept only when the
 * sequence is unchanged across the copy (bounded to 64 retries).
 * ========================================================================================== */

static PianoTelemetrySnapshot gTelemetry;
static volatile UINT8 gTelemetryLock;

_Static_assert(sizeof(PianoTelemetrySnapshot) + sizeof(gTelemetryLock) <= 192u,
               "telemetry slot must stay under 192 bytes of .bss");

static VOID TelemetryZeroBytes(VOID *dst, UINTN len)
{
    UINT8 *d = (UINT8 *)dst;
    UINTN i;

    for (i = 0u; i < len; ++i) {
        d[i] = 0u;
    }
}

static VOID TelemetryLock(VOID)
{
    while (__atomic_test_and_set(&gTelemetryLock, __ATOMIC_ACQUIRE)) {
        /* 1-byte TAS spinlock; critical sections are a few stores wide. */
    }
}

static VOID TelemetryUnlock(VOID)
{
    __atomic_clear(&gTelemetryLock, __ATOMIC_RELEASE);
}

/* Caller holds gTelemetryLock.  Odd seq = write in progress. */
static VOID TelemetryBeginWrite(VOID)
{
    const UINT32 seq = __atomic_load_n(&gTelemetry.seq, __ATOMIC_RELAXED);

    __atomic_store_n(&gTelemetry.seq, seq + 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
}

/* Caller holds gTelemetryLock.  Even seq = stable snapshot published. */
static VOID TelemetryEndWrite(VOID)
{
    const UINT32 seq = __atomic_load_n(&gTelemetry.seq, __ATOMIC_RELAXED);

    __atomic_store_n(&gTelemetry.seq, seq + 1u, __ATOMIC_RELEASE);
    TelemetryUnlock();
}

static VOID TelemetryCopyId(CHAR8 *dst, const CHAR8 *src)
{
    UINT32 i = 0u;

    if (src != 0) {
        while (i + 1u < PIANO_TELEMETRY_ID_MAX && src[i] != '\0') {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

VOID pianoTelemetryReset(VOID)
{
    TelemetryLock();
    TelemetryBeginWrite();
    TelemetryZeroBytes(((UINT8 *)&gTelemetry) + sizeof(UINT32),
                       sizeof(gTelemetry) - sizeof(UINT32));
    TelemetryEndWrite();
}

VOID pianoTelemetryInitIdentity(const CHAR8 *board, const CHAR8 *soc, UINT32 cpuCount)
{
    TelemetryLock();
    TelemetryBeginWrite();
    TelemetryCopyId(gTelemetry.board, board);
    TelemetryCopyId(gTelemetry.soc, soc);
    gTelemetry.cpuCount = cpuCount;
    gTelemetry.identityValid =
        (board != 0 && board[0] != '\0' && soc != 0 && soc[0] != '\0') ? (BOOL)1 : (BOOL)0;
    TelemetryEndWrite();
}

VOID pianoTelemetryPublishThermal(INT32 eaccMc, BOOL hasEacc, INT32 paccMc, BOOL hasPacc,
                                  INT32 gpuMc, BOOL hasGpu, INT32 battMc, BOOL hasBatt,
                                  UINT64 nowContinuousUs)
{
    TelemetryLock();
    TelemetryBeginWrite();
    gTelemetry.hasEaccTemp = (hasEacc != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    gTelemetry.tempEaccMc = (hasEacc != (BOOL)0) ? eaccMc : 0;
    gTelemetry.hasPaccTemp = (hasPacc != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    gTelemetry.tempPaccMc = (hasPacc != (BOOL)0) ? paccMc : 0;
    gTelemetry.hasGpuTemp = (hasGpu != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    gTelemetry.tempGpuMc = (hasGpu != (BOOL)0) ? gpuMc : 0;
    gTelemetry.hasBattTemp = (hasBatt != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    gTelemetry.tempBattMc = (hasBatt != (BOOL)0) ? battMc : 0;
    gTelemetry.updatedContinuousUs = nowContinuousUs;
    TelemetryEndWrite();
}

VOID pianoTelemetryPublishGpuFreq(UINT32 freqGpuKhz, BOOL valid, UINT64 nowContinuousUs)
{
    TelemetryLock();
    TelemetryBeginWrite();
    gTelemetry.hasGpuFreq = (valid != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    gTelemetry.freqGpuKhz = (valid != (BOOL)0) ? freqGpuKhz : 0u;
    gTelemetry.updatedContinuousUs = nowContinuousUs;
    TelemetryEndWrite();
}

VOID pianoTelemetryPublishDarkIdle(UINT32 darkIdleMask, UINT64 nowContinuousUs)
{
    TelemetryLock();
    TelemetryBeginWrite();
    gTelemetry.darkIdleMask = darkIdleMask;
    gTelemetry.updatedContinuousUs = nowContinuousUs;
    TelemetryEndWrite();
}

VOID pianoTelemetryPublishPower(const PianoPowerSample *sample, UINT64 nowContinuousUs)
{
    TelemetryLock();
    TelemetryBeginWrite();
    if (sample != 0) {
        gTelemetry.power = *sample;
    } else {
        TelemetryZeroBytes(&gTelemetry.power, sizeof(gTelemetry.power));
    }
    gTelemetry.updatedContinuousUs = nowContinuousUs;
    TelemetryEndWrite();
}

BOOL pianoTelemetryReadSnapshot(PianoTelemetrySnapshot *out)
{
    UINT32 tries;

    if (out == 0) {
        return (BOOL)0;
    }
    TelemetryZeroBytes(out, sizeof(*out));
    for (tries = 0u; tries < 64u; ++tries) {
        const UINT32 s1 = __atomic_load_n(&gTelemetry.seq, __ATOMIC_ACQUIRE);
        UINT32 s2;

        if ((s1 & 1u) != 0u) {
            continue; /* writer in progress */
        }
        *out = gTelemetry;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        s2 = __atomic_load_n(&gTelemetry.seq, __ATOMIC_ACQUIRE);
        if (s1 == s2) {
            return (BOOL)1;
        }
    }
    TelemetryZeroBytes(out, sizeof(*out));
    return (BOOL)0;
}

static VOID TelemetryAppendIdentityLine(PianoObserveText *t, const CHAR8 *key, const CHAR8 *value)
{
    pianoObserveAppendStr(t, key);
    pianoObserveAppendChar(t, '=');
    pianoObserveAppendStr(t, value);
    pianoObserveAppendChar(t, '\n');
}

UINT32 pianoTelemetryFormatObserveKv(CHAR8 *outBuf, UINT32 cap, BOOL *outOverflow)
{
    PianoTelemetrySnapshot snap;
    PianoObserveText t;

    if (outOverflow != 0) {
        *outOverflow = (BOOL)0;
    }
    if (outBuf == 0 || cap == 0u) {
        if (outOverflow != 0) {
            *outOverflow = (BOOL)1;
        }
        return 0u;
    }
    outBuf[0] = '\0';
    if (pianoTelemetryReadSnapshot(&snap) == (BOOL)0) {
        TelemetryZeroBytes(&snap, sizeof(snap)); /* never report a torn snapshot */
    }

    pianoObserveInit(&t, outBuf, cap);
    if (snap.identityValid != (BOOL)0) {
        TelemetryAppendIdentityLine(&t, "board", snap.board);
        TelemetryAppendIdentityLine(&t, "soc", snap.soc);
    }
    if (snap.hasEaccTemp != (BOOL)0) {
        pianoObserveAppendKv(&t, "temp.eacc_mc", (INT64)snap.tempEaccMc);
    }
    if (snap.hasPaccTemp != (BOOL)0) {
        pianoObserveAppendKv(&t, "temp.pacc_mc", (INT64)snap.tempPaccMc);
    }
    if (snap.hasGpuTemp != (BOOL)0) {
        pianoObserveAppendKv(&t, "temp.gpu_mc", (INT64)snap.tempGpuMc);
    }
    if (snap.hasBattTemp != (BOOL)0) {
        pianoObserveAppendKv(&t, "temp.batt_mc", (INT64)snap.tempBattMc);
    }
    if (snap.hasGpuFreq != (BOOL)0) {
        pianoObserveAppendKv(&t, "freq.gpu_khz", (INT64)snap.freqGpuKhz);
    }
    pianoObserveAppendKv(&t, "dark_idle.mask", (INT64)snap.darkIdleMask);

    pianoObserveAppendKv(&t, "batt.source_known",
                         (snap.power.sourceKnown != (BOOL)0) ? 1 : 0);
    pianoObserveAppendKv(&t, "batt.online", (snap.power.online != (BOOL)0) ? 1 : 0);
    if (snap.power.pack0Valid != (BOOL)0) {
        pianoObserveAppendKv(&t, "batt.pack0_mv", (INT64)snap.power.pack0Mv);
        pianoObserveAppendKv(&t, "batt.pack0_ma", (INT64)snap.power.pack0Ma);
    }
    if (snap.power.pack1Valid != (BOOL)0) {
        pianoObserveAppendKv(&t, "batt.pack1_mv", (INT64)snap.power.pack1Mv);
        pianoObserveAppendKv(&t, "batt.pack1_ma", (INT64)snap.power.pack1Ma);
    }
    pianoObserveAppendKv(&t, "power.input_measured",
                         (snap.power.inputMeasured != (BOOL)0) ? 1 : 0);
    if (snap.power.inputMeasured != (BOOL)0) {
        pianoObserveAppendKv(&t, "power.input_mv", (INT64)snap.power.inputMv);
        pianoObserveAppendKv(&t, "power.input_ma", (INT64)snap.power.inputMa);
    }
    pianoObserveAppendKv(&t, "power.contract_mv", (INT64)snap.power.contractMv);
    pianoObserveAppendKv(&t, "power.contract_ma", (INT64)snap.power.contractMa);

    if (outOverflow != 0) {
        *outOverflow = pianoObserveOverflowed(&t);
    }
    return t.len;
}
