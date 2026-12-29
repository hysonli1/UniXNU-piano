/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PowerTelemetryContract.h — truthful dual-pack battery/input/load accounting (L2.5).
 *
 * Truthfulness rules:
 *   - Never substitute negotiated PD contract for measured IBUS input power;
 *   - Hide systemLoadMw when online without measured input power;
 *   - Never fabricate 0 W when battery/input state is unknown. */
#pragma once
#ifndef PIANO_POWER_TELEMETRY_CONTRACT_H
#define PIANO_POWER_TELEMETRY_CONTRACT_H

#include "types.h"
#include "TimeContract.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PianoPowerSource {
    PIANO_POWER_SRC_UNKNOWN = 0,
    PIANO_POWER_SRC_INPUT   = 1,
    PIANO_POWER_SRC_LOAD    = 2,
    PIANO_POWER_SRC_NET     = 3,
} PianoPowerSource;

typedef struct PianoPowerSample {
    BOOL   sourceKnown;
    BOOL   online;
    BOOL   pack0Valid;
    INT32  pack0Mv;
    INT32  pack0Ma;
    BOOL   pack1Valid;
    INT32  pack1Mv;
    INT32  pack1Ma;
    BOOL   inputMeasured;
    UINT32 inputMv;
    UINT32 inputMa;
    UINT32 contractMv;
    UINT32 contractMa;
} PianoPowerSample;

typedef struct PianoPowerDisplay {
    BOOL             batteryKnown;
    INT32            batteryPowerMw;
    UINT32           systemPowerInMw;
    BOOL             showSystemLoad;
    UINT32           systemLoadMw;
    BOOL             showContract;
    PianoPowerSource primarySource;
    INT32            primaryMw;
} PianoPowerDisplay;

static inline INT32 pianoPowDivRoundSigned(INT64 num, INT64 den)
{
    if (den <= 0) {
        return 0;
    }
    return (INT32)((num >= 0) ? ((num + den / 2) / den) : ((num - den / 2) / den));
}

static inline VOID pianoPowerCompute(const PianoPowerSample *s, PianoPowerDisplay *out)
{
    INT64 uw = 0;
    INT32 load = 0;
    if (out == 0) {
        return;
    }
    out->batteryKnown = (BOOL)0;
    out->batteryPowerMw = 0;
    out->systemPowerInMw = 0u;
    out->showSystemLoad = (BOOL)0;
    out->systemLoadMw = 0u;
    out->showContract = (BOOL)0;
    out->primarySource = PIANO_POWER_SRC_UNKNOWN;
    out->primaryMw = 0;
    if (s == 0) {
        return;
    }

    if (s->pack0Valid) {
        uw += (INT64)s->pack0Mv * (INT64)s->pack0Ma;
        out->batteryKnown = (BOOL)1;
    }
    if (s->pack1Valid) {
        uw += (INT64)s->pack1Mv * (INT64)s->pack1Ma;
        out->batteryKnown = (BOOL)1;
    }
    if (out->batteryKnown) {
        out->batteryPowerMw = pianoPowDivRoundSigned(uw, 1000);
    }

    if (s->online && s->inputMeasured && s->inputMv > 0u && s->inputMa > 0u) {
        out->systemPowerInMw = (UINT32)(((UINT64)s->inputMv * (UINT64)s->inputMa + 500u) / 1000u);
    }

    load = (INT32)out->systemPowerInMw - out->batteryPowerMw;
    if (out->batteryKnown && load > 0 &&
        (out->systemPowerInMw > 0u || (s->sourceKnown && !s->online))) {
        out->showSystemLoad = (BOOL)1;
        out->systemLoadMw = (UINT32)load;
    }

    if (s->online && out->systemPowerInMw == 0u && s->contractMv > 0u && s->contractMa > 0u) {
        out->showContract = (BOOL)1;
    }

    if (s->online && out->systemPowerInMw > 0u) {
        out->primarySource = PIANO_POWER_SRC_INPUT;
        out->primaryMw = (INT32)out->systemPowerInMw;
    } else if (s->sourceKnown && !s->online && out->showSystemLoad) {
        out->primarySource = PIANO_POWER_SRC_LOAD;
        out->primaryMw = (INT32)out->systemLoadMw;
    } else if (out->batteryKnown) {
        out->primarySource = PIANO_POWER_SRC_NET;
        out->primaryMw = out->batteryPowerMw;
    }
}

