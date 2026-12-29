/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbXnu.cpp — XNU IOService wrapper for L3 USB0.
 *
 * Lifecycle:
 *   probe()  stage 0 INERT  -> nullptr with ZERO mapDeviceMemoryWithIndex calls.
 *   start()  stage 0 INERT  -> refuses without mapping.
 *            stage 1 SURVEY -> maps the 8 read-only survey windows only; registers.
 *            stage 2 INIT   -> adds EUSB2, SMMU and SPMI CHNLS (11 maps); device poll
 *                              timer (250 ms).
 *            stage 3 ACTIVE -> same maps + host loan driven by the timer and by the
 *                              CROSS_PFN_* platform functions.
 *   stop()/free()            -> timer cancelled/detached, driver reset, ops unbound,
 *                              every IOMemoryMap released.
 *
 * Compiles cleanly against real XNU Kernel.framework headers and scripts/piano/mock_xnu:
 * no unregisterService(), no removeProperty().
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
#include "../UsbDriver.h"
#include "UsbXnu.h"

OSDefineMetaClassAndStructors(UsbService, IOService)

namespace {

/* Survey windows: DWC3, QMP, GCC, TCSR, TLMM, SPMI CORE/CNFG/OBSRVR. */
constexpr UINT32 kSurveyWindowMask =
    (1u << USB_WIN_DWC3) | (1u << USB_WIN_QMP) | (1u << USB_WIN_GCC) |
    (1u << USB_WIN_TCSR) | (1u << USB_WIN_TLMM) |
    (1u << USB_WIN_SPMI_CORE) | (1u << USB_WIN_SPMI_CNFG) |
    (1u << USB_WIN_SPMI_OBS);
/* Stage 2/3 additions: EUSB2, Apps SMMU, SPMI CHNLS.  SE3 is never mapped. */
constexpr UINT32 kInitWindowMask =
    (1u << USB_WIN_EUSB2) | (1u << USB_WIN_SMMU) |
    (1u << USB_WIN_SPMI_CHNLS);

UINT32 WindowMinSize(UINT32 index)
{
    switch (index) {
    case USB_WIN_DWC3:
        return USB_DWC3_MIN_BYTES;
    case USB_WIN_EUSB2:
        return USB_EUSB2_MIN_BYTES;
    case USB_WIN_QMP:
        return USB_QMP_MIN_BYTES; /* 0x4000: DP PHY lives at +0x3C00 */
    case USB_WIN_GCC:
        return USB_GCC_MIN_BYTES;
    case USB_WIN_TCSR:
        return USB_TCSR_MIN_BYTES;
    case USB_WIN_SMMU:
        return USB_SMMU_MIN_BYTES;
    case USB_WIN_TLMM:
        return USB_TLMM_MIN_BYTES;
    case USB_WIN_SE3:
        return USB_SE3_MIN_BYTES;
    case USB_WIN_SPMI_CORE:
        return USB_SPMI_CORE_MIN_BYTES;
    case USB_WIN_SPMI_CNFG:
        return USB_SPMI_CNFG_MIN_BYTES;
    case USB_WIN_SPMI_OBS:
        return USB_SPMI_OBS_MIN_BYTES;
    default:
        return USB_SPMI_CHNLS_MIN_BYTES;
    }
}

BOOL UsbStrEq(const char *a, const char *b)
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

UINT32 WindowBytes(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

} /* namespace */

bool UsbService::init(OSDictionary *dictionary)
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
    for (i = 0u; i < (UINT32)sizeof(ops_); ++i) {
        ((UINT8 *)&ops_)[i] = 0u;
    }
    started_ = false;
    return true;
}

void UsbService::free()
{
    teardownTimer();
    usb_reset();
    usb_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    IOService::free();
}

IOService *UsbService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_USB) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline with ZERO mapDeviceMemoryWithIndex calls */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool UsbService::windowLengthOk(IOService *provider, unsigned int index, UINT32 minSize)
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

bool UsbService::mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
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
    if (map->getVirtualAddress() == 0 ||
        map->getLength() < (IOByteCount)minSize) {
        map->release();
        return false;
    }
    *outMap = map;
    return true;
}

void UsbService::releaseMaps()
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

void UsbService::teardownTimer()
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

