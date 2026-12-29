/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* thermal_xnu_test.cpp — host ASan/UBSan test for xnu/ThermalXnu.cpp against
 * scripts/piano/mock_xnu IOKit shim. */
#include "types.h"
#include "ThermalDriver.h"
#include "ThermalHwAdapter.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "PowerTelemetryContract.h"
#include "time/ArchTimer.h"
#include "xnu/ThermalXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSContainers.h>
#include <stdio.h>
#include <string.h>

static UINT32 gTm[4][0x1000 / 4u];
static UINT32 gSrot[4][0x1000 / 4u];
static UINT32 gSpmiCore[QCOM_SOC_SPMI_CORE_SIZE / 4u];
static UINT32 gSpmiCnfg[0x1000 / 4u];
static UINT32 gSpmiObsrvr[0x1000 / 4u];
static UINT32 gSpmiChnls[0x4000 / 4u];
static UINT32 gScmiShmem[QCOM_SOC_SCMI_SHMEM_TX_SIZE / 4u];
static UINT32 gCpucpTx[QCOM_SOC_CPUCP_TX_SIZE / 4u];

static int gChecks;
static int gFailures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        ++gChecks;                                                            \
        if (!(cond)) {                                                        \
            ++gFailures;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                     \
    } while (0)

static UINT32 tsensWord(INT32 deciC)
{
    return (((UINT32)deciC) & QCOM_TSENS_TEMP_MASK) | QCOM_TSENS_VALID_BIT;
}

static void resetFakeWindows(INT32 baseDeciC)
{
    memset(gTm, 0, sizeof(gTm));
    memset(gSrot, 0, sizeof(gSrot));
    memset(gSpmiCore, 0, sizeof(gSpmiCore));
    memset(gSpmiCnfg, 0, sizeof(gSpmiCnfg));
    memset(gSpmiObsrvr, 0, sizeof(gSpmiObsrvr));
    memset(gSpmiChnls, 0, sizeof(gSpmiChnls));
    memset(gScmiShmem, 0, sizeof(gScmiShmem));
    memset(gCpucpTx, 0, sizeof(gCpucpTx));

    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        gSrot[c][0] = 0x20030000u;
        gSrot[c][1] = 0x00200001u;
        for (UINT32 s = 0u; s < QCOM_TSENS_MAX_SENSORS; ++s) {
            gTm[c][(QCOM_TSENS_STATUS_BASE + 4u * s) >> 2] = tsensWord(baseDeciC);
        }
    }

    /* Static always-done SPMI v7 observer exposing PPID 0x090 owned by EE1 (non-EE0). */
    gSpmiCore[QCOM_SPMI_CORE_VERSION_OFF >> 2] = 0x70010000u;
    gSpmiCore[QCOM_SPMI_CORE_COUNT_OFF >> 2] = 1u;
    gSpmiCore[QCOM_SPMI_APID_MAP_OFF >> 2] =
        ((UINT32)QCOM_ADC5_PMK8550_PPID << QCOM_SPMI_PPID_SHIFT);
    gSpmiCnfg[0] = 1u; /* EE1 owner: graceful read-only fallback */
    gSpmiObsrvr[QCOM_SPMI_OBS_STATUS >> 2] = QCOM_SPMI_STATUS_DONE;
    gSpmiObsrvr[QCOM_SPMI_OBS_RDATA0 >> 2] = 0x00000504u; /* TYPE=0x04, SUBTYPE=0x05 */

    /* Leave SCMI status 0 (busy) so Stage 2 times out cleanly via ArchTimer host advance. */
    gScmiShmem[QCOM_SCMI_OFF_STATUS >> 2] = 0u;
}

static void addWindow(IOService *provider, unsigned int index, void *buf,
                      IOByteCount len, IOPhysicalAddress pa)
{
    IODeviceMemory *mem = IODeviceMemory::withBuffer(buf, len, pa);
    provider->mockAddDeviceMemory(index, mem);
    mem->release();
}

