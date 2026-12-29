/* PianoMmio.h — L0 MMIO window abstraction for UniXNU-piano.
 *
 * One place turns a physical register window into typed 32/64-bit accesses.  The mapping
 * backend is a callback (PianoMmioMapperFn) so this unit has no IOKit/XNU dependency and the
 * host tests can bind a fake register file.  A Board/Qcom module that can allocate kernel VA
 * installs its mapper once with pianoMmioSetMapper(); unmap uses the optional unmapper.
 *
 * Safety defaults:
 *   - PIANO_MMIO_CACHE_INHIBIT is 0, so an all-zero window is device memory by default and an
 *     out-of-range cache mode also falls back to cache-inhibit.
 *   - Every access is bounds- and alignment-checked; an out-of-range read returns 0 and a
 *     write is dropped.  pianoMmioAccessOk() distinguishes "register is 0" from "rejected".
 *   - pianoMmioMapOnce() is an idempotent three-state (UNMAPPED/MAPPING/READY) map guarded by
 *     atomics; a failed map returns to UNMAPPED so a retry is legal.
 *   - pianoMmioPoll32() takes tries (number of reads) and an optional udelay callback, and
 *     compares the MASKED value: (read & mask) == expected.
 *
 * Concurrency: PianoMmioLock is a one-byte TAS spinlock meant to wrap a single RMW of a
 * register.  It lives in caller storage (zero-initialised .bss is valid) and has no dynamic
 * initialisation.  The optional lock argument to the RMW helpers may be NULL only when the
 * register is single-owner.
 *
 * Zero static constructors, zero heap.  C11 and C++20 compatible (plain structs, extern "C").
 */
#ifndef PIANO_MMIO_H
#define PIANO_MMIO_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#if defined(KERNEL) && !defined(PIANO_MMIO_HOST_TEST) && !defined(PIANO_MMIO_KERNEL)
#define PIANO_MMIO_KERNEL 1
#endif
#if !defined(PIANO_MMIO_KERNEL) && !defined(PIANO_MMIO_HOST) && !defined(PIANO_MMIO_HOST_TEST)
#define PIANO_MMIO_HOST 1
#endif
#if defined(PIANO_MMIO_HOST_TEST) && !defined(PIANO_MMIO_HOST)
#define PIANO_MMIO_HOST 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================
 * 1. One-byte TAS lock (caller-owned, zero-initialisable)
 * ============================================================================================ */
typedef struct PianoMmioLock {
    volatile UINT8 locked;
} PianoMmioLock;

#define PIANO_MMIO_LOCK_INIT { 0 }

static inline VOID pianoMmioSpinHint(VOID)
{
#if defined(__aarch64__) || defined(__arm64__)
    __asm__ __volatile__("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause" ::: "memory");
#endif
}

static inline VOID pianoMmioLockAcquire(PianoMmioLock *lock)
{
    while (__atomic_test_and_set(&lock->locked, __ATOMIC_ACQUIRE) != 0) {
        pianoMmioSpinHint();
    }
}

static inline VOID pianoMmioLockRelease(PianoMmioLock *lock)
{
    __atomic_clear(&lock->locked, __ATOMIC_RELEASE);
}

static inline BOOL pianoMmioLockTryAcquire(PianoMmioLock *lock)
{
    return (__atomic_test_and_set(&lock->locked, __ATOMIC_ACQUIRE) == 0) ? TRUE : FALSE;
}

static inline BOOL pianoMmioLockHeld(const PianoMmioLock *lock)
{
    return (__atomic_load_n(&lock->locked, __ATOMIC_RELAXED) != 0u) ? TRUE : FALSE;
}

/* ============================================================================================
 * 2. Cache modes and window state (macros: C11 + C++ + constant expressions)
 * ============================================================================================ */
#define PIANO_MMIO_CACHE_INHIBIT 0u /* device registers — the default and zero value */
#define PIANO_MMIO_CACHE_WC      1u /* write-combining: firmware/framebuffer only */
#define PIANO_MMIO_CACHE_DEFAULT 2u /* platform default cache (ordinary RAM) */

#define PIANO_MMIO_STATE_UNMAPPED 0u
#define PIANO_MMIO_STATE_MAPPING  1u
#define PIANO_MMIO_STATE_READY    2u

typedef struct PianoMmioWindow {
    UINT64          phys;  /* physical base requested by the caller */
    UINT32          bytes; /* window length in bytes */
    UINT32          flags; /* PIANO_MMIO_CACHE_* */
    VOID           *desc;  /* opaque backend object (e.g. IOMemoryDescriptor *) */
    VOID           *map;   /* opaque backend object (e.g. IOMemoryMap *) */
    volatile UINT8 *va;    /* mapped bytes; NULL until READY */
    volatile UINT32 state; /* PIANO_MMIO_STATE_* */
} PianoMmioWindow;

#define PIANO_MMIO_WINDOW_INIT \
    { 0u, 0u, PIANO_MMIO_CACHE_INHIBIT, NULL, NULL, NULL, 0u }

/* ============================================================================================
 * 3. Barriers
 * ============================================================================================ */
