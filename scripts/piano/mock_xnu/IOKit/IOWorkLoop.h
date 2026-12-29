/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IOWorkLoop.h — host-test-only mock work loop and event-source registry.
 *
 * The host mock has no dedicated kernel thread: the test thread plays the work-loop
 * thread.  It keeps an owning registry of up to kMockMaxEventSources IOEventSource
 * objects (addEventSource() retains, removeEventSource() releases), and runAction()
 * executes the supplied action synchronously with inGate_ set across the call so
 * tests can observe gate state from inside the action.  onThread() reports true
 * because every host-side callback runs on the calling (work-loop) thread.
 *
 * This is NOT Apple code and must never be shipped in a kernel or a device payload.
 */
#ifndef PIANO_MOCK_IOKIT_IOWORKLOOP_H
#define PIANO_MOCK_IOKIT_IOWORKLOOP_H

#include <libkern/c++/OSObject.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOEventSource.h>

class IOWorkLoop : public OSObject {
public:
    static constexpr unsigned int kMockMaxEventSources = 32;

    typedef IOReturn (*Action)(OSObject *target, void *arg0, void *arg1, void *arg2,
                               void *arg3);

    IOWorkLoop() = default;
    ~IOWorkLoop() override = default;

    static IOWorkLoop *workLoop()
    {
        IOWorkLoop *loop = new IOWorkLoop();

        if (loop != nullptr && !loop->init()) {
            loop->release();
            return nullptr;
        }
        return loop;
    }

    static IOWorkLoop *workLoopWithOptions(IOOptionBits options = 0)
    {
        (void)options;
        return workLoop();
    }

    bool init() override
    {
        eventSourceCount_ = 0;
        inGate_ = false;
        return true;
    }

    /* Retains newEvent and points it back at this work loop.  Duplicate registrations
     * and a full registry are rejected with kIOReturnNoMemory (null is BadArgument). */
    virtual IOReturn addEventSource(IOEventSource *newEvent)
    {
        if (newEvent == nullptr) {
            return kIOReturnBadArgument;
        }
        for (unsigned int i = 0; i < eventSourceCount_; i++) {
            if (eventSources_[i] == newEvent) {
                return kIOReturnNoMemory;
            }
        }
        if (eventSourceCount_ >= kMockMaxEventSources) {
            return kIOReturnNoMemory;
        }
        newEvent->retain();
        eventSources_[eventSourceCount_++] = newEvent;
        newEvent->setWorkLoop(this);
        return kIOReturnSuccess;
    }

    /* Clears the work-loop back-pointer and releases the caller's source. */
    virtual IOReturn removeEventSource(IOEventSource *toRemove)
    {
        if (toRemove == nullptr) {
            return kIOReturnBadArgument;
        }
        for (unsigned int i = 0; i < eventSourceCount_; i++) {
            if (eventSources_[i] == toRemove) {
                for (unsigned int j = i + 1u; j < eventSourceCount_; j++) {
                    eventSources_[j - 1u] = eventSources_[j];
                }
                eventSourceCount_--;
                eventSources_[eventSourceCount_] = nullptr;
                toRemove->setWorkLoop(nullptr);
                toRemove->release();
                return kIOReturnSuccess;
            }
        }
        return kIOReturnBadArgument;
    }

    /* Clears the work loop back-pointer and releases every remaining source.  The slot
     * is cleared before release() so a re-entrant callback cannot see it twice. */
    void free() override
    {
        while (eventSourceCount_ > 0u) {
            IOEventSource *source = eventSources_[eventSourceCount_ - 1u];
            eventSources_[eventSourceCount_ - 1u] = nullptr;
            eventSourceCount_--;
            if (source != nullptr) {
                source->setWorkLoop(nullptr);
                source->release();
            }
        }
        inGate_ = false;
        OSObject::free();
    }

    virtual IOReturn runAction(Action action, OSObject *target, void *arg0 = nullptr,
                               void *arg1 = nullptr, void *arg2 = nullptr,
                               void *arg3 = nullptr)
    {
        bool wasInGate;
        IOReturn result;

        if (action == nullptr) {
            return kIOReturnBadArgument;
        }
        wasInGate = inGate_;
        inGate_ = true;
        result = action(target, arg0, arg1, arg2, arg3);
        inGate_ = wasInGate;
        return result;
    }

    /* Calls checkForWork() on every registered source while inGate() is set, repeating
     * while any source reports more work (bounded at 64 passes to keep a buggy source
     * from hanging a host test).  Always returns true, like a running work loop. */
    virtual bool runEventSources()
    {
        unsigned int passes = 0;

        while (passes < 64u) {
            bool more = false;
            bool wasInGate = inGate_;

            passes++;
            inGate_ = true;
            for (unsigned int i = 0; i < eventSourceCount_; i++) {
                if (eventSources_[i] != nullptr && eventSources_[i]->checkForWork()) {
                    more = true;
                }
            }
            inGate_ = wasInGate;
            if (!more) {
                break;
            }
        }
        return true;
    }

    virtual bool inGate() const { return inGate_; }
    /* No separate work-loop thread exists in the host mock: the calling thread is the
     * work-loop thread. */
    virtual bool onThread() const { return true; }

    virtual void enableAllEventSources() const
    {
        for (unsigned int i = 0; i < eventSourceCount_; i++) {
            if (eventSources_[i] != nullptr) {
                eventSources_[i]->enable();
            }
        }
    }

    virtual void disableAllEventSources() const
    {
        for (unsigned int i = 0; i < eventSourceCount_; i++) {
            if (eventSources_[i] != nullptr) {
                eventSources_[i]->disable();
            }
        }
    }

    /* ---- host-test helper (not part of the XNU ABI) ---- */
    unsigned int mockEventSourceCount() const { return eventSourceCount_; }

    PIANO_MOCK_CLASS_NAME(IOWorkLoop, OSObject)

protected:
    IOEventSource *eventSources_[kMockMaxEventSources] = {};
    unsigned int eventSourceCount_ = 0;
    bool inGate_ = false;
};

#endif /* PIANO_MOCK_IOKIT_IOWORKLOOP_H */
