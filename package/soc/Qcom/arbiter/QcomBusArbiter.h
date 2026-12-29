/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomBusArbiter.h — Layer 1 shared bus/resource arbitration for SM8750 (piano).
 *
 * Single owner of cross-driver concurrency primitives so L3/L4 drivers never need to
 * borrow lock words from an unrelated device driver (e.g. the GPU kext):
 *   - SPMI v7 lock (default 20 ms bounded takeover) + serialized ReadStable wrapper;
 *   - SCM yielding SiP lock (default 30 s bounded takeover);
 *   - RPMh DRV-2 lock + singleton QcomRpmhPool (never reuses poisoned timed-out TCS);
 *   - GCC shared vote lock (0x52008 RMW);
 *   - Apps SMMU lock + piano UFS SID 0x60 bank 0/1 allowance helper;
 *   - Multimedia vote aggregator (mxc/mmcx/mm1 max across 16 client slots);
 *   - WCN7860 6-rail ref-counted client mask (0->1 power-on, 1->0 power-off).
 *
 * Pure C ABI, zero heap allocation, zero static constructors, zero IOKit/XNU headers.
 */
#pragma once
#ifndef QCOM_BUS_ARBITER_H
#define QCOM_BUS_ARBITER_H

#include "types.h"
#include "../QcomSocConfig.h"
#include "../rpmh/QcomRpmh.h"
#include "../spmi/QcomSpmiV7.h"
#include "../clk/QcomClk.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_ARBITER_TAG(a, b, c, d) \
    (((UINT32)(UINT8)(a) << 24) | ((UINT32)(UINT8)(b) << 16) | \
     ((UINT32)(UINT8)(c) << 8)  |  (UINT32)(UINT8)(d))

#define QCOM_ARBITER_UFS_SID           ((UINT16)0x60u)
#define QCOM_ARBITER_UFS_BANK_0        ((UINT32)0u)
#define QCOM_ARBITER_UFS_BANK_1        ((UINT32)1u)

#define QCOM_MM_VOTE_MAX_CLIENTS       ((UINT32)16u)
#define QCOM_WCN_MAX_CLIENTS           ((UINT32)8u)
#define QCOM_WCN_CLIENT_WIFI           ((UINT32)0u)
#define QCOM_WCN_CLIENT_BT             ((UINT32)1u)

/* Default bounded-takeover windows at 19.2 MHz CNTVCT_EL0. */
#define QCOM_ARBITER_SPMI_TAKEOVER_TICKS  ((UINT64)384000ULL)      /* 20 ms */
#define QCOM_ARBITER_SCM_TAKEOVER_TICKS   ((UINT64)576000000ULL)   /* 30 s  */

typedef UINT64 (*QcomArbiterNowTicksFn)(VOID *ctx);
typedef VOID   (*QcomArbiterDelayFn)(VOID *ctx, UINT32 microseconds);

typedef struct QcomArbiterLock {
    UINT32 ownerTag;      /* 0 = free; non-zero = 4-char owner tag */
    UINT64 acquiredTick;
    UINT32 acquires;
    UINT32 contentions;
    UINT32 takeovers;
} QcomArbiterLock;

typedef struct QcomMmVoteSlot {
    BOOL   active;
    UINT32 mxcCorner;
    UINT32 mmcxCorner;
    UINT32 mm1BwLevel;
} QcomMmVoteSlot;

typedef struct QcomMmVotes {
    QcomArbiterLock lock;
    QcomMmVoteSlot  slots[QCOM_MM_VOTE_MAX_CLIENTS];
} QcomMmVotes;

typedef struct QcomWcnRails {
    UINT32 activeMask;
} QcomWcnRails;

typedef struct QcomBusArbiter {
    QcomArbiterLock spmiLock;
    QcomArbiterLock scmLock;
    QcomArbiterLock rpmhLock;
    QcomArbiterLock gccVoteLock;
    QcomArbiterLock smmuLock;
    QcomRpmhPool    rpmhPool;
    QcomMmVotes     mmVotes;
    QcomWcnRails    wcn;
    BOOL            rpmhPoolInitialized;
} QcomBusArbiter;

/* ---- generic lock primitives ------------------------------------------------------------ */
VOID  qcomArbiterLockInit(QcomArbiterLock *lock);
BOOL  qcomArbiterTryLock(QcomArbiterLock *lock, UINT32 ownerTag, UINT64 nowTick);
INT32 qcomArbiterLockAcquire(QcomArbiterLock *lock, UINT32 ownerTag,
                             QcomArbiterNowTicksFn nowTicks, QcomArbiterDelayFn delayFn,
                             VOID *ioCtx, UINT64 timeoutTicks, UINT64 takeoverTicks);
BOOL  qcomArbiterLockRelease(QcomArbiterLock *lock, UINT32 ownerTag);

/* ---- singleton & reset ------------------------------------------------------------------ */
QcomBusArbiter *qcomBusArbiterGlobal(VOID);
VOID            qcomBusArbiterReset(QcomBusArbiter *arb);

/* ---- serialized bus operations ---------------------------------------------------------- */
INT32 qcomArbiterSpmiReadStable(QcomBusArbiter *arb, const QcomSpmiIo *spmi, UINT32 bus,
                                UINT16 ppid, UINT8 reg, UINT8 *dst, UINT32 len,
                                UINT32 tries, UINT32 *outStatus, UINT32 ownerTag,
                                QcomArbiterNowTicksFn nowTicks, QcomArbiterDelayFn delayFn,
                                UINT64 timeoutTicks, UINT64 takeoverTicks);

INT32 qcomArbiterRpmhSend(QcomBusArbiter *arb, const QcomRegIo *io, UINT32 rscBase,
                          const QcomRpmhTcsLayout *layout, const QcomRpmhCmd *cmds,
                          UINT32 count, UINT32 timeoutUs, UINT32 pollUs,
                          QcomRpmhResult *out, UINT32 ownerTag,
                          QcomArbiterNowTicksFn nowTicks, QcomArbiterDelayFn delayFn,
                          UINT64 lockTimeoutTicks, UINT64 takeoverTicks);

INT32 qcomArbiterGccVoteSet(QcomBusArbiter *arb, const QcomRegIo *io, UINT32 voteRegOff,
                            UINT32 bits, UINT32 *outReadback, UINT32 ownerTag,
                            QcomArbiterNowTicksFn nowTicks, QcomArbiterDelayFn delayFn,
                            UINT64 timeoutTicks, UINT64 takeoverTicks);

/* ---- Apps SMMU piano UFS quirk helper --------------------------------------------------- */
BOOL qcomArbiterUfsBankAllowed(UINT16 sid, UINT32 bankIndex);

/* ---- Multimedia RPMh vote aggregator ---------------------------------------------------- */
INT32 qcomArbiterMmVoteSet(QcomBusArbiter *arb, UINT32 clientId,
                           UINT32 mxcCorner, UINT32 mmcxCorner, UINT32 mm1BwLevel);
INT32 qcomArbiterMmVoteClear(QcomBusArbiter *arb, UINT32 clientId);
INT32 qcomArbiterMmVoteResolved(const QcomBusArbiter *arb,
                                UINT32 *outMxc, UINT32 *outMmcx, UINT32 *outMm1);

/* ---- WCN7860 rail ref-count mask -------------------------------------------------------- */
INT32 qcomArbiterWcnAcquire(QcomBusArbiter *arb, UINT32 clientId, BOOL *outNeedPowerOn);
INT32 qcomArbiterWcnRelease(QcomBusArbiter *arb, UINT32 clientId, BOOL *outNeedPowerOff);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_BUS_ARBITER_H */
