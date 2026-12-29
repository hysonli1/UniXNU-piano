/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ButtonsXnu.h — XNU IOService wrapper for the read-only SPMI0 buttons driver.
 *
 * Matches PianoBoardNub "xiaomi,piano-buttons" (BootstrapDevices.def):
 *   - Window 0: QCOM_SOC_SPMI_CORE_BASE   (0x3000)
 *   - Window 1: QCOM_SOC_SPMI0_CNFG_BASE  (0x4000)
 *   - Window 2: QCOM_SOC_SPMI_OBSRVR_BASE (0x80000)
 *   - Window 3: QCOM_SOC_SPMI0_INTR_BASE  (0x10000, optional)
 *
 * Shared between the real kernel build (IOKit) and host tests (scripts/piano/mock_xnu).
 */
#pragma once
#ifndef PIANO_BUTTONS_XNU_H
#define PIANO_BUTTONS_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSObject.h>
#include "../ButtonsHwAdapter.h"

class PianoButtonsService : public IOService {
    OSDeclareDefaultStructors(PianoButtonsService)

public:
    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    /* Drive one debounced read-only poll cycle (timer/host consumer) and refresh
     * key-mask, report, and next-poll-ms IORegistry properties. */
    BOOL pollOnce(UINT64 nowMs);

    const UINT8 *latestHidReport(UINT32 *outLen) const;
    UINT8 latestKeyMask() const { return latestKeyMask_; }
    UINT32 nextPollMs() const { return nextPollMs_; }
    const ButtonsPollResult *lastPollResult() const { return &lastPollResult_; }
    BOOL hasIntrWindow() const { return adapter_.intrWindowBound(); }

    /* Optional test seam: inject a QcomBusArbiter before start(). Production leaves
     * this unset so ButtonsHwAdapter uses qcomBusArbiterGlobal(). */
    void setArbiter(QcomBusArbiter *arbiter);

private:
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    bool publishNumber(const char *key, UINT32 value);
    bool publishString(const char *key, const char *value);
    bool publishData(const char *key, const UINT8 *bytes, UINT32 length);
    void publishMetadata();
    void publishDynamicState();

    IOMemoryMap             *maps_[4];
    piano_buttons::HwAdapter adapter_;
    QcomBusArbiter          *arbiterOverride_;
    ButtonsPollResult        lastPollResult_;
    UINT8                    latestReport_[PIANO_BUTTONS_HID_REPORT_BYTES];
    UINT8                    latestKeyMask_;
    UINT32                   nextPollMs_;
    bool                     started_;
};

#endif /* PIANO_BUTTONS_XNU_H */
