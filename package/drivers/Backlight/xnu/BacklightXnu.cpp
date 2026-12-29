/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BacklightXnu.cpp — XNU IOService wrapper for the dual-KTZ8866 backlight driver.
 *
 * Lifecycle:
 *   probe()  stage 0 INERT -> nullptr with ZERO mapDeviceMemoryWithIndex calls.
 *   start()  stage 1..3    -> map SE window 0 (hub i2c3, 0x0098C000), SE window 1
 *                             (se8 i2c, 0x00880000), optional TLMM window 2; bind
 *                             BacklightHwAdapter; piano_backlight_init(); publish
 *                             PIANO_PROP_DISPLAY_POWER / code / panel; registerService().
 *   stop()/free()          -> piano_backlight_reset(), unbind, release all IOMemoryMaps.
 *
 * Runtime control (callPlatformFunction, ACTIVE stage 3 only):
 *   PIANO_PFN_BACKLIGHT_SET_PERCENT / _SET_CODE / _SET_POWER take param1 = pointer to a
 *   UINT32 value and return kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNotReady
 *   (service not active) or kIOReturnError (setter refused, e.g. write fault latch).
 *   Unknown function names fall through to IOService (kIOReturnUnsupported).
 *
 * The file compiles both in the real kernel build (IOKit headers from XNU) and in the
 * host ASan/UBSan suite against scripts/piano/mock_xnu.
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

#include "types.h"
#include "../BacklightDriver.h"
#include "../BacklightHwAdapter.h"
#include "BacklightXnu.h"

OSDefineMetaClassAndStructors(PianoBacklightService, IOService)

namespace {

constexpr UINT32 kMinSeWindowSize = PIANO_BOARD_BUS_QUP_SE_SIZE;
constexpr UINT32 kMapCount        = 3u;
/* Board TLMM window starts at the controller (0x0F000000); QcomTlmm pad offsets start at
 * the GPIO control block (0x0F100000). A full-window mapping is shifted by this amount. */
constexpr UINT32 kTlmmGpioOffset  =
    (UINT32)(PIANO_BOARD_TLMM_GPIO_BASE - PIANO_BOARD_TLMM_BASE);
constexpr UINT32 kTlmmGpioSpan    =
    (PIANO_BOARD_PIN_LCD_ID_GPIO + 1u) * PIANO_BOARD_TLMM_GPIO_STRIDE;

BOOL BacklightStrEq(const char *a, const char *b)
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

VOID BacklightDelayUs(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    if (us != 0u) {
        IODelay((unsigned int)us);
    }
}

UINT32 BacklightWindowSize(IOByteCount length)
{
    return (length > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (UINT32)length;
}

} /* namespace */

bool PianoBacklightService::init(OSDictionary *dictionary)
{
    if (!IOService::init(dictionary)) {
        return false;
    }
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        maps_[i] = nullptr;
    }
    adapter_.reset();
    started_ = false;
    return true;
}

void PianoBacklightService::free()
{
    piano_backlight_reset();
    piano_backlight_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::free();
}

