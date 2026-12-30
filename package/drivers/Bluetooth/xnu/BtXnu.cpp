/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BtXnu.cpp — XNU IOService wrapper for the L3 WCN7860 Bluetooth driver.
 *
 * Lifecycle:
 *   probe()      stage 0 INERT -> nullptr with ZERO mapDeviceMemoryWithIndex() calls.
 *   start()      stage >= 1    -> map the 8 survey windows (stage 1) or all 11 windows
 *                                 (stage 2/3), bind BtOps, run bt_init(), publish the
 *                                 stage/status properties (including CROSS_PROP_BT_READY),
 *                                 then registerService().
 *   stop()/free()              -> bt_reset() teardown, unbind ops, release every map.
 *
 * Compiles against the real Kernel.framework headers in kernel builds and against
 * scripts/piano/mock_xnu in host ASan/UBSan tests. Never logs or publishes BD_ADDR bytes.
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
#include "../BtDriver.h"
#include "../BtProtocol.h"
#include "../BtHardware.h"
#include "arbiter/QcomBusArbiter.h"
#include "BtXnu.h"

OSDefineMetaClassAndStructors(BluetoothService, IOService)

namespace {

const unsigned int kSurveyWindows[] = { 0u, 1u, 2u, 3u, 4u, 7u, 8u, 9u };
const unsigned int kFullWindows[] = { 0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u };

UINT32 MinWindowBytes(unsigned int index)
{
    switch (index) {
    case 0u: return bt::kSeWindowBytes;
    case 1u: return bt::kWrapWindowBytes;
    case 2u: return bt::kGccAccessBytes;
    case 3u: return bt::kTlmmAccessBytes;
    case 4u: return bt::kSmmuAccessBytes;
    case 5u: return bt::kCmdDbBytes;
    case 6u: return bt::kRscDrv2Bytes;
    case 7u: return bt::kSpmiCoreBytes;
    case 8u: return bt::kSpmiCnfgBytes;
    case 9u: return bt::kSpmiObsBytes;
    case 10u: return bt::kSpmiChnlsBytes;
    default: return 0u;
    }
}

UINT32 WindowBytes(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

} /* namespace */

bool BluetoothService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        maps_[i] = nullptr;
        windows_[i].base = nullptr;
        windows_[i].bytes = 0u;
    }
    for (UINTN i = 0u; i < sizeof(ops_); ++i) {
        reinterpret_cast<UINT8 *>(&ops_)[i] = 0u;
        reinterpret_cast<UINT8 *>(&overrideOps_)[i] = 0u;
    }
    hasOverride_ = false;
    hasFirmwareSource_ = false;
    hasAddressSource_ = false;
    started_ = false;
    return true;
}

void BluetoothService::free()
{
    bt_reset();
    bt_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    IOService::free();
}

IOService *BluetoothService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_BT) == DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline before any mapDeviceMemoryWithIndex call */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool BluetoothService::mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                                 IOMemoryMap **outMap)
{
    IODeviceMemory *memory;
    IOMemoryMap *map;

    if (provider == nullptr || outMap == nullptr || index >= kMapCount) {
        return false;
    }
    memory = provider->getDeviceMemoryWithIndex(index);
    if (memory == nullptr || memory->getLength() < (IOByteCount)minSize) {
        return false;
    }
    map = provider->mapDeviceMemoryWithIndex(index, 0);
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

void BluetoothService::releaseMaps()
{
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
        windows_[i].base = nullptr;
        windows_[i].bytes = 0u;
    }
}

bool BluetoothService::bindOps(bool full)
{
    for (UINTN i = 0u; i < sizeof(ops_); ++i) {
        reinterpret_cast<UINT8 *>(&ops_)[i] = 0u;
    }
    ops_.ctx = this;
    ops_.rd32 = &BluetoothService::ReadWindowCb;
    ops_.wr32 = &BluetoothService::WriteWindowCb;
    ops_.udelay = &BluetoothService::DelayUsCb;
    ops_.sleepMs = &BluetoothService::SleepMsCb;
    ops_.log = &BluetoothService::LogCb;
    ops_.arbiter = reinterpret_cast<struct QcomBusArbiter *>(qcomBusArbiterGlobal());
    if (hasFirmwareSource_) {
        ops_.firmware = &firmwareSource_;
    }
    if (hasAddressSource_) {
        ops_.address = &addressSource_;
    }
    (VOID)full;
    return true;
}

