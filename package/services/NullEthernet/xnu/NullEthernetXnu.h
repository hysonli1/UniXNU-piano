/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* NullEthernetXnu.h — XNU IOService wrapper for the L4 piano null Ethernet service.
 *
 * probe() declines at stage 0 (and while the boot-wide stand-down latch is set) before
 * any mapDeviceMemoryWithIndex call; start() publishes the fixed MAC, builtin flag,
 * link/feature properties and the state counters, then registerService().  stop()/free()
 * deactivate runtime state without clearing the boot-wide latch.
 *
 * Shared by the kernel build (real IOKit) and the host test build against
 * scripts/piano/mock_xnu, so only the common IOService surface is used.
 */
#pragma once
#ifndef PIANO_NULLETH_XNU_H
#define PIANO_NULLETH_XNU_H

#include <IOKit/IOService.h>
#include <libkern/c++/OSObject.h>
#include "../NullEthernetService.h"

class PianoNullEthernetService : public IOService {
    OSDeclareDefaultStructors(PianoNullEthernetService)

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
    IOReturn standDown();
    bool publishStaticProperties();
    bool publishState();

    bool started_ = false;
};

#endif /* PIANO_NULLETH_XNU_H */
