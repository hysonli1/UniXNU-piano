/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IOInterruptEventSource.h — host-test-only mock interrupt event source.
 *
 * Unlike a timer source, an interrupt event source starts DISABLED (the driver calls
 * enable() once it is ready for interrupts) and is explicitly enabled/disabled by the
 * driver.  The provider pointer is non-owning, exactly like real XNU (the owner is
 * assumed to hold the reference on the provider).  mockTrigger()/interruptOccurred()
 * deliver the interrupt synchronously with the count argument the driver expects.
 *
 * This is NOT Apple code and must never be shipped in a kernel or a device payload.
 */
#ifndef PIANO_MOCK_IOKIT_IOINTERRUPTEVENTSOURCE_H
#define PIANO_MOCK_IOKIT_IOINTERRUPTEVENTSOURCE_H

#include <IOKit/IOEventSource.h>
#include <IOKit/IOService.h>

class IOInterruptEventSource : public IOEventSource {
public:
    typedef void (*Action)(OSObject *owner, IOInterruptEventSource *sender, int count);

    using IOEventSource::init;

    IOInterruptEventSource() = default;
    ~IOInterruptEventSource() override = default;

    static IOInterruptEventSource *interruptEventSource(OSObject *owner, Action action,
                                                         IOService *provider = nullptr,
                                                         int intIndex = 0)
    {
        IOInterruptEventSource *source = new IOInterruptEventSource();

        if (source != nullptr && !source->init(owner, action, provider, intIndex)) {
            source->release();
            return nullptr;
        }
        return source;
    }

    /* Starts DISABLED, matching real XNU: the driver calls enable() explicitly. */
    virtual bool init(OSObject *owner, Action action, IOService *provider = nullptr,
                      int intIndex = 0)
    {
        if (intIndex < 0) {
            return false;
        }
        if (!IOEventSource::init(owner, nullptr)) {
            return false;
        }
        irqAction_ = action;
        provider_ = provider;
        intIndex_ = intIndex;
        triggerCount_ = 0;
        disable();
        return true;
    }

    virtual void enable() override { IOEventSource::enable(); }
    virtual void disable() override { IOEventSource::disable(); }

    virtual const IOService *getProvider() const { return provider_; }
    virtual int getIntIndex() const { return intIndex_; }

    virtual void interruptOccurred(void *refcon, IOService *nub, int source)
    {
        (void)refcon;
        (void)nub;
        (void)source;
        if (isEnabled() && irqAction_ != nullptr) {
            irqAction_(owner_, this, 1);
        }
    }

    /* ---- host-test helpers (not part of the XNU ABI) ---- */
    bool mockTrigger(int count = 1)
    {
        if (!isEnabled() || irqAction_ == nullptr) {
            return false;
        }
        triggerCount_++;
        irqAction_(owner_, this, count);
        return true;
    }

    UInt32 mockTriggerCount() const { return triggerCount_; }

    PIANO_MOCK_CLASS_NAME(IOInterruptEventSource, IOEventSource)

protected:
    Action irqAction_ = nullptr;
    IOService *provider_ = nullptr; /* non-owning, as in XNU */
    int intIndex_ = 0;
    UInt32 triggerCount_ = 0;
};

#endif /* PIANO_MOCK_IOKIT_IOINTERRUPTEVENTSOURCE_H */
