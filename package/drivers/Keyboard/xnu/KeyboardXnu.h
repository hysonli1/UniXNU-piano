/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* KeyboardXnu.h — XNU IOService wrapper for the Nanosic WN8030 keyboard cover driver.
 *
 * Matches PianoBoardNub "xiaomi,piano-keyboard" (BootstrapDevices.def, 5 windows):
 *   [0] SE6 I2C (16 KiB, required)
 *   [1] SE13 I2C (16 KiB, required)
 *   [2] TLMM (full 0x0F000000 controller shifted by 0x100000, or GPIO-only 0x0F100000)
 *   [3] cmd-db (optional)
 *   [4] APPS RSC DRV2 (optional)
 *
 * Shared between the real kernel build and host tests against scripts/piano/mock_xnu.
 */
#pragma once
#ifndef PIANO_KEYBOARD_XNU_H
#define PIANO_KEYBOARD_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSObject.h>
#include "../KeyboardDriver.h"
#include "../KeyboardHwAdapter.h"

class PianoKeyboardService : public IOService {
    OSDeclareDefaultStructors(PianoKeyboardService)

public:
    static constexpr unsigned int kMapCount = 5u;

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

    /* Policy and host-test integration surface. */
    BOOL pollOnce(UINT64 nowMs);
    BOOL handleFrame(const UINT8 *frame, UINT32 len, UINT64 nowMs);
    BOOL setSleepState(BOOL sleeping, UINT64 nowMs = 0u);
    BOOL setBacklightLevel(UINT8 level);
    BOOL setCapsLed(BOOL on);

    BOOL latestKeyboardReport(UINT8 out9[9], UINT8 out8[8]) const;
    BOOL latestConsumerReport(UINT8 out3[3]) const;
    BOOL latestPointerReport(UINT8 out7[7]) const;

    /* Optional host-test seam: overrides hardware binding with caller-supplied L1 I/O. */
    void setRegisterIo(const pianokeyboard::HwAdapterIo *io);
    const pianokeyboard::HwAdapter *hwAdapter() const { return &adapter_; }

private:
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    bool publishNumber(const char *key, UINT32 value);
    bool publishData(const char *key, const UINT8 *bytes, UINT32 length);
    void publishState();
    void publishHidMetadata();

    IOMemoryMap *maps_[kMapCount];
    pianokeyboard::HwAdapter adapter_;
    pianokeyboard::HwAdapterIo ioOverride_;
    bool hasIoOverride_;
    bool started_;
};

#endif /* PIANO_KEYBOARD_XNU_H */
