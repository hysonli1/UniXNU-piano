/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PowerBatteryXnu.cpp — XNU IOService wrapper for L3 PowerBattery (Phase 1, zero ADSP).
 *
 * Lifecycle:
 *   probe()  stage 0 INERT   -> returns nullptr with ZERO mapDeviceMemoryWithIndex calls.
 *   start()  stage 0 INERT   -> refuses without mapping.
 *            stage 1 SURVEY  -> maps [0,1,2,6] only (never [3] CHNLS or [4..5] QUPv3),
 *                               runs read-only SPMI0 + TLMM survey, publishes properties,
 *                               no periodic timer, registers service.
 *            stage 2 INIT    -> same maps + read-only bit-bang I2C poll + truthful telemetry
 *                               + CROSS_PFN_POWER_CHARGE_LIMIT enabled.
 *            stage 3 ACTIVE  -> same as INIT + 5000 ms IOTimerEventSource on work loop.
 *   stop()/free()            -> cancels/detaches timer, resets driver (clears stale
 *                               telemetry), unbinds ops, releases every IOMemoryMap.
 *
 * Compiles cleanly in real XNU builds and host ASan/UBSan tests (scripts/piano/mock_xnu).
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
#if __has_include(<libkern/c++/OSSymbol.h>)
#include <libkern/c++/OSSymbol.h>
#endif

#include "types.h"
#include "../PowerBatteryDriver.h"
#include "../PowerBatteryHwAdapter.h"
#include "PowerBatteryXnu.h"

OSDefineMetaClassAndStructors(PianoPowerBatteryService, IOService)

namespace {

constexpr UINT32 kWinSpmiCore   = 0u;
constexpr UINT32 kWinSpmiCnfg   = 1u;
constexpr UINT32 kWinSpmiObsrvr = 2u;
/* [3] SPMI CHNLS, [4] SE5 GENI, [5] SE11 GENI are intentionally never mapped. */
constexpr UINT32 kWinTlmm       = 6u;

constexpr UINT32 kTlmmGpioOffset =
    (UINT32)(BOARD_TLMM_GPIO_BASE - BOARD_TLMM_BASE);

BOOL PowerStrEq(const char *a, const char *b)
{
    if (a == nullptr || b == nullptr) {
        return FALSE;
    }
    while (*a != 0 && *a == *b) {
        ++a;
        ++b;
    }
    return (*a == *b) ? TRUE : FALSE;
}

VOID PowerDelayUs(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    if (us != 0u) {
        IODelay((unsigned int)us);
    }
}

UINT32 PowerWindowSize(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

} /* namespace */

bool PianoPowerBatteryService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        maps_[i] = nullptr;
    }
    workLoop_ = nullptr;
    pollTimer_ = nullptr;
    adapter_.reset();
    started_ = false;
    return true;
}

void PianoPowerBatteryService::free()
{
    teardownTimer();
    piano_power_reset();
    piano_power_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::free();
}

IOService *PianoPowerBatteryService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_POWER) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline with ZERO mapDeviceMemoryWithIndex calls */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool PianoPowerBatteryService::windowLengthOk(IOService *provider, unsigned int index,
                                              UINT32 minSize)
{
    IODeviceMemory *memory;

    if (provider == nullptr) {
        return false;
    }
    memory = provider->getDeviceMemoryWithIndex(index);
    if (memory == nullptr || memory->getLength() < (IOByteCount)minSize) {
        return false;
    }
    return true;
}

