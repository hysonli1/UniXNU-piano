/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AdspXnu.cpp — XNU IOService wrapper for L3 Adsp (Xiaomi Pad 8 Pro, SM8750).
 *
 * Lifecycle:
 *   probe()  stage 0 INERT   -> returns nullptr with ZERO mapDeviceMemoryWithIndex calls.
 *   start()  stage 0 INERT   -> refuses without mapping.
 *            stage 1 SURVEY  -> validates & maps [0..5], runs read-only survey,
 *                               publishes truthful properties, no periodic timer.
 *            stage 2 INIT    -> validates & maps [0..5], runs 20-step bring-up honoring
 *                               piano-adsp-stop=N, publishes properties & PM actions.
 *            stage 3 ACTIVE  -> same as INIT + 20 ms IOTimerEventSource on work loop.
 *   stop()/free()            -> cancels/detaches timer, resets driver, unbinds ops,
 *                               releases every IOMemoryMap.
 *
 * Compiles cleanly against both real macOS SDK Kernel.framework headers and
 * scripts/piano/mock_xnu. Never calls unregisterService() or removeProperty().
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
#include "time/ArchTimer.h"
#include "../AdspDriver.h"
#include "AdspXnu.h"

OSDefineMetaClassAndStructors(AdspService, IOService)

namespace {

constexpr UINT32 kWinSmem      = 0u;
constexpr UINT32 kWinTcsrMutex = 1u;
constexpr UINT32 kWinIpcc      = 2u;
constexpr UINT32 kWinAossQmp   = 3u;
constexpr UINT32 kWinRscDrv2   = 4u;
constexpr UINT32 kWinCmdDb     = 5u;

constexpr const char *kPfnPlatformSleep = "IOPlatformSleepAction";
constexpr const char *kPfnPlatformWake  = "IOPlatformWakeAction";

BOOL AdspStrEq(const char *a, const char *b)
{
    if (a == nullptr || b == nullptr) {
        return FALSE;
    }
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return (*a == *b) ? TRUE : FALSE;
}

VOID AdspDelayUs(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    if (us != 0u) {
        IODelay((unsigned int)us);
    }
}

VOID AdspSleepMs(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    if (ms != 0u) {
        IOSleep((unsigned int)ms);
    }
}

UINT64 AdspNowContinuousUs(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowUs();
}

UINT32 AdspWindowSize(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

} /* namespace */

bool AdspService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        maps_[i] = nullptr;
    }
    workLoop_ = nullptr;
    pollTimer_ = nullptr;
    opsOverride_ = {};
    hasOpsOverride_ = false;
    started_ = false;
    return true;
}

void AdspService::free()
{
    teardownTimer();
    adsp_reset();
    adsp_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    IOService::free();
}

void AdspService::setPlatformOpsOverride(const AdspPlatformOps *ops)
{
    if (ops != nullptr) {
        opsOverride_ = *ops;
        hasOpsOverride_ = true;
    } else {
        opsOverride_ = {};
        hasOpsOverride_ = false;
    }
}

