/*
 * DebugTrace.cpp — lock-free trace ring implementation (L0).
 *
 * Single-writer friendly, multi-writer best effort.  All file-scope state is zero-initialised
 * .bss (no dynamic constructors).  No heap, no XNU headers: the clock comes from PianoTime.
 */
#include "types.h"
#include "debug/DebugTrace.h"
#include "time/PianoTime.h"

#if defined(DEBUGUTIL_HOSTED)
#include <cstdio>
#else
extern "C" int vsnprintf(char *str, size_t size, const char *fmt, va_list ap);
extern "C" int snprintf(char *str, size_t size, const char *fmt, ...);
#endif

UINT32 DebugTrace::enabled = 0u;
UINT32 DebugTrace::nextSeq_ = 0u;
UINT32 DebugTrace::totalRecorded_ = 0u;
UINT32 DebugTrace::dropped_ = 0u;
alignas(64) TraceEvent DebugTrace::slots_[kTraceCapacity] = {};

namespace {

VOID EmitTrace(DebugUtil::OutFn out, VOID *ctx, const CHAR8 *str)
{
    if (out != nullptr) {
        out(ctx, str);
    }
#if defined(DEBUGUTIL_HOSTED)
    else {
        fputs(str, stderr);
    }
#else
    (VOID)ctx;
#endif
}

UINT32 AvailableEvents(UINT32 latest)
{
    return (latest > kTraceCapacity) ? kTraceCapacity : latest;
}

} /* namespace */

VOID DebugTrace::Enable(bool on)
{
    __atomic_store_n(&enabled, on ? 1u : 0u, __ATOMIC_RELEASE);
}

VOID DebugTrace::Clear(VOID)
{
    const TraceEvent zero = {};
    for (UINT32 i = 0u; i < kTraceCapacity; ++i) {
        slots_[i] = zero;
    }
    __atomic_store_n(&nextSeq_, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&totalRecorded_, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&dropped_, 0u, __ATOMIC_RELEASE);
}

UINT64 DebugTrace::NowTicks(VOID)
{
    return pianoTimeNowTicks();
}

UINT64 DebugTrace::TicksFreq(VOID)
{
    return pianoTimeFreq();
}

UINT32 DebugTrace::TicksToUs(UINT64 deltaTicks)
{
    const UINT64 freq = pianoTimeFreq();
    UINT64 us;

    if (freq == 0u) {
        return 0u;
    }
    us = (deltaTicks / freq) * 1000000ull + ((deltaTicks % freq) * 1000000ull) / freq;
    if (us > 0xFFFFFFFFull) {
        us = 0xFFFFFFFFull;
    }
    return static_cast<UINT32>(us);
}

bool DebugTrace::LoadSlot(UINT32 seq, TraceEvent *out)
{
    if (out == nullptr || seq == 0u) {
        return false;
    }
    TraceEvent *slot = &slots_[seq % kTraceCapacity];
    if (__atomic_load_n(&slot->seq, __ATOMIC_ACQUIRE) != seq) {
        return false;
    }
    const TraceEvent copy = *slot;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&slot->seq, __ATOMIC_ACQUIRE) != seq) {
        return false; /* overwritten while we copied: skip the torn record */
    }
    *out = copy;
    return true;
}

UINT32 DebugTrace::LatestSeq(VOID)
{
    return __atomic_load_n(&nextSeq_, __ATOMIC_ACQUIRE);
}

VOID DebugTrace::Record(const TraceRecord &rec)
{
    UINT32 seq;
    UINT32 slotIdx;
    TraceEvent *slot;
    UINT16 flags;

    if (!IsEnabled()) {
        return;
    }

    seq = __atomic_add_fetch(&nextSeq_, 1u, __ATOMIC_RELAXED);
    if (seq == 0u) {
        seq = __atomic_add_fetch(&nextSeq_, 1u, __ATOMIC_RELAXED);
    }
    (VOID)__atomic_add_fetch(&totalRecorded_, 1u, __ATOMIC_RELAXED);

    slotIdx = seq % kTraceCapacity;
    slot = &slots_[slotIdx];

    /* Invalidate the slot first; the final RELEASE store of seq publishes it. */
    __atomic_store_n(&slot->seq, 0u, __ATOMIC_RELEASE);

    slot->ticks   = (rec.ticks != 0u) ? rec.ticks : NowTicks();
    slot->arg0    = rec.arg0;
    slot->durUs   = rec.durUs;
    slot->tid     = 0u;
    slot->pid     = rec.pid;
    slot->eventId = static_cast<UINT16>(rec.eventId & 0xFFFFu);
    flags = static_cast<UINT16>(rec.flags &
                                ~(kTraceFlagIsr | kTraceFlagIrqOff | kTraceFlagPublished));
    slot->flags   = static_cast<UINT16>(flags | kTraceFlagPublished);
    slot->mod     = static_cast<UINT8>(static_cast<UINT32>(rec.mod));
    slot->sub     = rec.sub;
    slot->cpu     = 0u;
    slot->phase   = rec.phase;

    __atomic_store_n(&slot->seq, seq, __ATOMIC_RELEASE);
}

