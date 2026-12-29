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

#ifdef __cplusplus
}
#endif
#endif /* PIANO_POWER_TELEMETRY_CONTRACT_H */
