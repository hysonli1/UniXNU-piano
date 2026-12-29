/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IOLocks.h — host-test-only mock IOKit locks (IOLock, IORecursiveLock,
 * IOSimpleLock).
 *
 * The host runner is single-threaded, so these locks are plain counters: they model
 * ownership depth for host tests instead of blocking.  Everything is header-only and
 * C11/C++20 compatible; allocation uses calloc()/free() on both paths and no static
 * constructor is emitted.  This is NOT Apple code and must never be shipped in a
 * kernel or a device payload.
 *
 * Host-test notes:
 *   - IOLockLock()/IOSimpleLockLock() bump lockCount (balanced with the matching
 *     unlock); TryLock only succeeds from the unlocked state.
 *   - IORecursiveLock tracks the recursion depth and HaveLock() reports depth != 0.
 *   - IOLockAssert() is a no-op hook (real XNU panics on a mismatch).
 *   - IOSimpleLockLockDisableInterrupt() reports the previous interrupt state as
 *     enabled (1) because host "interrupts" are always enabled; the unlock helper
 *     ignores the saved state.
 */
#ifndef PIANO_MOCK_IOKIT_IOLOCKS_H
#define PIANO_MOCK_IOKIT_IOLOCKS_H

#include <IOKit/IOLib.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#define PIANO_IOLOCK_MOCK_INLINE inline
#else
#define PIANO_IOLOCK_MOCK_INLINE static inline
#endif

struct IOLock {
    unsigned int lockCount;
};
typedef struct IOLock IOLock;

struct IORecursiveLock {
    unsigned int lockCount;
};
typedef struct IORecursiveLock IORecursiveLock;

struct IOSimpleLock {
    unsigned int lockCount;
};
typedef struct IOSimpleLock IOSimpleLock;

typedef long int IOInterruptState;

typedef enum {
    kIOLockAssertOwned = 1,
    kIOLockAssertNotOwned = 2
} IOLockAssertState;

/* ---- IOLock (mutex) ---------------------------------------------------------------- */

PIANO_IOLOCK_MOCK_INLINE IOLock *IOLockAlloc(void)
{
    return (IOLock *)calloc(1u, sizeof(IOLock));
}

PIANO_IOLOCK_MOCK_INLINE void IOLockFree(IOLock *lock)
{
    free(lock);
}

PIANO_IOLOCK_MOCK_INLINE void IOLockLock(IOLock *lock)
{
    if (lock != NULL) {
        lock->lockCount++;
    }
}

PIANO_IOLOCK_MOCK_INLINE Boolean IOLockTryLock(IOLock *lock)
{
    if (lock == NULL || lock->lockCount != 0u) {
        return (Boolean)0;
    }
    lock->lockCount = 1u;
    return (Boolean)1;
}

PIANO_IOLOCK_MOCK_INLINE void IOLockUnlock(IOLock *lock)
{
    if (lock != NULL && lock->lockCount != 0u) {
        lock->lockCount--;
    }
}

PIANO_IOLOCK_MOCK_INLINE void IOLockAssert(IOLock *lock, IOLockAssertState type)
{
    (void)lock;
    (void)type;
}

PIANO_IOLOCK_MOCK_INLINE void IOTakeLock(IOLock *lock)
{
    IOLockLock(lock);
}

PIANO_IOLOCK_MOCK_INLINE Boolean IOTryLock(IOLock *lock)
{
    return IOLockTryLock(lock);
}

PIANO_IOLOCK_MOCK_INLINE void IOUnlock(IOLock *lock)
{
    IOLockUnlock(lock);
}

/* Host-test helpers: current ownership depth / whether the lock is held. */
PIANO_IOLOCK_MOCK_INLINE Boolean mockIOLockIsLocked(const IOLock *lock)
{
    return (lock != NULL && lock->lockCount != 0u) ? (Boolean)1 : (Boolean)0;
}

PIANO_IOLOCK_MOCK_INLINE unsigned int mockIOLockLockCount(const IOLock *lock)
{
    return lock != NULL ? lock->lockCount : 0u;
}

/* ---- IORecursiveLock --------------------------------------------------------------- */

PIANO_IOLOCK_MOCK_INLINE IORecursiveLock *IORecursiveLockAlloc(void)
{
    return (IORecursiveLock *)calloc(1u, sizeof(IORecursiveLock));
}

PIANO_IOLOCK_MOCK_INLINE void IORecursiveLockFree(IORecursiveLock *lock)
{
    free(lock);
}

PIANO_IOLOCK_MOCK_INLINE void IORecursiveLockLock(IORecursiveLock *lock)
{
    if (lock != NULL) {
        lock->lockCount++;
    }
}

PIANO_IOLOCK_MOCK_INLINE Boolean IORecursiveLockTryLock(IORecursiveLock *lock)
{
    if (lock == NULL) {
        return (Boolean)0;
    }
    lock->lockCount++;
    return (Boolean)1;
}

PIANO_IOLOCK_MOCK_INLINE void IORecursiveLockUnlock(IORecursiveLock *lock)
{
    if (lock != NULL && lock->lockCount != 0u) {
        lock->lockCount--;
    }
}

PIANO_IOLOCK_MOCK_INLINE Boolean IORecursiveLockHaveLock(const IORecursiveLock *lock)
{
    return (lock != NULL && lock->lockCount != 0u) ? (Boolean)1 : (Boolean)0;
}

/* ---- IOSimpleLock ------------------------------------------------------------------ */

PIANO_IOLOCK_MOCK_INLINE IOSimpleLock *IOSimpleLockAlloc(void)
{
    return (IOSimpleLock *)calloc(1u, sizeof(IOSimpleLock));
}

PIANO_IOLOCK_MOCK_INLINE void IOSimpleLockFree(IOSimpleLock *lock)
{
    free(lock);
}

PIANO_IOLOCK_MOCK_INLINE void IOSimpleLockInit(IOSimpleLock *lock)
{
    if (lock != NULL) {
        lock->lockCount = 0u;
    }
}

PIANO_IOLOCK_MOCK_INLINE void IOSimpleLockLock(IOSimpleLock *lock)
{
    if (lock != NULL) {
        lock->lockCount++;
    }
}

PIANO_IOLOCK_MOCK_INLINE Boolean IOSimpleLockTryLock(IOSimpleLock *lock)
{
    if (lock == NULL || lock->lockCount != 0u) {
        return (Boolean)0;
    }
    lock->lockCount = 1u;
    return (Boolean)1;
}

PIANO_IOLOCK_MOCK_INLINE void IOSimpleLockUnlock(IOSimpleLock *lock)
{
    if (lock != NULL && lock->lockCount != 0u) {
        lock->lockCount--;
    }
}

PIANO_IOLOCK_MOCK_INLINE IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *lock)
{
    IOSimpleLockLock(lock);
    return (IOInterruptState)1; /* host: interrupts were enabled */
}

PIANO_IOLOCK_MOCK_INLINE void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *lock,
                                                                 IOInterruptState state)
{
    (void)state;
    IOSimpleLockUnlock(lock);
}

#undef PIANO_IOLOCK_MOCK_INLINE

#ifdef __cplusplus
}
#endif

#endif /* PIANO_MOCK_IOKIT_IOLOCKS_H */
