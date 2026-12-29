/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PolicyXnu.cpp — XNU IOService wrapper for the L4 Policy + BootMailbox + observe service.
 *
 * Lifecycle:
 *   probe()   stage 0 INERT -> nullptr with ZERO mapDeviceMemoryWithIndex() calls.
 *   start()   stage 0       -> false with ZERO mapDeviceMemoryWithIndex() calls.
 *             stage 1..3    -> verify window sizes and map mandatory [0..2]
 *                              (CORE, CNFG0, OBSRVR); map optional [3] (CHNLS) ONLY when
 *                              BOTH FEATURE_SW_POLICY and FEATURE_SW_MAILBOX are
 *                              DRV_STAGE_ACTIVE; bind PolicyHwAdapter; call
 *                              policy_init(); publish state; registerService().
 *   stop()/free()           -> policy_reset(), unbind ops, reset adapter, release
 *                              all IOMemoryMaps cleanly.
 *
 * Zero static SYSCTL_* macros; zero L3 driver or sibling service includes.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#if __has_include(<libkern/c++/OSNumber.h>)
#include <libkern/c++/OSNumber.h>
#endif
#if __has_include(<libkern/c++/OSString.h>)
#include <libkern/c++/OSString.h>
#endif
#if __has_include(<libkern/c++/OSSymbol.h>)
#include <libkern/c++/OSSymbol.h>
#endif

#include "types.h"
#include "time/ArchTimer.h"
#include "../PolicyService.h"
#include "../BootMailbox.h"
#include "../PolicyEngine.h"
#include "../PolicyHwAdapter.h"
#include "PolicyXnu.h"

OSDefineMetaClassAndStructors(PolicyService, IOService)

namespace {

constexpr unsigned int kWinSpmiCore   = 0u;
constexpr unsigned int kWinSpmiCnfg0  = 1u;
constexpr unsigned int kWinSpmiObsrvr = 2u;
constexpr unsigned int kWinSpmiChnls  = 3u;

BOOL PolicyStrEq(const char *a, const char *b)
{
    if (a == nullptr || b == nullptr) {
        return FALSE;
    }
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return (*a == *b) ? TRUE : FALSE;
}

UINT32 PolicyWindowSize(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

UINT64 PolicyNowTicks(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowTicks();
}

UINT64 PolicyNowUs(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowUs();
}

VOID PolicyDelayUs(VOID *ctx, UINT32 microseconds)
{
    (VOID)ctx;
    if (microseconds != 0u) {
        IODelay((unsigned int)microseconds);
#if defined(ARCH_TIMER_HOST)
        archTimerHostAdvance(archTimerUsToTicks((UINT64)microseconds, archTimerFreq()));
#endif
    }
}

bool readEntryU32(IORegistryEntry *entry, const char *key, UINT32 *out)
{
    if (entry == nullptr || key == nullptr || out == nullptr) {
        return false;
    }
    OSObject *obj = entry->getProperty(key);
    OSNumber *num = (obj != nullptr) ? OSDynamicCast(OSNumber, obj) : nullptr;
    if (num == nullptr) {
        return false;
    }
    *out = (UINT32)num->unsigned32BitValue();
    return true;
}

IOReturn observeRcToIOReturn(INT32 rc)
{
    if (rc == OBSERVE_OK) {
        return kIOReturnSuccess;
    }
    if (rc == OBSERVE_ERR_PERM || rc == OBSERVE_ERR_RO) {
        return kIOReturnNotPermitted;
    }
    if (rc == OBSERVE_ERR_NOT_READY) {
        return kIOReturnNotReady;
    }
    return kIOReturnBadArgument;
}

} /* namespace */

bool PolicyService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    for (unsigned int i = 0u; i < kWindowCount; ++i) {
        maps_[i] = nullptr;
    }
    adapter_.reset();
    arbiterOverride_ = nullptr;
    ioOverride_ = {};
    hasIoOverride_ = false;
    started_ = false;
    return true;
}

void PolicyService::free()
{
    policy_reset();
    policy_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::free();
}

IOService *PolicyService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_POLICY) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline with ZERO mapDeviceMemoryWithIndex() calls */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool PolicyService::mapWindow(IOService *provider, unsigned int index,
                                   UINT32 minSize, IOMemoryMap **outMap)
{
    if (provider == nullptr || outMap == nullptr || index >= kWindowCount) {
        return false;
    }
    IODeviceMemory *memory = provider->getDeviceMemoryWithIndex(index);
    if (memory == nullptr || memory->getLength() < (IOByteCount)minSize) {
        return false;
    }
    IOMemoryMap *map = provider->mapDeviceMemoryWithIndex(index, 0);
    if (map == nullptr) {
        return false;
    }
    if (map->getVirtualAddress() == 0 || map->getLength() < (IOByteCount)minSize) {
        map->release();
        return false;
    }
    *outMap = map;
    return true;
}

