/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AppleSmcXnu.cpp — XNU IOService adapter for the L4 AppleSMC bridge (piano).
 *
 * Lifecycle:
 *   probe()  stage 0 INERT -> nullptr, zero mapDeviceMemoryWithIndex() calls;
 *   start()  stage 0       -> false, zero maps, no registration;
 *            stage 1..3    -> check /chosen and provider for "usb-c-smc-pwr"; when present
 *                             refuse to publish/start (PianoSmcCollisionRefused = 1);
 *                             otherwise piano_smc_init(), bind the charge-limit sink,
 *                             publish the four SMC properties and registerService();
 *   stop()/free()           -> reset the core (sink/settings/state) and call the superclass.
 *
 * There are zero device-memory windows for the software "xiaomi,piano-smc" PianoBoardNub;
 * this adapter never calls mapDeviceMemoryWithIndex().
 *
 * Charge-limit writes reach PowerBattery only at runtime:
 *   chargeLimitTarget_->callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false,
 *                                            &percentU32, nullptr, nullptr, nullptr)
 * with zero L3/L4 includes. */
#include "types.h"
#include "../AppleSmcService.h"
#include "AppleSmcXnu.h"

#include "BootArgsContract.h"
#include "CrossDriverContract.h"

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#if __has_include(<libkern/c++/OSNumber.h>)
#include <libkern/c++/OSNumber.h>
#endif

OSDefineMetaClassAndStructors(PianoAppleSmcService, IOService)

namespace {

bool EntryHasCollisionProperty(IORegistryEntry *entry)
{
    return (entry != nullptr &&
            entry->getProperty(PIANO_SMC_DT_COLLISION_PROP) != nullptr);
}

/* The DT collision guard: a real usb-c-smc-pwr endpoint (on /chosen or the provider nub)
 * owns SMC on this board, so this bridge must not publish. */
bool HasUsbCSmcPwrCollision(IOService *provider)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    bool collision = false;

    if (chosen != nullptr) {
        collision = EntryHasCollisionProperty(chosen);
        chosen->release();
    }
    if (!collision) {
        collision = EntryHasCollisionProperty(provider);
    }
    return collision;
}

} /* namespace */

/* C-linkage trampoline handed to the portable core as its charge-limit sink. */
extern "C" BOOL PianoSmcXnuChargeLimitSink(VOID *ctx, UINT8 pct)
{
    PianoAppleSmcService *service = static_cast<PianoAppleSmcService *>(ctx);

    if (service == nullptr) {
        return (BOOL)0;
    }
    return service->forwardChargeLimit(pct) ? (BOOL)1 : (BOOL)0;
}

bool PianoAppleSmcService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    chargeLimitTarget_ = nullptr;
    started_ = false;
    return true;
}

void PianoAppleSmcService::free()
{
    started_ = false;
    chargeLimitTarget_ = nullptr;
    piano_smc_reset();
    IOService::free();
}

IOService *PianoAppleSmcService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_SMC) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline before any mapping */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool PianoAppleSmcService::start(IOService *provider)
{
    if (provider == nullptr) {
        return false;
    }
    if (featureGetStage(FEATURE_SW_SMC) == DRV_STAGE_INERT) {
        return false; /* stage 0: never map or register */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    if (!piano_smc_init(HasUsbCSmcPwrCollision(provider) ? (BOOL)1 : (BOOL)0)) {
        /* DT collision: publish the observable refusal and never registerService(). */
        publishState();
        return false;
    }
    piano_smc_set_charge_limit_sink(&PianoSmcXnuChargeLimitSink, this);
    started_ = true;
    publishState();
    (VOID)registerService();
    return true;
}

void PianoAppleSmcService::stop(IOService *provider)
{
    started_ = false;
    piano_smc_reset();
    IOService::stop(provider);
}

bool PianoAppleSmcService::publishNumber(const char *key, UINT32 value)
{
    OSNumber *number;
    bool ok;

    if (key == nullptr) {
        return false;
    }
    number = OSNumber::withNumber((unsigned long long)value, 32u);
    if (number == nullptr) {
        return false;
    }
    ok = setProperty(key, number);
    number->release();
    return ok;
}

void PianoAppleSmcService::publishState()
{
    (VOID)publishNumber(PIANO_SMC_PROP_ACTIVE, started_ ? 1u : 0u);
    (VOID)publishNumber(PIANO_SMC_PROP_COLLISION_REFUSED,
                        (piano_smc_collision_refused() != (BOOL)0) ? 1u : 0u);
    (VOID)publishNumber(PIANO_SMC_PROP_CHARGE_LIMIT_PCT,
                        (UINT32)piano_smc_charge_limit());
    (VOID)publishNumber(PIANO_SMC_PROP_HPM_ENABLED,
                        (piano_smc_hpm_enabled() != (BOOL)0) ? 1u : 0u);
}

void PianoAppleSmcService::setChargeLimitTarget(IOService *target)
{
    chargeLimitTarget_ = target;
}

bool PianoAppleSmcService::forwardChargeLimit(UINT8 pct)
{
    UINT32 value = (UINT32)pct;
    IOReturn result;

    if (chargeLimitTarget_ == nullptr) {
        return false;
    }
    result = chargeLimitTarget_->callPlatformFunction(
        CROSS_PFN_POWER_CHARGE_LIMIT, false, &value, nullptr, nullptr, nullptr);
    return result == kIOReturnSuccess;
}

IOReturn PianoAppleSmcService::handleKeyCall(UINT32 clientType, const CallerCreds *creds,
                                             const UINT8 *inBuf, UINT32 inLen,
                                             UINT8 *outBuf, UINT32 outLen)
{
    PianoSmcCallStatus status;

    if (!started_) {
        return kIOReturnNotReady;
    }
    status = piano_smc_call(clientType, creds, inBuf, inLen, outBuf, outLen);
    if (status == PIANO_SMC_CALL_OK) {
        publishState();
    }
    switch (status) {
    case PIANO_SMC_CALL_OK:
        return kIOReturnSuccess;
    case PIANO_SMC_CALL_BAD_ARGUMENT:
        return kIOReturnBadArgument;
    case PIANO_SMC_CALL_NOT_PRIVILEGED:
    case PIANO_SMC_CALL_NOT_PERMITTED:
        return kIOReturnNotPermitted;
    case PIANO_SMC_CALL_NOT_READY:
        return kIOReturnNotReady;
    case PIANO_SMC_CALL_FAILED:
    default:
        return kIOReturnError;
    }
}

void PianoAppleSmcService::setAllowType0(bool allow)
{
    piano_smc_set_allow_type0(allow ? (BOOL)1 : (BOOL)0);
}

void PianoAppleSmcService::setHpmEnabled(bool enabled)
{
    piano_smc_set_hpm_enabled(enabled ? (BOOL)1 : (BOOL)0);
    if (started_) {
        publishState();
    }
}

DriverStage PianoAppleSmcService::stage() const
{
    return piano_smc_stage();
}

UINT8 PianoAppleSmcService::chargeLimitPct() const
{
    return piano_smc_charge_limit();
}
