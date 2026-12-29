/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UfsAsyncEngine.h — freestanding UFS 4.0 async submission/completion engine (L3 UfsStorage).
 *
 * Invariants carried over from the native UFS bring-up:
 *   STORAGE-001: 256-PRDT zero-copy geometry (kUcdStride 8192 / kDataOffset 12288),
 *                ufsBatchChunkBlocks() batching thresholds, Auto-Hibern8 (IS 0x60)
 *                detection, and the cache-then-FUA write policy (new-page writes never
 *                set FUA; a flush runs SYNCHRONIZE CACHE(10) for the whole LUN first).
 *   STORAGE-002: completion snapshots the callback and its context BEFORE the slot is
 *                given back to the pool; a callback that synchronously re-allocates the
 *                just-freed slot and overwrites its cb/ctx cannot redirect or lose the
 *                in-flight delivery.
 *
 * Zero heap, zero libc/STL headers, zero static constructors: all state is caller-owned
 * or zero-initialized .bss. Only "types.h" is included.
 */
#pragma once
#ifndef PIANO_UFS_ASYNC_ENGINE_H
#define PIANO_UFS_ASYNC_ENGINE_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

namespace piano {
namespace ufs {

/* ---------------------------------------------------------------------------------------
 * STORAGE-001: 256-PRDT transfer-descriptor geometry (4 KiB sectors).
 * --------------------------------------------------------------------------------------- */
inline constexpr UINT32 kMaxPrds = 256u;
inline constexpr UINT32 kUcdStride = 8192u;
inline constexpr UINT32 kDataOffset = 12288u;
inline constexpr UINT32 kUtrdSize = 32u;
inline constexpr UINT32 kPrdtOffset = 512u;
inline constexpr UINT32 kPrdEntrySize = 16u;
inline constexpr UINT32 kSectorBytes = 4096u;
inline constexpr UINT32 kXferMaxBytes = 1u << 20; /* 1 MiB per command */
inline constexpr UINT32 kXferMaxBlocks = kXferMaxBytes / kSectorBytes; /* 256 */

static_assert(kPrdtOffset + kMaxPrds * kPrdEntrySize <= kUcdStride,
              "PRDT table exceeds the UCD stride");
static_assert(kDataOffset >= kUcdStride, "data area overlaps the UCD");
static_assert(kUcdStride % 4096u == 0u && kDataOffset % 4096u == 0u,
              "UCD and data offsets must be 4 KiB aligned");
static_assert(kPrdtOffset % 16u == 0u && kUtrdSize % 32u == 0u,
              "PRDT entry and UTRD alignment");
static_assert(kXferMaxBlocks == kMaxPrds, "1 MiB needs exactly kMaxPrds 4 KiB PRDs");

/* 32-slot controller: slots 0..30 are the normal data pool, slot 31 is the recovery slot. */
inline constexpr UINT32 kMaxSlots = 32u;
inline constexpr UINT32 kMaxEntries = 32u;
inline constexpr UINT32 kDataSlotCount = 31u;
inline constexpr UINT32 kRecoverySlot = 31u;

/* ---------------------------------------------------------------------------------------
 * Interrupt status bits (UFSHCI IS) and the Auto-Hibern8 error detector.
 * --------------------------------------------------------------------------------------- */
inline constexpr UINT32 kUfsIrqUtrcs = 0x1u;    /* UTP Transfer Request Completion Status */
inline constexpr UINT32 kUfsIrqHibern8 = 0x60u; /* UHXS (bit 5) | UHES (bit 6) */
inline constexpr UINT32 kUfsIrqFatal = 0x71880u;
inline constexpr UINT32 kUfsIrqEnableMask = kUfsIrqUtrcs | kUfsIrqFatal;

/* Unexpected UHES/UHXS with auto-hibernate active and no manual DME_HIBERNATE_ENTER/EXIT
 * UIC command running indicates an Auto-Hibern8 error. */
inline BOOL ufsAutoHibern8Error(UINT32 is, BOOL autoHibern8, BOOL manualHibern8)
{
    return (autoHibern8 && !manualHibern8 && (is & kUfsIrqHibern8) != 0u) ? (BOOL)1 : (BOOL)0;
}

/* ---------------------------------------------------------------------------------------
 * Batch chunk size in 4 KiB blocks (STORAGE-001):
 *   <= 256 blocks (<= 1 MiB)  -> one slot, returns blockCount (0 for 0);
 *   257..1024 blocks          -> 128-block (512 KiB) chunks;
 *   > 1024 blocks             -> 256-block (1 MiB) chunks.
 * --------------------------------------------------------------------------------------- */
inline constexpr UINT32 ufsBatchChunkBlocks(UINT32 blockCount)
{
    return (blockCount == 0u) ? 0u :
           (blockCount <= 256u) ? blockCount :
           (blockCount <= 1024u) ? 128u : 256u;
}

/* ---------------------------------------------------------------------------------------
 * Cache-then-FUA write policy (STORAGE-001).
 * --------------------------------------------------------------------------------------- */
inline constexpr UINT8 kUfsScsiRead10 = 0x28u;
inline constexpr UINT8 kUfsScsiWrite10 = 0x2Au;
inline constexpr UINT8 kUfsScsiSynchronizeCache10 = 0x35u;
inline constexpr UINT8 kUfsCdbFuaBit = 0x08u;

struct UfsWritePolicy {
    BOOL fua;
    BOOL syncCacheFirst;
};

/* New-page/bulk writes never set FUA. A flush issues SYNCHRONIZE CACHE(10) for the whole
 * LUN first and only then the FUA write. */
inline UfsWritePolicy ufsWritePolicy(BOOL isFlush)
{
    UfsWritePolicy p;
    p.fua = isFlush ? (BOOL)1 : (BOOL)0;
    p.syncCacheFirst = isFlush ? (BOOL)1 : (BOOL)0;
    return p;
}

inline VOID ufsBuildSyncCache10Cdb(UINT8 cdb[10])
{
    for (UINT32 i = 0u; i < 10u; ++i) {
        cdb[i] = 0u;
    }
    cdb[0] = kUfsScsiSynchronizeCache10;
}

inline VOID ufsBuildRw10Cdb(UINT8 cdb[10], BOOL write, BOOL fua, UINT32 lba, UINT32 blocks)
{
    for (UINT32 i = 0u; i < 10u; ++i) {
        cdb[i] = 0u;
    }
    cdb[0] = write ? kUfsScsiWrite10 : kUfsScsiRead10;
    cdb[1] = (write && fua) ? kUfsCdbFuaBit : 0u;
    cdb[2] = (UINT8)(lba >> 24);
    cdb[3] = (UINT8)(lba >> 16);
    cdb[4] = (UINT8)(lba >> 8);
    cdb[5] = (UINT8)lba;
    cdb[7] = (UINT8)(blocks >> 8);
    cdb[8] = (UINT8)blocks;
}

/* ---------------------------------------------------------------------------------------
 * Async completion status values.
 * --------------------------------------------------------------------------------------- */
inline constexpr INT32 kUfsAsyncOk = 0;
inline constexpr INT32 kUfsAsyncIoError = -1;
inline constexpr INT32 kUfsAsyncTimeout = -2;
inline constexpr INT32 kUfsAsyncFatal = -3;
inline constexpr UINT32 kUfsOcsInvalid = 0x0Fu;

using UfsAsyncCallback = VOID (*)(VOID *ctx, INT32 status, UINT32 ocs, BOOL live);

/* ---------------------------------------------------------------------------------------
 * 31+1 slot pool.
 *
 * On a 32-slot controller slots 0..30 are the normal data pool and slot 31 is reserved
 * for the error handler's own commands, so recovery can run while every data slot is
 * held. Counts 1..32 are handled: for count > 1 the last slot is the recovery slot; for
 * count == 1 the single slot doubles as the recovery slot.
 * --------------------------------------------------------------------------------------- */
struct UfsSlotPool {
    UINT32 count;
    UINT32 recoverySlot;
    UINT32 poolMask; /* bits of the normal data pool */
    UINT32 freeMask; /* currently free normal data slots */
    UINT32 busy;
    UINT32 peak;
    UINT64 waits; /* refused normal allocations (held or exhausted) */
    BOOL recoveryHeld;