VOID DebugTrace::Record(ModuleTag mod, UINT32 sub, UINT32 eventId, UINT32 durUs, UINT64 arg0)
{
    TraceRecord rec = {};

    rec.mod     = mod;
    rec.sub     = static_cast<UINT8>(sub & 0xFFu);
    rec.eventId = eventId;
    rec.durUs   = durUs;
    rec.arg0    = arg0;
    rec.phase   = kTracePhaseInstant;
    Record(rec);
}

UINT32 DebugTrace::GetTotalCount(VOID)
{
    const UINT32 total = __atomic_load_n(&totalRecorded_, __ATOMIC_RELAXED);
    return (total > kTraceCapacity) ? kTraceCapacity : total;
}

UINT32 DebugTrace::GetTotalRecorded(VOID)
{
    return __atomic_load_n(&totalRecorded_, __ATOMIC_RELAXED);
}

UINT32 DebugTrace::GetDroppedCount(VOID)
{
    return __atomic_load_n(&dropped_, __ATOMIC_RELAXED);
}

UINT32 DebugTrace::GetLostCount(VOID)
{
    const UINT32 total = __atomic_load_n(&totalRecorded_, __ATOMIC_RELAXED);
    const UINT32 retained = (total > kTraceCapacity) ? kTraceCapacity : total;
    return total - retained;
}

UINT32 DebugTrace::Snapshot(TraceEvent *outBuf, UINT32 maxEntries)
{
    UINT32 latest;
    UINT32 available;
    UINT32 first;
    UINT32 count = 0u;

    if (outBuf == nullptr || maxEntries == 0u) {
        return 0u;
    }
    latest = LatestSeq();
    if (latest == 0u) {
        return 0u;
    }
    available = AvailableEvents(latest);
    first = latest - available + 1u;
    for (UINT32 i = 0u; i < available && count < maxEntries; ++i) {
        TraceEvent ev;
        if (LoadSlot(first + i, &ev)) {
            outBuf[count++] = ev;
        }
    }
    return count;
}

VOID DebugTrace::Dump(UINT32 maxEntries, DebugUtil::OutFn out, VOID *ctx)
{
    CHAR8 buf[192];
    UINT32 latest;
    UINT32 available;
    UINT32 first;
    UINT32 dumped = 0u;

    if (maxEntries == 0u) {
        return;
    }
    latest = LatestSeq();
    if (latest == 0u) {
        EmitTrace(out, ctx, "trace: empty\n");
        return;
    }
    available = AvailableEvents(latest);
    first = latest - available + 1u;
    {
        const UINT32 skip = (available > maxEntries) ? (available - maxEntries) : 0u;
        for (UINT32 i = skip; i < available && dumped < maxEntries; ++i) {
            const UINT32 seq = first + i;
            TraceEvent ev;
        int n;

            if (!LoadSlot(seq, &ev)) {
                continue;
            }
            n = snprintf(buf, sizeof(buf),
                         "#%u +%lluus %s::%s ev=0x%x dur=%uus arg=0x%llx phase=%c\n",
                         static_cast<unsigned>(ev.seq),
                         static_cast<unsigned long long>(pianoTimeTicksToUs(ev.ticks, TicksFreq())),
                         DebugUtil::ModuleName(static_cast<ModuleTag>(ev.mod)),
                         DebugUtil::SubName(static_cast<ModuleTag>(ev.mod), ev.sub),
                         static_cast<unsigned>(ev.eventId), static_cast<unsigned>(ev.durUs),
                         static_cast<unsigned long long>(ev.arg0),
                         static_cast<CHAR8>(ev.phase));
            if (n > 0) {
                buf[sizeof(buf) - 1u] = '\0';
                EmitTrace(out, ctx, buf);
                ++dumped;
            }
        }
    }
}
