/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* KeyboardXnu.cpp — XNU IOService wrapper for the Nanosic WN8030 keyboard cover driver.
 *
 * Lifecycle:
 *   probe()       Stage 0 INERT -> nullptr with ZERO mapDeviceMemoryWithIndex calls.
 *   start()       Stage 0 refuses without mapping; Stage 1..3 map windows [0..2]
 *                 (mandatory) and [3..4] (optional), bind KeyboardHwAdapter, run
 *                 piano_keyboard_init(), publish status/hall properties and all three
 *                 HID descriptors, and registerService().
 *   stop()/free() piano_keyboard_shutdown(), piano_keyboard_reset(), unbind ops,
 *                 reset adapter, and release every IOMemoryMap.
 *
 * Compiles cleanly against both real XNU IOKit headers and scripts/piano/mock_xnu.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSContainers.h>
#if __has_include(<libkern/c++/OSNumber.h>)
#include <libkern/c++/OSNumber.h>
#endif
#if __has_include(<libkern/c++/OSSymbol.h>)
#include <libkern/c++/OSSymbol.h>
#endif
#if __has_include(<libkern/c++/OSData.h>)
#include <libkern/c++/OSData.h>
#endif

#include "types.h"
#include "../KeyboardDriver.h"
#include "../KeyboardHwAdapter.h"
#include "../KeyboardHid.h"
#include "KeyboardXnu.h"

OSDefineMetaClassAndStructors(PianoKeyboardService, IOService)

namespace {

constexpr UINT32 kMinSeWindowSize = BOARD_BUS_QUP_SE_SIZE;
constexpr UINT32 kTlmmGpioOffset  = (UINT32)(BOARD_TLMM_GPIO_BASE - BOARD_TLMM_BASE);
constexpr UINT32 kMinCmdDbSize    = QCOM_RPMH_CMD_DB_HEADER;
constexpr UINT32 kMinRscSize      = QCOM_SOC_APPS_RSC_TCS_OFFSET + 0x100u;

BOOL KbStrEq(const char *a, const char *b)
{
    if (a == nullptr || b == nullptr) {
        return FALSE;
    }
    while (*a != 0 && *a == *b) {
        ++a;
        ++b;
    }
    return (*a == *b) ? TRUE : FALSE;
}

VOID KbDelayUs(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    if (us != 0u) {
        IODelay((unsigned int)us);
    }
}

VOID KbSleepMs(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    if (ms != 0u) {
        IOSleep((unsigned int)ms);
    }
}

UINT32 KbWindowSize(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

} /* namespace */

bool PianoKeyboardService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    for (unsigned int i = 0u; i < kMapCount; ++i) {
        maps_[i] = nullptr;
    }
    adapter_.reset();
    ioOverride_ = {};
    hasIoOverride_ = false;
    started_ = false;
    return true;
}

void PianoKeyboardService::free()
{
    piano_keyboard_shutdown();
    piano_keyboard_reset();
    piano_keyboard_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::free();
}

IOService *PianoKeyboardService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (featureGetStage(FEATURE_SW_KEYBOARD) == DRV_STAGE_INERT) {
        return nullptr; /* Stage 0: decline with ZERO mapDeviceMemoryWithIndex calls. */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}