    VOID init(UINT32 slotCount)
    {
        UINT32 n = slotCount;
        if (n < 1u) {
            n = 1u;
        }
        if (n > kMaxSlots) {
            n = kMaxSlots;
        }
        count = n;
        recoverySlot = (n > 1u) ? (n - 1u) : 0u;
        poolMask = (n > 1u) ? ((1u << (n - 1u)) - 1u) : 1u;
        freeMask = poolMask;
        busy = 0u;
        peak = 0u;
        waits = 0u;
        recoveryHeld = FALSE;
    }

    UINT32 totalCount() const { return count; }
    UINT32 poolCount() const { return (count > 1u) ? (count - 1u) : 1u; }
    BOOL isIdle() const
    {
        return (freeMask == poolMask && busy == 0u && !recoveryHeld) ? (BOOL)1 : (BOOL)0;
    }
    UINT32 freeCount() const { return (UINT32)__builtin_popcount(freeMask); }
    BOOL isRecoverySlot(UINT32 slot) const
    {
        return (count > 1u && slot == recoverySlot) ? (BOOL)1 : (BOOL)0;
    }

    /* Non-blocking allocation from the normal pool. Returns -1 when held or exhausted;
     * the recovery slot is never handed out here. */
    INT32 tryAlloc(BOOL held = FALSE)
    {
        if (held || freeMask == 0u) {
            ++waits;
            return -1;
        }
        const UINT32 idx = (UINT32)__builtin_ctz(freeMask);
        freeMask &= ~(1u << idx);
        ++busy;
        if (busy > peak) {
            peak = busy;
        }
        return (INT32)idx;
    }

