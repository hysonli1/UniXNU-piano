/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IOKit/IOTimerEventSource.h — host-test-only mock timer event source.
 *
 * A timer source starts enabled (IOEventSource::init sets enabled = true, matching real
 * XNU).  setTimeout*() records the interval in microseconds and arms the source;
 * cancelTimeout() disarms it.  There is no real clock in the host mock: the test calls
 * mockFire() to deliver the timeout synchronously.  mockFire() clears armed_ BEFORE
 * invoking the callback, so a periodic timer that re-arms itself from inside the action
 * remains armed after mockFire() returns.
 *
 * Timeout conversion mirrors XNU's scale factors: MS -> ms * 1000 us, US -> us,
 * Ticks -> ticks * 10000 us (100 Hz tick, kTickScale).
 *
 * This is NOT Apple code and must never be shipped in a kernel or a device payload.
 */
#ifndef PIANO_MOCK_IOKIT_IOTIMEREVENTSOURCE_H
#define PIANO_MOCK_IOKIT_IOTIMEREVENTSOURCE_H

#include <IOKit/IOEventSource.h>

class IOTimerEventSource : public IOEventSource {
public:
    typedef void (*Action)(OSObject *owner, IOTimerEventSource *sender);

    static constexpr UInt64 kMockTickUs = 10000u;

    using IOEventSource::init;

    IOTimerEventSource() = default;
    ~IOTimerEventSource() override = default;

    static IOTimerEventSource *timerEventSource(OSObject *owner, Action action = nullptr)
    {
        IOTimerEventSource *timer = new IOTimerEventSource();

        if (timer != nullptr && !timer->init(owner, action)) {
            timer->release();
            return nullptr;
        }
        return timer;
    }

    static IOTimerEventSource *timerEventSource(uint32_t options, OSObject *owner,
                                                Action action = nullptr)
    {
        (void)options;
        return timerEventSource(owner, action);
    }

    /* Starts ENABLED, like real XNU (IOEventSource::init sets enabled = true). */
    virtual bool init(OSObject *owner, Action action = nullptr)
    {
        if (!IOEventSource::init(owner, nullptr)) {
            return false;
        }
        timerAction_ = action;
        armed_ = false;
        timeoutUs_ = 0;
        fireCount_ = 0;
        return true;
    }

    virtual IOReturn setTimeoutMS(UInt32 ms)
    {
        return arm((UInt64)ms * 1000u);
    }

    virtual IOReturn setTimeoutUS(UInt32 us)
    {
        return arm((UInt64)us);
    }

    virtual IOReturn setTimeoutTicks(UInt32 ticks)
    {
        return arm((UInt64)ticks * kMockTickUs);
    }

    virtual void cancelTimeout()
    {
        armed_ = false;
    }

    /* ---- host-test helpers (not part of the XNU ABI) ---- */
    bool mockIsArmed() const { return armed_; }

    /* Microseconds of the pending timeout, or 0 while the timer is not armed. */
    UInt64 mockTimeoutUs() const { return armed_ ? timeoutUs_ : 0u; }

    UInt32 mockFireCount() const { return fireCount_; }

    /* Deliver the timeout synchronously.  The timer is disarmed before the callback runs
     * so a callback that re-arms the timer (periodic timer) leaves it armed. */
    bool mockFire()
    {
        if (!isEnabled() || !armed_ || timerAction_ == nullptr) {
            return false;
        }
        armed_ = false;
        fireCount_++;
        timerAction_(owner_, this);
        return true;
    }

    PIANO_MOCK_CLASS_NAME(IOTimerEventSource, IOEventSource)

protected:
    IOReturn arm(UInt64 timeoutUs)
    {
        timeoutUs_ = timeoutUs;
        armed_ = true;
        return kIOReturnSuccess;
    }

    Action timerAction_ = nullptr;
    UInt64 timeoutUs_ = 0;
    UInt32 fireCount_ = 0;
    bool armed_ = false;
};

#endif /* PIANO_MOCK_IOKIT_IOTIMEREVENTSOURCE_H */
