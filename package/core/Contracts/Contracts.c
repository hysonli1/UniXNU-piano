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

UINT32 contracts_abi_version(VOID)
{
    return CONTRACTS_ABI_VERSION;
}

/* ==========================================================================================
 * Plan A unified merged 4 KiB boot-args store
 * ========================================================================================== */

static CHAR8 gBootArgsBuf[BOOTARGS_EXTENDED_MAX + 1u];

BOOL bootArgsStoreInit(const CHAR8 *legacyArgs, const CHAR8 *adtTail)
{
    if (bootArgsMerge(legacyArgs, adtTail, gBootArgsBuf,
                           (UINT32)sizeof(gBootArgsBuf)) == (BOOL)0) {
        /* Safe INERT fallback: never leave a partial line behind. */
        gBootArgsBuf[0] = 0;
        return (BOOL)0;
    }
    return (BOOL)1;
}

VOID bootArgsStoreReset(VOID)
{
    gBootArgsBuf[0] = 0;
}

const CHAR8 *bootArgsStoreLine(VOID)
{
    return gBootArgsBuf;
}

BOOL bootArgsLookupU64(const CHAR8 *key, UINT64 *outVal)
{
    return bootArgsParseU64Found(gBootArgsBuf, key, outVal);
}

/* ==========================================================================================
 * Feature switch metadata (single source of truth: FeatureSwitches.def)
 * ========================================================================================== */

typedef struct StageSwitchMeta {
    const CHAR8 *key;
    const CHAR8 *moduleName;
    UINT32       defaultStage;
} StageSwitchMeta;

typedef struct ParamSwitchMeta {
    const CHAR8 *key;
    UINT32       defaultVal;
    UINT32       minVal;
    UINT32       maxVal;
} ParamSwitchMeta;

static const StageSwitchMeta kStageSwitches[FEATURE_SW_COUNT] = {
#define FEATURE_STAGE_SWITCH(enum_id, bootarg_key, module_name, default_stage) \
    { (bootarg_key), (module_name), (UINT32)(default_stage) },
#include "FeatureSwitches.def"
#undef FEATURE_STAGE_SWITCH
};

static const ParamSwitchMeta kParamSwitches[FEATURE_PARAM_COUNT] = {
#define FEATURE_PARAM_SWITCH(enum_id, bootarg_key, default_u32, min_u32, max_u32) \
    { (bootarg_key), (UINT32)(default_u32), (UINT32)(min_u32), (UINT32)(max_u32) },
#include "FeatureSwitches.def"
#undef FEATURE_PARAM_SWITCH
};

DriverStage featureGetStage(FeatureSwitchId id)
{
    UINT32 value = 0u;
    const UINT32 idx = (UINT32)id;

    if (idx >= (UINT32)FEATURE_SW_COUNT) {
        return DRV_STAGE_INERT;
    }
    if (bootArgsParseU32Found(gBootArgsBuf, kStageSwitches[idx].key, &value) == (BOOL)0) {
        return (DriverStage)kStageSwitches[idx].defaultStage;
    }
    /* Pure decimal U32 parsing already rejected hex/junk/overflow. Clamp the stage ladder:
     * anything above ACTIVE is a malformed request and safely falls back to INERT. */
    if (value > (UINT32)DRV_STAGE_ACTIVE) {
        return DRV_STAGE_INERT;
    }
    return (DriverStage)value;
}

UINT32 featureGetParam(FeatureParamId id)
{
    UINT32 value = 0u;
    const ParamSwitchMeta *meta;
    const UINT32 idx = (UINT32)id;

    if (idx >= (UINT32)FEATURE_PARAM_COUNT) {
        return 0u;
    }
    meta = &kParamSwitches[idx];
    if (bootArgsParseU32Found(gBootArgsBuf, meta->key, &value) == (BOOL)0) {
        return meta->defaultVal;
    }
    /* Out-of-range values fall back to the documented default rather than clamping. */
    if (value < meta->minVal || value > meta->maxVal) {
        return meta->defaultVal;
    }
    return value;
}

const CHAR8 *featureSwitchKey(FeatureSwitchId id)
{
    const UINT32 idx = (UINT32)id;

    if (idx >= (UINT32)FEATURE_SW_COUNT) {
        return "";
    }
    return kStageSwitches[idx].key;
}

