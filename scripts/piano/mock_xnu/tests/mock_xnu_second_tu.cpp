/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* mock_xnu_second_tu.cpp — second translation unit for the header-only link test.
 *
 * Includes every mock_xnu header and uses the inline functions/variables from a TU other
 * than mock_xnu_test.cpp.  A successful link with mock_xnu_test.cpp proves there are no
 * duplicate symbols and that the mock headers remain header-only.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOService.h>
#include <IOKit/IOCatalogue.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#include <pexpert/pexpert.h>

namespace {

class SecondOwner : public OSObject {
public:
    PIANO_MOCK_CLASS_NAME(SecondOwner, OSObject)
};

int gSecondTimerCalls = 0;
int gSecondIrqCalls = 0;

void secondTimerAction(OSObject *owner, IOTimerEventSource *sender)
{
    (void)owner;
    (void)sender;
    gSecondTimerCalls++;
}

void secondIrqAction(OSObject *owner, IOInterruptEventSource *sender, int count)
{
    (void)owner;
    (void)sender;
    (void)count;
    gSecondIrqCalls++;
}

} /* namespace */

int mockXnuSecondTuProbe(void)
{
    int failures = 0;
    unsigned int bootValue = 0;
    SecondOwner *owner = new SecondOwner();

    if (owner == nullptr) {
        return 1;
    }

    /* pexpert.h inline variable + parser (shared inline storage across TUs). */
    (void)mock_pe_set_boot_args("piano-probe=7");
    if (PE_parse_boot_argn("piano-probe", &bootValue, (int)sizeof(bootValue)) != 1 ||
        bootValue != 7u) {
        failures++;
    }

    IOLock *lock = IOLockAlloc();
    if (lock == nullptr) {
        return 2;
    }
    IOLockLock(lock);
    if (mockIOLockIsLocked(lock) == 0 || mockIOLockLockCount(lock) != 1u) {
        failures++;
    }
    IOLockUnlock(lock);
    IOLockFree(lock);

    IORecursiveLock *recursive = IORecursiveLockAlloc();
    if (recursive == nullptr) {
        return 3;
    }
    IORecursiveLockLock(recursive);
    IORecursiveLockLock(recursive);
    if (IORecursiveLockHaveLock(recursive) == 0) {
        failures++;
    }
    IORecursiveLockUnlock(recursive);
    IORecursiveLockUnlock(recursive);
    if (IORecursiveLockHaveLock(recursive) != 0) {
        failures++;
    }
    IORecursiveLockFree(recursive);

    IOSimpleLock stackLock;
    IOSimpleLockInit(&stackLock);
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(&stackLock);
    if (IOSimpleLockTryLock(&stackLock) != 0) {
        failures++;
    }
    IOSimpleLockUnlockEnableInterrupt(&stackLock, state);
    if (IOSimpleLockTryLock(&stackLock) == 0) {
        failures++;
    }
    IOSimpleLockUnlock(&stackLock);

    IODeviceMemory *memory =
        IODeviceMemory::withRange((IOPhysicalAddress)0x90000u, (IOByteCount)0x1000u);
    if (memory == nullptr || memory->getLength() != (IOByteCount)0x1000u) {
        failures++;
    }
    if (memory != nullptr) {
        memory->release();
    }

    IOWorkLoop *loop = IOWorkLoop::workLoop();
    if (loop == nullptr) {
        return 4;
    }

    IOTimerEventSource *timer =
        IOTimerEventSource::timerEventSource(owner, &secondTimerAction);
    if (timer == nullptr) {
        return 5;
    }
    if (loop->addEventSource(timer) != kIOReturnSuccess ||
        timer->getWorkLoop() != loop) {
        failures++;
    }
    if (timer->setTimeoutMS(1u) != kIOReturnSuccess || !timer->mockFire() ||
        gSecondTimerCalls != 1) {
        failures++;
    }

    IOInterruptEventSource *irq =
        IOInterruptEventSource::interruptEventSource(owner, &secondIrqAction);
    if (irq == nullptr) {
        return 6;
    }
    if (irq->isEnabled()) {
        failures++;
    }
    irq->enable();
    if (!irq->mockTrigger() || gSecondIrqCalls != 1) {
        failures++;
    }
    irq->release();

    if (loop->removeEventSource(timer) != kIOReturnSuccess) {
        failures++;
    }
    timer->release();
    loop->release();

    /* fromPath inline static table is shared with mock_xnu_test.cpp. */
    IOService *entry = new IOService();
    if (entry != nullptr) {
        IORegistryEntry::mockClearPaths();
        IORegistryEntry::mockSetPathEntry("/piano-second-tu", entry, gIODTPlane);
        IORegistryEntry *found =
            IORegistryEntry::fromPath("/piano-second-tu", gIODTPlane);
        if (found != entry) {
            failures++;
        }
        if (found != nullptr) {
            found->release();
        }
        IORegistryEntry::mockClearPaths();
        entry->release();
    }

    owner->release();
    return failures;
}
