/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomBusArbiter.cpp — Layer 1 shared bus/resource arbitration for SM8750 (piano). */
#include "types.h"
#include "QcomBusArbiter.h"

namespace {

/* Zero-initialized .bss singleton: zero static constructors, zero heap. */
QcomBusArbiter gBusArbiter;

VOID ZeroMem(VOID *ptr, UINTN bytes)
{
    UINT8 *p = static_cast<UINT8 *>(ptr);
    for (UINTN i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

VOID EnsureRpmhPool(QcomBusArbiter *arb)
{
    if (!arb->rpmhPoolInitialized) {
        qcomRpmhPoolInit(&arb->rpmhPool, QCOM_SOC_APPS_RSC_ACTIVE_TCS);
        arb->rpmhPoolInitialized = (BOOL)1;
    }
}

} /* namespace */

extern "C" {

VOID qcomArbiterLockInit(QcomArbiterLock *lock)
{
    if (lock == 0) {
        return;
    }
    ZeroMem(lock, sizeof(*lock));
}

BOOL qcomArbiterTryLock(QcomArbiterLock *lock, UINT32 ownerTag, UINT64 nowTick)
{
    if (lock == 0 || ownerTag == 0u) {
        return (BOOL)0;
    }
    UINT32 expected = 0u;
    if (__atomic_compare_exchange_n(&lock->ownerTag, &expected, ownerTag, 0,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        __atomic_store_n(&lock->acquiredTick, nowTick, __ATOMIC_RELEASE);
        __atomic_fetch_add(&lock->acquires, 1u, __ATOMIC_RELAXED);
        return (BOOL)1;
    }
    __atomic_fetch_add(&lock->contentions, 1u, __ATOMIC_RELAXED);
    return (BOOL)0;
}

INT32 qcomArbiterLockAcquire(QcomArbiterLock *lock, UINT32 ownerTag,
                             QcomArbiterNowTicksFn nowTicks, QcomArbiterDelayFn delayFn,
                             VOID *ioCtx, UINT64 timeoutTicks, UINT64 takeoverTicks)
{
    if (lock == 0 || ownerTag == 0u) {
        return QCOM_ERR_ARG;
    }
    const UINT64 startTick = (nowTicks != 0) ? nowTicks(ioCtx) : 0u;
    for (;;) {
        const UINT64 now = (nowTicks != 0) ? nowTicks(ioCtx) : startTick;
        UINT32 expected = 0u;
        if (__atomic_compare_exchange_n(&lock->ownerTag, &expected, ownerTag, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            __atomic_store_n(&lock->acquiredTick, now, __ATOMIC_RELEASE);
            __atomic_fetch_add(&lock->acquires, 1u, __ATOMIC_RELAXED);
            return QCOM_OK;
        }
        __atomic_fetch_add(&lock->contentions, 1u, __ATOMIC_RELAXED);

        /* Bounded stale-owner takeover when caller provides a clock and window. */
        if (nowTicks != 0 && takeoverTicks > 0u && expected != 0u) {
            const UINT64 heldSince = __atomic_load_n(&lock->acquiredTick, __ATOMIC_ACQUIRE);
            if (now >= heldSince && (now - heldSince) >= takeoverTicks) {
                UINT32 stale = expected;
                if (__atomic_compare_exchange_n(&lock->ownerTag, &stale, ownerTag, 0,
                                                __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                    __atomic_store_n(&lock->acquiredTick, now, __ATOMIC_RELEASE);
                    __atomic_fetch_add(&lock->takeovers, 1u, __ATOMIC_RELAXED);
                    __atomic_fetch_add(&lock->acquires, 1u, __ATOMIC_RELAXED);
                    return QCOM_OK;
                }
            }
        }

        if (nowTicks == 0) {
            return QCOM_ERR_TIMEOUT;
        }
        const UINT64 elapsed = (now >= startTick) ? (now - startTick) : 0u;
        if (elapsed >= timeoutTicks) {
            return QCOM_ERR_TIMEOUT;
        }
        if (delayFn != 0) {
            delayFn(ioCtx, 10u);
        }
    }
}

BOOL qcomArbiterLockRelease(QcomArbiterLock *lock, UINT32 ownerTag)
{
    if (lock == 0 || ownerTag == 0u) {
        return (BOOL)0;
    }
    UINT32 expected = ownerTag;
    if (__atomic_compare_exchange_n(&lock->ownerTag, &expected, 0u, 0,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
        return (BOOL)1;
    }
    return (BOOL)0;
}

QcomBusArbiter *qcomBusArbiterGlobal(VOID)
{
    EnsureRpmhPool(&gBusArbiter);
    return &gBusArbiter;
}

VOID qcomBusArbiterReset(QcomBusArbiter *arb)
{
    if (arb == 0) {
        return;
    }
    ZeroMem(arb, sizeof(*arb));
    qcomRpmhPoolInit(&arb->rpmhPool, QCOM_SOC_APPS_RSC_ACTIVE_TCS);
    arb->rpmhPoolInitialized = (BOOL)1;
}

INT32 qcomArbiterSpmiReadStable(QcomBusArbiter *arb, const QcomSpmiIo *spmi, UINT32 bus,
                                UINT16 ppid, UINT8 reg, UINT8 *dst, UINT32 len,
                                UINT32 tries, UINT32 *outStatus, UINT32 ownerTag,
                                QcomArbiterNowTicksFn nowTicks, QcomArbiterDelayFn delayFn,
                                UINT64 timeoutTicks, UINT64 takeoverTicks)
{
    if (arb == 0 || spmi == 0 || dst == 0 || len == 0u) {
        return QCOM_ERR_ARG;
    }
    INT32 rc = qcomArbiterLockAcquire(&arb->spmiLock, ownerTag, nowTicks, delayFn,
                                      spmi->ctx, timeoutTicks, takeoverTicks);
    if (rc != QCOM_OK) {
        return rc;
    }
    QcomSpmiApid apid;
    ZeroMem(&apid, sizeof(apid));
    rc = qcomSpmiFindPpid(spmi, bus, ppid, &apid);
    if (rc == QCOM_OK && apid.found) {
        rc = qcomSpmiReadStable(spmi, bus, apid.apid, reg, dst, len, tries, outStatus);
    } else if (rc == QCOM_OK) {
        rc = QCOM_ERR_NODEV;
    }
    (VOID)qcomArbiterLockRelease(&arb->spmiLock, ownerTag);
    return rc;
}

INT32 qcomArbiterRpmhSend(QcomBusArbiter *arb, const QcomRegIo *io, UINT32 rscBase,
                          const QcomRpmhTcsLayout *layout, const QcomRpmhCmd *cmds,
                          UINT32 count, UINT32 timeoutUs, UINT32 pollUs,
                          QcomRpmhResult *out, UINT32 ownerTag,
                          QcomArbiterNowTicksFn nowTicks, QcomArbiterDelayFn delayFn,
                          UINT64 lockTimeoutTicks, UINT64 takeoverTicks)
{
    if (arb == 0 || io == 0 || layout == 0 || cmds == 0 || out == 0) {
        return QCOM_ERR_ARG;
    }
    INT32 rc = qcomArbiterLockAcquire(&arb->rpmhLock, ownerTag, nowTicks, delayFn,
                                      io->ctx, lockTimeoutTicks, takeoverTicks);
    if (rc != QCOM_OK) {
        return rc;
    }
    EnsureRpmhPool(arb);
    rc = qcomRpmhSendActive(io, rscBase, layout, &arb->rpmhPool, cmds, count,
                            timeoutUs, pollUs, out);
    (VOID)qcomArbiterLockRelease(&arb->rpmhLock, ownerTag);
    return rc;
}

INT32 qcomArbiterGccVoteSet(QcomBusArbiter *arb, const QcomRegIo *io, UINT32 voteRegOff,
                            UINT32 bits, UINT32 *outReadback, UINT32 ownerTag,
                            QcomArbiterNowTicksFn nowTicks, QcomArbiterDelayFn delayFn,
                            UINT64 timeoutTicks, UINT64 takeoverTicks)
{
    if (arb == 0 || io == 0) {
        return QCOM_ERR_ARG;
    }
    INT32 rc = qcomArbiterLockAcquire(&arb->gccVoteLock, ownerTag, nowTicks, delayFn,
                                      io->ctx, timeoutTicks, takeoverTicks);
    if (rc != QCOM_OK) {
        return rc;
    }
    const BOOL ok = qcomClkGccVoteSet(io, voteRegOff, bits, outReadback);
    (VOID)qcomArbiterLockRelease(&arb->gccVoteLock, ownerTag);
    return ok ? QCOM_OK : QCOM_ERR_IO;
}

BOOL qcomArbiterUfsBankAllowed(UINT16 sid, UINT32 bankIndex)
{
    /* Xiaomi piano bootloader may leave UFS SID 0x60 on bank 1 instead of bank 0. */
    if (sid != QCOM_ARBITER_PIANO_UFS_SID) {
        return (BOOL)0;
    }
    return (bankIndex == QCOM_ARBITER_PIANO_UFS_BANK_0 ||
            bankIndex == QCOM_ARBITER_PIANO_UFS_BANK_1) ? (BOOL)1 : (BOOL)0;
}

INT32 qcomArbiterMmVoteSet(QcomBusArbiter *arb, UINT32 clientId,
                           UINT32 mxcCorner, UINT32 mmcxCorner, UINT32 mm1BwLevel)
{
    if (arb == 0 || clientId >= QCOM_MM_VOTE_MAX_CLIENTS) {
        return QCOM_ERR_RANGE;
    }
    const UINT32 tag = QCOM_ARBITER_TAG('M', 'M', 'V', 'S');
    if (qcomArbiterLockAcquire(&arb->mmVotes.lock, tag, 0, 0, 0, 0u, 0u) != QCOM_OK) {
        return QCOM_ERR_BUSY;
    }
    arb->mmVotes.slots[clientId].active = (BOOL)1;
    arb->mmVotes.slots[clientId].mxcCorner = mxcCorner;
    arb->mmVotes.slots[clientId].mmcxCorner = mmcxCorner;
    arb->mmVotes.slots[clientId].mm1BwLevel = mm1BwLevel;
    (VOID)qcomArbiterLockRelease(&arb->mmVotes.lock, tag);
    return QCOM_OK;
}

INT32 qcomArbiterMmVoteClear(QcomBusArbiter *arb, UINT32 clientId)
{
    if (arb == 0 || clientId >= QCOM_MM_VOTE_MAX_CLIENTS) {
        return QCOM_ERR_RANGE;
    }
    const UINT32 tag = QCOM_ARBITER_TAG('M', 'M', 'V', 'C');
    if (qcomArbiterLockAcquire(&arb->mmVotes.lock, tag, 0, 0, 0, 0u, 0u) != QCOM_OK) {
        return QCOM_ERR_BUSY;
    }
    arb->mmVotes.slots[clientId].active = (BOOL)0;
    arb->mmVotes.slots[clientId].mxcCorner = 0u;
    arb->mmVotes.slots[clientId].mmcxCorner = 0u;
    arb->mmVotes.slots[clientId].mm1BwLevel = 0u;
    (VOID)qcomArbiterLockRelease(&arb->mmVotes.lock, tag);
    return QCOM_OK;
}

INT32 qcomArbiterMmVoteResolved(const QcomBusArbiter *arb,
                                UINT32 *outMxc, UINT32 *outMmcx, UINT32 *outMm1)
{
    if (arb == 0 || outMxc == 0 || outMmcx == 0 || outMm1 == 0) {
        return QCOM_ERR_ARG;
    }
    UINT32 mxc = 0u;
    UINT32 mmcx = 0u;
    UINT32 mm1 = 0u;
    for (UINT32 i = 0u; i < QCOM_MM_VOTE_MAX_CLIENTS; ++i) {
        const QcomMmVoteSlot *s = &arb->mmVotes.slots[i];
        if (!s->active) {
            continue;
        }
        if (s->mxcCorner > mxc) {
            mxc = s->mxcCorner;
        }
        if (s->mmcxCorner > mmcx) {
            mmcx = s->mmcxCorner;
        }
        if (s->mm1BwLevel > mm1) {
            mm1 = s->mm1BwLevel;
        }
    }
    *outMxc = mxc;
    *outMmcx = mmcx;
    *outMm1 = mm1;
    return QCOM_OK;
}

INT32 qcomArbiterWcnAcquire(QcomBusArbiter *arb, UINT32 clientId, BOOL *outNeedPowerOn)
{
    if (arb == 0 || outNeedPowerOn == 0 || clientId >= QCOM_WCN_MAX_CLIENTS) {
        return QCOM_ERR_ARG;
    }
    const UINT32 bit = (UINT32)1u << clientId;
    const UINT32 prev = __atomic_fetch_or(&arb->wcn.activeMask, bit, __ATOMIC_ACQ_REL);
    *outNeedPowerOn = (prev == 0u) ? (BOOL)1 : (BOOL)0;
    return QCOM_OK;
}

INT32 qcomArbiterWcnRelease(QcomBusArbiter *arb, UINT32 clientId, BOOL *outNeedPowerOff)
{
    if (arb == 0 || outNeedPowerOff == 0 || clientId >= QCOM_WCN_MAX_CLIENTS) {
        return QCOM_ERR_ARG;
    }
    const UINT32 bit = (UINT32)1u << clientId;
    const UINT32 prev = __atomic_fetch_and(&arb->wcn.activeMask, ~bit, __ATOMIC_ACQ_REL);
    const UINT32 after = prev & ~bit;
    *outNeedPowerOff = ((prev & bit) != 0u && after == 0u) ? (BOOL)1 : (BOOL)0;
    return QCOM_OK;
}

} /* extern "C" */
