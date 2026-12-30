/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* WifiXnu.h — XNU IOService wrapper for L3 Wifi (WCN7860, 17cb:110e on PCIe0).
 *
 * Matches BoardNub "xiaomi,piano-wifi" (BootstrapDevices.def windows [0..15]):
 *   [0] PARF  [1] PHY  [2] DM core (DBI)  [3] ELBI  [4] iATU  [5] CONF  [6] MEM
 *   [7] GCC  [8] TCSR  [9] TLMM  [10] Apps SMMU  [11] cmd-db  [12] Apps RSC DRV2
 *   [13] SPMI0 CORE  [14] SPMI0 CNFG0  [15] SPMI0 OBSRVR
 *
 * Stage 0 maps nothing (probe declines and start refuses).  Stage 1 maps the 12 survey
 * windows; stage 2/3 adds ELBI, iATU, CONF and MEM (all 16).  Never calls
 * unregisterService(); registerService() is invoked for its effect only.  Shared by real
 * macOS Kernel.framework builds and host tests against scripts/piano/mock_xnu.
 */
#pragma once
#ifndef WIFI_XNU_H
#define WIFI_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSObject.h>
#include "../WifiDriver.h"

class WifiService : public IOService {
    OSDeclareDefaultStructors(WifiService)

public:
    static constexpr UINT32 kMapCount = 16u;
    static constexpr UINT32 kPollIntervalMs = 250u;

    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    /* Runtime firmware binding: the owner supplies the reader and the expected SHA-256 of
     * image/peach/amss20.bin.  Left unset, stage 3 fails closed after the PCIe link is up. */
    void setFirmwareSource(VOID *ctx,
                           INT32 (*sizeFn)(VOID *ctx, const CHAR8 *name, UINT32 *outSize),
                           INT32 (*readFn)(VOID *ctx, const CHAR8 *name, UINT32 offset,
                                           VOID *out, UINT32 maxLen, UINT32 *outLen),
                           const UINT8 *sha256);
    /* Optional DMA arena override (host tests / a future physically contiguous allocator). */
    void setDmaArena(UINT8 *va, UINT64 bus, UINT32 bytes);
    /* Test/integration override: when set, start() binds these ops instead of the
     * window-backed callbacks (the provider windows are still validated and mapped). */
    void setPlatformOpsOverride(const WifiOps *ops);

    bool pollNow();
    void refreshProperties();
    IOTimerEventSource *pollTimer() const { return pollTimer_; }
    UINT32 standDownCalls() const { return standDownCalls_; }

private:
    struct Window {
        volatile UINT8 *base;
        UINT32 bytes;
    };

    static void PollTimerFired(OSObject *owner, IOTimerEventSource *sender);
    static UINT32 WifiRd32(VOID *ctx, UINT32 window, UINT32 offset);
    static VOID WifiWr32(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value);
    static VOID WifiDelay(VOID *ctx, UINT32 microseconds);
    static VOID WifiSleep(VOID *ctx, UINT32 milliseconds);
    static UINT64 WifiNowUs(VOID *ctx);
    static const UINT8 *WifiWindowMemory(VOID *ctx, UINT32 window, UINT32 *outBytes);
    static BOOL WifiGetDmaArena(VOID *ctx, WifiDmaArena *out);
    static const WifiFirmwareIo *WifiFirmware(VOID *ctx);
    static const UINT8 *WifiFirmwareDigest(VOID *ctx);

    bool windowLengthOk(IOService *provider, unsigned int index, UINT32 minSize);
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    void teardownTimer();
    bool publishNumber(const char *key, UINT64 value, unsigned int bits);
    void publishState();
    void maybeStandDownNullEthernet();
    IOReturn callNullEthernetStandDown();

    IOMemoryMap *maps_[kMapCount];
    IOWorkLoop *workLoop_;
    IOTimerEventSource *pollTimer_;
    Window windows_[kMapCount];
    WifiOps ops_;
    WifiOps opsOverride_;
    bool hasOpsOverride_;
    WifiFirmwareIo firmware_;
    UINT8 firmwareDigest_[32];
    bool hasFirmware_;
    bool started_;
    bool hadAssociated_;
    UINT32 standDownCalls_;
    UINT8 *dmaVa_;
    UINT64 dmaBus_;
    UINT32 dmaBytes_;
#if defined(DEBUGUTIL_HOSTED)
    alignas(4096) UINT8 dmaBuffer_[0x40000];
#endif
};

#endif /* WIFI_XNU_H */