    /* Atomic all-or-nothing batch allocation of `wanted` normal slots. */
    BOOL tryAllocBatch(UINT32 wanted, UINT32 *outSlots, BOOL held = FALSE)
    {
        if (held || wanted == 0u || outSlots == 0 || wanted > poolCount() ||
            freeCount() < wanted) {
            return (BOOL)0;
        }
        for (UINT32 i = 0u; i < wanted; ++i) {
            const UINT32 idx = (UINT32)__builtin_ctz(freeMask);
            freeMask &= ~(1u << idx);
            outSlots[i] = idx;
        }
        busy += wanted;
        if (busy > peak) {
            peak = busy;
        }
        return (BOOL)1;
    }

    /* Give a normal data slot back. The recovery slot is refused here (use giveRecovery). */
    BOOL give(UINT32 slot)
    {
        if (slot >= count) {
            return (BOOL)0;
        }
        const UINT32 bit = 1u << slot;
        if ((poolMask & bit) == 0u || (freeMask & bit) != 0u) {
            return (BOOL)0;
        }
        freeMask |= bit;
        if (busy > 0u) {
            --busy;
        }
        return (BOOL)1;
    }

    /* Reserve the recovery slot for the error handler. */
    INT32 tryTakeRecovery()
    {
        if (count > 1u) {
            if (recoveryHeld) {
                return -1;
            }
            recoveryHeld = TRUE;
            return (INT32)recoverySlot;
        }
        return tryAlloc(FALSE);
    }

    BOOL giveRecovery()
    {
        if (count > 1u) {
            if (!recoveryHeld) {
                return (BOOL)0;
            }
            recoveryHeld = FALSE;
            return (BOOL)1;
        }
        return give(0u);
    }
};

/* Per-slot in-flight metadata. */
struct UfsSlotState {
    UfsAsyncCallback cb;
    VOID *ctx;
    UINT32 entry;
    UINT32 requeues;
    UINT64 submitTick;
    UINT64 deadline;
    BOOL active;
    BOOL held;
};

/* ---------------------------------------------------------------------------------------
 * UfsAsyncEngine — owns the 31+1 pool and per-slot metadata.
 *
 * All members are plain zero-initializable values (no constructors, no default member
 * initializers): a static instance lands in .bss with no static constructor, and callers
 * call init()/reset() before use.
 * --------------------------------------------------------------------------------------- */
class UfsAsyncEngine {
public:
    VOID init(UINT32 slotCount);
    VOID reset();

    UfsSlotPool &pool() { return pool_; }
    const UfsSlotPool &pool() const { return pool_; }
    UINT32 slotCount() const { return pool_.count; }
    UINT32 activeCount() const { return activeCount_; }
    UINT32 completedCount() const { return completedCount_; }
    BOOL slotActive(UINT32 slot) const;
    const UfsSlotState *slotState(UINT32 slot) const;
    UINT32 outstandingMask() const;

