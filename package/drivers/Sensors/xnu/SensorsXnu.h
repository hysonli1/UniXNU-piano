/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SensorsXnu.h — XNU IOService wrapper for the L3 ADSP SSC sensor hub client.
 *
 * Matches BoardNub "xiaomi,piano-sensors" with one window [0] = APPS_SMMU.
 * probe() declines at stage 0 with ZERO mapDeviceMemoryWithIndex() calls; start()
 * maps [0] only for stages 1..3, binds the mapped window and optional runtime pack
 * buffer / SNS transport, runs the staged bring-up, publishes:
 *   - CROSS_PROP_SENSORS_LUX          (lux, integer)
 *   - CROSS_PROP_SENSORS_LIGHT_TARGET (permille)
 *   - CROSS_PROP_SENSORS_EDGE         (0..3, 0xFFFFFFFF = none)
 *   - CROSS_PROP_SENSORS_SEQ          (monotonic change sequence)
 * and consumes CROSS_PFN_ADSP_HEALTH from the injected health source plus the
 * keyboard attached/hall properties from the keyboard source (or provider).
 * Light-target / display-rotation notifications go to the injected targets via
 * callPlatformFunction(CROSS_PFN_ALS_LIGHT_TARGET / CROSS_PFN_DISPLAY_ROTATION,
 * false, &UINT32 value, nullptr, nullptr, nullptr).
 *
 * Compiles against both real macOS Kernel.framework headers and scripts/piano/mock_xnu.
 * Never calls unregisterService() or removeProperty().
 */
#pragma once
#ifndef SENSORS_XNU_H
#define SENSORS_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSObject.h>
#include "../SensorsDriver.h"

class SensorsService : public IOService {
    OSDeclareDefaultStructors(SensorsService)

public:
    static constexpr UINT32 kMapCount = 1u;
    static constexpr UINT32 kPollIntervalMs = 100u;

    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    /* Non-owning injection seams (set before start). */
    void setHealthSource(IOService *source);
    void setKeyboardSource(IOService *source);
    void setLightTarget(IOService *target);
    void setDisplayTarget(IOService *target);
    void setPackBuffer(const UINT8 *buffer, UINT32 size);
    void setSnsSendCallback(BOOL (*send)(VOID *ctx, const UINT8 *data, UINT32 length),
                            VOID *ctx);

    bool pollNow();
    void refreshProperties();
    IOTimerEventSource *pollTimer() const { return pollTimer_; }

private:
    static void PollTimerFired(OSObject *owner, IOTimerEventSource *sender);
    static UINT64 NowMs(VOID *ctx);
    static BOOL SnsSendTrampoline(VOID *ctx, const UINT8 *data, UINT32 length);

    bool mapWindow(IOService *provider, IOMemoryMap **outMap);
    void releaseMaps();
    void teardownTimer();
    void loadHealth();
    void readConditions();
    UINT32 readNumberProperty(IOService *source, const char *key);
    void publishState();
    void notifyTargets();
    bool publishNumber(const char *key, UINT32 value);

    IOMemoryMap        *smmuMap_;
    IOWorkLoop         *workLoop_;
    IOTimerEventSource *pollTimer_;
    IOService          *healthSource_;
    IOService          *keyboardSource_;
    IOService          *lightTarget_;
    IOService          *displayTarget_;
    BOOL              (*snsSendFn_)(VOID *ctx, const UINT8 *data, UINT32 length);
    VOID               *snsSendCtx_;
    const UINT8        *packBuffer_;
    UINT32              packSize_;
    SensorsPlatformOps  ops_;
    bool                started_;
    bool                haveToldLight_;
    bool                haveToldRotation_;
    UINT32              toldLight_;
    UINT32              toldRotation_;
};

#endif /* SENSORS_XNU_H */
