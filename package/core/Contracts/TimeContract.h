/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TimeContract.h — awake vs sleep-safe clock domains and exec-context rules (L2.5). */
#pragma once
#ifndef PIANO_TIME_CONTRACT_H
#define PIANO_TIME_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PianoTimeDomain {
    PIANO_TIME_ABSOLUTE_AWAKE       = 0, /* pauses across suspend */
    PIANO_TIME_CONTINUOUS_SLEEP_SAFE = 1, /* advances across suspend; required for sensor/ADC freshness */
} PianoTimeDomain;

typedef enum PianoExecContext {
    PIANO_CTX_NORMAL = 0,
    PIANO_CTX_IRQ    = 1,
    PIANO_CTX_PANIC  = 2,
} PianoExecContext;

static inline BOOL pianoTimeIsFresh(UINT64 sampleContinuousUs, UINT64 nowContinuousUs,
                                    UINT64 maxAgeUs)
{
    if (nowContinuousUs < sampleContinuousUs) {
        return (BOOL)0; /* reject future/corrupt timestamp */
    }
    return ((nowContinuousUs - sampleContinuousUs) <= maxAgeUs) ? (BOOL)1 : (BOOL)0;
}

static inline BOOL pianoExecMayBlock(PianoExecContext ctx)
{
    return (ctx == PIANO_CTX_NORMAL) ? (BOOL)1 : (BOOL)0;
}

static inline BOOL pianoExecMayAlloc(PianoExecContext ctx)
{
    return (ctx == PIANO_CTX_NORMAL) ? (BOOL)1 : (BOOL)0;
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_TIME_CONTRACT_H */
