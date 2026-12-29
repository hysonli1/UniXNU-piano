/* ArchTimer.cpp — counter source and host mock storage.
 *
 * Kernel build: read CNTVCT_EL0 / CNTFRQ_EL0 directly.
 * Host build:   return the zero-initialised mock in .bss (no dynamic initialisation).
 */
#include "types.h"
#include "time/ArchTimer.h"

#if defined(ARCH_TIMER_ARCH_COUNTER)

extern "C" UINT64 archTimerNowTicks(VOID)
{
    UINT64 ticks;
    __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(ticks));
    return ticks;
}

extern "C" UINT64 archTimerFreq(VOID)
{
    UINT64 freq;
    __asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(freq));
    return freq;
}

#else

extern "C" {
UINT64 g_archTimerHostTicks;
UINT64 g_archTimerHostFreq = ARCH_TIMER_CNTFRQ_HZ;

UINT64 archTimerNowTicks(VOID)
{
    return __atomic_load_n(&g_archTimerHostTicks, __ATOMIC_RELAXED);
}

UINT64 archTimerFreq(VOID)
{
    return __atomic_load_n(&g_archTimerHostFreq, __ATOMIC_RELAXED);
}

VOID archTimerHostSetTicks(UINT64 ticks)
{
    __atomic_store_n(&g_archTimerHostTicks, ticks, __ATOMIC_RELAXED);
}

VOID archTimerHostSetFreq(UINT64 freqHz)
{
    __atomic_store_n(&g_archTimerHostFreq, freqHz, __ATOMIC_RELAXED);
}

VOID archTimerHostAdvance(UINT64 deltaTicks)
{
    (VOID)__atomic_add_fetch(&g_archTimerHostTicks, deltaTicks, __ATOMIC_RELAXED);
}

UINT64 archTimerHostGetTicks(VOID)
{
    return __atomic_load_n(&g_archTimerHostTicks, __ATOMIC_RELAXED);
}

UINT64 archTimerHostGetFreq(VOID)
{
    return __atomic_load_n(&g_archTimerHostFreq, __ATOMIC_RELAXED);
}
}

#endif /* PIANO_TIME_ARCH_COUNTER */
