/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* mock_xnu_test.cpp — host tests for the header-only mock XNU/IOKit shim.
 *
 * Covers IOLock/IORecursiveLock/IOSimpleLock, IODeviceMemory::withRange and the
 * IODeviceMemory.h forwarder, IORegistryEntry::compareName and fromPath semantics,
 * IOService::setDeviceMemory()/getDeviceMemory()/mapDeviceMemoryWithIndex(), attach
 * ownership (retain on attach, release on detach/provider free, non-owning
 * mockAddChild), getWorkLoop() lazy allocation / provider inheritance / mockSetWorkLoop,
 * IOWorkLoop add/remove/runAction/free cleanup, IOTimerEventSource arming/cancelling/
 * firing and periodic re-arm, and IOInterruptEventSource enable/disable/trigger.
 *
 * The file is linked together with mock_xnu_second_tu.cpp to prove the headers are
 * header-only and produce no duplicate symbols across translation units.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOCatalogue.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#include <pexpert/pexpert.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

int mockXnuSecondTuProbe(void);

static int gChecks = 0;
static int gFailures = 0;

static void checkFailed(const char *file, int line, const char *expr)
{
    ++gFailures;
    printf("FAIL %s:%d: %s\n", file, line, expr);
}

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++gChecks;                                                               \
        if (!(cond)) {                                                           \
            checkFailed(__FILE__, __LINE__, #cond);                              \
        }                                                                        \
    } while (0)

namespace {

class TestOwner : public OSObject {
public:
    PIANO_MOCK_CLASS_NAME(TestOwner, OSObject)
};

class TrackedService : public IOService {
public:
    static int liveCount;

    TrackedService() { liveCount++; }
    ~TrackedService() override { liveCount--; }

    PIANO_MOCK_CLASS_NAME(TrackedService, IOService)
};

int TrackedService::liveCount = 0;

/* ---- timer callback state ----------------------------------------------------------- */

struct TimerProbe {
    int calls = 0;
    bool armedInside = true;
    bool enabledInside = false;
    bool rearm = false;
    IOTimerEventSource *senderSeen = nullptr;
    OSObject *ownerSeen = nullptr;
};

class TimerOwner : public OSObject {
public:
    TimerProbe *probe = nullptr;

    PIANO_MOCK_CLASS_NAME(TimerOwner, OSObject)
};

void timerAction(OSObject *owner, IOTimerEventSource *sender)
{
    TimerProbe *probe = static_cast<TimerOwner *>(owner)->probe;

    probe->calls++;
    probe->armedInside = sender->mockIsArmed();
    probe->enabledInside = sender->isEnabled();
    probe->senderSeen = sender;
    probe->ownerSeen = owner;
    if (probe->rearm) {
        (void)sender->setTimeoutMS(10u);
    }
}

/* ---- interrupt callback state ------------------------------------------------------- */

struct IrqProbe {
    int calls = 0;
    int lastCount = -1;
    IOInterruptEventSource *senderSeen = nullptr;
    OSObject *ownerSeen = nullptr;
};

class IrqOwner : public OSObject {
public:
    IrqProbe *probe = nullptr;

    PIANO_MOCK_CLASS_NAME(IrqOwner, OSObject)
};

void irqAction(OSObject *owner, IOInterruptEventSource *sender, int count)
{
    IrqProbe *probe = static_cast<IrqOwner *>(owner)->probe;

    probe->calls++;
    probe->lastCount = count;
    probe->senderSeen = sender;
    probe->ownerSeen = owner;
}

/* ---- work-loop runAction state ------------------------------------------------------ */

struct ActionProbe {
    IOWorkLoop *loop = nullptr;
    bool sawInGate = false;
    bool sawOnThread = false;
    OSObject *targetSeen = nullptr;
    void *arg0Seen = nullptr;
    void *arg1Seen = nullptr;
    void *arg2Seen = nullptr;
    void *arg3Seen = nullptr;
    int calls = 0;
};

IOReturn workLoopAction(OSObject *target, void *arg0, void *arg1, void *arg2, void *arg3)
{
    ActionProbe *probe = static_cast<ActionProbe *>(arg0);

    probe->calls++;
    probe->sawInGate = probe->loop != nullptr && probe->loop->inGate();
    probe->sawOnThread = probe->loop != nullptr && probe->loop->onThread();
    probe->targetSeen = target;
    probe->arg0Seen = arg0;
    probe->arg1Seen = arg1;
    probe->arg2Seen = arg2;
    probe->arg3Seen = arg3;
    return 42;
}
class CountingEventSource : public IOEventSource {
public:
    int checks = 0;
    bool moreOnce = false;

    bool checkForWork() override
    {
        checks++;
        if (moreOnce && checks == 1) {
            moreOnce = false;
            return true;
        }
        return false;
    }