IOService *AdspService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_ADSP) == DRV_STAGE_INERT) {
        return nullptr; /* Stage 0: decline with ZERO mapDeviceMemoryWithIndex calls. */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool AdspService::windowLengthOk(IOService *provider, unsigned int index,
                                      UINT32 minSize)
{
    if (provider == nullptr) {
        return false;
    }
    IODeviceMemory *memory = provider->getDeviceMemoryWithIndex(index);
    if (memory == nullptr || memory->getLength() < (IOByteCount)minSize) {
        return false;
    }
    return true;
}

bool AdspService::mapWindow(IOService *provider, unsigned int index,
                                 UINT32 minSize, IOMemoryMap **outMap)
{
    if (provider == nullptr || outMap == nullptr) {
        return false;
    }
    if (!windowLengthOk(provider, index, minSize)) {
        return false;
    }
    IOMemoryMap *map = provider->mapDeviceMemoryWithIndex(index, 0);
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

void AdspService::releaseMaps()
{
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
    }
}

void AdspService::teardownTimer()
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

bool AdspService::start(IOService *provider)
{
    AdspPlatformOps ops = {};

    if (provider == nullptr) {
        return false;
    }
    if (featureGetStage(FEATURE_SW_ADSP) == DRV_STAGE_INERT) {
        return false; /* Refuse Stage 0 even if start() is called directly. */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    releaseMaps();
    /* Pre-validate all 6 windows before creating any mapping. */
    if (!windowLengthOk(provider, kWinSmem, ADSP_MIN_SMEM_SIZE) ||
        !windowLengthOk(provider, kWinTcsrMutex, ADSP_MIN_TCSR_SIZE) ||
        !windowLengthOk(provider, kWinIpcc, ADSP_MIN_IPCC_SIZE) ||
        !windowLengthOk(provider, kWinAossQmp, ADSP_MIN_AOSS_QMP_SIZE) ||
        !windowLengthOk(provider, kWinRscDrv2, ADSP_MIN_RSC_DRV2_SIZE) ||
        !windowLengthOk(provider, kWinCmdDb, ADSP_MIN_CMD_DB_SIZE)) {
        stop(provider);
        return false;
    }

    if (!mapWindow(provider, kWinSmem, ADSP_MIN_SMEM_SIZE, &maps_[kWinSmem]) ||
        !mapWindow(provider, kWinTcsrMutex, ADSP_MIN_TCSR_SIZE, &maps_[kWinTcsrMutex]) ||
        !mapWindow(provider, kWinIpcc, ADSP_MIN_IPCC_SIZE, &maps_[kWinIpcc]) ||
        !mapWindow(provider, kWinAossQmp, ADSP_MIN_AOSS_QMP_SIZE, &maps_[kWinAossQmp]) ||
        !mapWindow(provider, kWinRscDrv2, ADSP_MIN_RSC_DRV2_SIZE, &maps_[kWinRscDrv2]) ||
        !mapWindow(provider, kWinCmdDb, ADSP_MIN_CMD_DB_SIZE, &maps_[kWinCmdDb])) {
        stop(provider);
        return false;
    }

    if (hasOpsOverride_) {
        ops = opsOverride_;
    }
    ops.mmio.smemBase =
        reinterpret_cast<volatile UINT8 *>(maps_[kWinSmem]->getVirtualAddress());
    ops.mmio.smemSize = AdspWindowSize(maps_[kWinSmem]->getLength());
    ops.mmio.tcsrMutexBase =
        reinterpret_cast<volatile UINT8 *>(maps_[kWinTcsrMutex]->getVirtualAddress());
    ops.mmio.tcsrMutexSize = AdspWindowSize(maps_[kWinTcsrMutex]->getLength());
    ops.mmio.ipccBase =
        reinterpret_cast<volatile UINT8 *>(maps_[kWinIpcc]->getVirtualAddress());
    ops.mmio.ipccSize = AdspWindowSize(maps_[kWinIpcc]->getLength());
    ops.mmio.aossQmpBase =
        reinterpret_cast<volatile UINT8 *>(maps_[kWinAossQmp]->getVirtualAddress());
    ops.mmio.aossQmpSize = AdspWindowSize(maps_[kWinAossQmp]->getLength());
    ops.mmio.rscDrv2Base =
        reinterpret_cast<volatile UINT8 *>(maps_[kWinRscDrv2]->getVirtualAddress());
    ops.mmio.rscDrv2Size = AdspWindowSize(maps_[kWinRscDrv2]->getLength());
    ops.mmio.cmdDbBase =
        reinterpret_cast<const UINT8 *>(maps_[kWinCmdDb]->getVirtualAddress());
    ops.mmio.cmdDbSize = AdspWindowSize(maps_[kWinCmdDb]->getLength());

    if (ops.mmio.delayUs == nullptr) {
        ops.mmio.delayUs = &AdspDelayUs;
    }
    if (ops.mmio.sleepMs == nullptr) {
        ops.mmio.sleepMs = &AdspSleepMs;
    }
    if (ops.mmio.nowContinuousUs == nullptr) {
        ops.mmio.nowContinuousUs = &AdspNowContinuousUs;
    }

    adsp_bind_ops(&ops);
    if (!adsp_init()) {
        stop(provider);
        return false;
    }

    const DriverStage st = adsp_stage();
    if (st == DRV_STAGE_INIT || st == DRV_STAGE_ACTIVE) {
        (void)publishNumber(kPfnPlatformSleep, kPmActionPrio);
        (void)publishNumber(kPfnPlatformWake, kPmActionPrio);
    }

    if (st == DRV_STAGE_ACTIVE) {
        workLoop_ = getWorkLoop();
        if (workLoop_ == nullptr) {
            stop(provider);
            return false;
        }
        pollTimer_ = IOTimerEventSource::timerEventSource(
            this, &AdspService::PollTimerFired);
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

void AdspService::stop(IOService *provider)
{
    teardownTimer();
    adsp_reset();
    adsp_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    IOService::stop(provider);
}

void AdspService::PollTimerFired(OSObject *owner, IOTimerEventSource *sender)
{
    AdspService *self = OSDynamicCast(AdspService, owner);
    if (self == nullptr || !self->started_) {
        return;
    }
    (void)self->pollNow();
    if (sender != nullptr && self->started_ && adsp_stage() == DRV_STAGE_ACTIVE) {
        (void)sender->setTimeoutMS(kPollIntervalMs);
    }
}

bool AdspService::pollNow()
{
    if (!started_) {
        return false;
    }
    const BOOL ok = adsp_poll();
    publishState();
    return ok ? true : false;
}

void AdspService::refreshProperties()
{
    if (started_) {
        publishState();
    }
}

bool AdspService::publishNumber(const char *key, UINT32 value)
{
    if (key == nullptr) {
        return false;
    }
    OSNumber *number = OSNumber::withNumber((unsigned long long)value, 32u);
    if (number == nullptr) {
        return false;
    }
    const bool ok = setProperty(key, number);
    number->release();
    return ok;
}

void AdspService::publishState()
{
    AdspHealthSnapshot health = {};
    (void)adsp_get_health(&health);

    const UINT32 stageVal = (UINT32)health.stage;
    (void)publishNumber(PROP_ADSP_STAGE, stageVal);
    (void)publishNumber(PROP_ADSP_UP, health.dspUp ? 1u : 0u);
    (void)publishNumber(PROP_ADSP_FATAL, health.fatal ? 1u : 0u);
    (void)publishNumber(PROP_ADSP_FATAL_REPORTS, health.fatalReports);
    (void)publishNumber(PROP_ADSP_CHARGER_PD, health.chargerPdState);
    (void)publishNumber(PROP_ADSP_LINK_GEN, health.linkGeneration);
    (void)publishNumber(PROP_ADSP_QUIET_MASK, health.quietMask);
}

IOReturn AdspService::callPlatformFunction(const OSSymbol *functionName,
                                                bool waitForFunction, void *param1,
                                                void *param2, void *param3,
                                                void *param4)
{
    if (functionName == nullptr) {
        return kIOReturnBadArgument;
    }
    return callPlatformFunction(functionName->getCStringNoCopy(), waitForFunction,
                                param1, param2, param3, param4);
}

IOReturn AdspService::callPlatformFunction(const char *functionName,
                                                bool waitForFunction, void *param1,
                                                void *param2, void *param3,
                                                void *param4)
{
    if (AdspStrEq(functionName, CROSS_PFN_ADSP_HEALTH)) {
        if (!started_) {
            return kIOReturnNotReady;
        }
        if (param1 == nullptr) {
            return kIOReturnBadArgument;
        }
        AdspHealthSnapshot *out = reinterpret_cast<AdspHealthSnapshot *>(param1);
        if (!adsp_get_health(out)) {
            return kIOReturnError;
        }
        return kIOReturnSuccess;
    }

    if (AdspStrEq(functionName, CROSS_PFN_USBC_SNAPSHOT)) {
        const DriverStage st = adsp_stage();
        if (!started_ || (st != DRV_STAGE_INIT && st != DRV_STAGE_ACTIVE)) {
            return kIOReturnNotReady;
        }
        if (param1 == nullptr) {
            return kIOReturnBadArgument;
        }
        UsbcConnectorSnapshot *out = reinterpret_cast<UsbcConnectorSnapshot *>(param1);
        if (!adsp_get_usbc_snapshot(out)) {
            return kIOReturnNotReady;
        }
        return kIOReturnSuccess;
    }

    if (AdspStrEq(functionName, CROSS_PFN_ADSP_PORT_EVENT)) {
        const DriverStage st = adsp_stage();
        if (!started_ || (st != DRV_STAGE_INIT && st != DRV_STAGE_ACTIVE)) {
            return kIOReturnNotReady;
        }
        if (param1 == nullptr) {
            adsp_port_done();
            publishState();
            return kIOReturnSuccess;
        }
        UsbcPortEvent *out = reinterpret_cast<UsbcPortEvent *>(param1);
        if (!adsp_get_last_port_event(out)) {
            return kIOReturnNotReady;
        }
        if (param2 != nullptr && *reinterpret_cast<const BOOL *>(param2) != FALSE) {
            adsp_port_done();
            publishState();
        }
        return kIOReturnSuccess;
    }

    if (AdspStrEq(functionName, kPfnPlatformSleep)) {
        if (!started_) {
            return kIOReturnNotReady;
        }
        (void)adsp_sleep_enter(0u);
        publishState();
        return kIOReturnSuccess;
    }

    if (AdspStrEq(functionName, kPfnPlatformWake)) {
        if (!started_) {
            return kIOReturnNotReady;
        }
        adsp_sleep_exit();
        publishState();
        return kIOReturnSuccess;
    }

    return IOService::callPlatformFunction(functionName, waitForFunction, param1,
                                           param2, param3, param4);
}
