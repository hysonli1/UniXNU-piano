/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IOEventSource.h — host-test-only mock work-loop event source base.
 *
 * Mirrors the small slice of IOEventSource that kernel-path drivers touch: owner/action
 * (the owner is non-owning, exactly like real XNU, so a driver does not form a retain
 * cycle with its own event source), enable/disable state, the back-pointer to the work
 * loop that owns the source, and the default no-work checkForWork().
 *
 * This header deliberately only forward-declares IOWorkLoop so <IOKit/IOWorkLoop.h> can
 * include this file without a circular include; the two classes are linked through the
 * work-loop API declared there.  This is NOT Apple code and must never be shipped in a
 * kernel or a device payload.
 */
#ifndef PIANO_MOCK_IOKIT_IOEVENTSOURCE_H
#define PIANO_MOCK_IOKIT_IOEVENTSOURCE_H

#include <libkern/c++/OSObject.h>
#include <IOKit/IOLib.h>

class IOWorkLoop;

class IOEventSource : public OSObject {
public:
    typedef IOReturn (*Action)(OSObject *owner, void *arg0, void *arg1, void *arg2,
                               void *arg3);

    using OSObject::init;

    IOEventSource() = default;
    ~IOEventSource() override = default;

    /* Real XNU requires an owner (it is the first argument of every action callout).
     * The owner is NOT retained.  Like XNU, a freshly initialised source is enabled. */
    virtual bool init(OSObject *owner, Action action = nullptr)
    {
        if (owner == nullptr) {
            return false;
        }
        owner_ = owner;
        action_ = action;
        enabled_ = true;
        workLoop_ = nullptr;
        return true;
    }

    virtual void free() override
    {
        workLoop_ = nullptr;
        owner_ = nullptr;
        action_ = nullptr;
        OSObject::free();
    }

    virtual void enable() { enabled_ = true; }
    virtual void disable() { enabled_ = false; }
    virtual bool isEnabled() const { return enabled_; }

    virtual void setWorkLoop(IOWorkLoop *workLoop) { workLoop_ = workLoop; }
    virtual IOWorkLoop *getWorkLoop() const { return workLoop_; }

    /* Default: this event source never has work to do. */
    virtual bool checkForWork() { return false; }

    /* Convenience wrapper for workLoop->onThread(); the host mock has no separate
     * work-loop thread, so the calling thread is always treated as that thread. */
    virtual bool onThread() const { return true; }

    virtual void setAction(Action action) { action_ = action; }
    virtual Action getAction() const { return action_; }

    virtual void setNext(IOEventSource *next) { next_ = next; }
    virtual IOEventSource *getNext() const { return next_; }

    virtual void setRefcon(void *refcon) { refcon_ = refcon; }
    virtual void *getRefcon() const { return refcon_; }

    /* ---- host-test helpers (not part of the XNU ABI) ---- */
    OSObject *mockOwner() const { return owner_; }
    Action mockAction() const { return action_; }

    PIANO_MOCK_CLASS_NAME(IOEventSource, OSObject)

protected:
    OSObject *owner_ = nullptr;       /* non-owning, as in XNU */
    Action action_ = nullptr;
    bool enabled_ = true;
    IOWorkLoop *workLoop_ = nullptr;  /* non-owning; the work loop owns the source */
    IOEventSource *next_ = nullptr;   /* non-owning chain link (not used by the mock) */
    void *refcon_ = nullptr;
};

#endif /* PIANO_MOCK_IOKIT_IOEVENTSOURCE_H */
