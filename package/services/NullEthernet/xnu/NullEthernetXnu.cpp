/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* NullEthernetXnu.cpp — XNU IOService adapter for the L4 piano null Ethernet service.
 *
 * Lifecycle:
 *   init()   refuses while the boot-wide stand-down latch is set.
 *   probe()  stage 0 INERT (or stood down) -> nullptr with ZERO
 *            mapDeviceMemoryWithIndex calls (the nub has no MMIO windows).
 *   start()  stage 0/latch -> false; stages 1..3 -> publish IOMACAddress, IOBuiltin,
 *            IOLinkStatus, IOLinkSpeed, IOFeatures, PianoNullEthernetActive,
 *            PianoNullEthernetStoodDown, PianoNullEthernetTxDrops; registerService().
 *   stop()/free() -> deactivate runtime state, preserving the boot-wide latch.
 *
 * Runtime control: callPlatformFunction("PianoNullEthernetStandDown", ...) (both the
 * OSSymbol and C-string overloads) sets the latch synchronously, republishes the state
 * properties, unregisters the service and returns kIOReturnSuccess.  Every other
 * function name delegates to IOService::callPlatformFunction.
 *
 * Zero MMIO access and zero IOMemoryMap objects: the service is pure software.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>

#include "types.h"
#include "../NullEthernetService.h"
#include "NullEthernetXnu.h"

OSDefineMetaClassAndStructors(PianoNullEthernetService, IOService)

namespace {

constexpr unsigned int kBits32 = 32u;
constexpr unsigned int kBits64 = 64u;
/* IOService::kIOServiceSynchronous (IOKit/IOService.h) = 0x00000002; spelled out as a
 * plain constant so the mock_xnu build (which defines neither the constant nor
 * terminate()) can parse this template helper. */
constexpr IOOptionBits kNullEthernetTerminateSynchronous = 0x00000002u;

BOOL NullEthernetStrEq(const char *a, const char *b)
{
    if ((a == nullptr) || (b == nullptr)) {
        return FALSE;
    }
    while ((*a != '\0') && (*a == *b)) {
        ++a;
        ++b;
    }
    return (*a == *b) ? TRUE : FALSE;
}

/* The host mock (and a patched IOService) offer unregisterService(); stock XNU's
 * IOService only declares registerService()/terminate().  Prefer the specified
 * unregisterService() when the member exists (SFINAE-detected) and otherwise withdraw
 * the service synchronously with terminate(), so the same translation unit compiles
 * against both scripts/piano/mock_xnu and the real kernel headers. */
template <typename Service>
auto NullEthernetWithdraw(Service *service, int)
    -> decltype(service->unregisterService(), void())
{
    service->unregisterService();
}

template <typename Service>
void NullEthernetWithdraw(Service *service, long)
{
    (void)service->terminate(kNullEthernetTerminateSynchronous);
}

bool NullEthernetPublishNumber(IOService *service, const char *key, UINT64 value,
                               unsigned int bits)
{
    OSNumber *number;
    bool ok;

    if ((service == nullptr) || (key == nullptr)) {
        return false;
    }
    number = OSNumber::withNumber((unsigned long long)value, bits);
    if (number == nullptr) {
        return false;
    }
    ok = service->setProperty(key, number);
    number->release();
    return ok;
}

} /* namespace */

bool PianoNullEthernetService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    if (piano_nulleth_is_stood_down() != FALSE) {
        return false; /* boot-wide latch: refuse a new instance for this boot */
    }
    started_ = false;
    return true;
}

void PianoNullEthernetService::free()
{
    piano_nulleth_stop(); /* does not clear the boot-wide stand-down latch */
    started_ = false;
    IOService::free();
}