void PolicyService::releaseMaps()
{
    for (unsigned int i = 0u; i < kWindowCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
    }
}

bool PolicyService::start(IOService *provider)
{
    if (provider == nullptr) {
        return false;
    }
    const DriverStage policyStage = featureGetStage(FEATURE_SW_POLICY);
    const DriverStage mailboxStage = featureGetStage(FEATURE_SW_MAILBOX);
    if (policyStage == DRV_STAGE_INERT) {
        return false; /* never map at stage 0, even if start() is called directly */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    const BOOL allowWrites =
        (policyStage == DRV_STAGE_ACTIVE && mailboxStage == DRV_STAGE_ACTIVE)
            ? TRUE
            : FALSE;

    releaseMaps();
    adapter_.reset();

    if (hasIoOverride_) {
        policy_svc::HwAdapterIo io = ioOverride_;
        io.allowWrites = (allowWrites != FALSE && io.allowWrites != FALSE) ? TRUE : FALSE;
        if (io.arbiter == nullptr) {
            io.arbiter = arbiterOverride_;
        }
        if (adapter_.bindIo(io) == FALSE) {
            stop(provider);
            return false;
        }
    } else {
        if (!mapWindow(provider, kWinSpmiCore, policy_svc::kMinSpmiCoreSize,
                       &maps_[kWinSpmiCore]) ||
            !mapWindow(provider, kWinSpmiCnfg0, policy_svc::kMinSpmiCnfgSize,
                       &maps_[kWinSpmiCnfg0]) ||
            !mapWindow(provider, kWinSpmiObsrvr, policy_svc::kMinSpmiObsrvrSize,
                       &maps_[kWinSpmiObsrvr])) {
            stop(provider);
            return false;
        }

        policy_svc::HwAdapterConfig config = {};
        config.coreBase = reinterpret_cast<VOID *>(maps_[kWinSpmiCore]->getVirtualAddress());
        config.coreSize = PolicyWindowSize(maps_[kWinSpmiCore]->getLength());
        config.cnfgBase = reinterpret_cast<VOID *>(maps_[kWinSpmiCnfg0]->getVirtualAddress());
        config.cnfgSize = PolicyWindowSize(maps_[kWinSpmiCnfg0]->getLength());
        config.obsrvrBase =
            reinterpret_cast<VOID *>(maps_[kWinSpmiObsrvr]->getVirtualAddress());
        config.obsrvrSize = PolicyWindowSize(maps_[kWinSpmiObsrvr]->getLength());

        /* Optional CHNLS window [3]: map ONLY when both switches are ACTIVE. */
        if (allowWrites != FALSE &&
            provider->getDeviceMemoryWithIndex(kWinSpmiChnls) != nullptr) {
            IOMemoryMap *chnlsMap = nullptr;
            if (mapWindow(provider, kWinSpmiChnls, policy_svc::kMinSpmiChnlsSize,
                          &chnlsMap)) {
                maps_[kWinSpmiChnls] = chnlsMap;
                config.chnlsBase = reinterpret_cast<VOID *>(chnlsMap->getVirtualAddress());
                config.chnlsSize = PolicyWindowSize(chnlsMap->getLength());
            }
        }

        config.allowWrites = allowWrites;
        config.arbiter = arbiterOverride_;
        config.nowTicks = &PolicyNowTicks;
        config.nowUs = &PolicyNowUs;
        config.delayUs = &PolicyDelayUs;
        config.timeCtx = nullptr;

        if (adapter_.bind(config) == FALSE) {
            stop(provider);
            return false;
        }
    }

    policy_bind_ops(adapter_.platformOps());
    if (policy_init() == FALSE) {
        stop(provider);
        return false;
    }

    started_ = true;
    publishState();
    registerService();
    return true;
}

void PolicyService::stop(IOService *provider)
{
    policy_reset();
    policy_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::stop(provider);
}

bool PolicyService::publishNumber(const char *key, UINT32 value)
{
    if (key == nullptr) {
        return false;
    }
    OSNumber *num = OSNumber::withNumber((unsigned long long)value, 32u);
    if (num == nullptr) {
        return false;
    }
    const bool ok = setProperty(key, num);
    num->release();
    return ok;
}

bool PolicyService::publishString(const char *key, const char *value)
{
    if (key == nullptr || value == nullptr) {
        return false;
    }
    OSString *str = OSString::withCString(value);
    if (str == nullptr) {
        return false;
    }
    const bool ok = setProperty(key, str);
    str->release();
    return ok;
}

void PolicyService::clearProperty(const char *key)
{
    if (key == nullptr) {
        return;
    }
    removeProperty(key);
}

void PolicyService::publishState()
{
    PolicySnapshot snap = {};
    if (policy_get_snapshot(&snap) == FALSE) {
        return;
    }

    (void)publishNumber(POLICY_PROP_STAGE, (UINT32)snap.stage);
    (void)publishNumber(MAILBOX_PROP_STAGE, (UINT32)snap.mailboxStage);
    (void)publishNumber(MAILBOX_PROP_HAVE_ANDROID,
                        ((snap.mailbox.installedOsMask & BOOT_OS_ANDROID) != 0u)
                            ? 1u
                            : 0u);
    (void)publishNumber(MAILBOX_PROP_HAVE_MACOS,
                        ((snap.mailbox.installedOsMask & BOOT_OS_MACOS) != 0u)
                            ? 1u
                            : 0u);
    (void)publishNumber(MAILBOX_PROP_WRITABLE,
                        (snap.mailbox.writable != FALSE) ? 1u : 0u);
    (void)publishNumber(MAILBOX_PROP_EE0_OWNED,
                        (snap.mailbox.ee0Owned != FALSE) ? 1u : 0u);
    (void)publishNumber(POLICY_PROP_PROFILE, (UINT32)snap.outputs.thermalProfile);
    (void)publishNumber(POLICY_PROP_GPU_CEILING, snap.outputs.gpuCeilingKhz);
    (void)publishNumber(POLICY_PROP_DARK_IDLE, snap.outputs.darkIdleMask);
    (void)publishNumber(POLICY_PROP_CLAMSHELL_ALLOW,
                        (snap.outputs.clamshellSleepAllowed != FALSE) ? 1u : 0u);
    (void)publishNumber(POLICY_PROP_OBSERVE_READY,
                        (snap.stage == DRV_STAGE_ACTIVE) ? 1u : 0u);

    const CHAR8 *pending = policy_svc::targetName(snap.mailbox.pendingTarget);
    if (pending != nullptr) {
        (void)publishString(MAILBOX_PROP_PENDING, pending);
    } else {
        clearProperty(MAILBOX_PROP_PENDING);
    }
}

bool PolicyService::ingestInputsFromEntries(IORegistryEntry *keyboardEntry,
                                                 IORegistryEntry *displayEntry,
                                                 IORegistryEntry *thermalEntry,
                                                 PolicyInputs *out) const
{
    if (out == nullptr) {
        return false;
    }
    UINT32 val = 0u;
    if (readEntryU32(keyboardEntry, CROSS_PROP_KEYBOARD_HALL, &val)) {
        out->lidKnown = TRUE;
        /* KeyboardXnu publishes 1 = open, 0 = closed. */
        out->lidClosed = (val == 0u) ? TRUE : FALSE;
    } else {
        out->lidKnown = FALSE;
        out->lidClosed = FALSE;
    }
    if (readEntryU32(keyboardEntry, CROSS_PROP_KEYBOARD_ATTACHED, &val)) {
        out->keyboardAttached = (val != 0u) ? TRUE : FALSE;
    } else {
        out->keyboardAttached = FALSE;
    }
    if (readEntryU32(displayEntry, CROSS_PROP_DISPLAY_POWER, &val)) {
        out->displayKnown = TRUE;
        out->displayOn = (val != 0u) ? TRUE : FALSE;
    } else {
        out->displayKnown = FALSE;
        out->displayOn = FALSE;
    }
    if (readEntryU32(thermalEntry, CROSS_PROP_THERMAL_STATE, &val)) {
        out->thermalKnown = TRUE;
        out->thermalPressure = val;
    } else {
        out->thermalKnown = FALSE;
        out->thermalPressure = 0u;
    }
    return true;
}

bool PolicyService::evaluatePolicy(const PolicyInputs *inputs, UINT64 nowMs,
                                        PolicyOutputs *out)
{
    if (!started_) {
        return false;
    }
    const bool ok = (policy_evaluate(inputs, nowMs, out) != FALSE);
    publishState();
    return ok;
}

INT32 PolicyService::requestNextBoot(const CallerCreds *creds,
                                          const CHAR8 *targetNameStr)
{
    if (!started_) {
        return MAILBOX_ERR_NOT_READY;
    }
    BootTarget target = BOOT_TARGET_NONE;
    if (policy_svc::parseTargetName(targetNameStr, &target) == FALSE) {
        return MAILBOX_ERR_INVALID_TARGET;
    }
    const INT32 rc = mailbox_request_next(creds, target);
    publishState();
    return rc;
}

INT32 PolicyService::clearPendingBoot(const CallerCreds *creds)
{
    if (!started_) {
        return MAILBOX_ERR_NOT_READY;
    }
    const INT32 rc = mailbox_clear_pending(creds);
    publishState();
    return rc;
}

bool PolicyService::handleSystemWillPowerOff()
{
    if (!started_) {
        return true;
    }
    const bool ok = (mailbox_handle_power_off() != FALSE);
    publishState();
    return ok;
}

INT32 PolicyService::readObserve(BOOL isRoot, BOOL isWrite, CHAR8 *outBuf,
                                      UINT32 outCap, UINT32 *outLen)
{
    if (!started_) {
        if (outLen != nullptr) {
            *outLen = 0u;
        }
        return OBSERVE_ERR_NOT_READY;
    }
    return observe_read(isRoot, isWrite, outBuf, outCap, outLen);
}

void PolicyService::setArbiter(QcomBusArbiter *arbiter)
{
    arbiterOverride_ = arbiter;
}

void PolicyService::setSpmiIo(const policy_svc::HwAdapterIo *io)
{
    if (io != nullptr) {
        ioOverride_ = *io;
        hasIoOverride_ = true;
    } else {
        ioOverride_ = {};
        hasIoOverride_ = false;
    }
}

IOReturn PolicyService::callPlatformFunction(const OSSymbol *functionName,
                                                  bool waitForFunction, void *param1,
                                                  void *param2, void *param3,
                                                  void *param4)
{
    if (functionName == nullptr) {
        return kIOReturnBadArgument;
    }
    return callPlatformFunction(functionName->getCStringNoCopy(), waitForFunction, param1,
                                param2, param3, param4);
}

IOReturn PolicyService::callPlatformFunction(const char *functionName,
                                                  bool waitForFunction, void *param1,
                                                  void *param2, void *param3,
                                                  void *param4)
{
    if (PolicyStrEq(functionName, CROSS_PFN_SLEEP_CANCEL) != FALSE) {
        if (!started_ || (policy_stage() != DRV_STAGE_INIT &&
                          policy_stage() != DRV_STAGE_ACTIVE)) {
            return kIOReturnNotReady;
        }
        policy_sleep_cancel();
        publishState();
        return kIOReturnSuccess;
    }

    if (PolicyStrEq(functionName, CROSS_PFN_PERF_INPUT) != FALSE) {
        if (!started_ || policy_stage() != DRV_STAGE_ACTIVE) {
            return kIOReturnNotReady;
        }
        const UINT32 durationMs =
            (param1 != nullptr) ? *reinterpret_cast<const UINT32 *>(param1)
                                : policy_svc::kDefaultPerfBoostMs;
        if (policy_perf_input(durationMs, 0u) == FALSE) {
            return kIOReturnError;
        }
        publishState();
        return kIOReturnSuccess;
    }

    if (PolicyStrEq(functionName, POLICY_PFN_POWER_KEY) != FALSE) {
        if (!started_ || policy_stage() != DRV_STAGE_ACTIVE) {
            return kIOReturnNotReady;
        }
        const UINT32 heldMs =
            (param1 != nullptr) ? *reinterpret_cast<const UINT32 *>(param1) : 0u;
        PolicyOutputs outputs = {};
        if (policy_handle_power_key(heldMs, 0u, &outputs) == FALSE) {
            return kIOReturnError;
        }
        if (param2 != nullptr) {
            *reinterpret_cast<PolicyOutputs *>(param2) = outputs;
        }
        publishState();
        return kIOReturnSuccess;
    }

    if (PolicyStrEq(functionName, POLICY_PFN_OBSERVE) != FALSE) {
        if (param1 == nullptr) {
            return kIOReturnBadArgument;
        }
        PolicyObserveRequest *req = reinterpret_cast<PolicyObserveRequest *>(param1);
        if (!started_) {
            req->outLen = 0u;
            return kIOReturnNotReady;
        }
        UINT32 outLen = 0u;
        const INT32 rc = observe_read(req->isRoot, req->isWrite, req->buf, req->cap,
                                            &outLen);
        req->outLen = outLen;
        return observeRcToIOReturn(rc);
    }

    return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2,
                                           param3, param4);
}
