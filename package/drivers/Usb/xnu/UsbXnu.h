/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbXnu.h — XNU IOService wrapper for L3 USB0 (DWC3 / xHCI / eUSB2 / QMP / SMMU / SPMI).
 *
 * Matches PianoBoardNub "xiaomi,piano-usb" with 12 windows:
 *   [0] DWC3  [1] M31 eUSB2  [2] QMP combo (0x4000!)  [3] GCC  [4] TCSR (0x0F204000)
 *   [5] Apps SMMU  [6] TLMM  [7] QUP1 SE3 (never mapped)  [8..11] SPMI0 CORE/CNFG/OBSRVR/CHNLS
 *
 * Stage 0 maps nothing; Stage 1 maps the 8 survey windows; Stage 2/3 adds EUSB2, SMMU and
 * SPMI CHNLS (11 maps total; SE3 is never touched because no I2C transaction is issued).
 *
 * Shared by real IOKit builds and host tests against scripts/piano/mock_xnu.
 */
#pragma once
#ifndef USB_XNU_H
#define USB_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSObject.h>
#include "../UsbDriver.h"

class UsbService : public IOService {
    OSDeclareDefaultStructors(UsbService)

public:
    static constexpr UINT32 kMapCount = 12u;
    static constexpr UINT32 kPollIntervalMs = 250u;

    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override;
    IOReturn callPlatformFunction(const char *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override;

    bool pollNow();
    IOTimerEventSource *pollTimer() const { return pollTimer_; }

private:
    struct Window {
        volatile UINT8 *base;
        UINT32 bytes;
    };

    static void PollTimerFired(OSObject *owner, IOTimerEventSource *sender);
    static UINT32 UsbRd32(VOID *ctx, UINT32 window, UINT32 offset);
    static VOID UsbWr32(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value);
    static VOID UsbDelay(VOID *ctx, UINT32 microseconds);
    static BOOL UsbGetDmaArena(VOID *ctx, UsbDmaArena *out);

    bool windowLengthOk(IOService *provider, unsigned int index, UINT32 minSize);
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    void teardownTimer();
    bool publishNumber(const char *key, UINT32 value);
    void publishState();

    IOMemoryMap *maps_[kMapCount];
    IOWorkLoop *workLoop_;
    IOTimerEventSource *pollTimer_;
    Window windows_[kMapCount];
    UsbOps ops_;
#if defined(DEBUGUTIL_HOSTED)
    alignas(4096) UINT8 dmaBuffer_[0x4000];
#endif
    bool started_;
};

#endif /* USB_XNU_H */
