/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BtXnu.h — XNU IOService wrapper for the L3 WCN7860 Bluetooth driver.
 *
 * Matches BoardNub "xiaomi,piano-bluetooth" (BootstrapDevices.def) with 11 windows:
 *   [0] QUP2 SE6 / UART14  [1] QUP2 wrapper  [2] GCC  [3] TLMM  [4] Apps SMMU
 *   [5] AOP cmd-db  [6] APPS RSC DRV-2  [7] SPMI CORE  [8] SPMI0 CNFG
 *   [9] SPMI OBSRVR  [10] SPMI CHNLS
 *
 * probe() declines at stage 0 with ZERO mapDeviceMemoryWithIndex() calls. start() maps
 * the 8 read-only survey windows at stage 1 and all 11 at stage 2/3, then binds BtOps and
 * calls bt_init(). The service publishes "piano-bt-ready" (CROSS_PROP_BT_READY) and a
 * small set of stage/status properties. It never publishes or logs BD_ADDR bytes.
 *
 * Shared between the real Kernel.framework build and scripts/piano/mock_xnu host tests.
 */
#pragma once
#ifndef BLUETOOTH_XNU_H
#define BLUETOOTH_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSObject.h>
#include "../BtDriver.h"

class BluetoothService : public IOService {
    OSDeclareDefaultStructors(BluetoothService)

public:
    static constexpr UINT32 kMapCount = 11u;

    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    /* Window access used by the static BtOps callbacks. Bounds-checked; returns 0 / drops
     * the write for an unmapped window or offset. */
    UINT32 windowRead(UINT32 window, UINT32 offset) const;
    void windowWrite(UINT32 window, UINT32 offset, UINT32 value) const;
    bool hasWindow(UINT32 window) const;

    /* Radio power transitions (BT_EN low / WCN client released, and the ladder again). */
    bool sleepRadio(void);
    bool wakeRadio(void);
    bool btReady(void) const;
    DriverStage stage(void) const;
    const BtSurvey *survey(void) const { return &survey_; }
    const BtStatus *status(void) const { return &status_; }

    /* Test / integration seams. Production leaves them unset. */
    void setOpsOverride(const BtOps *ops);
    void setFirmwareSource(const BtFirmwareReader *reader);
    void setAddressSource(const BtAddressSource *source);

private:
    struct Window {
        volatile UINT8 *base;
        UINT32 bytes;
    };

    static UINT32 ReadWindowCb(VOID *ctx, UINT32 window, UINT32 offset);
    static VOID WriteWindowCb(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value);
    static VOID DelayUsCb(VOID *ctx, UINT32 microseconds);
    static VOID SleepMsCb(VOID *ctx, UINT32 milliseconds);
    static VOID LogCb(VOID *ctx, UINT32 level, const CHAR8 *text);

    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    bool publishNumber(const char *key, UINT32 value);
    bool publishString(const char *key, const char *value);
    void publishState();
    bool bindOps(bool full);

    IOMemoryMap *maps_[kMapCount];
    Window windows_[kMapCount];
    BtOps ops_;
    BtOps overrideOps_;
    BtFirmwareReader firmwareSource_;
    BtAddressSource addressSource_;
    BtSurvey survey_;
    BtStatus status_;
    bool hasOverride_;
    bool hasFirmwareSource_;
    bool hasAddressSource_;
    bool started_;
};

#endif /* BLUETOOTH_XNU_H */