static void addTsensWindows(IOService *provider)
{
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        addWindow(provider, c, gTm[c], sizeof(gTm[c]), QCOM_SOC_TSENS_TM_BASE(c));
        addWindow(provider, 4u + c, gSrot[c], sizeof(gSrot[c]), QCOM_SOC_TSENS_SROT_BASE(c));
    }
}

static void addAll14Windows(IOService *provider)
{
    addTsensWindows(provider);
    addWindow(provider, 8u, gSpmiCore, sizeof(gSpmiCore), QCOM_SOC_SPMI_CORE_BASE);
    addWindow(provider, 9u, gSpmiCnfg, sizeof(gSpmiCnfg), QCOM_SOC_SPMI0_CNFG_BASE);
    addWindow(provider, 10u, gSpmiObsrvr, sizeof(gSpmiObsrvr), QCOM_SOC_SPMI_OBSRVR_BASE);
    addWindow(provider, 11u, gSpmiChnls, sizeof(gSpmiChnls), QCOM_SOC_SPMI_CHNLS_BASE);
    addWindow(provider, 12u, gScmiShmem, sizeof(gScmiShmem), QCOM_SOC_SCMI_SHMEM_TX_BASE);
    addWindow(provider, 13u, gCpucpTx, sizeof(gCpucpTx), QCOM_SOC_CPUCP_TX_BASE);
}

static UINT32 propU32(IORegistryEntry *entry, const char *key, BOOL *found)
{
    if (found != 0) {
        *found = FALSE;
    }
    OSObject *obj = entry->getProperty(key);
    OSNumber *num = (obj != 0) ? OSDynamicCast(OSNumber, obj) : 0;
    if (num == 0) {
        return 0u;
    }
    if (found != 0) {
        *found = TRUE;
    }
    return (UINT32)num->unsigned32BitValue();
}

static void testXnuStage0(void)
{
    IOService provider;
    SInt32 score = 999;
    PianoThermalService *svc;

    resetFakeWindows(360);
    telemetryReset();
    bootArgsStoreReset();
    archTimerHostSetTicks(0u);
    addAll14Windows(&provider);

    svc = new PianoThermalService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(piano_thermal_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

static void testXnuStage1All14Windows(void)
{
    IOService provider;
    SInt32 score = 0;
    BOOL found = FALSE;
    TelemetrySnapshot tsnap = {};
    UINT32 prof = (UINT32)THERMAL_PROFILE_POWER_SAVER;
    PianoThermalService *svc;

    resetFakeWindows(415);
    telemetryReset();
    archTimerHostSetTicks(0u);
    CHECK(bootArgsStoreInit("piano-thermal=1 piano-thermal-poll=500", "") == TRUE);
    addAll14Windows(&provider);

    svc = new PianoThermalService();
    CHECK(svc->init() == true);
    CHECK(svc->probe(&provider, &score) == svc && score == 1000);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 14u);
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->hwAdapter()->spmiReady() == TRUE);
    CHECK(svc->hwAdapter()->spmiChnlsReady() == TRUE);
    CHECK(svc->hwAdapter()->scmiReady() == TRUE);
    CHECK(svc->hwAdapter()->adcSdamValid() == TRUE);
    CHECK(svc->hwAdapter()->adcEe0Owned() == FALSE);
    CHECK(svc->hwAdapter()->scmiDoorbells() == 0u);
    CHECK(gSpmiChnls[QCOM_SPMI_CH_CMD >> 2] == 0u);
    CHECK(gCpucpTx[pianothermal::kCpucpDoorbellOffset >> 2] == 0u);

    CHECK(propU32(svc, CROSS_PROP_THERMAL_STATE, &found) == (UINT32)THERMAL_PRESSURE_NORMAL &&
          found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_POLL_MS, &found) == 500u && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_VALID_MASK, &found) ==
          (PIANO_THERMAL_VALID_EACC | PIANO_THERMAL_VALID_PACC | PIANO_THERMAL_VALID_GPU) &&
          found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_TEMP_EACC, &found) == 41500u && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_TEMP_PACC, &found) == 41500u && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_TEMP_GPU, &found) == 41500u && found == TRUE);
    CHECK(svc->callPlatformFunction(CROSS_PFN_THERMAL_PROFILE, false, &prof, 0, 0, 0) ==
          kIOReturnNotReady);
    CHECK(telemetryReadSnapshot(&tsnap) == TRUE);
    CHECK(tsnap.hasEaccTemp == TRUE && tsnap.tempEaccMc == 41500);
    CHECK(tsnap.hasBattTemp == FALSE);

    svc->stop(&provider);
    CHECK(piano_thermal_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

static void testXnuStage2DegradedFallback(void)
{
    IOService provider;
    UINT32 prof = (UINT32)THERMAL_PROFILE_PERFORMANCE;
    PianoThermalService *svc;

    resetFakeWindows(380);
    telemetryReset();
    archTimerHostSetTicks(0u);
    CHECK(bootArgsStoreInit("piano-thermal=2", "") == TRUE);
    addAll14Windows(&provider);

    svc = new PianoThermalService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == true);
    CHECK(piano_thermal_stage() == DRV_STAGE_INIT);
    CHECK(svc->hwAdapter()->adcEe0Owned() == FALSE);
    CHECK(gSpmiChnls[QCOM_SPMI_CH_CMD >> 2] == 0u);
    CHECK(svc->callPlatformFunction(CROSS_PFN_THERMAL_PROFILE, false, &prof, 0, 0, 0) ==
          kIOReturnNotReady);
    CHECK(svc->pollOnce(2000000ULL) == true);
    svc->stop(&provider);
    svc->release();
    provider.free();
}