static inline VOID pianoMmioBarrierFull(VOID)
{
#if defined(PIANO_MMIO_KERNEL) && (defined(__aarch64__) || defined(__arm64__))
    __asm__ __volatile__("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline VOID pianoMmioBarrierWrite(VOID)
{
#if defined(PIANO_MMIO_KERNEL) && (defined(__aarch64__) || defined(__arm64__))
    __asm__ __volatile__("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

/* Clean and invalidate [va, va + bytes) to the point of coherency, then a full barrier. */
static inline VOID pianoMmioCleanToPoc(const VOID *va, UINTN bytes)
{
    if (va == NULL || bytes == 0u) {
        return;
    }
#if defined(PIANO_MMIO_KERNEL) && (defined(__aarch64__) || defined(__arm64__))
    {
        UINT64 ctr = 0u;
        UINTN line;
        ADDRESS start;
        ADDRESS end;
        ADDRESS at;

        __asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
        line = (UINTN)4u << ((UINT32)(ctr >> 16) & 15u);
        start = PTR_TO_ADDR(va) & ~(ADDRESS)(line - 1u);
        end = PTR_TO_ADDR(va) + bytes;
        for (at = start; at < end; at += line) {
            __asm__ __volatile__("dc civac, %0" ::"r"(at) : "memory");
        }
        __asm__ __volatile__("dsb sy" ::: "memory");
    }
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

/* ============================================================================================
 * 4. Window predicates
 * ============================================================================================ */
static inline BOOL pianoMmioIsReady(const PianoMmioWindow *win)
{
    return (win != NULL &&
            __atomic_load_n(&win->state, __ATOMIC_ACQUIRE) == PIANO_MMIO_STATE_READY)
               ? TRUE
               : FALSE;
}

/* offset .. offset+width inside the window, and va mapped. */
static inline BOOL pianoMmioBoundsOk(const PianoMmioWindow *win, UINT32 offset, UINT32 width)
{
    if (win == NULL || win->va == NULL || width == 0u) {
        return FALSE;
    }
    if (offset > win->bytes) {
        return FALSE;
    }
    return ((win->bytes - offset) >= width) ? TRUE : FALSE;
}

static inline BOOL pianoMmioAligned(UINT32 offset, UINT32 width)
{
    if (width == 0u || (width & (width - 1u)) != 0u) {
        return FALSE;
    }
    return ((offset & (width - 1u)) == 0u) ? TRUE : FALSE;
}

static inline BOOL pianoMmioAccessOk(const PianoMmioWindow *win, UINT32 offset, UINT32 width)
{
    if (pianoMmioAligned(offset, width) == FALSE) {
        return FALSE;
    }
    return pianoMmioBoundsOk(win, offset, width);
}

/* ============================================================================================
 * 5. Raw accesses (no barrier of their own — batch use only, then one BarrierFull)
 * ============================================================================================ */
static inline UINT32 pianoMmioRd32Raw(const PianoMmioWindow *win, UINT32 offset)
{
    if (pianoMmioAccessOk(win, offset, 4u) == FALSE) {
        return 0u;
    }
    return *(volatile UINT32 *)(win->va + offset);
}

static inline VOID pianoMmioWr32Raw(const PianoMmioWindow *win, UINT32 offset, UINT32 value)
{
    if (pianoMmioAccessOk(win, offset, 4u) == FALSE) {
        return;
    }
    *(volatile UINT32 *)(win->va + offset) = value;
}

static inline UINT64 pianoMmioRd64Raw(const PianoMmioWindow *win, UINT32 offset)
{
    if (pianoMmioAccessOk(win, offset, 8u) == FALSE) {
        return 0u;
    }
    return *(volatile UINT64 *)(win->va + offset);
}

static inline VOID pianoMmioWr64Raw(const PianoMmioWindow *win, UINT32 offset, UINT64 value)
{
    if (pianoMmioAccessOk(win, offset, 8u) == FALSE) {
        return;
    }
    *(volatile UINT64 *)(win->va + offset) = value;
}

/* Raw-VA helpers for drivers holding an already bounds-checked virtual base pointer. */
static inline UINT32 pianoMmioVaRd32(const volatile UINT8 *base, UINT32 offset)
{
    return *(const volatile UINT32 *)(base + offset);
}

static inline VOID pianoMmioVaWr32(volatile UINT8 *base, UINT32 offset, UINT32 value)
{
    *(volatile UINT32 *)(base + offset) = value;
}

/* ============================================================================================
 * 6. Barriered accesses (the default for register writes)
 * ============================================================================================ */
static inline UINT32 pianoMmioRd32(const PianoMmioWindow *win, UINT32 offset)
{
    return pianoMmioRd32Raw(win, offset);
}

static inline VOID pianoMmioWr32(const PianoMmioWindow *win, UINT32 offset, UINT32 value)
{
    if (pianoMmioAccessOk(win, offset, 4u) == FALSE) {
        return;
    }
    pianoMmioWr32Raw(win, offset, value);
    pianoMmioBarrierFull();
}

static inline UINT64 pianoMmioRd64(const PianoMmioWindow *win, UINT32 offset)
{
    return pianoMmioRd64Raw(win, offset);
}

static inline VOID pianoMmioWr64(const PianoMmioWindow *win, UINT32 offset, UINT64 value)
{
    if (pianoMmioAccessOk(win, offset, 8u) == FALSE) {
        return;
    }
    pianoMmioWr64Raw(win, offset, value);
    pianoMmioBarrierFull();
}

/* ============================================================================================
 * 7. Read-modify-write (optional lock; pass NULL only for single-owner registers)
 * ============================================================================================ */
static inline UINT32 pianoMmioSetBits32(const PianoMmioWindow *win, UINT32 offset, UINT32 bits,
                                        PianoMmioLock *optLock)
{
    UINT32 value;

    if (pianoMmioAccessOk(win, offset, 4u) == FALSE) {
        return 0u;
    }
    if (optLock != NULL) {
        pianoMmioLockAcquire(optLock);
    }
    value = pianoMmioRd32Raw(win, offset) | bits;
    pianoMmioWr32Raw(win, offset, value);
    pianoMmioBarrierFull();
    if (optLock != NULL) {
        pianoMmioLockRelease(optLock);
    }
    return value;
}

static inline UINT32 pianoMmioClearBits32(const PianoMmioWindow *win, UINT32 offset, UINT32 bits,
                                          PianoMmioLock *optLock)
{
    UINT32 value;

    if (pianoMmioAccessOk(win, offset, 4u) == FALSE) {
        return 0u;
    }
    if (optLock != NULL) {
        pianoMmioLockAcquire(optLock);
    }
    value = pianoMmioRd32Raw(win, offset) & ~bits;
    pianoMmioWr32Raw(win, offset, value);
    pianoMmioBarrierFull();
    if (optLock != NULL) {
        pianoMmioLockRelease(optLock);
    }
    return value;
}

static inline UINT32 pianoMmioUpdateField32(const PianoMmioWindow *win, UINT32 offset,
                                            UINT32 mask, UINT32 value, PianoMmioLock *optLock)
{
    UINT32 next;

    if (pianoMmioAccessOk(win, offset, 4u) == FALSE) {
        return 0u;
    }
    if (optLock != NULL) {
        pianoMmioLockAcquire(optLock);
    }
    next = (pianoMmioRd32Raw(win, offset) & ~mask) | (value & mask);
    pianoMmioWr32Raw(win, offset, next);
    pianoMmioBarrierFull();
    if (optLock != NULL) {
        pianoMmioLockRelease(optLock);
    }
    return next;
}

/* ============================================================================================
 * 8. Bounded polling: (read & mask) == expected, at most `tries` reads.
 *    The delay runs after a miss and only when another read follows.
 * ============================================================================================ */
static inline BOOL pianoMmioPoll32(const PianoMmioWindow *win, UINT32 offset, UINT32 mask,
                                   UINT32 expected, UINT32 tries, UINT32 delayUs,
                                   VOID (*udelayFn)(UINT32), UINT32 *outLast)
{
    UINT32 i;
    UINT32 value;

    if (outLast != NULL) {
        *outLast = 0u;
    }
    if (tries == 0u || pianoMmioAccessOk(win, offset, 4u) == FALSE) {
        return FALSE;
    }

    for (i = 0u; i < tries; ++i) {
        value = pianoMmioRd32Raw(win, offset);
        if ((value & mask) == expected) {
            if (outLast != NULL) {
                *outLast = value;
            }
            return TRUE;
        }
        if (outLast != NULL) {
            *outLast = value;
        }
        if ((i + 1u) < tries && delayUs != 0u && udelayFn != NULL) {
            udelayFn(delayUs);
        }
    }
    return FALSE;
}

/* ============================================================================================
 * 9. Mapping backend (implemented in PianoMmio.cpp)
 * ============================================================================================ */

/* A mapper turns (phys, bytes, cacheMode) into win->va/desc/map.  It returns TRUE only when
 * it set a non-NULL win->va.  Install one with pianoMmioSetMapper(); on the host there is no
 * default mapper, so tests call pianoMmioBindHostWindow(). */
typedef BOOL (*PianoMmioMapperFn)(PianoMmioWindow *win, UINT64 phys, UINT32 bytes,
                                  UINT32 cacheMode);

/* Releases the backend-owned desc/map of a window that is being unmapped.  Optional. */
typedef VOID (*PianoMmioUnmapperFn)(VOID *desc, VOID *map);

BOOL pianoMmioMapOnce(PianoMmioWindow *win, UINT64 phys, UINT32 bytes, UINT32 cacheMode);
VOID pianoMmioUnmap(PianoMmioWindow *win);
VOID pianoMmioSetMapper(PianoMmioMapperFn mapper);
VOID pianoMmioSetUnmapper(PianoMmioUnmapperFn unmapper);

#if defined(PIANO_MMIO_HOST)
/* Host/test binding: point the window at caller-owned memory and mark it READY.  The buffer
 * must outlive every access; binding is refused while the window is not UNMAPPED. */
BOOL pianoMmioBindHostWindow(PianoMmioWindow *win, UINT64 phys, VOID *buf, UINT32 bytes);
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_MMIO_H */