static inline BOOL pianoPowerSnapshotConsistent(UINT64 genBefore, UINT64 genAfter,
                                                BOOL valid, UINT64 sampleContinuousUs,
                                                UINT64 nowContinuousUs, UINT64 resumeUs,
                                                UINT64 maxAgeUs)
{
    if (!valid || genBefore != genAfter) {
        return (BOOL)0;
    }
    if (sampleContinuousUs < resumeUs) {
        return (BOOL)0;
    }
    return pianoTimeIsFresh(sampleContinuousUs, nowContinuousUs, maxAgeUs);
}

/* ==========================================================================================
 * Lightweight fixed-struct SeqLock telemetry slot (replaces the retired L0 string-table bus)
 *
 * One statically allocated slot in .bss: fixed fields only, zero heap, zero string-table
 * matching.  Writers serialise through a 1-byte TAS spinlock and publish an odd/even
 * sequence number with RELEASE stores; readers retry a bounded number of times and accept
 * a snapshot only when the sequence is unchanged across the copy.  A torn read returns
 * FALSE rather than a half-updated snapshot.
 *
 * Truthfulness: pianoTelemetryFormatObserveKv() omits every optional key whose has* flag
 * is FALSE (temp.*, freq.gpu_khz), omits batt.pack0_* / batt.pack1_* when the pack is
 * invalid, and omits power.input_{mv,ma} when the input is not measured.
 * ========================================================================================== */
#define PIANO_TELEMETRY_ID_MAX ((UINT32)16u)

typedef struct PianoTelemetrySnapshot {
    UINT32           seq;                 /* even = stable, odd = write in progress */
    CHAR8            board[PIANO_TELEMETRY_ID_MAX];
    CHAR8            soc[PIANO_TELEMETRY_ID_MAX];
    UINT32           cpuCount;
    BOOL             identityValid;
    BOOL             hasEaccTemp;
    INT32            tempEaccMc;
    BOOL             hasPaccTemp;
    INT32            tempPaccMc;
    BOOL             hasGpuTemp;
    INT32            tempGpuMc;
    BOOL             hasBattTemp;
    INT32            tempBattMc;
    BOOL             hasGpuFreq;
    UINT32           freqGpuKhz;
    UINT32           darkIdleMask;
    PianoPowerSample power;
    UINT64           updatedContinuousUs;
} PianoTelemetrySnapshot;

/* Clear the slot (identity, thermal, GPU frequency, dark-idle mask and power sample). */
VOID pianoTelemetryReset(VOID);
/* Set board/soc identity strings (bounded to PIANO_TELEMETRY_ID_MAX - 1 chars) and CPU count.
 * identityValid is TRUE only when both strings are non-NULL and non-empty. */
VOID pianoTelemetryInitIdentity(const CHAR8 *board, const CHAR8 *soc, UINT32 cpuCount);
/* Publish all four thermal channels at once; has* FALSE clears the channel and its value. */
VOID pianoTelemetryPublishThermal(INT32 eaccMc, BOOL hasEacc, INT32 paccMc, BOOL hasPacc,
                                  INT32 gpuMc, BOOL hasGpu, INT32 battMc, BOOL hasBatt,
                                  UINT64 nowContinuousUs);
VOID pianoTelemetryPublishGpuFreq(UINT32 freqGpuKhz, BOOL valid, UINT64 nowContinuousUs);
VOID pianoTelemetryPublishDarkIdle(UINT32 darkIdleMask, UINT64 nowContinuousUs);
/* Copy the power sample (NULL clears it to all-zero / unknown). */
VOID pianoTelemetryPublishPower(const PianoPowerSample *sample, UINT64 nowContinuousUs);
/* Bounded-retry lock-free read.  Returns FALSE for out == NULL or if no stable snapshot
 * could be read; on FALSE *out (when non-NULL) is zeroed. */
BOOL pianoTelemetryReadSnapshot(PianoTelemetrySnapshot *out);
/* Format the snapshot as `key=value\n` lines in the exact schema parsed by
 * userland/piano-top/piano-top.c.  Writes a NUL-terminated string and returns the number
 * of bytes written (excluding the NUL).  *outOverflow is set TRUE when cap is too small
 * (or outBuf == NULL / cap == 0); the output is always NUL-terminated when cap > 0. */
UINT32 pianoTelemetryFormatObserveKv(CHAR8 *outBuf, UINT32 cap, BOOL *outOverflow);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_POWER_TELEMETRY_CONTRACT_H */
