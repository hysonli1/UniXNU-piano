/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SensorsXnu.cpp — XNU IOService wrapper for the L3 Sensors driver.
 *
 * probe() declines at stage 0 before any mapDeviceMemoryWithIndex() call.
 * start()  maps window [0] (Apps SMMU), binds the read-only ops, runs the staged
 *          bring-up and publishes the sensor properties; stage 3 additionally arms
 *          100 ms polling on the work loop. stop()/free() cancel the timer, clear
 *          the driver (sensors_reset) and release the mapping.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#if __has_include(<libkern/c++/OSNumber.h>)
#include <libkern/c++/OSNumber.h>
#endif

#include "types.h"
#include "time/ArchTimer.h"
#include "../SensorsDriver.h"
#include "SensorsXnu.h"

OSDefineMetaClassAndStructors(SensorsService, IOService)

namespace {

constexpr const char *kPropStage = "sensors-stage";
constexpr const char *kPropGuard = "sensors-guard";
constexpr const char *kPropSnsState = "sensors-sns-state";
constexpr const char *kPropRate = "sensors-rate";

} /* namespace */

bool SensorsService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    smmuMap_ = nullptr;
    workLoop_ = nullptr;
    pollTimer_ = nullptr;
    healthSource_ = nullptr;
    keyboardSource_ = nullptr;
    lightTarget_ = nullptr;
    displayTarget_ = nullptr;
    snsSendFn_ = nullptr;
    snsSendCtx_ = nullptr;
    packBuffer_ = nullptr;
    packSize_ = 0u;
    ops_ = {};
    started_ = false;
    haveToldLight_ = false;
    haveToldRotation_ = false;
    toldLight_ = 0u;
    toldRotation_ = 0u;
    return true;
}

void SensorsService::free()
{
    teardownTimer();
    sensors_reset();
    sensors_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    IOService::free();
}

