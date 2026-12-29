/*
 * DebugTrace.h — lightweight lock-free trace ring v1 (UniXNU-piano, L0).
 *
 * LOG_* is human-readable text; DebugTrace is a machine-readable fixed-width event stream.
 *   - 4096 slots x 40 bytes = 160 KiB static .bss (alignas(64)), zero heap, zero locks,
 *     zero libc, zero static constructors;
 *   - disabled by default; the hot path is one relaxed load of `enabled`;
 *   - ring overwrite: the most recent events always survive a panic;
 *   - a slot is published by a RELEASE store of `seq` (the last word, +36) and read with
 *     an ACQUIRE double-check, so a reader sees a whole record or skips it.
 *
 * Usage:
 *   TRACE_MARK(TAG_CORE, CORE_INIT, TraceEv_CORE_INIT_BootStart, 1);
 *   TRACE_SPAN_BEGIN(t0);
 *   ... work ...
 *   TRACE_SPAN_END(t0, TAG_CORE, CORE_MMIO, TraceEv_CORE_MMIO_MapDone, bytes);
 *   TRACE_COUNTER(TAG_CORE, CORE_BOOTLOG, TraceEv_CORE_BOOTLOG_Overflow, dropped);
 *
 * Clock: pianoTimeNowTicks()/pianoTimeFreq() (CNTVCT_EL0 / CNTFRQ_EL0 = 19.2 MHz on SM8750;
 * a programmable mock on the host).
 */
#ifndef DEBUGTRACE_H
#define DEBUGTRACE_H

#include "types.h"
#include "debug/DebugUtil.h"

/* 4096 x 40 B = 160 KiB BSS. */
static constexpr UINT32 kTraceCapacity = 4096u;

/* flags: bit0 = ISR context, bit1 = interrupts off, bit15 = published (written last). */
static constexpr UINT16 kTraceFlagIsr       = 0x0001u;
static constexpr UINT16 kTraceFlagIrqOff    = 0x0002u;
static constexpr UINT16 kTraceFlagPublished = 0x8000u;

/* phase: 'X' = span (start tick + duration), 'i' = instant, 'C' = counter. */
static constexpr UINT8 kTracePhaseSpan    = 'X';
static constexpr UINT8 kTracePhaseInstant = 'i';
static constexpr UINT8 kTracePhaseCounter = 'C';

/* 40-byte fixed record; offsets are a host-decoder contract:
 *   +0 ticks  +8 arg0  +16 durUs  +20 tid  +24 pid  +28 eventId  +30 flags
 *   +32 mod   +33 sub   +34 cpu    +35 phase +36 seq */
struct TraceEvent {
    UINT64 ticks;   /* +0  absolute start tick (or record time for instants) */
    UINT64 arg0;    /* +8  event-specific value / pointer */
    UINT32 durUs;   /* +16 duration in microseconds (0 for instant/counter) */
    UINT32 tid;     /* +20 thread id (0 on host) */
    UINT32 pid;     /* +24 process id (0 = unspecified) */
    UINT16 eventId; /* +28 event number from TraceEvents.def */
    UINT16 flags;   /* +30 kTraceFlag* */
    UINT8  mod;     /* +32 ModuleTag */
    UINT8  sub;     /* +33 submodule bit number */
    UINT8  cpu;     /* +34 cpu number (0 on host) */
    UINT8  phase;   /* +35 kTracePhase* */
    UINT32 seq;     /* +36 publish sequence (0 = empty), written last with RELEASE */
};

static_assert(sizeof(TraceEvent) == 40,
              "TraceEvent must stay 40 B so 4096 slots cost exactly 160 KiB");
static_assert(offsetof(TraceEvent, seq) == 36,
              "seq must be the last word (+36) so its RELEASE store publishes the record");
static_assert(offsetof(TraceEvent, phase) == 35 && offsetof(TraceEvent, cpu) == 34 &&
                  offsetof(TraceEvent, sub) == 33 && offsetof(TraceEvent, mod) == 32,
              "TraceEvent byte layout is a host-side contract (+32..+35)");

/* Event id single source of truth: TraceEvents.def (module + submodule checked at compile time). */
enum TraceEventId : UINT32 {
#define TRACE_EVENT(Mod, Sub, Id, Name) TraceEv_##Sub##_##Name = (Id),
#include "TraceEvents.def"
#undef TRACE_EVENT
    TraceEv_Max = 0xFFFFFFFFu
};

/* One record to be written; filled on the stack by the macros and passed to Record(). */
struct TraceRecord {
    UINT64    ticks;   /* start tick; 0 = NowTicks() */
    UINT64    arg0;
    UINT32    durUs;
    UINT32    pid;     /* explicit pid; 0 = unspecified */
    UINT32    eventId;
    UINT16    flags;   /* ISR/PUBLISHED are owned by the implementation */
    UINT8     phase;   /* kTracePhase* */
    UINT8     sub;     /* submodule bit number */
    ModuleTag mod;
};

class DebugTrace {
public:
    /* Global switch (default 0 = silent): the hot path reads only this. */
    static UINT32 enabled;

    static inline bool IsEnabled()
    {
        return __atomic_load_n(&enabled, __ATOMIC_RELAXED) != 0u;
    }

    static VOID Enable(bool on);

    /* Clear the ring and all counters (call while trace is off; not concurrent-safe). */
    static VOID Clear(VOID);

    /* Monotonic raw tick and its frequency in Hz (0 when unknown). */
    static UINT64 NowTicks(VOID);
    static UINT64 TicksFreq(VOID);

    /* Tick delta -> microseconds (clamped to UINT32). */
    static UINT32 TicksToUs(UINT64 deltaTicks);