    PIANO_MOCK_CLASS_NAME(CountingEventSource, IOEventSource)
};

/* ---- IOLock / IORecursiveLock / IOSimpleLock ---------------------------------------- */

void testIOLocks()
{
    IOLock *lock = IOLockAlloc();

    CHECK(lock != nullptr);
    CHECK(mockIOLockIsLocked(lock) == 0);
    CHECK(mockIOLockLockCount(lock) == 0u);

    IOLockLock(lock);
    CHECK(mockIOLockIsLocked(lock) != 0);
    CHECK(mockIOLockLockCount(lock) == 1u);
    CHECK(IOLockTryLock(lock) == 0);
    CHECK(mockIOLockLockCount(lock) == 1u);
    IOLockUnlock(lock);
    CHECK(mockIOLockIsLocked(lock) == 0);
    CHECK(mockIOLockLockCount(lock) == 0u);

    CHECK(IOLockTryLock(lock) != 0);
    CHECK(mockIOLockLockCount(lock) == 1u);
    IOUnlock(lock);
    IOTakeLock(lock);
    CHECK(mockIOLockIsLocked(lock) != 0);
    CHECK(IOTryLock(lock) == 0);
    IOUnlock(lock);
    CHECK(mockIOLockIsLocked(lock) == 0);

    IOLockAssert(lock, kIOLockAssertNotOwned);
    IOLockLock(lock);
    IOLockAssert(lock, kIOLockAssertOwned);
    IOLockLock(lock); /* host mock counts balanced nested lock/unlock pairs */
    CHECK(mockIOLockLockCount(lock) == 2u);
    IOLockUnlock(lock);
    CHECK(mockIOLockLockCount(lock) == 1u);
    IOLockUnlock(lock);
    CHECK(mockIOLockLockCount(lock) == 0u);

    IOLockFree(lock);
    IOLockFree(nullptr);
    CHECK(mockIOLockIsLocked(nullptr) == 0);
    CHECK(mockIOLockLockCount(nullptr) == 0u);
}

void testIORecursiveLock()
{
    IORecursiveLock *lock = IORecursiveLockAlloc();

    CHECK(lock != nullptr);
    CHECK(IORecursiveLockHaveLock(lock) == 0);
    IORecursiveLockLock(lock);
    CHECK(IORecursiveLockHaveLock(lock) != 0);
    IORecursiveLockLock(lock);
    CHECK(IORecursiveLockHaveLock(lock) != 0);
    CHECK(IORecursiveLockTryLock(lock) != 0); /* same (only) host thread may recurse */
    CHECK(IORecursiveLockHaveLock(lock) != 0);

    IORecursiveLockUnlock(lock);
    CHECK(IORecursiveLockHaveLock(lock) != 0);
    IORecursiveLockUnlock(lock);
    CHECK(IORecursiveLockHaveLock(lock) != 0);
    IORecursiveLockUnlock(lock);
    CHECK(IORecursiveLockHaveLock(lock) == 0);
    IORecursiveLockUnlock(lock); /* extra unlock is a safe no-op */
    CHECK(IORecursiveLockHaveLock(lock) == 0);

    IORecursiveLockFree(lock);
    IORecursiveLockFree(nullptr);
}

void testIOSimpleLock()
{
    IOSimpleLock *lock = IOSimpleLockAlloc();

    CHECK(lock != nullptr);
    IOSimpleLockLock(lock);
    CHECK(IOSimpleLockTryLock(lock) == 0);
    IOSimpleLockUnlock(lock);
    CHECK(IOSimpleLockTryLock(lock) != 0);
    IOSimpleLockUnlock(lock);

    IOInterruptState state = IOSimpleLockLockDisableInterrupt(lock);
    CHECK(state == (IOInterruptState)1);
    CHECK(IOSimpleLockTryLock(lock) == 0);
    IOSimpleLockUnlockEnableInterrupt(lock, state);
    CHECK(IOSimpleLockTryLock(lock) != 0);
    IOSimpleLockUnlock(lock);
    IOSimpleLockFree(lock);

    IOSimpleLock stackLock;
    stackLock.lockCount = 7u;
    IOSimpleLockInit(&stackLock);
    CHECK(IOSimpleLockTryLock(&stackLock) != 0);
    IOSimpleLockUnlock(&stackLock);
    CHECK(IOSimpleLockTryLock(&stackLock) != 0);
    IOSimpleLockUnlock(&stackLock);
}

/* ---- IODeviceMemory ----------------------------------------------------------------- */

void testIODeviceMemory()
{
    static_assert(sizeof(IOPhysicalLength) == sizeof(IOByteCount),
                  "IOPhysicalLength aliases IOByteCount");

    IODeviceMemory *memory =
        IODeviceMemory::withRange((IOPhysicalAddress)0x88000u, (IOByteCount)0x4000u);

    CHECK(memory != nullptr);
    CHECK(memory->getPhysicalAddress() == (IOPhysicalAddress)0x88000u);
    CHECK(memory->getLength() == (IOByteCount)0x4000u);
    CHECK(memory->getBytes() == (void *)(uintptr_t)0x88000u);

    IOMemoryMap *map = memory->map();
    CHECK(map != nullptr);
    CHECK(map->getVirtualAddress() == (IOVirtualAddress)0x88000u);
    CHECK(map->getPhysicalAddress() == memory->getPhysicalAddress());
    CHECK(map->getLength() == memory->getLength());
    CHECK(map->getBytes() == memory->getBytes());
    map->release();

    CHECK(memory->getRetainCount() == 1);
    memory->release();
}

/* ---- IORegistryEntry::compareName / fromPath --------------------------------------- */

void testRegistryNameAndPaths()
{
    IOService *entry = new IOService();

    CHECK(entry->setName("piano-node"));
    OSString *matching = OSString::withCString("piano-node");
    OSString *other = OSString::withCString("piano-other");
    CHECK(matching != nullptr && other != nullptr);

    CHECK(entry->compareName(matching) == true);
    CHECK(entry->compareName(other) == false);
    CHECK(entry->compareName(static_cast<OSString *>(nullptr)) == false);

    OSString *matched = nullptr;
    CHECK(entry->compareName(matching, &matched) == true);
    CHECK(matched == matching);
    CHECK(matching->getRetainCount() == 2);
    matched->release();
    matched = nullptr;
    CHECK(entry->compareName(other, &matched) == false);
    CHECK(matched == nullptr);

    matching->release();
    other->release();
    entry->release();

    /* fromPath: XNU-compatible +1 retain semantics, shared across translation units. */
    IOService *chosen = new IOService();

    CHECK(chosen->setProperty("piano-boot-args", "piano-touch=3"));
    IORegistryEntry::mockClearPaths();
    CHECK(IORegistryEntry::fromPath("/chosen", gIODTPlane) == nullptr);
    IORegistryEntry::mockSetPathEntry("/chosen", chosen, gIODTPlane);

    IORegistryEntry *found = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    CHECK(found == chosen);
    CHECK(found->getRetainCount() == 2);
    OSString *args = OSDynamicCast(OSString, found->getProperty("piano-boot-args"));
    CHECK(args != nullptr && std::strcmp(args->getCStringNoCopy(), "piano-touch=3") == 0);
    found->release();
    CHECK(chosen->getRetainCount() == 1);

    CHECK(IORegistryEntry::fromPath("/chosen", gIOServicePlane) == nullptr);
    IORegistryEntry *anyPlane = IORegistryEntry::fromPath("/chosen", nullptr);
    CHECK(anyPlane == chosen);
    anyPlane->release();
    CHECK(IORegistryEntry::fromPath("/missing", gIODTPlane) == nullptr);

    IORegistryEntry::mockClearPaths();
    CHECK(IORegistryEntry::fromPath("/chosen", gIODTPlane) == nullptr);
    CHECK(chosen->setProperty("temp-key", "temp-value"));
    CHECK(chosen->getProperty("temp-key") != nullptr);
    chosen->removeProperty("temp-key");
    CHECK(chosen->getProperty("temp-key") == nullptr);
    chosen->removeProperty(nullptr);
    chosen->release();

    /* PE_boot_args returns char * matching CommandLine (real XNU signature). */
    (void)mock_pe_set_boot_args("piano-touch=3 -v");
    char *bootArgsStr = PE_boot_args();
    CHECK(bootArgsStr != nullptr && std::strcmp(bootArgsStr, "piano-touch=3 -v") == 0);
}

/* ---- IOService::setDeviceMemory / getDeviceMemory / mapDeviceMemoryWithIndex -------- */

void testDeviceMemoryArray()
{
    IOService *service = new IOService();
    IODeviceMemory *mem0 = IODeviceMemory::withBuffer((void *)(uintptr_t)0x1000u, 0x100u, 0x1000u);
    IODeviceMemory *mem1 = IODeviceMemory::withBuffer((void *)(uintptr_t)0x2000u, 0x200u, 0x2000u);
    OSArray *array = OSArray::withCapacity(2u);

    CHECK(mem0 != nullptr && mem1 != nullptr && array != nullptr);
    CHECK(array->setObject(0u, mem0));
    CHECK(array->setObject(1u, mem1));
    mem0->release(); /* the array now owns the creator's reference */
    mem1->release();

    CHECK(service->getDeviceMemory() == nullptr);
    CHECK(service->getDeviceMemoryWithIndex(0u) == nullptr);

    service->setDeviceMemory(array);
    CHECK(service->getDeviceMemory() == array);
    CHECK(service->getProperty("IODeviceMemory") == array);
    CHECK(service->getDeviceMemoryWithIndex(0u) == mem0);
    CHECK(service->getDeviceMemoryWithIndex(1u) == mem1);
    CHECK(service->getDeviceMemoryWithIndex(2u) == nullptr);
    CHECK(mem0->getRetainCount() == 2); /* array + service */
    CHECK(mem1->getRetainCount() == 2);
    CHECK(array->getRetainCount() == 2); /* creator + "IODeviceMemory" property */

    IOMemoryMap *map = service->mapDeviceMemoryWithIndex(0u);
    CHECK(map != nullptr);
    CHECK(map->getLength() == 0x100u);
    CHECK(map->getPhysicalAddress() == 0x1000u);
    CHECK(service->mockMapCount() == 1u);
    map->release();

    /* Replacing the array releases the old entries (the old array still holds them). */
    IODeviceMemory *mem2 = IODeviceMemory::withBuffer((void *)(uintptr_t)0x3000u, 0x300u, 0x3000u);
    OSArray *replacement = OSArray::withCapacity(1u);
    CHECK(mem2 != nullptr && replacement != nullptr);
    CHECK(replacement->setObject(0u, mem2));
    mem2->release();
    service->setDeviceMemory(replacement);
    CHECK(service->getDeviceMemory() == replacement);
    CHECK(service->getDeviceMemoryWithIndex(0u) == mem2);
    CHECK(service->getDeviceMemoryWithIndex(1u) == nullptr);
    CHECK(mem0->getRetainCount() == 1);
    CHECK(mem1->getRetainCount() == 1);
    CHECK(mem2->getRetainCount() == 2);
    array->release();       /* frees mem0 / mem1 with the old array */
    replacement->release(); /* property still owns replacement */

    /* setDeviceMemory(nullptr) clears both the property and the index table. */
    service->setDeviceMemory(nullptr);
    CHECK(service->getDeviceMemory() == nullptr);
    CHECK(service->getProperty("IODeviceMemory") == nullptr);
    CHECK(service->getDeviceMemoryWithIndex(0u) == nullptr);
    service->release();
}

void testDeviceMemoryCap()
{
    IOService *service = new IOService();
    OSArray *array = OSArray::withCapacity(20u);

    CHECK(array != nullptr);
    for (unsigned int i = 0; i < 20u; i++) {
        IODeviceMemory *memory = IODeviceMemory::withBuffer(
            (void *)(uintptr_t)(0x1000u + i * 0x100u), 0x100u,
            (IOPhysicalAddress)(0x1000u + i * 0x100u));
        CHECK(memory != nullptr);
        CHECK(array->setObject(i, memory));
        memory->release();
    }
    service->setDeviceMemory(array);
    CHECK(service->getDeviceMemoryWithIndex(0u) != nullptr);
    CHECK(service->getDeviceMemoryWithIndex(15u) != nullptr);
    CHECK(service->getDeviceMemoryWithIndex(16u) == nullptr);
    CHECK(service->getDeviceMemoryWithIndex(19u) == nullptr);
    CHECK(array->getCount() == 20u);
    CHECK(service->getDeviceMemory() == array);
    service->setDeviceMemory(nullptr);
    array->release();
    service->release();
}

/* ---- IOWorkLoop --------------------------------------------------------------------- */

void testWorkLoop()
{
    TestOwner *owner = new TestOwner();
    IOWorkLoop *loop = IOWorkLoop::workLoop();

    CHECK(owner != nullptr && loop != nullptr);
    CHECK(loop->inGate() == false);
    CHECK(loop->onThread() == true);
    CHECK(loop->mockEventSourceCount() == 0u);
    CHECK(loop->runAction(nullptr, owner) == kIOReturnBadArgument);

    IOEventSource *source = new IOEventSource();
    CHECK(source != nullptr);
    CHECK(source->init(nullptr) == false);
    CHECK(source->init(owner) == true);
    CHECK(source->isEnabled() == true);
    CHECK(source->getWorkLoop() == nullptr);
    CHECK(source->mockOwner() == owner);
    CHECK(source->checkForWork() == false);

    /* accessors that mirror the real IOEventSource ivars */
    source->setRefcon((void *)(uintptr_t)0x77u);
    CHECK(source->getRefcon() == (void *)(uintptr_t)0x77u);
    source->setAction(nullptr);
    CHECK(source->getAction() == nullptr);
    source->setNext(nullptr);
    CHECK(source->getNext() == nullptr);

    CHECK(loop->addEventSource(nullptr) == kIOReturnBadArgument);
    CHECK(loop->addEventSource(source) == kIOReturnSuccess);
    CHECK(source->getWorkLoop() == loop);
    CHECK(source->getRetainCount() == 2);
    CHECK(loop->mockEventSourceCount() == 1u);
    CHECK(loop->addEventSource(source) == kIOReturnNoMemory); /* duplicate */
    CHECK(source->getRetainCount() == 2);
    CHECK(loop->mockEventSourceCount() == 1u);

    source->disable();
    CHECK(source->isEnabled() == false);
    loop->enableAllEventSources();
    CHECK(source->isEnabled() == true);
    loop->disableAllEventSources();
    CHECK(source->isEnabled() == false);

    ActionProbe probe;
    probe.loop = loop;
    CHECK(loop->runAction(&workLoopAction, owner, &probe, (void *)(uintptr_t)0x1111u,
                          (void *)(uintptr_t)0x2222u, (void *)(uintptr_t)0x3333u) == 42);
    CHECK(probe.calls == 1);
    CHECK(probe.sawInGate == true);
    CHECK(probe.sawOnThread == true);
    CHECK(probe.targetSeen == owner);
    CHECK(probe.arg0Seen == &probe);
    CHECK(probe.arg1Seen == (void *)(uintptr_t)0x1111u);
    CHECK(probe.arg2Seen == (void *)(uintptr_t)0x2222u);
    CHECK(probe.arg3Seen == (void *)(uintptr_t)0x3333u);
    CHECK(loop->inGate() == false);

    CHECK(loop->removeEventSource(nullptr) == kIOReturnBadArgument);
    CHECK(loop->removeEventSource(source) == kIOReturnSuccess);
    CHECK(source->getWorkLoop() == nullptr);
    CHECK(source->getRetainCount() == 1);
    CHECK(loop->mockEventSourceCount() == 0u);
    CHECK(loop->removeEventSource(source) == kIOReturnBadArgument);
    source->release();
    /* runEventSources() polls every source until none reports more work. */
    CountingEventSource *counting = new CountingEventSource();
    CHECK(counting != nullptr);
    CHECK(counting->init(owner) == true);
    counting->moreOnce = true;
    CHECK(counting->onThread() == true);
    CHECK(loop->addEventSource(counting) == kIOReturnSuccess);
    CHECK(loop->runEventSources() == true);
    CHECK(counting->checks == 2);
    CHECK(loop->inGate() == false);
    CHECK(loop->removeEventSource(counting) == kIOReturnSuccess);
    counting->release();

    /* Full registry: 32 accepted, the 33rd is rejected with kIOReturnNoMemory. */
    IOEventSource *sources[IOWorkLoop::kMockMaxEventSources + 1u];
    for (unsigned int i = 0; i < IOWorkLoop::kMockMaxEventSources + 1u; i++) {
        sources[i] = new IOEventSource();
        CHECK(sources[i] != nullptr);
        CHECK(sources[i]->init(owner) == true);
    }
    for (unsigned int i = 0; i < IOWorkLoop::kMockMaxEventSources; i++) {
        CHECK(loop->addEventSource(sources[i]) == kIOReturnSuccess);
    }
    CHECK(loop->mockEventSourceCount() == IOWorkLoop::kMockMaxEventSources);
    CHECK(loop->addEventSource(sources[IOWorkLoop::kMockMaxEventSources]) == kIOReturnNoMemory);
    CHECK(sources[IOWorkLoop::kMockMaxEventSources]->getWorkLoop() == nullptr);
    CHECK(sources[IOWorkLoop::kMockMaxEventSources]->getRetainCount() == 1);

    /* free() releases every remaining source and clears its work-loop back-pointer. */
    loop->release();
    for (unsigned int i = 0; i < IOWorkLoop::kMockMaxEventSources; i++) {
        CHECK(sources[i]->getWorkLoop() == nullptr);
        CHECK(sources[i]->getRetainCount() == 1);
        sources[i]->release();
    }
    sources[IOWorkLoop::kMockMaxEventSources]->release();
    owner->release();

    IOWorkLoop *optionsLoop = IOWorkLoop::workLoopWithOptions(1u);
    CHECK(optionsLoop != nullptr);
    optionsLoop->release();
}

/* ---- IOTimerEventSource ------------------------------------------------------------- */

void testTimerEventSource()
{
    TimerOwner *owner = new TimerOwner();
    TimerProbe probe;
    owner->probe = &probe;

    IOTimerEventSource *timer =
        IOTimerEventSource::timerEventSource(owner, &timerAction);
    CHECK(timer != nullptr);
    CHECK(timer->isEnabled() == true); /* real XNU timers start enabled */
    CHECK(timer->mockIsArmed() == false);
    CHECK(timer->mockTimeoutUs() == 0u);
    CHECK(timer->mockFireCount() == 0u);
    CHECK(timer->getWorkLoop() == nullptr);
    CHECK(timer->mockOwner() == owner);
    CHECK(timer->mockFire() == false); /* not armed yet */
    CHECK(probe.calls == 0);

    CHECK(timer->setTimeoutMS(50u) == kIOReturnSuccess);
    CHECK(timer->mockIsArmed() == true);
    CHECK(timer->mockTimeoutUs() == 50000u);
    CHECK(timer->mockFire() == true);
    CHECK(probe.calls == 1);
    CHECK(probe.senderSeen == timer);
    CHECK(probe.ownerSeen == owner);
    CHECK(probe.armedInside == false); /* disarmed BEFORE the callback ran */
    CHECK(probe.enabledInside == true);
    CHECK(timer->mockFireCount() == 1u);
    CHECK(timer->mockIsArmed() == false);
    CHECK(timer->mockTimeoutUs() == 0u);
    CHECK(timer->mockFire() == false);
    CHECK(probe.calls == 1);

    CHECK(timer->setTimeoutUS(1234u) == kIOReturnSuccess);
    CHECK(timer->mockTimeoutUs() == 1234u);
    CHECK(timer->setTimeoutTicks(2u) == kIOReturnSuccess);
    CHECK(timer->mockTimeoutUs() == 20000u); /* 100 Hz tick: 10 ms each */
    timer->cancelTimeout();
    CHECK(timer->mockIsArmed() == false);
    CHECK(timer->mockTimeoutUs() == 0u);
    CHECK(timer->mockFire() == false);
    CHECK(timer->mockFireCount() == 1u);

    /* A disabled timer does not fire and stays armed. */
    CHECK(timer->setTimeoutMS(10u) == kIOReturnSuccess);
    timer->disable();
    CHECK(timer->isEnabled() == false);
    CHECK(timer->mockIsArmed() == true);
    CHECK(timer->mockFire() == false);
    CHECK(timer->mockFireCount() == 1u);
    CHECK(probe.calls == 1);
    CHECK(timer->mockIsArmed() == true);
    timer->enable();
    CHECK(timer->mockFire() == true);
    CHECK(timer->mockFireCount() == 2u);
    CHECK(probe.calls == 2);

    /* Periodic timer: re-arming from inside the callback leaves it armed. */
    probe.rearm = true;
    CHECK(timer->setTimeoutMS(5u) == kIOReturnSuccess);
    CHECK(timer->mockFire() == true);
    CHECK(probe.calls == 3);
    CHECK(timer->mockIsArmed() == true);
    CHECK(timer->mockTimeoutUs() == 10000u); /* re-armed to 10 ms inside the callback */
    CHECK(timer->mockFireCount() == 3u);
    CHECK(timer->mockFire() == true);
    CHECK(timer->mockFireCount() == 4u);
    CHECK(timer->mockIsArmed() == true);
    probe.rearm = false;
    timer->cancelTimeout();
    CHECK(timer->mockIsArmed() == false);
    timer->release();

    /* Options factory, and a timer with no action can arm but never fires. */
    IOTimerEventSource *optionsTimer =
        IOTimerEventSource::timerEventSource(0u, owner, &timerAction);
    CHECK(optionsTimer != nullptr);
    CHECK(optionsTimer->isEnabled() == true);
    optionsTimer->release();

    IOTimerEventSource *noAction = IOTimerEventSource::timerEventSource(owner);
    CHECK(noAction != nullptr);
    CHECK(noAction->isEnabled() == true);
    CHECK(noAction->setTimeoutMS(1u) == kIOReturnSuccess);
    CHECK(noAction->mockIsArmed() == true);
    CHECK(noAction->mockFire() == false);
    CHECK(noAction->mockFireCount() == 0u);
    noAction->release();

    /* init requires a non-null owner, as in real XNU. */
    CHECK(IOTimerEventSource::timerEventSource(nullptr, &timerAction) == nullptr);

    /* Work-loop membership. */
    IOWorkLoop *loop = IOWorkLoop::workLoop();
    IOTimerEventSource *loopTimer =
        IOTimerEventSource::timerEventSource(owner, &timerAction);
    CHECK(loop != nullptr && loopTimer != nullptr);
    CHECK(loop->addEventSource(loopTimer) == kIOReturnSuccess);
    CHECK(loopTimer->getWorkLoop() == loop);
    CHECK(loop->mockEventSourceCount() == 1u);
    CHECK(loop->removeEventSource(loopTimer) == kIOReturnSuccess);
    CHECK(loopTimer->getWorkLoop() == nullptr);
    loopTimer->release();
    loop->release();

    owner->release();
}

/* ---- IOInterruptEventSource --------------------------------------------------------- */

void testInterruptEventSource()
{
    IOService *provider = new IOService();
    IrqOwner *owner = new IrqOwner();
    IrqProbe probe;
    owner->probe = &probe;

    IOInterruptEventSource *source =
        IOInterruptEventSource::interruptEventSource(owner, &irqAction, provider, 3);
    CHECK(source != nullptr);
    CHECK(source->isEnabled() == false); /* real XNU: starts DISABLED */
    CHECK(source->getProvider() == provider);
    CHECK(source->getIntIndex() == 3);
    CHECK(source->mockTriggerCount() == 0u);
    CHECK(source->mockTrigger() == false);
    CHECK(source->mockTriggerCount() == 0u);
    CHECK(probe.calls == 0);
    source->interruptOccurred(nullptr, provider, 3);
    CHECK(probe.calls == 0);

    source->enable();
    CHECK(source->isEnabled() == true);
    CHECK(source->mockTrigger() == true);
    CHECK(probe.calls == 1);
    CHECK(probe.lastCount == 1);
    CHECK(probe.senderSeen == source);
    CHECK(probe.ownerSeen == owner);
    CHECK(source->mockTriggerCount() == 1u);
    CHECK(source->mockTrigger(4) == true);
    CHECK(probe.calls == 2);
    CHECK(probe.lastCount == 4);
    CHECK(source->mockTriggerCount() == 2u);
    source->interruptOccurred(nullptr, provider, 3);
    CHECK(probe.calls == 3);
    CHECK(probe.lastCount == 1);
    CHECK(source->mockTriggerCount() == 2u);

    source->disable();
    CHECK(source->isEnabled() == false);
    CHECK(source->mockTrigger() == false);
    CHECK(source->mockTriggerCount() == 2u);
    CHECK(probe.calls == 3);
    source->interruptOccurred(nullptr, provider, 3);
    CHECK(probe.calls == 3);
    source->release();

    /* Defaults: no provider, interrupt index 0. */
    IOInterruptEventSource *plain =
        IOInterruptEventSource::interruptEventSource(owner, &irqAction);
    CHECK(plain != nullptr);
    CHECK(plain->getProvider() == nullptr);
    CHECK(plain->getIntIndex() == 0);
    CHECK(plain->isEnabled() == false);
    plain->enable();
    CHECK(plain->mockTrigger() == true);
    CHECK(plain->mockTriggerCount() == 1u);
    plain->release();

    /* A negative interrupt index is rejected, matching real XNU init(). */
    CHECK(IOInterruptEventSource::interruptEventSource(owner, &irqAction, provider, -1) ==
          nullptr);

    /* Null action: enable() works, trigger/interruptOccurred are safe no-ops. */
    IOInterruptEventSource *noAction =
        IOInterruptEventSource::interruptEventSource(owner, nullptr, provider);
    CHECK(noAction != nullptr);
    CHECK(noAction->isEnabled() == false);
    noAction->enable();
    CHECK(noAction->isEnabled() == true);
    CHECK(noAction->mockTrigger() == false);
    noAction->interruptOccurred(nullptr, provider, 0);
    CHECK(noAction->mockTriggerCount() == 0u);
    noAction->release();

    /* Work-loop membership. */
    IOWorkLoop *loop = IOWorkLoop::workLoop();
    IOInterruptEventSource *loopSource =
        IOInterruptEventSource::interruptEventSource(owner, &irqAction, provider, 1);
    CHECK(loop != nullptr && loopSource != nullptr);
    CHECK(loop->addEventSource(loopSource) == kIOReturnSuccess);
    CHECK(loopSource->getWorkLoop() == loop);
    CHECK(loopSource->isEnabled() == false);
    loopSource->enable();
    CHECK(loopSource->mockTrigger() == true);
    CHECK(loop->removeEventSource(loopSource) == kIOReturnSuccess);
    CHECK(loopSource->getWorkLoop() == nullptr);
    loopSource->release();
    loop->release();

    owner->release();
    provider->release();
}

/* ---- IOService attach ownership ----------------------------------------------------- */

void testServiceAttachOwnership()
{
    TrackedService::liveCount = 0;

    IOService *provider = new IOService();
    TrackedService *child = new TrackedService();
    CHECK(provider != nullptr && child != nullptr);
    CHECK(child->getRetainCount() == 1);

    /* attach() retains the child and records an owned entry on the provider. */
    CHECK(child->attach(provider) == true);
    CHECK(child->getRetainCount() == 2);
    CHECK(provider->mockChildCount() == 1u);
    CHECK(child->getProvider() == provider);
    CHECK(TrackedService::liveCount == 1);

    /* Duplicate attach on the same provider must not take a second retain. */
    CHECK(child->attach(provider) == true);
    CHECK(child->getRetainCount() == 2);
    CHECK(provider->mockChildCount() == 1u);

    /* Dropping the creator's reference leaves the provider owning the child. */
    child->release();
    CHECK(TrackedService::liveCount == 1);
    CHECK(child->getRetainCount() == 1);

    /* provider->free() releases the owned child exactly once (ASan would flag double free). */
    provider->release();
    CHECK(TrackedService::liveCount == 0);

    /* detach() releases an owned child; the creator then drops the last reference. */
    provider = new IOService();
    child = new TrackedService();
    CHECK(child->attach(provider) == true);
    CHECK(child->getRetainCount() == 2);
    child->detach(provider);
    CHECK(child->getProvider() == nullptr);
    CHECK(provider->mockChildCount() == 0u);
    CHECK(child->getRetainCount() == 1);
    CHECK(TrackedService::liveCount == 1);
    child->release();
    CHECK(TrackedService::liveCount == 0);
    provider->release();

    /* mockAddChild() stays non-owning: provider free() must not release the child. */
    provider = new IOService();
    child = new TrackedService();
    provider->mockAddChild(child);
    CHECK(provider->mockChildCount() == 1u);
    CHECK(child->getRetainCount() == 1);
    CHECK(child->getProvider() == provider);
    provider->release();
    CHECK(TrackedService::liveCount == 1);
    CHECK(child->getProvider() == nullptr);
    CHECK(child->getRetainCount() == 1);
    child->release();
    CHECK(TrackedService::liveCount == 0);

    /* detach() on a non-owned link must not release the child. */
    provider = new IOService();
    child = new TrackedService();
    provider->mockAddChild(child);
    child->detach(provider);
    CHECK(provider->mockChildCount() == 0u);
    CHECK(child->getRetainCount() == 1);
    CHECK(TrackedService::liveCount == 1);
    child->release();
    CHECK(TrackedService::liveCount == 0);
    provider->release();

    /* mockRemoveChild() on an owned link releases the provider's reference exactly once. */
    provider = new IOService();
    child = new TrackedService();
    CHECK(child->attach(provider) == true);
    child->release(); /* provider is the sole owner */
    CHECK(TrackedService::liveCount == 1);
    provider->mockRemoveChild(child);
    CHECK(TrackedService::liveCount == 0);
    CHECK(provider->mockChildCount() == 0u);
    provider->release();
}

/* ---- IOService::getWorkLoop --------------------------------------------------------- */

void testServiceWorkLoop()
{
    IOService *service = new IOService();
    IOWorkLoop *lazy = service->getWorkLoop();

    CHECK(lazy != nullptr);
    CHECK(service->getWorkLoop() == lazy);
    CHECK(lazy->getRetainCount() == 1); /* owned by the service */

    IOWorkLoop *external = IOWorkLoop::workLoop();
    CHECK(external != nullptr);
    service->mockSetWorkLoop(external);
    CHECK(service->getWorkLoop() == external); /* override wins over the lazy loop */
    CHECK(external->getRetainCount() == 1);    /* non-owning override */
    service->release();
    CHECK(external->getRetainCount() == 1);    /* still alive after the service is gone */
    external->release();

    /* Provider inheritance: a child with no override returns the provider's work loop. */
    IOService *provider = new IOService();
    IOService *child = new IOService();
    CHECK(child->attach(provider) == true);
    IOWorkLoop *providerLoop = provider->getWorkLoop();
    CHECK(providerLoop != nullptr);
    CHECK(child->getWorkLoop() == providerLoop);
    child->detach(provider);
    child->release();
    provider->release();

    /* mockSetWorkLoop() overrides the provider's work loop too. */
    provider = new IOService();
    child = new IOService();
    IOWorkLoop *overrideLoop = IOWorkLoop::workLoop();
    child->mockSetWorkLoop(overrideLoop);
    CHECK(child->attach(provider) == true);
    CHECK(child->getWorkLoop() == overrideLoop);
    child->detach(provider);
    child->release();
    overrideLoop->release();
    provider->release();
}

/* ---- multi-TU link probe ------------------------------------------------------------ */

void testSecondTu()
{
    CHECK(mockXnuSecondTuProbe() == 0);
}

} /* namespace */

int main()
{
    testIOLocks();
    testIORecursiveLock();
    testIOSimpleLock();
    testIODeviceMemory();
    testRegistryNameAndPaths();
    testDeviceMemoryArray();
    testDeviceMemoryCap();
    testWorkLoop();
    testTimerEventSource();
    testInterruptEventSource();
    testServiceAttachOwnership();
    testServiceWorkLoop();
    testSecondTu();

    if (gFailures != 0) {
        printf("mock_xnu_test: FAIL: %d failure(s) in %d checks\n", gFailures, gChecks);
        return 1;
    }
    printf("mock_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
