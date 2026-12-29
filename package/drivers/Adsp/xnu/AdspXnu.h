/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AdspXnu.h — XNU IOService wrapper for L3 Adsp (Xiaomi Pad 8 Pro, SM8750).
 *
 * Matches PianoBoardNub "xiaomi,piano-adsp" (BootstrapDevices.def windows [0..5]):
 *   [0] SMEM, [1] TCSR mutex, [2] IPCC, [3] AOSS QMP, [4] APPS RSC DRV2, [5] cmd-db.
 *
 * Shared by real XNU Kernel.framework builds and host tests against
 * scripts/piano/mock_xnu. Never calls unregisterService() or removeProperty().
 */
#pragma once
#ifndef ADSP_XNU_H
#define ADSP_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSObject.h>
#include "../AdspDriver.h"

class AdspService : public IOService {
    OSDeclareDefaultStructors(AdspService)

public:
    static constexpr UINT32 kMapCount       = 6u;
    static constexpr UINT32 kPollIntervalMs = 20u;
    static constexpr UINT32 kPmActionPrio   = 80000u;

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

    /* Test/integration override merged with mapped provider windows before init(). */
    void setPlatformOpsOverride(const AdspPlatformOps *ops);

    bool pollNow();
    void refreshProperties();
    IOTimerEventSource *pollTimer() const { return pollTimer_; }

private:
    static void PollTimerFired(OSObject *owner, IOTimerEventSource *sender);

    bool windowLengthOk(IOService *provider, unsigned int index, UINT32 minSize);
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    void teardownTimer();
    bool publishNumber(const char *key, UINT32 value);
    void publishState();

    IOMemoryMap        *maps_[kMapCount];
    IOWorkLoop         *workLoop_;
    IOTimerEventSource *pollTimer_;
    AdspPlatformOps     opsOverride_;
    bool                hasOpsOverride_;
    bool                started_;
};

#endif /* ADSP_XNU_H */