bool BluetoothService::start(IOService *provider)
{
    const DriverStage stage = featureGetStage(FEATURE_SW_BT);
    UINT32 bad = 0u;

    if (provider == nullptr) {
        return false;
    }
    if (stage == DRV_STAGE_INERT) {
        return false; /* refuse stage 0 even when start() is invoked directly */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }
    releaseMaps();
    if (hasOverride_ != false) {
        ops_ = overrideOps_;
    } else {
        const unsigned int *list = (stage == DRV_STAGE_SURVEY)
                                       ? kSurveyWindows
                                       : kFullWindows;
        const UINT32 count = (stage == DRV_STAGE_SURVEY)
                                 ? (UINT32)(sizeof(kSurveyWindows) / sizeof(kSurveyWindows[0]))
                                 : (UINT32)(sizeof(kFullWindows) / sizeof(kFullWindows[0]));
        for (UINT32 i = 0u; i < count; ++i) {
            const unsigned int index = list[i];
            if (!mapWindow(provider, index, MinWindowBytes(index), &maps_[index])) {
                bad = index + 1u;
                break;
            }
            windows_[index].base =
                reinterpret_cast<volatile UINT8 *>(maps_[index]->getVirtualAddress());
            windows_[index].bytes = WindowBytes(maps_[index]->getLength());
        }
        if (bad != 0u || !bindOps(stage != DRV_STAGE_SURVEY)) {
            stop(provider);
            return false;
        }
    }
    bt_bind_ops(&ops_);
    if (bt_init() == FALSE) {
        stop(provider);
        return false;
    }
    started_ = true;
    (void)bt_get_survey(&survey_);
    (void)bt_get_status(&status_);
    publishState();
    registerService();
    return true;
}

void BluetoothService::stop(IOService *provider)
{
    bt_reset();
    bt_bind_ops(nullptr);
    releaseMaps();
    started_ = false;
    (void)bt_get_status(&status_);
    publishState();
    IOService::stop(provider);
}

UINT32 BluetoothService::windowRead(UINT32 window, UINT32 offset) const
{
    if (window >= kMapCount || windows_[window].base == nullptr) {
        return 0u;
    }
    if ((offset & 3u) != 0u || ((UINTN)windows_[window].base & 3u) != 0u ||
        offset > windows_[window].bytes || windows_[window].bytes - offset < 4u) {
        return 0u;
    }
    return *reinterpret_cast<volatile UINT32 *>(
        const_cast<UINT8 *>(windows_[window].base) + offset);
}

void BluetoothService::windowWrite(UINT32 window, UINT32 offset, UINT32 value) const
{
    if (window >= kMapCount || windows_[window].base == nullptr) {
        return;
    }
    if ((offset & 3u) != 0u || ((UINTN)windows_[window].base & 3u) != 0u ||
        offset > windows_[window].bytes || windows_[window].bytes - offset < 4u) {
        return;
    }
    *reinterpret_cast<volatile UINT32 *>(
        const_cast<UINT8 *>(windows_[window].base) + offset) = value;
}

bool BluetoothService::hasWindow(UINT32 window) const
{
    return (window < kMapCount && windows_[window].base != nullptr);
}

UINT32 BluetoothService::ReadWindowCb(VOID *ctx, UINT32 window, UINT32 offset)
{
    BluetoothService *self = static_cast<BluetoothService *>(ctx);
    return (self != nullptr) ? self->windowRead(window, offset) : 0u;
}

VOID BluetoothService::WriteWindowCb(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value)
{
    BluetoothService *self = static_cast<BluetoothService *>(ctx);
    if (self != nullptr) {
        self->windowWrite(window, offset, value);
    }
}

VOID BluetoothService::DelayUsCb(VOID *ctx, UINT32 microseconds)
{
    (VOID)ctx;
    if (microseconds != 0u) {
        IODelay((unsigned int)microseconds);
    }
}

VOID BluetoothService::SleepMsCb(VOID *ctx, UINT32 milliseconds)
{
    (VOID)ctx;
    if (milliseconds != 0u) {
        IOSleep((unsigned int)milliseconds);
    }
}