UINT32 UsbService::UsbRd32(VOID *ctx, UINT32 window, UINT32 offset)
{
    UsbService *self = (UsbService *)ctx;
    const volatile UINT8 *base;

    if (self == nullptr || window >= kMapCount) {
        return 0u;
    }
    base = self->windows_[window].base;
    if (base == nullptr || (offset & 3u) != 0u ||
        offset + 4u > self->windows_[window].bytes ||
        offset > 0xFFFFFF00u) {
        return 0u;
    }
    return *(const volatile UINT32 *)(base + offset);
}

VOID UsbService::UsbWr32(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value)
{
    UsbService *self = (UsbService *)ctx;
    volatile UINT8 *base;

    if (self == nullptr || window >= kMapCount) {
        return;
    }
    base = self->windows_[window].base;
    if (base == nullptr || (offset & 3u) != 0u ||
        offset + 4u > self->windows_[window].bytes ||
        offset > 0xFFFFFF00u) {
        return;
    }
    *(volatile UINT32 *)(base + offset) = value;
}

VOID UsbService::UsbDelay(VOID *ctx, UINT32 microseconds)
{
    (VOID)ctx;
    if (microseconds != 0u) {
        IODelay((unsigned int)microseconds);
    }
}

BOOL UsbService::UsbGetDmaArena(VOID *ctx, UsbDmaArena *out)
{
#if defined(DEBUGUTIL_HOSTED)
    UsbService *self = (UsbService *)ctx;
    const UINT64 base = (UINT64)(UINTPTR)self->dmaBuffer_;

    if (self == nullptr || out == nullptr) {
        return FALSE;
    }
    out->cpu = self->dmaBuffer_;
    out->phys = base; /* host tests: identity-mapped arena (window = itself) */
    out->windowBase = base;
    out->windowBytes = sizeof(self->dmaBuffer_);
    out->bytes = sizeof(self->dmaBuffer_);
    return TRUE;
#else
    (VOID)ctx;
    (VOID)out;
    /* Real kernel builds have no DMA-arena allocator yet: the host loan fails closed with
     * "no-dma-arena" instead of programming an untrusted physical address. */
    return FALSE;
#endif
}