IOService *SensorsService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_SENSORS) == DRV_STAGE_INERT) {
        return nullptr; /* Stage 0: decline with ZERO mapDeviceMemoryWithIndex calls. */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

void SensorsService::setHealthSource(IOService *source)
{
    healthSource_ = source;
}

void SensorsService::setKeyboardSource(IOService *source)
{
    keyboardSource_ = source;
}

void SensorsService::setLightTarget(IOService *target)
{
    lightTarget_ = target;
}

void SensorsService::setDisplayTarget(IOService *target)
{
    displayTarget_ = target;
}

void SensorsService::setPackBuffer(const UINT8 *buffer, UINT32 size)
{
    packBuffer_ = buffer;
    packSize_ = size;
}

void SensorsService::setSnsSendCallback(BOOL (*send)(VOID *ctx, const UINT8 *data,
                                                      UINT32 length),
                                        VOID *ctx)
{
    snsSendFn_ = send;
    snsSendCtx_ = ctx;
}

UINT64 SensorsService::NowMs(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowUs() / 1000u;
}

BOOL SensorsService::SnsSendTrampoline(VOID *ctx, const UINT8 *data, UINT32 length)
{
    SensorsService *self = static_cast<SensorsService *>(ctx);
    if (self == nullptr || self->snsSendFn_ == nullptr) {
        return (BOOL)0;
    }
    return self->snsSendFn_(self->snsSendCtx_, data, length);
}

bool SensorsService::mapWindow(IOService *provider, IOMemoryMap **outMap)
{
    IODeviceMemory *memory;
    IOMemoryMap *map;
    if (provider == nullptr || outMap == nullptr) {
        return false;
    }
    memory = provider->getDeviceMemoryWithIndex(0u);
    if (memory == nullptr || memory->getLength() < (IOByteCount)SNS_APPS_SMMU_MIN_SIZE) {
        return false;
    }
    map = provider->mapDeviceMemoryWithIndex(0u, 0);
    if (map == nullptr) {
        return false;
    }
    if (map->getVirtualAddress() == 0 ||
        map->getLength() < (IOByteCount)SNS_APPS_SMMU_MIN_SIZE) {
        map->release();
        return false;
    }
    *outMap = map;
    return true;
}

void SensorsService::releaseMaps()
{
    if (smmuMap_ != nullptr) {
        smmuMap_->release();
        smmuMap_ = nullptr;
    }
}

void SensorsService::teardownTimer()
{
    if (pollTimer_ != nullptr) {
        pollTimer_->cancelTimeout();
        if (workLoop_ != nullptr) {
            (void)workLoop_->removeEventSource(pollTimer_);
        }
        pollTimer_->release();
        pollTimer_ = nullptr;
    }
    workLoop_ = nullptr;
}

bool SensorsService::start(IOService *provider)
{
    if (provider == nullptr) {
        return false;
    }
    if (featureGetStage(FEATURE_SW_SENSORS) == DRV_STAGE_INERT) {
        return false; /* Refuse stage 0 even if start() is called directly. */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }
    releaseMaps();
    if (!mapWindow(provider, &smmuMap_)) {
        stop(provider);
        return false;
    }

    ops_ = {};
    ops_.ctx = this;
    ops_.nowMs = &SensorsService::NowMs;
    ops_.smmuBase =
        reinterpret_cast<const volatile UINT8 *>(smmuMap_->getVirtualAddress());
    ops_.smmuSize = (smmuMap_->getLength() > (IOByteCount)0xFFFFFFFFULL)
                        ? 0xFFFFFFFFu : (UINT32)smmuMap_->getLength();
    ops_.pack = packBuffer_;
    ops_.packSize = packSize_;
    ops_.snsSend = (snsSendFn_ != nullptr) ? &SensorsService::SnsSendTrampoline : nullptr;

    sensors_bind_ops(&ops_);
    if (!sensors_init()) {
        stop(provider);
        return false;
    }
    started_ = true;
    haveToldLight_ = false;
    haveToldRotation_ = false;
    toldLight_ = 0u;
    toldRotation_ = 0u;
    loadHealth();
    readConditions();
    (void)sensors_poll();
    publishState();
    notifyTargets();

    if (sensors_stage() == DRV_STAGE_ACTIVE) {
        workLoop_ = getWorkLoop();
        if (workLoop_ == nullptr) {
            stop(provider);
            return false;
        }
        pollTimer_ = IOTimerEventSource::timerEventSource(
            this, &SensorsService::PollTimerFired);
        if (pollTimer_ == nullptr ||
            workLoop_->addEventSource(pollTimer_) != kIOReturnSuccess) {
            stop(provider);
            return false;
        }
        (void)pollTimer_->setTimeoutMS(kPollIntervalMs);
    }
    registerService();
    return true;
}

void SensorsService::stop(IOService *provider)
{
    teardownTimer();
    sensors_reset();
    sensors_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    haveToldLight_ = false;
    haveToldRotation_ = false;
    IOService::stop(provider);
}

void SensorsService::PollTimerFired(OSObject *owner, IOTimerEventSource *sender)
{
    SensorsService *self = OSDynamicCast(SensorsService, owner);
    if (self == nullptr || !self->started_) {
        return;
    }
    (void)self->pollNow();
    if (sender != nullptr && self->started_ && sensors_stage() == DRV_STAGE_ACTIVE) {
        (void)sender->setTimeoutMS(kPollIntervalMs);
    }
}

void SensorsService::loadHealth()
{
    AdspHealthSnapshot health = {};
    IOReturn rc;
    IOService *source = (healthSource_ != nullptr) ? healthSource_ : getProvider();
    if (source == nullptr) {
        return;
    }
    rc = source->callPlatformFunction(SNS_PFN_ADSP_HEALTH, false, &health,
                                      nullptr, nullptr, nullptr);
    if (rc == kIOReturnSuccess) {
        (void)sensors_set_health(&health);
    }
}

UINT32 SensorsService::readNumberProperty(IOService *source, const char *key)
{
    OSObject *object;
    OSNumber *number;
    if (source == nullptr || key == nullptr) {
        return 0u;
    }
    object = source->getProperty(key);
    if (object == nullptr) {
        return 0u;
    }
    number = OSDynamicCast(OSNumber, object);
    if (number == nullptr) {
        return 0u;
    }
    return (UINT32)number->unsigned32BitValue();
}

void SensorsService::readConditions()
{
    IOService *source = (keyboardSource_ != nullptr) ? keyboardSource_ : getProvider();
    const BOOL attached =
        (readNumberProperty(source, SNS_PROP_KEYBOARD_ATTACHED) != 0u) ? (BOOL)1 : (BOOL)0;
    const BOOL hall =
        (readNumberProperty(source, SNS_PROP_KEYBOARD_HALL) != 0u) ? (BOOL)1 : (BOOL)0;
    sensors_set_conditions(attached, hall, (BOOL)0);
}

bool SensorsService::pollNow()
{
    bool ok;
    if (!started_) {
        return false;
    }
    loadHealth();
    readConditions();
    ok = (sensors_poll() != (BOOL)0);
    publishState();
    notifyTargets();
    return ok;
}

void SensorsService::refreshProperties()
{
    if (started_) {
        publishState();
        notifyTargets();
    }
}

bool SensorsService::publishNumber(const char *key, UINT32 value)
{
    OSNumber *number;
    bool ok;
    if (key == nullptr) {
        return false;
    }
    number = OSNumber::withNumber((unsigned long long)value, 32u);
    if (number == nullptr) {
        return false;
    }
    ok = setProperty(key, number);
    number->release();
    return ok;
}

void SensorsService::publishState()
{
    SensorsState st = {};
    UINT32 lux = 0u;
    if (!sensors_get_state(&st)) {
        return;
    }
    if (st.lightValid) {
        lux = (UINT32)(((UINT64)st.milliLux + 500ull) / 1000ull);
    }
    (void)publishNumber(SNS_PROP_LUX, lux);
    (void)publishNumber(SNS_PROP_LIGHT_TARGET,
                        st.targetValid ? st.lightTargetPermille : 0u);
    (void)publishNumber(SNS_PROP_EDGE,
                        (st.edge < 0) ? SNS_EDGE_NONE_VALUE : (UINT32)st.edge);
    (void)publishNumber(SNS_PROP_SEQ, st.seq);
    (void)publishNumber(kPropStage, (UINT32)st.stage);
    (void)publishNumber(kPropGuard, (UINT32)st.guardState);
    (void)publishNumber(kPropSnsState, (UINT32)st.snsState);
    (void)publishNumber(kPropRate, st.rateHz);
}

void SensorsService::notifyTargets()
{
    SensorsState st = {};
    if (!sensors_get_state(&st)) {
        return;
    }
    if (lightTarget_ != nullptr && st.targetValid &&
        (!haveToldLight_ || toldLight_ != st.lightTargetPermille)) {
        UINT32 value = st.lightTargetPermille;
        const IOReturn rc = lightTarget_->callPlatformFunction(
            SNS_PFN_ALS_LIGHT_TARGET, false, &value, nullptr, nullptr, nullptr);
        if (rc == kIOReturnSuccess) {
            haveToldLight_ = true;
            toldLight_ = value;
        }
    }
    if (displayTarget_ != nullptr && st.rotation >= 0 &&
        (!haveToldRotation_ || toldRotation_ != (UINT32)st.rotation)) {
        UINT32 degrees = (UINT32)st.rotation;
        const IOReturn rc = displayTarget_->callPlatformFunction(
            SNS_PFN_DISPLAY_ROTATION, false, &degrees, nullptr, nullptr, nullptr);
        if (rc == kIOReturnSuccess) {
            haveToldRotation_ = true;
            toldRotation_ = degrees;
        }
    }
}
