/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* WifiXnu.cpp — XNU IOService wrapper for L3 Wifi (WCN7860, 17cb:110e on PCIe0).
 *
 * Lifecycle:
 *   probe()  stage 0 INERT -> nullptr with ZERO mapDeviceMemoryWithIndex calls.
 *   start()  stage 0 INERT -> refuses without mapping.
 *            stage 1 SURVEY -> validates and maps the 12 survey windows, runs the
 *                              read-only survey, registers, publishes properties.
 *            stage 2 INIT   -> validates and maps all 16 windows, runs bring-up,
 *                              arms the 250 ms poll timer.
 *            stage 3 ACTIVE -> stage 2 + MHI boot and link model; the timer polls it.
 *   stop()/free()            -> timer cancelled/detached, fail-closed teardown, ops
 *                              unbound, every IOMemoryMap released.
 *
 * The associated transition publishes CROSS_PROP_WIFI_ASSOCIATED (0/1) and invokes
 * CROSS_PFN_NULLETH_STAND_DOWN on the provider (then the provider's parent once if the
 * provider does not service it).  Compiles against real macOS Kernel.framework headers and
 * scripts/piano/mock_xnu; never calls unregisterService() or removeProperty().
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
#include "../WifiDriver.h"
#include "WifiXnu.h"

OSDefineMetaClassAndStructors(WifiService, IOService)