static void testXnuStage3ControlAndFailure(void)
{
    IOService provider;
    BOOL found = FALSE;
    TelemetrySnapshot tsnap = {};
    UINT32 prof = 0u;
    OSSymbol *sym = nullptr;
    PianoThermalService *svc;

    resetFakeWindows(350);
    telemetryReset();
    archTimerHostSetTicks(0u);
    CHECK(bootArgsStoreInit("piano-thermal=3 piano-thermal-poll=1000", "") == TRUE);
    addTsensWindows(&provider); /* optional SPMI/SCMI omitted */

    svc = new PianoThermalService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 8u);
    CHECK(piano_thermal_stage() == DRV_STAGE_ACTIVE);

    /* Ramp 35 -> 82 (MODERATE) -> 92 (HEAVY) -> 101 (CRITICAL) -> 70 (NORMAL). */
    gTm[0][(QCOM_TSENS_STATUS_BASE + 4u * 1u) >> 2] = tsensWord(820);
    CHECK(svc->pollOnce(1000000ULL) == true);
    CHECK(propU32(svc, CROSS_PROP_THERMAL_STATE, &found) ==
          (UINT32)THERMAL_PRESSURE_MODERATE && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_GPU_CEILING, &found) == 734000u && found == TRUE);

    gTm[2][(QCOM_TSENS_STATUS_BASE + 4u * 1u) >> 2] = tsensWord(920);
    CHECK(svc->pollOnce(2000000ULL) == true);
    CHECK(propU32(svc, CROSS_PROP_THERMAL_STATE, &found) ==
          (UINT32)THERMAL_PRESSURE_HEAVY && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_GPU_CEILING, &found) == 450000u && found == TRUE);

    gTm[1][(QCOM_TSENS_STATUS_BASE + 4u * 1u) >> 2] = tsensWord(1010);
    CHECK(svc->pollOnce(3000000ULL) == true);
    CHECK(propU32(svc, CROSS_PROP_THERMAL_STATE, &found) ==
          (UINT32)THERMAL_PRESSURE_CRITICAL && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_GPU_CEILING, &found) == 160000u && found == TRUE);

    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        for (UINT32 s = 0u; s < QCOM_TSENS_MAX_SENSORS; ++s) {
            gTm[c][(QCOM_TSENS_STATUS_BASE + 4u * s) >> 2] = tsensWord(700);
        }
    }
    CHECK(svc->pollOnce(4000000ULL) == true);
    CHECK(propU32(svc, CROSS_PROP_THERMAL_STATE, &found) ==
          (UINT32)THERMAL_PRESSURE_NORMAL && found == TRUE);

    /* Profile override via char* and OSSymbol*. */
    prof = (UINT32)THERMAL_PROFILE_POWER_SAVER;
    CHECK(svc->callPlatformFunction(CROSS_PFN_THERMAL_PROFILE, false, &prof, 0, 0, 0) ==
          kIOReturnSuccess);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_PROFILE, &found) ==
          (UINT32)THERMAL_PROFILE_POWER_SAVER && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_THERMAL_GPU_CEILING, &found) == 650000u && found == TRUE);

    sym = OSSymbol::withCString(CROSS_PFN_THERMAL_PROFILE);
    CHECK(sym != nullptr);
    prof = (UINT32)THERMAL_PROFILE_PERFORMANCE;
    CHECK(svc->callPlatformFunction(sym, false, &prof, 0, 0, 0) == kIOReturnSuccess);
    sym->release();
    CHECK(propU32(svc, PIANO_PROP_THERMAL_GPU_CEILING, &found) == 1100000u && found == TRUE);

    prof = 9u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_THERMAL_PROFILE, false, &prof, 0, 0, 0) ==
          kIOReturnBadArgument);
    CHECK(svc->callPlatformFunction(CROSS_PFN_THERMAL_PROFILE, false, 0, 0, 0, 0) ==
          kIOReturnBadArgument);
    CHECK(svc->callPlatformFunction("piano-unknown-fn", false, 0, 0, 0, 0) ==
          kIOReturnUnsupported);

    /* 0xFFFFFFFF bus error + staleness clears valid-mask bit 0 and hasEaccTemp. */
    for (UINT32 s = 0u; s < QCOM_TSENS_MAX_SENSORS; ++s) {
        gTm[0][(QCOM_TSENS_STATUS_BASE + 4u * s) >> 2] = 0xFFFFFFFFu;
    }
    CHECK(svc->pollOnce(9000000ULL) == true);
    CHECK((propU32(svc, PIANO_PROP_THERMAL_VALID_MASK, &found) & PIANO_THERMAL_VALID_EACC) ==
          0u && found == TRUE);
    CHECK(telemetryReadSnapshot(&tsnap) == TRUE);
    CHECK(tsnap.hasEaccTemp == FALSE);

    svc->stop(&provider);
    CHECK(piano_thermal_stage() == DRV_STAGE_INERT);
    CHECK(telemetryReadSnapshot(&tsnap) == TRUE);
    CHECK(tsnap.hasPaccTemp == FALSE && tsnap.hasGpuTemp == FALSE);
    prof = (UINT32)THERMAL_PROFILE_BALANCED;
    CHECK(svc->callPlatformFunction(CROSS_PFN_THERMAL_PROFILE, false, &prof, 0, 0, 0) ==
          kIOReturnNotReady);
    svc->release();
    provider.free();

    /* Start failure when mandatory TSENS window is missing or too small. */
    IOService badProvider;
    resetFakeWindows(350);
    CHECK(bootArgsStoreInit("piano-thermal=1", "") == TRUE);
    static UINT32 tiny[16];
    addWindow(&badProvider, 0u, tiny, sizeof(tiny), QCOM_SOC_TSENS0_TM_BASE);
    svc = new PianoThermalService();
    CHECK(svc->init() == true);
    badProvider.mockResetMapCount();
    CHECK(svc->start(&badProvider) == false);
    CHECK(badProvider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    svc->release();
    badProvider.free();
}

int main(void)
{
    testXnuStage0();
    testXnuStage1All14Windows();
    testXnuStage2DegradedFallback();
    testXnuStage3ControlAndFailure();

    if (gFailures != 0) {
        fprintf(stderr, "thermal_xnu_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("thermal_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
