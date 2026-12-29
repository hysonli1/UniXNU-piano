/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ThermalXnu.h — XNU IOService wrapper for the SM8750 piano thermal driver.
 *
 * Matches PianoBoardNub ("xiaomi,piano-thermal", 14 windows from BootstrapDevices.def):
 *   [0..3]  TSENS0..3 TM (mandatory)
 *   [4..7]  TSENS0..3 SROT (mandatory)
 *   [8..11] SPMI0 CORE, CNFG0, OBSRVR, CHNLS (optional)
 *   [12]    SCMI shmem TX (optional)
 *   [13]    CPUCP TX mailbox (optional)
 *
 * probe() declines at stage 0 with zero mapDeviceMemoryWithIndex() calls. start()
 * refuses stage 0, maps windows, initializes ThermalHwAdapter and piano_thermal_init(),
 * publishes thermal properties, and handles CROSS_PFN_THERMAL_PROFILE via
 * callPlatformFunction(). stop()/free() reset the driver, unbind ops, and release all
 * IOMemoryMaps cleanly.
 */
#pragma once
#ifndef PIANO_THERMAL_XNU_H
#define PIANO_THERMAL_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSObject.h>
#include "../ThermalHwAdapter.h"

class PianoThermalService : public IOService {
    OSDeclareDefaultStructors(PianoThermalService)

public:
    static constexpr unsigned int kWindowCount = 14u;

    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    bool pollOnce(UINT64 nowUs);

    IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override;
    IOReturn callPlatformFunction(const char *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override;

    const pianothermal::HwAdapter *hwAdapter() const { return &adapter_; }

private:
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    bool publishNumber(const char *key, UINT32 value);
    void publishState();

    IOMemoryMap *maps_[kWindowCount];
    pianothermal::HwAdapter adapter_;
    bool started_;
};

#endif /* PIANO_THERMAL_XNU_H */
