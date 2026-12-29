/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* mock_xnu_c11_probe.c — C11 probe for <IOKit/IOLocks.h> and <IOKit/IOLib.h>.
 *
 * Proves the lock mock is usable from plain C11 (no C++ compiler / runtime needed):
 * calloc/free allocation, stack IOSimpleLockInit(), and the C-friendly scalar typedefs.
 */
#include <IOKit/IOLocks.h>
#include <IOKit/IOLib.h>

#include <stdio.h>

static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++gChecks;                                                               \
        if (!(cond)) {                                                           \
            ++gFailures;                                                         \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                        \
    } while (0)

int main(void)
{
    IOPhysicalLength physicalLength = 0;

    (void)physicalLength;

    IOLock *lock = IOLockAlloc();
    CHECK(lock != NULL);
    CHECK(mockIOLockIsLocked(lock) == 0);
    CHECK(mockIOLockLockCount(lock) == 0u);
    IOLockLock(lock);
    CHECK(mockIOLockIsLocked(lock) != 0);
    CHECK(mockIOLockLockCount(lock) == 1u);
    CHECK(IOLockTryLock(lock) == 0);
    IOLockUnlock(lock);
    CHECK(mockIOLockIsLocked(lock) == 0);
    IOTakeLock(lock);
    CHECK(mockIOLockLockCount(lock) == 1u);
    IOUnlock(lock);
    CHECK(IOLockTryLock(lock) != 0);
    IOLockUnlock(lock);
    IOLockAssert(lock, kIOLockAssertOwned);
    IOLockAssert(lock, kIOLockAssertNotOwned);
    IOLockFree(lock);
    IOLockFree(NULL);

    IORecursiveLock *recursive = IORecursiveLockAlloc();
    CHECK(recursive != NULL);
    CHECK(IORecursiveLockHaveLock(recursive) == 0);
    IORecursiveLockLock(recursive);
    IORecursiveLockLock(recursive);
    CHECK(IORecursiveLockHaveLock(recursive) != 0);
    CHECK(IORecursiveLockTryLock(recursive) != 0);
    IORecursiveLockUnlock(recursive);
    CHECK(IORecursiveLockHaveLock(recursive) != 0);
    IORecursiveLockUnlock(recursive);
    CHECK(IORecursiveLockHaveLock(recursive) != 0);
    IORecursiveLockUnlock(recursive);
    CHECK(IORecursiveLockHaveLock(recursive) == 0);
    IORecursiveLockFree(recursive);

    IOSimpleLock *simple = IOSimpleLockAlloc();
    CHECK(simple != NULL);
    IOSimpleLockLock(simple);
    CHECK(IOSimpleLockTryLock(simple) == 0);
    IOSimpleLockUnlock(simple);
    CHECK(IOSimpleLockTryLock(simple) != 0);
    IOSimpleLockUnlock(simple);
    IOSimpleLockFree(simple);

    IOSimpleLock inlineLock;
    IOSimpleLockInit(&inlineLock);
    CHECK(IOSimpleLockTryLock(&inlineLock) != 0);
    IOSimpleLockUnlock(&inlineLock);
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(&inlineLock);
    CHECK(state == (IOInterruptState)1);
    CHECK(IOSimpleLockTryLock(&inlineLock) == 0);
    IOSimpleLockUnlockEnableInterrupt(&inlineLock, state);
    CHECK(IOSimpleLockTryLock(&inlineLock) != 0);
    IOSimpleLockUnlock(&inlineLock);

    if (gFailures != 0) {
        printf("mock_xnu_c11_probe: FAIL: %d failure(s) in %d checks\n", gFailures, gChecks);
        return 1;
    }
    printf("mock_xnu_c11_probe: PASS: %d checks\n", gChecks);
    return 0;
}