VOID BluetoothService::LogCb(VOID *ctx, UINT32 level, const CHAR8 *text)
{
    (VOID)ctx;
    (VOID)level;
    if (text != nullptr) {
        IOLog("%s\n", text);
    }
}

bool BluetoothService::publishNumber(const char *key, UINT32 value)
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

bool BluetoothService::publishString(const char *key, const char *value)
{
    OSString *str;
    bool ok;

    if (key == nullptr || value == nullptr) {
        return false;
    }
    str = OSString::withCString(value);
    if (str == nullptr) {
        return false;
    }
    ok = setProperty(key, str);
    str->release();
    return ok;
}

void BluetoothService::publishState()
{
    (void)bt_get_status(&status_);
    (VOID)bt_get_survey(&survey_);

    (void)publishNumber(CROSS_PROP_BT_READY, bt_ready() ? 1u : 0u);
    (void)publishNumber("piano-bt-stage", (UINT32)status_.stage);
    (void)publishNumber("piano-bt-survey-valid", (status_.surveyValid != FALSE) ? 1u : 0u);
    (void)publishNumber("piano-bt-sleeping", (status_.sleeping != FALSE) ? 1u : 0u);
    (void)publishNumber("piano-bt-rail-held", (status_.railHeld != FALSE) ? 1u : 0u);
    (void)publishNumber("piano-bt-bt-en", (status_.btEnHigh != FALSE) ? 1u : 0u);
    (void)publishNumber("piano-bt-uart-loopback", (status_.loopbackOk != FALSE) ? 1u : 0u);
    (void)publishNumber("piano-bt-controller-ready",
                        (status_.controllerReady != FALSE) ? 1u : 0u);
    (void)publishNumber("piano-bt-firmware-ready",
                        (status_.firmwareReady != FALSE) ? 1u : 0u);
    (void)publishNumber("piano-bt-baud", status_.baud);
    (void)publishNumber("piano-bt-serial-clock-hz", status_.serClkHz);
    (void)publishNumber("piano-bt-qca-step", (UINT32)status_.qcaStep);
    (void)publishNumber("piano-bt-qca-error", (UINT32)status_.qcaError);
    (void)publishNumber("piano-bt-address-kind", (UINT32)status_.addressKind);
    (void)publishNumber("piano-bt-address-verified",
                        (status_.addressVerified != FALSE) ? 1u : 0u);
    (void)publishNumber("piano-bt-blocked-writes", status_.blockedWrites);
    (void)publishNumber("piano-bt-rampatch-bytes", status_.rampatchBytes);
    (void)publishNumber("piano-bt-nvm-bytes", status_.nvmBytes);
    (void)publishNumber("piano-bt-uart-spi", bt::kUart14Spi);
    (void)publishNumber("piano-bt-uart-intid", bt::kUart14Intid);
    (void)publishNumber("piano-bt-window-count", kMapCount);
    (void)publishString("piano-bt-uart-se", "qup2-se6-uart14");
    (void)publishString("piano-bt-firmware-part", "bluetooth_a");
    (void)publishString("Transport", "UART");
}

bool BluetoothService::btReady(void) const
{
    return bt_ready() != FALSE;
}

DriverStage BluetoothService::stage(void) const
{
    return bt_stage();
}

bool BluetoothService::sleepRadio(void)
{
    const bool ok = bt_sleep() != FALSE;
    publishState();
    return ok;
}

bool BluetoothService::wakeRadio(void)
{
    const bool ok = bt_wake() != FALSE;
    publishState();
    return ok;
}

void BluetoothService::setOpsOverride(const BtOps *ops)
{
    if (ops == nullptr) {
        hasOverride_ = false;
        return;
    }
    overrideOps_ = *ops;
    hasOverride_ = true;
}

void BluetoothService::setFirmwareSource(const BtFirmwareReader *reader)
{
    if (reader == nullptr) {
        hasFirmwareSource_ = false;
        return;
    }
    firmwareSource_ = *reader;
    hasFirmwareSource_ = true;
}

void BluetoothService::setAddressSource(const BtAddressSource *source)
{
    if (source == nullptr) {
        hasAddressSource_ = false;
        return;
    }
    addressSource_ = *source;
    hasAddressSource_ = true;
}