namespace {

UINT32 WindowBytes(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

UINT32 WindowMinSize(UINT32 index)
{
    if (index >= WIFI_WINDOW_COUNT) {
        return 0u;
    }
    return kWifiWindows[index].minBytes;
}

} /* namespace */

bool WifiService::init(OSDictionary *dictionary)
{
    UINT32 i;

    if (!IOService::init(dictionary)) {
        return false;
    }
    for (i = 0u; i < kMapCount; ++i) {
        maps_[i] = nullptr;
        windows_[i].base = nullptr;
        windows_[i].bytes = 0u;
    }
    workLoop_ = nullptr;
    pollTimer_ = nullptr;
    hasOpsOverride_ = false;
    for (i = 0u; i < (UINT32)sizeof(ops_); ++i) {
        ((UINT8 *)&ops_)[i] = 0u;
    }
    for (i = 0u; i < (UINT32)sizeof(opsOverride_); ++i) {
        ((UINT8 *)&opsOverride_)[i] = 0u;
    }
    for (i = 0u; i < (UINT32)sizeof(firmware_); ++i) {
        ((UINT8 *)&firmware_)[i] = 0u;
    }
    for (i = 0u; i < (UINT32)sizeof(firmwareDigest_); ++i) {
        firmwareDigest_[i] = 0u;
    }
    hasFirmware_ = false;
    started_ = false;
    hadAssociated_ = false;
    standDownCalls_ = 0u;
    dmaVa_ = nullptr;
    dmaBus_ = 0u;
    dmaBytes_ = 0u;
#if defined(DEBUGUTIL_HOSTED)
    dmaVa_ = dmaBuffer_;
    dmaBus_ = (UINT64)(UINTPTR)dmaBuffer_;
    dmaBytes_ = (UINT32)sizeof(dmaBuffer_);
#endif
    return true;
}

void WifiService::free()
{
    teardownTimer();
    (void)wifi_teardown();
    wifi_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    IOService::free();
}

void WifiService::setFirmwareSource(VOID *ctx,
                                    INT32 (*sizeFn)(VOID *ctx, const CHAR8 *name,
                                                    UINT32 *outSize),
                                    INT32 (*readFn)(VOID *ctx, const CHAR8 *name,
                                                    UINT32 offset, VOID *out, UINT32 maxLen,
                                                    UINT32 *outLen),
                                    const UINT8 *sha256)
{
    UINT32 i;

    firmware_.ctx = ctx;
    firmware_.sizeFn = sizeFn;
    firmware_.readFn = readFn;
    hasFirmware_ = false;
    if (sizeFn == nullptr || readFn == nullptr || sha256 == nullptr) {
        return;
    }
    for (i = 0u; i < (UINT32)sizeof(firmwareDigest_); ++i) {
        firmwareDigest_[i] = sha256[i];
    }
    hasFirmware_ = true;
}

void WifiService::setPlatformOpsOverride(const WifiOps *ops)
{
    if (ops != nullptr) {
        opsOverride_ = *ops;
        hasOpsOverride_ = true;
    } else {
        for (UINT32 i = 0u; i < (UINT32)sizeof(opsOverride_); ++i) {
            ((UINT8 *)&opsOverride_)[i] = 0u;
        }
        hasOpsOverride_ = false;
    }
}

void WifiService::setDmaArena(UINT8 *va, UINT64 bus, UINT32 bytes)
{
    if (va != nullptr && bytes != 0u) {
        dmaVa_ = va;
        dmaBus_ = bus;
        dmaBytes_ = bytes;
        return;
    }
    dmaVa_ = nullptr;
    dmaBus_ = 0u;
    dmaBytes_ = 0u;
#if defined(DEBUGUTIL_HOSTED)
    dmaVa_ = dmaBuffer_;
    dmaBus_ = (UINT64)(UINTPTR)dmaBuffer_;
    dmaBytes_ = (UINT32)sizeof(dmaBuffer_);
#endif
}

IOService *WifiService::probe(IOService *provider, SInt32 *score)
{
    UINT32 i;

    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_WIFI) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline with ZERO mapDeviceMemoryWithIndex calls */
    }
    for (i = 0u; i < kMapCount; ++i) {
        if (!windowLengthOk(provider, i, WindowMinSize(i))) {
            return nullptr; /* not the "xiaomi,piano-wifi" BoardNub window set */
        }
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool WifiService::windowLengthOk(IOService *provider, unsigned int index, UINT32 minSize)
{
    IODeviceMemory *memory;

    if (provider == nullptr || index >= kMapCount) {
        return false;
    }
    memory = provider->getDeviceMemoryWithIndex(index);
    if (memory == nullptr || memory->getLength() < (IOByteCount)minSize) {
        return false;
    }
    return true;
}

bool WifiService::mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                            IOMemoryMap **outMap)
{
    IOMemoryMap *map;

    if (provider == nullptr || outMap == nullptr || index >= kMapCount) {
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

void WifiService::releaseMaps()
{
    UINT32 i;

    for (i = 0u; i < kMapCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
        windows_[i].base = nullptr;
        windows_[i].bytes = 0u;
    }
}

void WifiService::teardownTimer()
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

UINT32 WifiService::WifiRd32(VOID *ctx, UINT32 window, UINT32 offset)
{
    WifiService *self = (WifiService *)ctx;
    const volatile UINT8 *base;

    if (self == nullptr || window >= kMapCount) {
        return 0u;
    }
    base = self->windows_[window].base;
    if (base == nullptr || (offset & 3u) != 0u || offset > 0xFFFFFFF0u ||
        offset + 4u > self->windows_[window].bytes) {
        return 0u;
    }
    return *(const volatile UINT32 *)(base + offset);
}

VOID WifiService::WifiWr32(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value)
{
    WifiService *self = (WifiService *)ctx;
    volatile UINT8 *base;

    if (self == nullptr || window >= kMapCount) {
        return;
    }
    base = self->windows_[window].base;
    if (base == nullptr || (offset & 3u) != 0u || offset > 0xFFFFFFF0u ||
        offset + 4u > self->windows_[window].bytes) {
        return;
    }
    *(volatile UINT32 *)(base + offset) = value;
}

VOID WifiService::WifiDelay(VOID *ctx, UINT32 microseconds)
{
    (VOID)ctx;
    if (microseconds != 0u) {
        IODelay((unsigned int)microseconds);
    }
}

VOID WifiService::WifiSleep(VOID *ctx, UINT32 milliseconds)
{
    (VOID)ctx;
    if (milliseconds != 0u) {
        IOSleep((unsigned int)milliseconds);
    }
}

UINT64 WifiService::WifiNowUs(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowUs();
}

const UINT8 *WifiService::WifiWindowMemory(VOID *ctx, UINT32 window, UINT32 *outBytes)
{
    WifiService *self = (WifiService *)ctx;

    if (outBytes != nullptr) {
        *outBytes = 0u;
    }
    if (self == nullptr || window >= kMapCount || self->windows_[window].base == nullptr) {
        return nullptr;
    }
    if (outBytes != nullptr) {
        *outBytes = self->windows_[window].bytes;
    }
    return (const UINT8 *)self->windows_[window].base;
}

BOOL WifiService::WifiGetDmaArena(VOID *ctx, WifiDmaArena *out)
{
    WifiService *self = (WifiService *)ctx;

    if (self == nullptr || out == nullptr || self->dmaVa_ == nullptr ||
        self->dmaBytes_ == 0u) {
        return FALSE;
    }
    out->cpu = self->dmaVa_;
    out->bus = self->dmaBus_;
    out->bytes = self->dmaBytes_;
    return TRUE;
}

const WifiFirmwareIo *WifiService::WifiFirmware(VOID *ctx)
{
    WifiService *self = (WifiService *)ctx;

    if (self == nullptr || !self->hasFirmware_) {
        return nullptr;
    }
    return &self->firmware_;
}

const UINT8 *WifiService::WifiFirmwareDigest(VOID *ctx)
{
    WifiService *self = (WifiService *)ctx;

    if (self == nullptr || !self->hasFirmware_) {
        return nullptr;
    }
    return self->firmwareDigest_;
}

bool WifiService::start(IOService *provider)
{
    const DriverStage stage = featureGetStage(FEATURE_SW_WIFI);
    UINT32 requiredMask;
    UINT32 i;

    if (provider == nullptr) {
        return false;
    }
    if (stage == DRV_STAGE_INERT) {
        return false; /* refuse stage 0 even when start() is called directly */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }
    requiredMask = WIFI_SURVEY_WINDOW_MASK;
    if (stage >= DRV_STAGE_INIT) {
        requiredMask |= WIFI_LINK_WINDOW_MASK;
    }
    releaseMaps();
    /* Pre-validate every required window before creating any mapping. */
    for (i = 0u; i < kMapCount; ++i) {
        if ((requiredMask & (1u << i)) == 0u) {
            continue;
        }
        if (!windowLengthOk(provider, i, WindowMinSize(i))) {
            stop(provider);
            return false;
        }
    }
    for (i = 0u; i < kMapCount; ++i) {
        if ((requiredMask & (1u << i)) == 0u) {
            continue;
        }
        if (!mapWindow(provider, i, WindowMinSize(i), &maps_[i])) {
            stop(provider);
            return false;
        }
        windows_[i].base = (volatile UINT8 *)maps_[i]->getVirtualAddress();
        windows_[i].bytes = WindowBytes(maps_[i]->getLength());
    }
    for (i = 0u; i < (UINT32)sizeof(ops_); ++i) {
        ((UINT8 *)&ops_)[i] = 0u;
    }
    ops_.ctx = this;
    ops_.rd32 = &WifiService::WifiRd32;
    ops_.wr32 = &WifiService::WifiWr32;
    ops_.udelay = &WifiService::WifiDelay;
    ops_.msleep = &WifiService::WifiSleep;
    ops_.nowUs = &WifiService::WifiNowUs;
    ops_.windowMemory = &WifiService::WifiWindowMemory;
    ops_.getDmaArena = &WifiService::WifiGetDmaArena;
    ops_.firmware = &WifiService::WifiFirmware;
    ops_.firmwareDigest = &WifiService::WifiFirmwareDigest;
    if (hasOpsOverride_) {
        ops_ = opsOverride_;
    }
    wifi_bind_ops(&ops_);
    if (!wifi_init()) {
        stop(provider);
        return false;
    }
    if (wifi_stage() >= DRV_STAGE_INIT) {
        workLoop_ = getWorkLoop();
        if (workLoop_ == nullptr) {
            stop(provider);
            return false;
        }
        pollTimer_ = IOTimerEventSource::timerEventSource(this, &WifiService::PollTimerFired);
        if (pollTimer_ == nullptr ||
            workLoop_->addEventSource(pollTimer_) != kIOReturnSuccess) {
            stop(provider);
            return false;
        }
        (void)pollTimer_->setTimeoutMS(kPollIntervalMs);
    }
    started_ = true;
    hadAssociated_ = false;
    standDownCalls_ = 0u;
    publishState();
    registerService();
    return true;
}

void WifiService::stop(IOService *provider)
{
    teardownTimer();
    (void)wifi_teardown();
    wifi_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    IOService::stop(provider);
}

void WifiService::PollTimerFired(OSObject *owner, IOTimerEventSource *sender)
{
    WifiService *self = OSDynamicCast(WifiService, owner);

    if (self == nullptr || !self->started_ || wifi_stage() < DRV_STAGE_INIT) {
        return;
    }
    (void)self->pollNow();
    if (sender != nullptr && self->started_) {
        (void)sender->setTimeoutMS(kPollIntervalMs);
    }
}

bool WifiService::pollNow()
{
    bool ok;

    if (!started_) {
        return false;
    }
    ok = (wifi_poll() != (BOOL)0);
    publishState();
    maybeStandDownNullEthernet();
    return ok;
}

bool WifiService::publishNumber(const char *key, UINT64 value, unsigned int bits)
{
    OSNumber *number;
    bool ok;

    if (key == nullptr) {
        return false;
    }
    number = OSNumber::withNumber((unsigned long long)value, bits);
    if (number == nullptr) {
        return false;
    }
    ok = setProperty(key, number);
    number->release();
    return ok;
}

void WifiService::publishState()
{
    WifiStatus status;
    WifiLinkStatus link;

    (void)wifi_get_status(&status);
    (void)wifi_get_link(&link);

    (void)publishNumber("WifiStage", (UINT32)status.stage, 32u);
    (void)publishNumber("WifiGen", status.gen, 32u);
    (void)publishNumber("WifiBringupAttempted", status.bringupAttempted ? 1u : 0u, 32u);
    (void)publishNumber("WifiBringupOk", status.bringupOk ? 1u : 0u, 32u);
    (void)publishNumber("WifiEndpointOk", status.endpointOk ? 1u : 0u, 32u);
    (void)publishNumber("WifiEndpointId", status.endpointId, 32u);
    (void)publishNumber("WifiBarAddress", status.barAddress, 32u);
    (void)publishNumber("WifiBarBytes", status.barBytes, 32u);
    (void)publishNumber("WifiSmmuBypassOk", status.smmuBypassOk ? 1u : 0u, 32u);
    (void)publishNumber("WifiRailsVoted", status.railsVoted ? 1u : 0u, 32u);
    (void)publishNumber("WifiMhiPhase", status.mhiPhase, 32u);
    (void)publishNumber("WifiMhiError", status.mhiError, 32u);
    (void)publishNumber("WifiLinkPhase", status.linkPhase, 32u);
    (void)publishNumber("WifiLinkError", status.linkError, 32u);
    (void)publishNumber("WifiScanCount", status.scanCount, 32u);
    (void)publishNumber("WifiAssociated", status.associated ? 1u : 0u, 32u);
    (void)publishNumber("WifiAid", link.aid, 32u);
    (void)publishNumber("WifiChannel", link.channel, 32u);
    (void)publishNumber("WifiBand", link.band, 32u);
    (void)publishNumber("WifiPollCount", status.pollCount, 32u);
    (void)publishNumber("WifiSurveyRuns", status.surveyRuns, 32u);
    (void)publishNumber("WifiTeardowns", status.teardowns, 32u);
    (void)publishNumber("WifiStandDownCalls", standDownCalls_, 32u);
    /* Cross-driver contract property (0/1). */
    (void)publishNumber(CROSS_PROP_WIFI_ASSOCIATED, status.associated ? 1u : 0u, 32u);
    if (status.error != nullptr) {
        (void)setProperty("WifiError", status.error);
    }
}

IOReturn WifiService::callNullEthernetStandDown()
{
    IOService *provider;
    IOReturn rc;

    provider = getProvider();
    if (provider == nullptr) {
        return kIOReturnNotReady;
    }
    rc = provider->callPlatformFunction(CROSS_PFN_NULLETH_STAND_DOWN, false, nullptr, nullptr,
                                        nullptr, nullptr);
    if (rc == kIOReturnSuccess) {
        standDownCalls_++;
        return rc;
    }
    {
        IOService *up = provider->getProvider();
        if (up != nullptr && up != provider) {
            rc = up->callPlatformFunction(CROSS_PFN_NULLETH_STAND_DOWN, false, nullptr,
                                          nullptr, nullptr, nullptr);
            if (rc == kIOReturnSuccess) {
                standDownCalls_++;
                return rc;
            }
        }
    }
    return rc;
}

void WifiService::maybeStandDownNullEthernet()
{
    WifiLinkStatus link;

    if (!started_ || wifi_get_link(&link) == FALSE) {
        return;
    }
    if (link.associated != FALSE) {
        if (!hadAssociated_) {
            hadAssociated_ = true;
            (void)callNullEthernetStandDown();
            (void)publishNumber("WifiStandDownCalls", standDownCalls_, 32u);
        }
    } else {
        hadAssociated_ = false;
    }
}

void WifiService::refreshProperties()
{
    publishState();
}