bool UsbService::start(IOService *provider)
{
    const DriverStage stage = featureGetStage(FEATURE_SW_USB);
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
    requiredMask = kSurveyWindowMask;
    if (stage >= DRV_STAGE_INIT) {
        requiredMask |= kInitWindowMask;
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
    ops_.rd32 = &UsbService::UsbRd32;
    ops_.wr32 = &UsbService::UsbWr32;
    ops_.udelay = &UsbService::UsbDelay;
    ops_.nowContinuousUs = nullptr; /* driver advances a nominal 1 ms per poll */
    ops_.getDmaArena = &UsbService::UsbGetDmaArena;

    usb_bind_ops(&ops_);
    if (!usb_init()) {
        stop(provider);
        return false;
    }

    if (usb_stage() >= DRV_STAGE_INIT) {
        workLoop_ = getWorkLoop();
        if (workLoop_ == nullptr) {
            stop(provider);
            return false;
        }
        pollTimer_ = IOTimerEventSource::timerEventSource(
            this, &UsbService::PollTimerFired);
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

void UsbService::stop(IOService *provider)
{
    teardownTimer();
    usb_reset();
    usb_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    IOService::stop(provider);
}

void UsbService::PollTimerFired(OSObject *owner, IOTimerEventSource *sender)
{
    UsbService *self = OSDynamicCast(UsbService, owner);

    if (self == nullptr || !self->started_ || usb_stage() < DRV_STAGE_INIT) {
        return;
    }
    (void)self->pollNow();
    if (sender != nullptr && self->started_ && usb_stage() >= DRV_STAGE_INIT) {
        (void)sender->setTimeoutMS(kPollIntervalMs);
    }
}

bool UsbService::pollNow()
{
    if (!started_) {
        return false;
    }
    {
        const BOOL ok = usb_poll();
        publishState();
        return ok ? true : false;
    }
}

bool UsbService::publishNumber(const char *key, UINT32 value)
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

void UsbService::publishState()
{
    UsbStatus status;
    UsbSurvey survey;
    UsbDeviceStatus device;
    UsbHostStatus host;
    UsbLoanStatus loan;

    (void)usb_get_status(&status);
    (void)usb_get_survey(&survey);
    (void)usb_get_device(&device);
    (void)usb_get_host(&host);
    (void)usb_get_loan(&loan);

    (void)publishNumber("UsbStage", (UINT32)status.stage);
    (void)publishNumber("UsbRole", (UINT32)status.role);
    (void)publishNumber("UsbOrientation", (UINT32)status.orientation);
    (void)publishNumber("UsbDwc3Known", (survey.core.known != (BOOL)0) ? 1u : 0u);
    (void)publishNumber("UsbLoanState", (UINT32)loan.state);
    (void)publishNumber("UsbLoanPinned", (loan.pinned != (BOOL)0) ? 1u : 0u);

    (void)publishNumber("UsbProbeOk", (status.probeOk != (BOOL)0) ? 1u : 0u);
    (void)publishNumber("UsbDeviceReady", (device.ready != (BOOL)0) ? 1u : 0u);
    (void)publishNumber("UsbSmmuOk", (device.smmuOk != (BOOL)0) ? 1u : 0u);
    (void)publishNumber("UsbHostReady", (host.ready != (BOOL)0) ? 1u : 0u);
    (void)publishNumber("UsbHostFailed", (host.failed != (BOOL)0) ? 1u : 0u);
    (void)publishNumber("UsbLoanEndReason", (UINT32)loan.endReason);
    (void)publishNumber("UsbLoanCompleted", loan.loansCompleted);
    (void)publishNumber("UsbLoanPinnedCount", loan.loansPinned);
}

IOReturn UsbService::callPlatformFunction(const OSSymbol *functionName,
                                               bool waitForFunction, void *param1,
                                               void *param2, void *param3, void *param4)
{
    if (functionName == nullptr) {
        return kIOReturnBadArgument;
    }
    return callPlatformFunction(functionName->getCStringNoCopy(), waitForFunction, param1,
                                param2, param3, param4);
}

IOReturn UsbService::callPlatformFunction(const char *functionName, bool waitForFunction,
                                               void *param1, void *param2, void *param3,
                                               void *param4)
{
    if (functionName == nullptr) {
        return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2,
                                               param3, param4);
    }
    if (UsbStrEq(functionName, CROSS_PFN_USBC_SNAPSHOT)) {
        if (!started_) {
            return kIOReturnNotReady;
        }
        if (param1 == nullptr) {
            return kIOReturnBadArgument;
        }
        if (usb_adsp_snapshot((const UsbcConnectorSnapshot *)param1) == FALSE) {
            return kIOReturnBadArgument;
        }
        (void)pollNow();
        return kIOReturnSuccess;
    }
    if (UsbStrEq(functionName, CROSS_PFN_ADSP_PORT_EVENT)) {
        if (!started_) {
            return kIOReturnNotReady;
        }
        if (param1 == nullptr) {
            return kIOReturnBadArgument;
        }
        if (usb_adsp_port_event((const UsbcPortEvent *)param1) == FALSE) {
            return kIOReturnBadArgument;
        }
        (void)pollNow();
        return kIOReturnSuccess;
    }
    if (UsbStrEq(functionName, CROSS_PFN_USB_HANDOFF)) {
        const UsbHandoffRequest *request;

        if (!started_) {
            return kIOReturnNotReady;
        }
        if (param1 == nullptr) {
            return kIOReturnBadArgument;
        }
        request = (const UsbHandoffRequest *)param1;
        if (request->version != USB_HANDOFF_VERSION) {
            return kIOReturnBadArgument;
        }
        if (request->action == USB_HANDOFF_QUERY) {
            if (param2 != nullptr) {
                (void)usb_get_loan((UsbLoanStatus *)param2);
            }
            publishState();
            return kIOReturnSuccess;
        }
        if (request->action == USB_HANDOFF_ACQUIRE) {
            const BOOL ok = usb_handoff_acquire(request->budgetMs);
            (void)pollNow();
            if (ok != (BOOL)0) {
                return kIOReturnSuccess;
            }
            return (usb_stage() == DRV_STAGE_ACTIVE) ? kIOReturnNotPermitted
                                                           : kIOReturnNotReady;
        }
        if (request->action == USB_HANDOFF_RELEASE) {
            const BOOL ok = usb_handoff_release();
            (void)pollNow();
            return (ok != (BOOL)0) ? kIOReturnSuccess : kIOReturnNotPermitted;
        }
        return kIOReturnBadArgument;
    }
    return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2,
                                           param3, param4);
}