    /* Submit on the next free normal data slot; returns the slot or -1. */
    INT32 submit(UfsAsyncCallback cb, VOID *ctx, UINT32 entry, UINT64 nowTick,
                 UINT64 timeoutTicks);
    /* Submit on a caller-held normal slot (from pool().tryAlloc/tryAllocBatch). */
    BOOL submitHeldSlot(UINT32 slot, UfsAsyncCallback cb, VOID *ctx, UINT32 entry,
                        UINT64 nowTick, UINT64 timeoutTicks);
    /* Submit on the reserved recovery slot (the error handler's own command). */
    INT32 submitRecovery(UfsAsyncCallback cb, VOID *ctx, UINT32 entry, UINT64 nowTick,
                         UINT64 timeoutTicks);

    /* STORAGE-002 completion: snapshot cb+ctx BEFORE giving the slot back, then invoke
     * the snapshot. Returns FALSE when the slot was not active. */
    BOOL complete(UINT32 slot, INT32 status, UINT32 ocs, BOOL live);
    /* Complete every active slot whose entry bit is set in doneMask (the doorbell bits
     * the controller already cleared). Returns the number of slots completed. */
    UINT32 completeMask(UINT32 doneMask, INT32 status, UINT32 ocs, BOOL live);

private:
    BOOL fillSlot(UINT32 slot, UfsAsyncCallback cb, VOID *ctx, UINT32 entry, UINT64 nowTick,
                  UINT64 timeoutTicks);

