/* ArchTimer.h — 19.2 MHz architectural counter helpers (L0).
 *
 * On the target the generic timer counter is read directly:
 *   CNTVCT_EL0 (monotonic tick count) and CNTFRQ_EL0 (frequency; SM8750 = 19 200 000 Hz).
 * Both are EL0-readable.  On a host build the counter is a zero-initialised mock
 * (g_pianoTimeHostTicks / g_pianoTimeHostFreq in ArchTimer.cpp) so unit tests are fully
 * deterministic; the default mock tick is 0 at 19.2 MHz and pianoTimeHostAdvance() moves it.
 *
 * All conversions split quotient and remainder before multiplying, so a 19.2 MHz counter does
 * not overflow UINT64 for realistic uptimes (e.g. ticks/1e6 seconds).  Frequency 0 is
 * treated as "unknown": conversions return 0 rather than dividing by zero.
 *
 * Zero heap, zero static constructors, C11 and C++20 compatible.
 */
#ifndef PIANO_ARCH_TIMER_H
#define PIANO_ARCH_TIMER_H

#include "types.h"

#define PIANO_TIME_CNTFRQ_HZ 19200000ull

#if (defined(KERNEL) || defined(PIANO_TIME_KERNEL)) && !defined(PIANO_TIME_HOST_TEST) && !defined(PIANO_TIME_HOST)
#define PIANO_TIME_ARCH_COUNTER 1
#endif
#if !defined(PIANO_TIME_ARCH_COUNTER)
#define PIANO_TIME_HOST 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Raw architectural tick count and its frequency in Hz. */
UINT64 pianoTimeNowTicks(VOID);
UINT64 pianoTimeFreq(VOID);

/* Exact split-arithmetic conversions. */
static inline UINT64 pianoTimeTicksToNs(UINT64 ticks, UINT64 freqHz)
{
    if (freqHz == 0u) {
        return 0u;
    }
    return (ticks / freqHz) * 1000000000ull + ((ticks % freqHz) * 1000000000ull) / freqHz;
}

static inline UINT64 pianoTimeTicksToUs(UINT64 ticks, UINT64 freqHz)
{
    if (freqHz == 0u) {
        return 0u;
    }
    return (ticks / freqHz) * 1000000ull + ((ticks % freqHz) * 1000000ull) / freqHz;
}

static inline UINT64 pianoTimeTicksToMs(UINT64 ticks, UINT64 freqHz)
{
    if (freqHz == 0u) {
        return 0u;
    }
    return (ticks / freqHz) * 1000ull + ((ticks % freqHz) * 1000ull) / freqHz;
}

static inline UINT64 pianoTimeNsToTicks(UINT64 ns, UINT64 freqHz)
{
    return (ns / 1000000000ull) * freqHz + ((ns % 1000000000ull) * freqHz) / 1000000000ull;
}

static inline UINT64 pianoTimeUsToTicks(UINT64 us, UINT64 freqHz)
{
    return (us / 1000000ull) * freqHz + ((us % 1000000ull) * freqHz) / 1000000ull;
}

static inline UINT64 pianoTimeMsToTicks(UINT64 ms, UINT64 freqHz)
{
    return (ms / 1000ull) * freqHz + ((ms % 1000ull) * freqHz) / 1000ull;
}

/* Convenience: "now" in each unit, using pianoTimeFreq(). */
static inline UINT64 pianoTimeNowNs(VOID)
{
    return pianoTimeTicksToNs(pianoTimeNowTicks(), pianoTimeFreq());
}

static inline UINT64 pianoTimeNowUs(VOID)
{
    return pianoTimeTicksToUs(pianoTimeNowTicks(), pianoTimeFreq());
}

static inline UINT64 pianoTimeNowMs(VOID)
{
    return pianoTimeTicksToMs(pianoTimeNowTicks(), pianoTimeFreq());
}

/* Monotonic-millisecond shim matching the old per-driver nowMs() helpers.
 * Returns the low 32 bits; use pianoTimeNowMs() for a non-wrapping 64-bit value. */
static inline UINT32 pianoTimeNowMs32(VOID)
{
    return (UINT32)pianoTimeNowMs();
}

#if defined(PIANO_TIME_HOST)
/* Host mock controls (implemented in ArchTimer.cpp).  Default: ticks = 0, 19.2 MHz. */
VOID pianoTimeHostSetTicks(UINT64 ticks);
VOID pianoTimeHostSetFreq(UINT64 freqHz);
VOID pianoTimeHostAdvance(UINT64 deltaTicks);
UINT64 pianoTimeHostGetTicks(VOID);
UINT64 pianoTimeHostGetFreq(VOID);
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_ARCH_TIMER_H */
