/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TimeContract.h — awake vs sleep-safe clock domains and exec-context rules (L2.5). */
#pragma once
#ifndef CORE_CONTRACTS_TIME_CONTRACT_H
#define CORE_CONTRACTS_TIME_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TimeDomain {
    TIME_DOMAIN_ABSOLUTE_AWAKE       = 0, /* pauses across suspend */
    TIME_DOMAIN_CONTINUOUS_SLEEP_SAFE = 1, /* advances across suspend; required for sensor/ADC freshness */
} TimeDomain;

typedef enum ExecContext {
    EXEC_CTX_NORMAL = 0,
    EXEC_CTX_IRQ    = 1,
    EXEC_CTX_PANIC  = 2,
} ExecContext;

static inline BOOL timeContractIsFresh(UINT64 sampleContinuousUs, UINT64 nowContinuousUs,
                                    UINT64 maxAgeUs)
{
    if (nowContinuousUs < sampleContinuousUs) {
        return (BOOL)0; /* reject future/corrupt timestamp */
    }
    return ((nowContinuousUs - sampleContinuousUs) <= maxAgeUs) ? (BOOL)1 : (BOOL)0;
}

static inline BOOL execCtxMayBlock(ExecContext ctx)
{
    return (ctx == EXEC_CTX_NORMAL) ? (BOOL)1 : (BOOL)0;
}

static inline BOOL execCtxMayAlloc(ExecContext ctx)
{
    return (ctx == EXEC_CTX_NORMAL) ? (BOOL)1 : (BOOL)0;
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_TIME_CONTRACT_H */