IOService *PianoNullEthernetService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (piano_nulleth_is_stood_down() != FALSE) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_NULL_ETH) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline before any mapDeviceMemoryWithIndex call */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool PianoNullEthernetService::start(IOService *provider)
{
    if (provider == nullptr) {
        return false;
    }
    if (piano_nulleth_is_stood_down() != FALSE) {
        return false; /* en0 is Wi-Fi's for this boot */
    }
    if (featureGetStage(FEATURE_SW_NULL_ETH) == DRV_STAGE_INERT) {
        return false; /* stage 0: never map anything, even if called directly */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }
    if (piano_nulleth_init() == FALSE) {
        stop(provider);
        return false;
    }
    if (!publishStaticProperties() || !publishState()) {
        stop(provider);
        return false;
    }
    started_ = true;
    (VOID)registerService();
    return true;
}

void PianoNullEthernetService::stop(IOService *provider)
{
    piano_nulleth_stop(); /* runtime off; the boot-wide stood-down latch is preserved */
    started_ = false;
    (VOID)publishState();
    IOService::stop(provider);
}

IOReturn PianoNullEthernetService::standDown()
{
    piano_nulleth_stand_down();
    (VOID)publishState();
    NullEthernetWithdraw(this, 0);
    started_ = false;
    return kIOReturnSuccess;
}

IOReturn PianoNullEthernetService::callPlatformFunction(const OSSymbol *functionName,
                                                        bool waitForFunction, void *param1,
                                                        void *param2, void *param3,
                                                        void *param4)
{
    if ((functionName != nullptr) &&
        (NullEthernetStrEq(functionName->getCStringNoCopy(),
                           PIANO_NULLETH_PFN_STAND_DOWN) != FALSE)) {
        return standDown();
    }
    return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2,
                                           param3, param4);
}

IOReturn PianoNullEthernetService::callPlatformFunction(const char *functionName,
                                                        bool waitForFunction, void *param1,
                                                        void *param2, void *param3,
                                                        void *param4)
{
    if ((functionName != nullptr) &&
        (NullEthernetStrEq(functionName, PIANO_NULLETH_PFN_STAND_DOWN) != FALSE)) {
        return standDown();
    }
    return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2,
                                           param3, param4);
}

bool PianoNullEthernetService::publishStaticProperties()
{
    OSData *macData;
    OSBoolean *builtin;
    bool ok = true;

    macData = OSData::withBytes(piano_nulleth_mac(),
                                (unsigned int)PIANO_NULLETH_MAC_LENGTH);
    if (macData == nullptr) {
        return false;
    }
    if (!setProperty(PIANO_NULLETH_PROP_MAC, macData)) {
        ok = false;
    }
    macData->release();

    builtin = OSBoolean::withBoolean(true); /* kOSBooleanTrue */
    if (builtin == nullptr) {
        return false;
    }
    if (!setProperty(PIANO_NULLETH_PROP_BUILTIN, builtin)) {
        ok = false;
    }
    if (!NullEthernetPublishNumber(this, PIANO_NULLETH_PROP_LINK_SPEED,
                                   piano_nulleth_link_speed(), kBits64)) {
        ok = false;
    }
    if (!NullEthernetPublishNumber(this, PIANO_NULLETH_PROP_FEATURES,
                                   (UINT64)piano_nulleth_features(), kBits32)) {
        ok = false;
    }
    return ok;
}

bool PianoNullEthernetService::publishState()
{
    bool ok = true;

    if (!NullEthernetPublishNumber(this, PIANO_NULLETH_PROP_LINK_STATUS,
                                   (UINT64)piano_nulleth_link_status(), kBits32)) {
        ok = false;
    }
    if (!NullEthernetPublishNumber(this, PIANO_NULLETH_PROP_ACTIVE,
                                   (piano_nulleth_is_active() != FALSE) ? 1u : 0u,
                                   kBits32)) {
        ok = false;
    }
    if (!NullEthernetPublishNumber(this, PIANO_NULLETH_PROP_STOOD_DOWN,
                                   (piano_nulleth_is_stood_down() != FALSE) ? 1u : 0u,
                                   kBits32)) {
        ok = false;
    }
    if (!NullEthernetPublishNumber(this, PIANO_NULLETH_PROP_TX_DROPS,
                                   piano_nulleth_tx_drops(), kBits64)) {
        ok = false;
    }
    return ok;
}
