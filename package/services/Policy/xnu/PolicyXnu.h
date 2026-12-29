/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PolicyXnu.h — XNU IOService wrapper for the L4 Policy + BootMailbox + observe service.
 *
 * Matches PianoBoardNub ("xiaomi,piano-policy", 4 SPMI0 windows from BootstrapDevices.def):
 *   [0] QCOM_SOC_SPMI_CORE_BASE   (QCOM_SOC_SPMI_CORE_SIZE)   mandatory
 *   [1] QCOM_SOC_SPMI0_CNFG_BASE  (QCOM_SOC_SPMI_CNFG_SIZE)   mandatory
 *   [2] QCOM_SOC_SPMI_OBSRVR_BASE (QCOM_SOC_SPMI_OBSRVR_SIZE) mandatory
 *   [3] QCOM_SOC_SPMI_CHNLS_BASE  (QCOM_SOC_SPMI_CHNLS_SIZE)  optional (mapped only when
 *       BOTH FEATURE_SW_POLICY and FEATURE_SW_MAILBOX are DRV_STAGE_ACTIVE)
 *
 * Zero static SYSCTL_* macros; observe snapshots are served at runtime via
 * piano_observe_read() / PIANO_PFN_POLICY_OBSERVE. Compiles against both real XNU IOKit
 * headers and scripts/piano/mock_xnu.
 */
#pragma once
#ifndef PIANO_POLICY_XNU_H
#define PIANO_POLICY_XNU_H

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSObject.h>
#include "../PolicyService.h"
#include "../PolicyHwAdapter.h"

class PianoPolicyService : public IOService {
    OSDeclareDefaultStructors(PianoPolicyService)

public:
    static constexpr unsigned int kWindowCount = 4u;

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

    /* Cross-driver runtime property ingestion (zero L3 includes). */
    bool ingestInputsFromEntries(IORegistryEntry *keyboardEntry,
                                 IORegistryEntry *displayEntry,
                                 IORegistryEntry *thermalEntry,
                                 PolicyInputs *out) const;
    bool evaluatePolicy(const PolicyInputs *inputs, UINT64 nowMs, PolicyOutputs *out);
    INT32 requestNextBoot(const CallerCreds *creds, const CHAR8 *targetName);
    INT32 clearPendingBoot(const CallerCreds *creds);
    bool handleSystemWillPowerOff();
    INT32 readObserve(BOOL isRoot, BOOL isWrite, CHAR8 *outBuf, UINT32 outCap,
                      UINT32 *outLen);

    /* Host-test injection hooks (optional; production uses mapped windows + global arbiter). */
    void setArbiter(QcomBusArbiter *arbiter);
    void setSpmiIo(const pianopolicy::HwAdapterIo *io);
    const pianopolicy::HwAdapter *hwAdapter() const { return &adapter_; }

private:
    bool mapWindow(IOService *provider, unsigned int index, UINT32 minSize,
                   IOMemoryMap **outMap);
    void releaseMaps();
    bool publishNumber(const char *key, UINT32 value);
    bool publishString(const char *key, const char *value);
    void clearProperty(const char *key);
    void publishState();

    IOMemoryMap *maps_[kWindowCount];
    pianopolicy::HwAdapter adapter_;
    QcomBusArbiter *arbiterOverride_;
    pianopolicy::HwAdapterIo ioOverride_;
    bool hasIoOverride_;
    bool started_;
};

#endif /* PIANO_POLICY_XNU_H */