const CHAR8 *featureParamKey(FeatureParamId id)
{
    const UINT32 idx = (UINT32)id;

    if (idx >= (UINT32)FEATURE_PARAM_COUNT) {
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

static TelemetrySnapshot gTelemetry;
static volatile UINT8 gTelemetryLock;

_Static_assert(sizeof(TelemetrySnapshot) + sizeof(gTelemetryLock) <= 192u,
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
        while (i + 1u < TELEMETRY_ID_MAX && src[i] != '\0') {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

VOID telemetryReset(VOID)
{
    TelemetryLock();
    TelemetryBeginWrite();
    TelemetryZeroBytes(((UINT8 *)&gTelemetry) + sizeof(UINT32),
                       sizeof(gTelemetry) - sizeof(UINT32));
    TelemetryEndWrite();
}

VOID telemetryInitIdentity(const CHAR8 *board, const CHAR8 *soc, UINT32 cpuCount)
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

VOID telemetryPublishThermal(INT32 eaccMc, BOOL hasEacc, INT32 paccMc, BOOL hasPacc,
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

VOID telemetryPublishGpuFreq(UINT32 freqGpuKhz, BOOL valid, UINT64 nowContinuousUs)
{
    TelemetryLock();
    TelemetryBeginWrite();
    gTelemetry.hasGpuFreq = (valid != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    gTelemetry.freqGpuKhz = (valid != (BOOL)0) ? freqGpuKhz : 0u;
    gTelemetry.updatedContinuousUs = nowContinuousUs;
    TelemetryEndWrite();
}

VOID telemetryPublishDarkIdle(UINT32 darkIdleMask, UINT64 nowContinuousUs)
{
    TelemetryLock();
    TelemetryBeginWrite();
    gTelemetry.darkIdleMask = darkIdleMask;
    gTelemetry.updatedContinuousUs = nowContinuousUs;
    TelemetryEndWrite();
}

VOID telemetryPublishPower(const PowerSample *sample, UINT64 nowContinuousUs)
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

BOOL telemetryReadSnapshot(TelemetrySnapshot *out)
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

static VOID TelemetryAppendIdentityLine(ObserveText *t, const CHAR8 *key, const CHAR8 *value)
{
    observeTextAppendStr(t, key);
    observeTextAppendChar(t, '=');
    observeTextAppendStr(t, value);
    observeTextAppendChar(t, '\n');
}

UINT32 telemetryFormatObserveKv(CHAR8 *outBuf, UINT32 cap, BOOL *outOverflow)
{
    TelemetrySnapshot snap;
    ObserveText t;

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
    if (telemetryReadSnapshot(&snap) == (BOOL)0) {
        TelemetryZeroBytes(&snap, sizeof(snap)); /* never report a torn snapshot */
    }

    observeTextInit(&t, outBuf, cap);
    if (snap.identityValid != (BOOL)0) {
        TelemetryAppendIdentityLine(&t, "board", snap.board);
        TelemetryAppendIdentityLine(&t, "soc", snap.soc);
    }
    if (snap.hasEaccTemp != (BOOL)0) {
        observeTextAppendKv(&t, "temp.eacc_mc", (INT64)snap.tempEaccMc);
    }
    if (snap.hasPaccTemp != (BOOL)0) {
        observeTextAppendKv(&t, "temp.pacc_mc", (INT64)snap.tempPaccMc);
    }
    if (snap.hasGpuTemp != (BOOL)0) {
        observeTextAppendKv(&t, "temp.gpu_mc", (INT64)snap.tempGpuMc);
    }
    if (snap.hasBattTemp != (BOOL)0) {
        observeTextAppendKv(&t, "temp.batt_mc", (INT64)snap.tempBattMc);
    }
    if (snap.hasGpuFreq != (BOOL)0) {
        observeTextAppendKv(&t, "freq.gpu_khz", (INT64)snap.freqGpuKhz);
    }
    observeTextAppendKv(&t, "dark_idle.mask", (INT64)snap.darkIdleMask);

    observeTextAppendKv(&t, "batt.source_known",
                         (snap.power.sourceKnown != (BOOL)0) ? 1 : 0);
    observeTextAppendKv(&t, "batt.online", (snap.power.online != (BOOL)0) ? 1 : 0);
    if (snap.power.pack0Valid != (BOOL)0) {
        observeTextAppendKv(&t, "batt.pack0_mv", (INT64)snap.power.pack0Mv);
        observeTextAppendKv(&t, "batt.pack0_ma", (INT64)snap.power.pack0Ma);
    }
    if (snap.power.pack1Valid != (BOOL)0) {
        observeTextAppendKv(&t, "batt.pack1_mv", (INT64)snap.power.pack1Mv);
        observeTextAppendKv(&t, "batt.pack1_ma", (INT64)snap.power.pack1Ma);
    }
    observeTextAppendKv(&t, "power.input_measured",
                         (snap.power.inputMeasured != (BOOL)0) ? 1 : 0);
    if (snap.power.inputMeasured != (BOOL)0) {
        observeTextAppendKv(&t, "power.input_mv", (INT64)snap.power.inputMv);
        observeTextAppendKv(&t, "power.input_ma", (INT64)snap.power.inputMa);
    }
    observeTextAppendKv(&t, "power.contract_mv", (INT64)snap.power.contractMv);
    observeTextAppendKv(&t, "power.contract_ma", (INT64)snap.power.contractMa);

    if (outOverflow != 0) {
        *outOverflow = observeTextOverflowed(&t);
    }
    return t.len;
}