    /* Record one event when enabled. */
    static VOID Record(const TraceRecord &rec);

    /* Convenience overload: instant event with explicit duration and arg. */
    static VOID Record(ModuleTag mod, UINT32 sub, UINT32 eventId, UINT32 durUs, UINT64 arg0);

    static UINT32 GetTotalCount(VOID);    /* retained = min(recorded, capacity) */
    static UINT32 GetTotalRecorded(VOID); /* cumulative (wraps) */
    static UINT32 GetDroppedCount(VOID);  /* actively dropped (normally 0) */
    static UINT32 GetLostCount(VOID);     /* overwritten = recorded - retained */

    /* Newest events, oldest first; returns the number written (<= min(maxEntries, capacity)). */
    static UINT32 Snapshot(TraceEvent *outBuf, UINT32 maxEntries);

    /* Human-readable dump of up to maxEntries newest events through `out`. */
    static VOID Dump(UINT32 maxEntries, DebugUtil::OutFn out, VOID *ctx);

private:
    static bool LoadSlot(UINT32 seq, TraceEvent *out);
    static UINT32 LatestSeq(VOID);

    static UINT32 nextSeq_;       /* cumulative sequence, 1-based */
    static UINT32 totalRecorded_;
    static UINT32 dropped_;
    alignas(64) static TraceEvent slots_[kTraceCapacity];
};

/* Strongly typed trace macros (a wrong module/submodule pair is a compile error). */
#define TRACE_MARK(Mod, Sub, Event, Arg0)                                        \
    do {                                                                         \
        const ::ModuleSubTrait<(Mod)>::Type piano_trace_sub_ = (Sub);            \
        if (::DebugTrace::IsEnabled()) {                                         \
            ::TraceRecord piano_trace_rec_ = {};                                 \
            piano_trace_rec_.mod = (Mod);                                        \
            piano_trace_rec_.sub = static_cast<UINT8>(                           \
                static_cast<UINT32>(piano_trace_sub_));                          \
            piano_trace_rec_.eventId = static_cast<UINT32>(Event);               \
            piano_trace_rec_.arg0 = static_cast<UINT64>(Arg0);                   \
            piano_trace_rec_.phase = ::kTracePhaseInstant;                       \
            ::DebugTrace::Record(piano_trace_rec_);                              \
        }                                                                        \
    } while (0)

#define TRACE_MARK_PID(Mod, Sub, Event, Pid, Arg0)                               \
    do {                                                                         \
        const ::ModuleSubTrait<(Mod)>::Type piano_trace_sub_ = (Sub);            \
        if (::DebugTrace::IsEnabled()) {                                         \
            ::TraceRecord piano_trace_rec_ = {};                                 \
            piano_trace_rec_.mod = (Mod);                                        \
            piano_trace_rec_.sub = static_cast<UINT8>(                           \
                static_cast<UINT32>(piano_trace_sub_));                          \
            piano_trace_rec_.eventId = static_cast<UINT32>(Event);               \
            piano_trace_rec_.pid = static_cast<UINT32>(Pid);                     \
            piano_trace_rec_.arg0 = static_cast<UINT64>(Arg0);                   \
            piano_trace_rec_.phase = ::kTracePhaseInstant;                       \
            ::DebugTrace::Record(piano_trace_rec_);                              \
        }                                                                        \
    } while (0)

#define TRACE_COUNTER(Mod, Sub, Event, Value)                                    \
    do {                                                                         \
        const ::ModuleSubTrait<(Mod)>::Type piano_trace_sub_ = (Sub);            \
        if (::DebugTrace::IsEnabled()) {                                         \
            ::TraceRecord piano_trace_rec_ = {};                                 \
            piano_trace_rec_.mod = (Mod);                                        \
            piano_trace_rec_.sub = static_cast<UINT8>(                           \
                static_cast<UINT32>(piano_trace_sub_));                          \
            piano_trace_rec_.eventId = static_cast<UINT32>(Event);               \
            piano_trace_rec_.arg0 = static_cast<UINT64>(Value);                  \
            piano_trace_rec_.phase = ::kTracePhaseCounter;                       \
            ::DebugTrace::Record(piano_trace_rec_);                              \
        }                                                                        \
    } while (0)

#define TRACE_SPAN_BEGIN(Var)                                                    \
    const UINT64 Var =                                                           \
        ::DebugTrace::IsEnabled() ? ::DebugTrace::NowTicks() : 0ULL

#define TRACE_SPAN_END(Var, Mod, Sub, Event, Arg0)                               \
    do {                                                                         \
        const ::ModuleSubTrait<(Mod)>::Type piano_trace_sub_ = (Sub);            \
        if ((Var) != 0ULL && ::DebugTrace::IsEnabled()) {                        \
            const UINT64 piano_trace_now_ = ::DebugTrace::NowTicks();            \
            ::TraceRecord piano_trace_rec_ = {};                                 \
            piano_trace_rec_.mod = (Mod);                                        \
            piano_trace_rec_.sub = static_cast<UINT8>(                           \
                static_cast<UINT32>(piano_trace_sub_));                          \
            piano_trace_rec_.eventId = static_cast<UINT32>(Event);               \
            piano_trace_rec_.ticks = (Var);                                      \
            piano_trace_rec_.durUs = ::DebugTrace::TicksToUs(                    \
                piano_trace_now_ - (Var));                                       \
            piano_trace_rec_.arg0 = static_cast<UINT64>(Arg0);                   \
            piano_trace_rec_.phase = ::kTracePhaseSpan;                          \
            ::DebugTrace::Record(piano_trace_rec_);                              \
        }                                                                        \
    } while (0)

#endif /* DEBUGTRACE_H */
