/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchXnu.h — XNU IOService wrapper for the NT36532E touch driver (L3 Touch).
 *
 * Host tests compile this against scripts/piano/mock_xnu; the production kernel
 * build compiles the same source against the real IOKit headers with
 * -DPIANO_KERNEL_BUILD=1.  The class owns only the device-memory mappings and a
 * non-owning reference to caller-owned firmware; it performs no allocation of its own.
 */
#pragma once
#ifndef PIANO_TOUCH_XNU_H
#define PIANO_TOUCH_XNU_H

#include <IOKit/IOService.h>
#include "types.h"
#include "TouchDriver.h"
#include "TouchHwAdapter.h"
#include "TouchScreenHid.h"
#include "fs/FirmwareLoader.h"
#include "geni/QcomGeniSpi.h"
#include "pinctrl/QcomTlmm.h"

/* One mapped register window: bounds-checked 32-bit MMIO goes through base + size. */
struct TouchXnuWindow {
    volatile UINT8 *base;
    UINT32 size;
};

class PianoTouchService : public IOService {
    OSDeclareDefaultStructors(PianoTouchService)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    /* IRQ-first frame path (GPIO162 owner): feed one transport block + THP packet,
     * then latch the latest 49-byte HID report for the interrupt consumer. */
    BOOL handleInterruptFrame(const UINT8 *thpBlock, UINT32 blockLen, UINT64 nowMs);
    const UINT8 *latestHidReport(UINT32 *outLen) const;
    /* GPIO162 helpers for the interrupt owner (forwarded to TouchHwAdapter). */
    BOOL irqStatus(UINT32 *outStatus);
    BOOL clearIrq(UINT32 bits);

    /* Optional platform/test seams.  Production leaves these unset: start() maps the
     * provider's device memory and reads DT firmware-boe / firmware-csot. */
    void setRegisterIo(const QcomGeniIo *seIo, const QcomRegIo *tlmmIo);
    void setFirmwareImage(const UINT8 *data, UINT32 bytes);
    void setFirmwareReader(const PianoFirmwareReader *reader);
    void setFirmwareSha256(const UINT8 expected[PIANO_SHA256_BYTES]);

private:
    void releaseMappings();

    TouchHwAdapter hw_ = {};
    IOMemoryMap *seMap_ = nullptr;
    IOMemoryMap *tlmmMap_ = nullptr;
    TouchXnuWindow seWindow_ = {};
    TouchXnuWindow tlmmWindow_ = {};
    QcomGeniIo seIoOverride_ = {};
    QcomRegIo tlmmIoOverride_ = {};
    bool hasSeIoOverride_ = false;
    bool hasTlmmOverride_ = false;
    const UINT8 *firmwareImage_ = nullptr;
    UINT32 firmwareImageBytes_ = 0u;
    const PianoFirmwareReader *firmwareReader_ = nullptr;
    bool hasFirmwareSha_ = false;
    UINT8 firmwareSha_[PIANO_SHA256_BYTES] = {};
    UINT8 latestReport_[piano_touch::kScreenReportBytes] = {};
    UINT32 latestReportLength_ = 0u;
    bool started_ = false;
};

#endif /* PIANO_TOUCH_XNU_H */