bool PianoKeyboardService::mapWindow(IOService *provider, unsigned int index,
                                     UINT32 minSize, IOMemoryMap **outMap)
{
    if (provider == nullptr || outMap == nullptr) {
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

void PianoKeyboardService::releaseMaps()
{
    for (unsigned int i = 0u; i < kMapCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
    }
}

bool PianoKeyboardService::start(IOService *provider)
{
    if (provider == nullptr) {
        return false;
    }
    if (featureGetStage(FEATURE_SW_KEYBOARD) == DRV_STAGE_INERT) {
        return false; /* Stage 0: refuse without mapping even if called directly. */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    releaseMaps();
    /* Mandatory windows: [0] SE6, [1] SE13, [2] TLMM. */
    if (!mapWindow(provider, 0u, kMinSeWindowSize, &maps_[0]) ||
        !mapWindow(provider, 1u, kMinSeWindowSize, &maps_[1]) ||
        !mapWindow(provider, 2u, pianokeyboard::kHwTlmmMinSpan, &maps_[2])) {
        stop(provider);
        return false;
    }

    /* Optional windows: [3] cmd-db, [4] APPS RSC DRV2. */
    if (provider->getDeviceMemoryWithIndex(3u) != nullptr) {
        (void)mapWindow(provider, 3u, kMinCmdDbSize, &maps_[3]);
    }
    if (provider->getDeviceMemoryWithIndex(4u) != nullptr) {
        (void)mapWindow(provider, 4u, kMinRscSize, &maps_[4]);
    }

    adapter_.reset();
    BOOL bound = FALSE;
    if (hasIoOverride_) {
        bound = adapter_.bindIo(ioOverride_);
    } else {
        pianokeyboard::HwAdapterConfig config = {};
        config.se6Base = reinterpret_cast<VOID *>(maps_[0]->getVirtualAddress());
        config.se6Size = KbWindowSize(maps_[0]->getLength());
        config.se13Base = reinterpret_cast<VOID *>(maps_[1]->getVirtualAddress());
        config.se13Size = KbWindowSize(maps_[1]->getLength());

        /* Full TLMM controller window starts at 0x0F000000; shift by 0x100000 to reach
         * GPIO 0 (0x0F100000). A GPIO-only window is accepted directly. */
        const IOVirtualAddress tlmmVa = maps_[2]->getVirtualAddress();
        const IOByteCount tlmmLen = maps_[2]->getLength();
        if (tlmmLen >= (IOByteCount)kTlmmGpioOffset +
                       (IOByteCount)pianokeyboard::kHwTlmmMinSpan) {
            config.tlmmBase = reinterpret_cast<VOID *>(
                tlmmVa + (IOVirtualAddress)kTlmmGpioOffset);
            config.tlmmSize = KbWindowSize(tlmmLen - (IOByteCount)kTlmmGpioOffset);
        } else {
            config.tlmmBase = reinterpret_cast<VOID *>(tlmmVa);
            config.tlmmSize = KbWindowSize(tlmmLen);
        }

        if (maps_[3] != nullptr) {
            config.cmdDbBase = reinterpret_cast<const VOID *>(maps_[3]->getVirtualAddress());
            config.cmdDbSize = KbWindowSize(maps_[3]->getLength());
        }
        if (maps_[4] != nullptr) {
            config.rscBase = reinterpret_cast<VOID *>(maps_[4]->getVirtualAddress());
            config.rscSize = KbWindowSize(maps_[4]->getLength());
        }
        config.delayUs = &KbDelayUs;
        config.sleepMs = &KbSleepMs;
        bound = adapter_.bind(config);
    }

    if (bound == FALSE) {
        stop(provider);
        return false;
    }

    piano_keyboard_bind_ops(adapter_.platformOps());
    if (piano_keyboard_init() == FALSE) {
        stop(provider);
        return false;
    }

    started_ = true;
    publishHidMetadata();
    publishState();
    registerService();
    return true;
}

void PianoKeyboardService::stop(IOService *provider)
{
    piano_keyboard_shutdown();
    piano_keyboard_reset();
    piano_keyboard_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::stop(provider);
}

bool PianoKeyboardService::publishNumber(const char *key, UINT32 value)
{
    if (key == nullptr) {
        return false;
    }
    OSNumber *number = OSNumber::withNumber((unsigned long long)value, 32u);
    if (number == nullptr) {
        return false;
    }
    const bool ok = setProperty(key, number);
    number->release();
    return ok;
}

bool PianoKeyboardService::publishData(const char *key, const UINT8 *bytes, UINT32 length)
{
    if (key == nullptr || bytes == nullptr || length == 0u) {
        return false;
    }
    OSData *data = OSData::withBytes(bytes, length);
    if (data == nullptr) {
        return false;
    }
    const bool ok = setProperty(key, data);
    data->release();
    return ok;
}

void PianoKeyboardService::publishHidMetadata()
{
    (void)publishNumber("VendorID", pianokeyboard::kHidVendorId);
    (void)publishNumber("ProductID", pianokeyboard::kHidProductId);
    (void)publishNumber("LocationID", pianokeyboard::kHidLocationId);
    (void)publishData(PIANO_PROP_KEYBOARD_HID_DESC_KB,
                      pianokeyboard::kKeyboardHidDescriptor,
                      (UINT32)sizeof(pianokeyboard::kKeyboardHidDescriptor));
    (void)publishData(PIANO_PROP_KEYBOARD_HID_DESC_CONSUMER,
                      pianokeyboard::kConsumerHidDescriptor,
                      (UINT32)sizeof(pianokeyboard::kConsumerHidDescriptor));
    (void)publishData(PIANO_PROP_KEYBOARD_HID_DESC_TOUCHPAD,
                      pianokeyboard::kTouchpadHidDescriptor.bytes,
                      pianokeyboard::kTouchpadHidDescriptor.length);
}

void PianoKeyboardService::publishState()
{
    KeyboardHallState hall = {};
    piano_keyboard_hall_state(&hall);
    (void)publishNumber(CROSS_PROP_KEYBOARD_ATTACHED,
                        (piano_keyboard_attached() != FALSE) ? 1u : 0u);
    (void)publishNumber(CROSS_PROP_KEYBOARD_HALL,
                        (hall.lidValid && hall.lidClosed) ? 0u : 1u);
    (void)publishNumber(PIANO_PROP_KEYBOARD_TABLE_HALL,
                        (hall.tableValid && hall.tableFolded) ? 0u : 1u);
    (void)publishNumber(PIANO_PROP_KEYBOARD_SUPPRESSED,
                        (piano_keyboard_is_suppressed() != FALSE) ? 1u : 0u);
    (void)publishNumber(PIANO_PROP_KEYBOARD_SLEEPING,
                        (piano_keyboard_is_sleeping() != FALSE) ? 1u : 0u);
    (void)publishNumber(PIANO_PROP_KEYBOARD_STAGE,
                        (UINT32)piano_keyboard_stage());
    (void)publishNumber(PIANO_PROP_KEYBOARD_BACKLIGHT,
                        (UINT32)piano_keyboard_backlight_level());
    (void)publishNumber(PIANO_PROP_KEYBOARD_CAPS_LED,
                        (piano_keyboard_caps_led() != FALSE) ? 1u : 0u);
}

BOOL PianoKeyboardService::pollOnce(UINT64 nowMs)
{
    if (!started_) {
        return FALSE;
    }
    const BOOL ok = piano_keyboard_poll_once(nowMs);
    publishState();
    return ok;
}

BOOL PianoKeyboardService::handleFrame(const UINT8 *frame, UINT32 len, UINT64 nowMs)
{
    if (!started_) {
        return FALSE;
    }
    const BOOL ok = piano_keyboard_handle_frame(frame, len, nowMs);
    publishState();
    return ok;
}

BOOL PianoKeyboardService::setSleepState(BOOL sleeping, UINT64 nowMs)
{
    if (!started_) {
        return FALSE;
    }
    const BOOL ok = piano_keyboard_set_sleep(sleeping, nowMs);
    publishState();
    return ok;
}

BOOL PianoKeyboardService::setBacklightLevel(UINT8 level)
{
    if (!started_) {
        return FALSE;
    }
    const BOOL ok = piano_keyboard_set_backlight(level);
    publishState();
    return ok;
}

BOOL PianoKeyboardService::setCapsLed(BOOL on)
{
    if (!started_) {
        return FALSE;
    }
    const BOOL ok = piano_keyboard_set_caps_led(on);
    publishState();
    return ok;
}

BOOL PianoKeyboardService::latestKeyboardReport(UINT8 out9[9], UINT8 out8[8]) const
{
    return piano_keyboard_latest_keyboard_report(out9, out8);
}

BOOL PianoKeyboardService::latestConsumerReport(UINT8 out3[3]) const
{
    return piano_keyboard_latest_consumer_report(out3);
}

BOOL PianoKeyboardService::latestPointerReport(UINT8 out7[7]) const
{
    return piano_keyboard_latest_pointer_report(out7);
}

void PianoKeyboardService::setRegisterIo(const pianokeyboard::HwAdapterIo *io)
{
    if (io != nullptr) {
        ioOverride_ = *io;
        hasIoOverride_ = true;
    } else {
        ioOverride_ = {};
        hasIoOverride_ = false;
    }
}

IOReturn PianoKeyboardService::callPlatformFunction(const OSSymbol *functionName,
                                                    bool waitForFunction, void *param1,
                                                    void *param2, void *param3,
                                                    void *param4)
{
    if (functionName == nullptr) {
        return kIOReturnBadArgument;
    }
    return callPlatformFunction(functionName->getCStringNoCopy(), waitForFunction,
                                param1, param2, param3, param4);
}

IOReturn PianoKeyboardService::callPlatformFunction(const char *functionName,
                                                    bool waitForFunction, void *param1,
                                                    void *param2, void *param3,
                                                    void *param4)
{
    const BOOL isSleep = KbStrEq(functionName, PIANO_PFN_KEYBOARD_SET_SLEEP);
    const BOOL isBl = KbStrEq(functionName, PIANO_PFN_KEYBOARD_SET_BACKLIGHT);
    const BOOL isCaps = KbStrEq(functionName, PIANO_PFN_KEYBOARD_SET_CAPS_LED);
    if (!isSleep && !isBl && !isCaps) {
        return IOService::callPlatformFunction(functionName, waitForFunction, param1,
                                               param2, param3, param4);
    }
    if (!started_ || piano_keyboard_stage() != DRV_STAGE_ACTIVE) {
        return kIOReturnNotReady;
    }
    if (param1 == nullptr) {
        return kIOReturnBadArgument;
    }
    const UINT32 val = *reinterpret_cast<const UINT32 *>(param1);
    BOOL ok = FALSE;
    if (isSleep) {
        ok = piano_keyboard_set_sleep((val != 0u) ? TRUE : FALSE, 0u);
    } else if (isBl) {
        ok = piano_keyboard_set_backlight((UINT8)((val > 100u) ? 100u : val));
    } else {
        ok = piano_keyboard_set_caps_led((val != 0u) ? TRUE : FALSE);
    }
    if (!ok) {
        return kIOReturnError;
    }
    publishState();
    return kIOReturnSuccess;
}
