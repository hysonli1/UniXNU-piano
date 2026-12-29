/* ArchTimer.cpp — counter source and host mock storage.
 *
 * Kernel build: read CNTVCT_EL0 / CNTFRQ_EL0 directly.
 * Host build:   return the zero-initialised mock in .bss (no dynamic initialisation).
 */
#include "types.h"
#include "time/ArchTimer.h"

#if defined(PIANO_TIME_ARCH_COUNTER)

extern "C" UINT64 pianoTimeNowTicks(VOID)
{
    UINT64 ticks;
    __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(ticks));
    return ticks;
}

extern "C" UINT64 pianoTimeFreq(VOID)
{
    UINT64 freq;
    __asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(freq));
    return freq;
}

#else

extern "C" {
UINT64 g_pianoTimeHostTicks;
UINT64 g_pianoTimeHostFreq = PIANO_TIME_CNTFRQ_HZ;

UINT64 pianoTimeNowTicks(VOID)
{
    return __atomic_load_n(&g_pianoTimeHostTicks, __ATOMIC_RELAXED);
}

UINT64 pianoTimeFreq(VOID)
{
    return __atomic_load_n(&g_pianoTimeHostFreq, __ATOMIC_RELAXED);
}

VOID pianoTimeHostSetTicks(UINT64 ticks)
{
    __atomic_store_n(&g_pianoTimeHostTicks, ticks, __ATOMIC_RELAXED);
}

VOID pianoTimeHostSetFreq(UINT64 freqHz)
{
    __atomic_store_n(&g_pianoTimeHostFreq, freqHz, __ATOMIC_RELAXED);
}

VOID pianoTimeHostAdvance(UINT64 deltaTicks)
{
    (VOID)__atomic_add_fetch(&g_pianoTimeHostTicks, deltaTicks, __ATOMIC_RELAXED);
}

UINT64 pianoTimeHostGetTicks(VOID)
{
    return __atomic_load_n(&g_pianoTimeHostTicks, __ATOMIC_RELAXED);
}

UINT64 pianoTimeHostGetFreq(VOID)
{
    return __atomic_load_n(&g_pianoTimeHostFreq, __ATOMIC_RELAXED);
}
}

#endif /* PIANO_TIME_ARCH_COUNTER */
