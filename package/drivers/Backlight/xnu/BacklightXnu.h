/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BacklightXnu.h — XNU IOService wrapper for the dual-KTZ8866 backlight controller.
 *
 * probe() declines at stage 0 before mapping anything; start() maps the two GENI SE
 * windows (and the optional TLMM GPIO window at index 2), binds the hardware adapter and
 * publishes the display-power / brightness-code / panel-variant properties. stop()/free()
 * reset the driver and release every IOMemoryMap.
 *
 * The class header is shared by the kernel build (real IOKit) and the host test build
 * (scripts/piano/mock_xnu), so only the common IOService surface is used.
 */
#pragma once
#ifndef PIANO_BACKLIGHT_XNU_H
#define PIANO_BACKLIGHT_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSObject.h>
#include "../BacklightHwAdapter.h"

class PianoBacklightService : public IOService {
    OSDeclareDefaultStructors(PianoBacklightService)

public:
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

private:
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    bool publishNumber(const char *key, UINT32 value);
    void publishState();

    IOMemoryMap *maps_[3];
    pianobacklight::HwAdapter adapter_;
    bool started_;
};

#endif /* PIANO_BACKLIGHT_XNU_H */
