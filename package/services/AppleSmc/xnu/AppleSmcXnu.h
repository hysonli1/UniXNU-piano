/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AppleSmcXnu.h — XNU IOService wrapper for the L4 AppleSMC bridge (piano).
 *
 * PianoAppleSmcService subclasses IOService only (NEVER AppleSMCFamily).  It matches the
 * Bootstrap-published PianoBoardNub "xiaomi,piano-smc" (zero MMIO windows) and stands in
 * for AppleSMC.kext: powerd (clientType 1) reads/writes CHLS/BSCL through the portable
 * AppleSmcService.cpp core, which forwards an accepted charge limit to PowerBattery via
 * callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, ...).
 *
 * Shared by the real kernel build and the scripts/piano/mock_xnu host test, so only the
 * common IOService surface is used. */
#pragma once
#ifndef PIANO_APPLE_SMC_XNU_H
#define PIANO_APPLE_SMC_XNU_H

#include <IOKit/IOService.h>
#include <libkern/c++/OSObject.h>
#include "../AppleSmcService.h"

class PianoAppleSmcService : public IOService {
    OSDeclareDefaultStructors(PianoAppleSmcService)

public:
    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    /* Charge-limit target (PowerBattery).  Non-owning; the wrapper forwards accepted
     * CHLS/BSCL writes through callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT,
     * false, &percentU32, nullptr, nullptr, nullptr). */
    void setChargeLimitTarget(IOService *target);

    /* Host-test seam for the portable SMC key call (no IOUserClient headers needed).
     * Maps PianoSmcCallStatus to IOReturn: OK -> kIOReturnSuccess,
     * BAD_ARGUMENT -> kIOReturnBadArgument, NOT_PRIVILEGED/NOT_PERMITTED ->
     * kIOReturnNotPermitted, NOT_READY -> kIOReturnNotReady, FAILED -> kIOReturnError. */
    IOReturn handleKeyCall(UINT32 clientType, const CallerCreds *creds,
                           const UINT8 *inBuf, UINT32 inLen,
                           UINT8 *outBuf, UINT32 outLen);

    /* Forward an accepted charge limit to the bound PowerBattery target (runtime PFN).
     * Returns false when no target is bound or the target did not return kIOReturnSuccess. */
    bool forwardChargeLimit(UINT8 pct);

    /* Test/bring-up configuration knobs (defaults: type 0 denied, HPM disabled). */
    void setAllowType0(bool allow);
    void setHpmEnabled(bool enabled);
    DriverStage stage() const;
    UINT8 chargeLimitPct() const;

private:
    bool publishNumber(const char *key, UINT32 value);
    void publishState();

    IOService *chargeLimitTarget_;
    bool started_;
};

#endif /* PIANO_APPLE_SMC_XNU_H */