    UfsSlotPool pool_;
    UfsSlotState slots_[kMaxSlots];
    INT32 entryToSlot_[kMaxEntries];
    UINT32 activeCount_;
    UINT32 completedCount_;
};

inline VOID UfsAsyncEngine::init(UINT32 slotCount)
{
    pool_.init(slotCount);
    for (UINT32 i = 0u; i < kMaxSlots; ++i) {
        slots_[i].cb = 0;
        slots_[i].ctx = 0;
        slots_[i].entry = 0u;
        slots_[i].requeues = 0u;
        slots_[i].submitTick = 0u;
        slots_[i].deadline = 0u;
        slots_[i].active = FALSE;
        slots_[i].held = FALSE;
    }
    for (UINT32 i = 0u; i < kMaxEntries; ++i) {
        entryToSlot_[i] = -1;
    }
    activeCount_ = 0u;
    completedCount_ = 0u;
}

inline VOID UfsAsyncEngine::reset()
{
    const UINT32 n = pool_.count;
    init((n == 0u) ? kMaxSlots : n);
}

inline BOOL UfsAsyncEngine::slotActive(UINT32 slot) const
{
    return (slot < kMaxSlots && slots_[slot].active) ? (BOOL)1 : (BOOL)0;
}

inline const UfsSlotState *UfsAsyncEngine::slotState(UINT32 slot) const
{
    return (slot < kMaxSlots) ? &slots_[slot] : 0;
}

inline UINT32 UfsAsyncEngine::outstandingMask() const
{
    UINT32 mask = 0u;
    for (UINT32 e = 0u; e < kMaxEntries; ++e) {
        if (entryToSlot_[e] >= 0) {
            mask |= (1u << e);
        }
    }
    return mask;
}

inline BOOL UfsAsyncEngine::fillSlot(UINT32 slot, UfsAsyncCallback cb, VOID *ctx, UINT32 entry,
                                     UINT64 nowTick, UINT64 timeoutTicks)
{
    if (slot >= kMaxSlots || slot >= pool_.count || cb == 0 || entry >= kMaxEntries) {
        return (BOOL)0;
    }
    if (slots_[slot].active || entryToSlot_[entry] >= 0) {
        return (BOOL)0;
    }
    UfsSlotState *st = &slots_[slot];
    st->cb = cb;
    st->ctx = ctx;
    st->entry = entry;
    st->requeues = 0u;
    st->submitTick = nowTick;
    st->deadline = nowTick + timeoutTicks;
    st->active = TRUE;
    st->held = FALSE;
    entryToSlot_[entry] = (INT32)slot;
    ++activeCount_;
    return (BOOL)1;
}

inline INT32 UfsAsyncEngine::submit(UfsAsyncCallback cb, VOID *ctx, UINT32 entry,
                                    UINT64 nowTick, UINT64 timeoutTicks)
{
    const INT32 slot = pool_.tryAlloc(FALSE);
    if (slot < 0) {
        return -1;
    }
    if (fillSlot((UINT32)slot, cb, ctx, entry, nowTick, timeoutTicks) == (BOOL)0) {
        (VOID)pool_.give((UINT32)slot);
        return -1;
    }
    return slot;
}

inline BOOL UfsAsyncEngine::submitHeldSlot(UINT32 slot, UfsAsyncCallback cb, VOID *ctx,
                                           UINT32 entry, UINT64 nowTick, UINT64 timeoutTicks)
{
    if (slot >= kMaxSlots) {
        return (BOOL)0;
    }
    const UINT32 bit = 1u << slot;
    if (pool_.isRecoverySlot(slot)) {
        if (!pool_.recoveryHeld) {
            return (BOOL)0;
        }
    } else if ((pool_.poolMask & bit) == 0u || (pool_.freeMask & bit) != 0u) {
        return (BOOL)0;
    }
    return fillSlot(slot, cb, ctx, entry, nowTick, timeoutTicks);
}

inline INT32 UfsAsyncEngine::submitRecovery(UfsAsyncCallback cb, VOID *ctx, UINT32 entry,
                                            UINT64 nowTick, UINT64 timeoutTicks)
{
    const INT32 slot = pool_.tryTakeRecovery();
    if (slot < 0) {
        return -1;
    }
    if (fillSlot((UINT32)slot, cb, ctx, entry, nowTick, timeoutTicks) == (BOOL)0) {
        (VOID)pool_.giveRecovery();
        return -1;
    }
    return slot;
}

inline BOOL UfsAsyncEngine::complete(UINT32 slot, INT32 status, UINT32 ocs, BOOL live)
{
    if (slot >= kMaxSlots || !slots_[slot].active) {
        return (BOOL)0;
    }

    /* STORAGE-002: snapshot the callback and its context BEFORE giving the slot back.
     * The callback may synchronously re-allocate this exact slot and overwrite cb/ctx;
     * the in-flight delivery must use only these locals. */
    const UfsAsyncCallback cb = slots_[slot].cb;
    VOID *const ctx = slots_[slot].ctx;
    const UINT32 entry = slots_[slot].entry;

    slots_[slot].cb = 0;
    slots_[slot].ctx = 0;
    slots_[slot].entry = 0u;
    slots_[slot].requeues = 0u;
    slots_[slot].submitTick = 0u;
    slots_[slot].deadline = 0u;
    slots_[slot].active = FALSE;
    slots_[slot].held = FALSE;
    if (entry < kMaxEntries && entryToSlot_[entry] == (INT32)slot) {
        entryToSlot_[entry] = -1;
    }
    if (activeCount_ > 0u) {
        --activeCount_;
    }
    ++completedCount_;

    if (pool_.isRecoverySlot(slot)) {
        (VOID)pool_.giveRecovery();
    } else {
        (VOID)pool_.give(slot);
    }

    /* Deliver from the snapshotted locals only. */
    if (cb != 0) {
        cb(ctx, status, ocs, live);
    }
    return (BOOL)1;
}

inline UINT32 UfsAsyncEngine::completeMask(UINT32 doneMask, INT32 status, UINT32 ocs, BOOL live)
{
    /* Snapshot the pending slots first: callbacks delivered below may synchronously
     * re-submit and reuse entries/slots, but every slot listed here is still active until
     * its own complete() call, so the list stays valid. */
    UINT32 pending[kMaxSlots];
    UINT32 n = 0u;
    for (UINT32 e = 0u; e < kMaxEntries; ++e) {
        if ((doneMask & (1u << e)) == 0u) {
            continue;
        }
        const INT32 s = entryToSlot_[e];
        if (s < 0 || !slots_[s].active) {
            continue;
        }
        pending[n++] = (UINT32)s;
    }
    UINT32 delivered = 0u;
    for (UINT32 i = 0u; i < n; ++i) {
        if (complete(pending[i], status, ocs, live) != (BOOL)0) {
            ++delivered;
        }
    }
    return delivered;
}

} /* namespace ufs */
} /* namespace piano */

#endif /* PIANO_UFS_ASYNC_ENGINE_H */