bool PianoPowerBatteryService::mapWindow(IOService *provider, unsigned int index,
                                         UINT32 minSize, IOMemoryMap **outMap)
{
    IOMemoryMap *map;

    if (provider == nullptr || outMap == nullptr) {
        return false;
    }
    if (!windowLengthOk(provider, index, minSize)) {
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

void PianoPowerBatteryService::releaseMaps()
{
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
    }
}

void PianoPowerBatteryService::teardownTimer()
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

bool PianoPowerBatteryService::start(IOService *provider)
{
    pianopower::HwAdapterConfig config = {};

    if (provider == nullptr) {
        return false;
    }
    if (featureGetStage(FEATURE_SW_POWER) == DRV_STAGE_INERT) {
        return false; /* refuse stage 0 even if start() is called directly */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    releaseMaps();
    /* Pre-validate every required window before creating any mapping. */
    if (!windowLengthOk(provider, kWinSpmiCore, pianopower::kMinSpmiCoreSize) ||
        !windowLengthOk(provider, kWinSpmiCnfg, pianopower::kMinSpmiCnfgSize) ||
        !windowLengthOk(provider, kWinSpmiObsrvr, pianopower::kMinSpmiObsrvrSize) ||
        !windowLengthOk(provider, kWinTlmm, pianopower::kMinTlmmGpioSize)) {
        stop(provider);
        return false;
    }

    if (!mapWindow(provider, kWinSpmiCore, pianopower::kMinSpmiCoreSize, &maps_[kWinSpmiCore]) ||
        !mapWindow(provider, kWinSpmiCnfg, pianopower::kMinSpmiCnfgSize, &maps_[kWinSpmiCnfg]) ||
        !mapWindow(provider, kWinSpmiObsrvr, pianopower::kMinSpmiObsrvrSize,
                   &maps_[kWinSpmiObsrvr]) ||
        !mapWindow(provider, kWinTlmm, pianopower::kMinTlmmGpioSize, &maps_[kWinTlmm])) {
        stop(provider);
        return false;
    }

    const IOVirtualAddress tlmmVa = maps_[kWinTlmm]->getVirtualAddress();
    const IOByteCount tlmmLen = maps_[kWinTlmm]->getLength();
    if (tlmmLen >= (IOByteCount)kTlmmGpioOffset + (IOByteCount)pianopower::kMinTlmmGpioSize) {
        config.tlmmBase = reinterpret_cast<VOID *>(tlmmVa + (IOVirtualAddress)kTlmmGpioOffset);
        config.tlmmSize = PowerWindowSize(tlmmLen - (IOByteCount)kTlmmGpioOffset);
    } else {
        config.tlmmBase = reinterpret_cast<VOID *>(tlmmVa);
        config.tlmmSize = PowerWindowSize(tlmmLen);
    }

    config.spmiCoreBase = reinterpret_cast<VOID *>(maps_[kWinSpmiCore]->getVirtualAddress());
    config.spmiCoreSize = PowerWindowSize(maps_[kWinSpmiCore]->getLength());
    config.spmiCnfgBase = reinterpret_cast<VOID *>(maps_[kWinSpmiCnfg]->getVirtualAddress());
    config.spmiCnfgSize = PowerWindowSize(maps_[kWinSpmiCnfg]->getLength());
    config.spmiObsrvrBase = reinterpret_cast<VOID *>(maps_[kWinSpmiObsrvr]->getVirtualAddress());
    config.spmiObsrvrSize = PowerWindowSize(maps_[kWinSpmiObsrvr]->getLength());
    config.arbiter = nullptr;
    config.nowTicks = nullptr;
    config.delayUs = &PowerDelayUs;
    config.nowContinuousUs = nullptr;
    config.timeCtx = nullptr;

    adapter_.reset();
    if (!adapter_.bind(config)) {
        stop(provider);
        return false;
    }

    piano_power_bind_ops(adapter_.busOps());
    if (!piano_power_init()) {
        stop(provider);
        return false;
    }

    if (piano_power_stage() == DRV_STAGE_ACTIVE) {
        workLoop_ = getWorkLoop();
        if (workLoop_ == nullptr) {
            stop(provider);
            return false;
        }
        pollTimer_ = IOTimerEventSource::timerEventSource(
            this, &PianoPowerBatteryService::PollTimerFired);
        if (pollTimer_ == nullptr ||
            workLoop_->addEventSource(pollTimer_) != kIOReturnSuccess) {
            stop(provider);
            return false;
        }
        (void)pollTimer_->setTimeoutMS(kPollIntervalMs);
    }

    started_ = true;
    publishState();
    registerService();
    return true;
}

void PianoPowerBatteryService::stop(IOService *provider)
{
    teardownTimer();
    piano_power_reset();
    piano_power_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::stop(provider);
}

void PianoPowerBatteryService::PollTimerFired(OSObject *owner, IOTimerEventSource *sender)
{
    PianoPowerBatteryService *self = OSDynamicCast(PianoPowerBatteryService, owner);
    if (self == nullptr || !self->started_ || piano_power_stage() != DRV_STAGE_ACTIVE) {
        return;
    }
    (void)self->pollNow();
    if (sender != nullptr && self->started_ && piano_power_stage() == DRV_STAGE_ACTIVE) {
        (void)sender->setTimeoutMS(kPollIntervalMs);
    }
}

bool PianoPowerBatteryService::pollNow()
{
    if (!started_) {
        return false;
    }
    const BOOL ok = piano_power_poll();
    publishState();
    return ok ? true : false;
}

bool PianoPowerBatteryService::publishNumber(const char *key, UINT32 value)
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

void PianoPowerBatteryService::publishState()
{
    PowerBatteryAggregate batt = {};
    PowerSafetyState safety = {};
    PowerSpmiSurvey spmi = {};
    PowerSample sample = {};
    BOOL limitEnabled = FALSE;
    const UINT32 limitPct = piano_power_get_charge_limit(&limitEnabled);
    const BOOL haveBatt = piano_power_get_battery(&batt);
    const BOOL haveSafety = piano_power_get_safety(&safety);
    const BOOL haveSpmi = piano_power_get_spmi_survey(&spmi);
    const BOOL haveSample = piano_power_get_telemetry(&sample);
    const UINT32 packMask = (haveBatt && batt.pack0Valid ? 1u : 0u) |
                            (haveBatt && batt.pack1Valid ? 2u : 0u);

    (void)publishNumber(PIANO_PROP_POWER_STAGE, (UINT32)piano_power_stage());
    (void)publishNumber(PIANO_PROP_POWER_PACK_MASK, packMask);
    (void)publishNumber(PIANO_PROP_POWER_CHARGE_LIMIT, limitPct);
    (void)publishNumber(PIANO_PROP_POWER_PUMP_DISABLED,
                        (!haveSafety || !safety.pumpAllowed) ? 1u : 0u);
    (void)publishNumber(PIANO_PROP_POWER_CHARGE_INHIBIT,
                        (haveSafety && safety.chargeInhibited) ? 1u : 0u);
    (void)publishNumber(PIANO_PROP_POWER_THERMAL_GUARD,
                        haveSafety ? (UINT32)safety.thermalState : (UINT32)POWER_THERM_UNKNOWN);
    (void)publishNumber(PIANO_PROP_POWER_SC8541_PRESENT,
                        (haveSafety && safety.sc8541.present) ? 1u : 0u);
    (void)publishNumber(PIANO_PROP_POWER_RTC_SECONDS, haveSpmi ? spmi.rtcCount : 0u);
    (void)publishNumber(PIANO_PROP_POWER_PMIH_PRESENT,
                        (haveSpmi && spmi.pmihPresent) ? 1u : 0u);
    (void)publishNumber(PIANO_PROP_POWER_PON_REASON,
                        haveSpmi ? (UINT32)spmi.restartReasonCode : 0u);
    (void)publishNumber(PIANO_PROP_POWER_SOURCE_KNOWN,
                        (haveSample && sample.sourceKnown) ? 1u : 0u);
    (void)publishNumber(PIANO_PROP_POWER_ONLINE,
                        (haveSample && sample.online) ? 1u : 0u);

    if (haveBatt && batt.valid) {
        (void)publishNumber(PIANO_PROP_POWER_SOC_PCT, batt.socPct);
        (void)publishNumber(PIANO_PROP_POWER_VOLTAGE_MV, batt.voltageMv);
        (void)publishNumber(PIANO_PROP_POWER_CURRENT_MA, (UINT32)batt.currentMa);
        (void)publishNumber(PIANO_PROP_POWER_REM_MAH, batt.remainingMah);
        (void)publishNumber(PIANO_PROP_POWER_FCC_MAH, batt.fullChargeMah);
        (void)publishNumber(PIANO_PROP_POWER_DESIGN_MAH, batt.designMah);
        (void)publishNumber(PIANO_PROP_POWER_TEMP_DC, (UINT32)batt.maxTempDeciC);
        (void)publishNumber(PIANO_PROP_POWER_CYCLES, batt.cycleCount);
    }
}

IOReturn PianoPowerBatteryService::callPlatformFunction(const OSSymbol *functionName,
                                                        bool waitForFunction, void *param1,
                                                        void *param2, void *param3,
                                                        void *param4)
{
    if (functionName == nullptr) {
        return kIOReturnBadArgument;
    }
    return callPlatformFunction(functionName->getCStringNoCopy(), waitForFunction, param1,
                                param2, param3, param4);
}

IOReturn PianoPowerBatteryService::callPlatformFunction(const char *functionName,
                                                        bool waitForFunction, void *param1,
                                                        void *param2, void *param3,
                                                        void *param4)
{
    if (!PowerStrEq(functionName, CROSS_PFN_POWER_CHARGE_LIMIT)) {
        return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2,
                                               param3, param4);
    }
    const DriverStage stage = piano_power_stage();
    if (!started_ || (stage != DRV_STAGE_INIT && stage != DRV_STAGE_ACTIVE)) {
        return kIOReturnNotReady;
    }
    if (param1 == nullptr) {
        return kIOReturnBadArgument;
    }
    const UINT32 percent = *reinterpret_cast<const UINT32 *>(param1);
    if (!piano_power_set_charge_limit(percent)) {
        return kIOReturnBadArgument;
    }
    publishState();
    return kIOReturnSuccess;
}
