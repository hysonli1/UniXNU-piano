/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PowerBatteryXnu.h — XNU IOService wrapper for L3 PowerBattery (Phase 1, zero ADSP).
 *
 * Matches PianoBoardNub "xiaomi,piano-power" (BootstrapDevices.def windows [0..6]):
 *   [0] SPMI0 CORE, [1] SPMI0 CNFG0, [2] SPMI0 OBSRVR, [6] TLMM.
 *   [3] SPMI0 CHNLS and [4..5] QUPv3 SE5/SE11 are intentionally NEVER mapped.
 *
 * Shared by real IOKit builds and host tests against scripts/piano/mock_xnu.
 */
#pragma once
#ifndef PIANO_POWER_BATTERY_XNU_H
#define PIANO_POWER_BATTERY_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSObject.h>
#include "../PowerBatteryHwAdapter.h"

class PianoPowerBatteryService : public IOService {
    OSDeclareDefaultStructors(PianoPowerBatteryService)

public:
    static constexpr UINT32 kMapCount      = 7u;
    static constexpr UINT32 kPollIntervalMs = 5000u;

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
    static void PollTimerFired(OSObject *owner, IOTimerEventSource *sender);

    bool windowLengthOk(IOService *provider, unsigned int index, UINT32 minSize);
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    void teardownTimer();
    bool publishNumber(const char *key, UINT32 value);
    void publishState();

    IOMemoryMap              *maps_[kMapCount];
    IOWorkLoop               *workLoop_;
    IOTimerEventSource       *pollTimer_;
    pianopower::HwAdapter     adapter_;
    bool                      started_;
};

#endif /* PIANO_POWER_BATTERY_XNU_H */
