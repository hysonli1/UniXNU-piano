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
#ifndef CORE_COMMON_ARCH_TIMER_H
#define CORE_COMMON_ARCH_TIMER_H

#include "types.h"

#define ARCH_TIMER_CNTFRQ_HZ 19200000ull

#if (defined(KERNEL) || defined(ARCH_TIMER_KERNEL)) && !defined(ARCH_TIMER_HOST_TEST) && !defined(ARCH_TIMER_HOST)
#define ARCH_TIMER_ARCH_COUNTER 1
#endif
#if !defined(ARCH_TIMER_ARCH_COUNTER)
#define ARCH_TIMER_HOST 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Raw architectural tick count and its frequency in Hz. */
UINT64 archTimerNowTicks(VOID);
UINT64 archTimerFreq(VOID);

/* Exact split-arithmetic conversions. */
static inline UINT64 archTimerTicksToNs(UINT64 ticks, UINT64 freqHz)
{
    if (freqHz == 0u) {
        return 0u;
    }
    return (ticks / freqHz) * 1000000000ull + ((ticks % freqHz) * 1000000000ull) / freqHz;
}

static inline UINT64 archTimerTicksToUs(UINT64 ticks, UINT64 freqHz)
{
    if (freqHz == 0u) {
        return 0u;
    }
    return (ticks / freqHz) * 1000000ull + ((ticks % freqHz) * 1000000ull) / freqHz;
}

static inline UINT64 archTimerTicksToMs(UINT64 ticks, UINT64 freqHz)
{
    if (freqHz == 0u) {
        return 0u;
    }
    return (ticks / freqHz) * 1000ull + ((ticks % freqHz) * 1000ull) / freqHz;
}

static inline UINT64 archTimerNsToTicks(UINT64 ns, UINT64 freqHz)
{
    return (ns / 1000000000ull) * freqHz + ((ns % 1000000000ull) * freqHz) / 1000000000ull;
}

static inline UINT64 archTimerUsToTicks(UINT64 us, UINT64 freqHz)
{
    return (us / 1000000ull) * freqHz + ((us % 1000000ull) * freqHz) / 1000000ull;
}

static inline UINT64 archTimerMsToTicks(UINT64 ms, UINT64 freqHz)
{
    return (ms / 1000ull) * freqHz + ((ms % 1000ull) * freqHz) / 1000ull;
}

/* Convenience: "now" in each unit, using pianoTimeFreq(). */
static inline UINT64 archTimerNowNs(VOID)
{
    return archTimerTicksToNs(archTimerNowTicks(), archTimerFreq());
}

static inline UINT64 archTimerNowUs(VOID)
{
    return archTimerTicksToUs(archTimerNowTicks(), archTimerFreq());
}

static inline UINT64 archTimerNowMs(VOID)
{
    return archTimerTicksToMs(archTimerNowTicks(), archTimerFreq());
}

/* Monotonic-millisecond shim matching the old per-driver nowMs() helpers.
 * Returns the low 32 bits; use pianoTimeNowMs() for a non-wrapping 64-bit value. */
static inline UINT32 archTimerNowMs32(VOID)
{
    return (UINT32)archTimerNowMs();
}

#if defined(ARCH_TIMER_HOST)
/* Host mock controls (implemented in ArchTimer.cpp).  Default: ticks = 0, 19.2 MHz. */
VOID archTimerHostSetTicks(UINT64 ticks);
VOID archTimerHostSetFreq(UINT64 freqHz);
VOID archTimerHostAdvance(UINT64 deltaTicks);
UINT64 archTimerHostGetTicks(VOID);
UINT64 archTimerHostGetFreq(VOID);
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_ARCH_TIMER_H */
