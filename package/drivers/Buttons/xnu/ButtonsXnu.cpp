/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ButtonsXnu.cpp — XNU IOService wrapper for the read-only SPMI0 buttons driver.
 *
 * Lifecycle:
 *   probe()      stage 0 INERT -> nullptr with ZERO mapDeviceMemoryWithIndex() calls.
 *   start()      stage 1..3    -> refuse stage 0; map mandatory windows [0..2]
 *                                 (CORE/CNFG/OBSRVR) and optional window [3] (INTR);
 *                                 bind ButtonsHwAdapter; run buttons_init();
 *                                 publish HIDDescriptor, identity, survey metadata,
 *                                 initial report/key-mask/next-poll properties;
 *                                 registerService().
 *   pollOnce()   stage 3 only  -> run buttons_poll(nowMs), latch report, refresh
 *                                 dynamic IORegistry properties.
 *   stop()/free()              -> buttons_reset(), unbind ops, reset adapter,
 *                                 release all IOMemoryMaps.
 *
 * Compiles against real XNU IOKit headers in kernel builds and against
 * scripts/piano/mock_xnu in host ASan/UBSan tests.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#if __has_include(<libkern/c++/OSNumber.h>)
#include <libkern/c++/OSNumber.h>
#endif
#if __has_include(<libkern/c++/OSData.h>)
#include <libkern/c++/OSData.h>
#endif
#if __has_include(<libkern/c++/OSString.h>)
#include <libkern/c++/OSString.h>
#endif
#if __has_include(<libkern/c++/OSSymbol.h>)
#include <libkern/c++/OSSymbol.h>
#endif

#include "types.h"
#include "../ButtonsDriver.h"
#include "../ButtonsProtocol.h"
#include "../ButtonsHwAdapter.h"
#include "ButtonsXnu.h"

OSDefineMetaClassAndStructors(ButtonsService, IOService)

namespace {

constexpr UINT32 kMapCount = 4u;

VOID ButtonsDelayUs(VOID *ctx, UINT32 microseconds)
{
    (VOID)ctx;
    if (microseconds != 0u) {
        IODelay((unsigned int)microseconds);
    }
}

UINT32 ButtonsWindowSize(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

} /* namespace */

bool ButtonsService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        maps_[i] = nullptr;
    }
    adapter_.reset();
    arbiterOverride_ = nullptr;
    lastPollResult_ = {};
    latestReport_[0] = 0u;
    latestKeyMask_ = 0u;
    nextPollMs_ = 0u;
    started_ = false;
    return true;
}

void ButtonsService::free()
{
    buttons_reset();
    buttons_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    lastPollResult_ = {};
    latestReport_[0] = 0u;
    latestKeyMask_ = 0u;
    nextPollMs_ = 0u;
    started_ = false;
    IOService::free();
}

IOService *ButtonsService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_BUTTONS) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline before any mapDeviceMemoryWithIndex call */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool ButtonsService::mapWindow(IOService *provider, unsigned int index,
                                    UINT32 minSize, IOMemoryMap **outMap)
{
    IODeviceMemory *memory;
    IOMemoryMap *map;

    if (provider == nullptr || outMap == nullptr) {
        return false;
    }
    /* Check window size before creating a mapping we would immediately reject. */
    memory = provider->getDeviceMemoryWithIndex(index);
    if (memory == nullptr || memory->getLength() < (IOByteCount)minSize) {
        return false;
    }
    map = provider->mapDeviceMemoryWithIndex(index, 0);
    if (map == nullptr) {
        return false;
    }
    if (map->getVirtualAddress() == 0 || map->getLength() < (IOByteCount)minSize) {
        map->release();
        return false;
    }
    *outMap = map;
    return true;
}

void ButtonsService::releaseMaps()
{
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
    }
}