IOService *PianoBacklightService::probe(IOService *provider, SInt32 *score)
{
    if (provider == nullptr) {
        return nullptr;
    }
    if (pianoFeatureGetStage(PIANO_SW_BACKLIGHT) == PIANO_DRV_STAGE_INERT) {
        return nullptr; /* stage 0: decline before any mapDeviceMemoryWithIndex call */
    }
    if (score != nullptr) {
        *score = 1000;
    }
    return this;
}
bool PianoBacklightService::mapWindow(IOService *provider, unsigned int index,
                                      UINT32 minSize, IOMemoryMap **outMap)
{
    IODeviceMemory *memory;
    IOMemoryMap *map;

    if (provider == nullptr || outMap == nullptr) {
        return false;
    }
    /* Check the window length before creating a mapping we would reject. */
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

void PianoBacklightService::releaseMaps()
{
    for (UINT32 i = 0u; i < kMapCount; ++i) {
        if (maps_[i] != nullptr) {
            maps_[i]->release();
            maps_[i] = nullptr;
        }
    }
}

bool PianoBacklightService::start(IOService *provider)
{
    pianobacklight::HwAdapterConfig config = {};

    if (provider == nullptr) {
        return false;
    }
    if (pianoFeatureGetStage(PIANO_SW_BACKLIGHT) == PIANO_DRV_STAGE_INERT) {
        return false; /* never map at stage 0, even if start() is called directly */
    }
    if (started_) {
        return true;
    }
    if (!IOService::start(provider)) {
        return false;
    }

    releaseMaps();
    if (!mapWindow(provider, 0u, kMinSeWindowSize, &maps_[0]) ||
        !mapWindow(provider, 1u, kMinSeWindowSize, &maps_[1])) {
        stop(provider);
        return false;
    }
    /* Optional TLMM window at index 2; absence just leaves the panel strap unknown. The
     * Board window may be the full controller (0x0F000000, shifted to the GPIO block) or
     * a GPIO-only window already at 0x0F100000. */
    if (provider->getDeviceMemoryWithIndex(2u) != nullptr) {
        IOMemoryMap *tlmmMap = nullptr;
        if (mapWindow(provider, 2u, kTlmmGpioSpan, &tlmmMap)) {
            const IOVirtualAddress tlmmVa = tlmmMap->getVirtualAddress();
            const IOByteCount tlmmLen = tlmmMap->getLength();
            if (tlmmLen >= (IOByteCount)kTlmmGpioOffset + (IOByteCount)kTlmmGpioSpan) {
                config.tlmmBase = reinterpret_cast<VOID *>(tlmmVa +
                                                           (IOVirtualAddress)kTlmmGpioOffset);
                config.tlmmSize =
                    BacklightWindowSize(tlmmLen - (IOByteCount)kTlmmGpioOffset);
            } else {
                config.tlmmBase = reinterpret_cast<VOID *>(tlmmVa);
                config.tlmmSize = BacklightWindowSize(tlmmLen);
            }
            maps_[2] = tlmmMap;
        }
    }

    config.primaryBase = reinterpret_cast<VOID *>(maps_[0]->getVirtualAddress());
    config.primarySize = BacklightWindowSize(maps_[0]->getLength());
    config.secondaryBase = reinterpret_cast<VOID *>(maps_[1]->getVirtualAddress());
    config.secondarySize = BacklightWindowSize(maps_[1]->getLength());
    config.delayUs = &BacklightDelayUs;
    config.delayCtx = nullptr;

    adapter_.reset();
    if (adapter_.bind(config) == FALSE) {
        stop(provider);
        return false;
    }
    piano_backlight_bind_ops(adapter_.busOps());
    if (piano_backlight_init() == FALSE) {
        stop(provider);
        return false;
    }

    started_ = true;
    publishState();
    registerService();
    return true;
}

void PianoBacklightService::stop(IOService *provider)
{
    piano_backlight_reset();
    piano_backlight_bind_ops(nullptr);
    adapter_.reset();
    releaseMaps();
    started_ = false;
    IOService::stop(provider);
}

bool PianoBacklightService::publishNumber(const char *key, UINT32 value)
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

void PianoBacklightService::publishState()
{
    (void)publishNumber(PIANO_PROP_DISPLAY_POWER,
                        (piano_backlight_is_lit() != FALSE) ? 1u : 0u);
    (void)publishNumber(PIANO_PROP_BACKLIGHT_CODE, (UINT32)piano_backlight_get_code());
    (void)publishNumber(PIANO_PROP_BACKLIGHT_PANEL,
                        (UINT32)piano_backlight_panel_variant());
}

IOReturn PianoBacklightService::callPlatformFunction(const OSSymbol *functionName,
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

IOReturn PianoBacklightService::callPlatformFunction(const char *functionName,
                                                     bool waitForFunction, void *param1,
                                                     void *param2, void *param3,
                                                     void *param4)
{
    const BOOL isPercent = BacklightStrEq(functionName, PIANO_PFN_BACKLIGHT_SET_PERCENT);
    const BOOL isCode = BacklightStrEq(functionName, PIANO_PFN_BACKLIGHT_SET_CODE);
    const BOOL isPower = BacklightStrEq(functionName, PIANO_PFN_BACKLIGHT_SET_POWER);
    UINT32 value;
    BOOL ok;

    if (isPercent == FALSE && isCode == FALSE && isPower == FALSE) {
        return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2,
                                               param3, param4);
    }
    if (started_ == false || piano_backlight_stage() != PIANO_DRV_STAGE_ACTIVE) {
        return kIOReturnNotReady;
    }
    if (param1 == nullptr) {
        return kIOReturnBadArgument;
    }
    value = *reinterpret_cast<const UINT32 *>(param1);
    if (isPercent != FALSE) {
        ok = piano_backlight_set_percent(value);
    } else if (isCode != FALSE) {
        ok = piano_backlight_set_code((UINT16)value);
    } else {
        ok = piano_backlight_set_power((value != 0u) ? TRUE : FALSE);
    }
    if (ok == FALSE) {
        return kIOReturnError;
    }
    publishState();
    return kIOReturnSuccess;
}