bool ButtonsService::start(IOService *provider)
{
    buttons::HwAdapterConfig config = {};

    if (provider == nullptr) {
        return false;
    }
    if (featureGetStage(FEATURE_SW_BUTTONS) == DRV_STAGE_INERT) {
        return false; /* refuse stage 0 even when start() is invoked directly */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    releaseMaps();
    if (!mapWindow(provider, 0u, QCOM_SPMI_CORE_BYTES, &maps_[0]) ||
        !mapWindow(provider, 1u, QCOM_SPMI_CNFG_BYTES, &maps_[1]) ||
        !mapWindow(provider, 2u, QCOM_SPMI_OBS_BYTES, &maps_[2])) {
        stop(provider);
        return false;
    }

    /* Optional Window 3: SPMI0 INTR block. Absence or smaller length is non-fatal. */
    if (provider->getDeviceMemoryWithIndex(3u) != nullptr) {
        if (mapWindow(provider, 3u, QCOM_SPMI_INTR_BYTES, &maps_[3])) {
            config.intrBase = reinterpret_cast<VOID *>(maps_[3]->getVirtualAddress());
            config.intrSize = ButtonsWindowSize(maps_[3]->getLength());
        }
    }

    config.coreBase = reinterpret_cast<VOID *>(maps_[0]->getVirtualAddress());
    config.coreSize = ButtonsWindowSize(maps_[0]->getLength());
    config.cnfgBase = reinterpret_cast<VOID *>(maps_[1]->getVirtualAddress());
    config.cnfgSize = ButtonsWindowSize(maps_[1]->getLength());
    config.obsrvrBase = reinterpret_cast<VOID *>(maps_[2]->getVirtualAddress());
    config.obsrvrSize = ButtonsWindowSize(maps_[2]->getLength());
    config.arbiter = arbiterOverride_;
    config.delayUs = &ButtonsDelayUs;
    config.delayCtx = nullptr;

    adapter_.reset();
    if (adapter_.bind(config) == FALSE) {
        stop(provider);
        return false;
    }
    buttons_bind_ops(adapter_.busOps());
    if (buttons_init() == FALSE) {
        stop(provider);
        return false;
    }

    lastPollResult_ = {};
    latestKeyMask_ = buttons_key_mask();
    buttons::encodeHidReport(latestKeyMask_, latestReport_);
    nextPollMs_ = buttons_next_poll_ms();
    started_ = true;

    publishMetadata();
    publishDynamicState();
    registerService();
    return true;
}

void ButtonsService::stop(IOService *provider)
{
    buttons_reset();
    buttons_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    lastPollResult_ = {};
    latestReport_[0] = 0u;
    latestKeyMask_ = 0u;
    nextPollMs_ = 0u;
    started_ = false;
    IOService::stop(provider);
}

BOOL ButtonsService::pollOnce(UINT64 nowMs)
{
    ButtonsPollResult result = {};

    if (!started_ || buttons_stage() != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    if (buttons_poll(nowMs, &result) == FALSE) {
        return FALSE;
    }
    lastPollResult_ = result;
    latestKeyMask_ = result.reportedKeyMask;
    latestReport_[0] = result.hidReport[0];
    nextPollMs_ = result.nextPollMs;
    publishDynamicState();
    return TRUE;
}

const UINT8 *ButtonsService::latestHidReport(UINT32 *outLen) const
{
    if (!started_ || buttons_stage() != DRV_STAGE_ACTIVE) {
        if (outLen != nullptr) {
            *outLen = 0u;
        }
        return nullptr;
    }
    if (outLen != nullptr) {
        *outLen = BUTTONS_HID_REPORT_BYTES;
    }
    return latestReport_;
}

void ButtonsService::setArbiter(QcomBusArbiter *arbiter)
{
    arbiterOverride_ = arbiter;
}

bool ButtonsService::publishNumber(const char *key, UINT32 value)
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

bool ButtonsService::publishString(const char *key, const char *value)
{
    OSString *str;
    bool ok;

    if (key == nullptr || value == nullptr) {
        return false;
    }
    str = OSString::withCString(value);
    if (str == nullptr) {
        return false;
    }
    ok = setProperty(key, str);
    str->release();
    return ok;
}

bool ButtonsService::publishData(const char *key, const UINT8 *bytes, UINT32 length)
{
    OSData *data;
    bool ok;

    if (key == nullptr || bytes == nullptr || length == 0u) {
        return false;
    }
    data = OSData::withBytes(bytes, (unsigned int)length);
    if (data == nullptr) {
        return false;
    }
    ok = setProperty(key, data);
    data->release();
    return ok;
}

void ButtonsService::publishMetadata()
{
    UINT32 descLen = 0u;
    const UINT8 *desc = buttons_hid_descriptor(&descLen);
    ButtonsSurvey survey = {};

    (void)publishData(PROP_BUTTONS_HID_DESC, desc, descLen);
    (void)publishNumber("VendorID", buttons::kHidVendorId);
    (void)publishNumber("ProductID", buttons::kHidProductId);
    (void)publishNumber("LocationID", buttons::kHidLocationId);
    (void)publishNumber("PrimaryUsagePage", buttons::kHidUsagePage);
    (void)publishNumber("PrimaryUsage", buttons::kHidUsage);
    (void)publishString("Product", "Piano Buttons");
    (void)publishString("Transport", "SPMI");

    (void)publishNumber(PROP_BUTTONS_STAGE, (UINT32)buttons_stage());
    (void)publishNumber(PROP_BUTTONS_IDLE_MS, buttons_idle_ms());
    (void)publishNumber(PROP_BUTTONS_SURVEY_VALID,
                        (buttons_survey_valid() != FALSE) ? 1u : 0u);

    if (buttons_get_survey(&survey) != FALSE) {
        (void)publishNumber(PROP_BUTTONS_PON_APID, survey.ponApid);
        (void)publishNumber(PROP_BUTTONS_GPIO_APID, survey.gpioApid);
        (void)publishNumber(PROP_BUTTONS_PON_TYPE, (UINT32)survey.ponType);
        (void)publishNumber(PROP_BUTTONS_PON_SUBTYPE, (UINT32)survey.ponSubtype);
        (void)publishNumber(PROP_BUTTONS_GPIO_TYPE, (UINT32)survey.gpioType);
        (void)publishNumber(PROP_BUTTONS_GPIO_SUBTYPE, (UINT32)survey.gpioSubtype);
        (void)publishNumber(PROP_BUTTONS_GPIO_MODE, (UINT32)survey.gpioMode);
        (void)publishNumber(PROP_BUTTONS_GPIO_ENABLE, (UINT32)survey.gpioEnable);
    }
}

void ButtonsService::publishDynamicState()
{
    (void)publishNumber(PROP_BUTTONS_KEY_MASK, (UINT32)latestKeyMask_);
    (void)publishData(PROP_BUTTONS_REPORT, latestReport_,
                      BUTTONS_HID_REPORT_BYTES);
    (void)publishNumber(PROP_BUTTONS_NEXT_POLL_MS, nextPollMs_);
}
