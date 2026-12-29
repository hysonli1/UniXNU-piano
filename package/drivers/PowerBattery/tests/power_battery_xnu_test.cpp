/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* power_battery_xnu_test.cpp — host ASan/UBSan test for xnu/PowerBatteryXnu.cpp against
 * scripts/piano/mock_xnu.
 *
 * Verifies:
 *   - Stage 0 probe() returns nullptr with 0 maps; direct start() refuses with 0 maps.
 *   - Stage 1 start() maps ONLY [0,1,2,6] (never [3] CHNLS or [4..5] QUPv3), shifts full
 *     TLMM window (0x202000) and accepts GPIO-only TLMM window, runs read-only SPMI0 +
 *     7-pin TLMM survey, publishes properties, returns kIOReturnNotReady for charge-limit PFN.
 *   - Stage 2/3 start(), CROSS_PFN_POWER_CHARGE_LIMIT (const char* and OSSymbol* overloads,
 *     valid 80/50/100/0, invalid nullptr/1/49/101, unknown PFN), Stage 3 IOTimerEventSource
 *     armed + mockFire() re-arm, truthful PowerSample, stop() cleanup & telemetry reset.
 *   - start() failure on missing/undersized windows leaves mockRegistered() == false.
 */
#include "types.h"
#include "PowerBatteryDriver.h"
#include "PowerBatteryHwAdapter.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "PowerTelemetryContract.h"
#include "xnu/PowerBatteryXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSContainers.h>
#include <stdio.h>
#include <string.h>

static UINT32 gCore[QCOM_SOC_SPMI_CORE_SIZE / 4u];
static UINT32 gCnfg[QCOM_SOC_SPMI_CNFG_SIZE / 4u];
static UINT32 gObs[QCOM_SPMI_MAX_APIDS * QCOM_SPMI_OBS_STRIDE / 4u];
static UINT32 gUnused[0x4000 / 4u];
static UINT32 gTlmmFull[QCOM_SOC_TLMM_SIZE / 4u];
static UINT32 gTlmmGpioOnly[pianopower::kMinTlmmGpioSize / 4u];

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

static void seedStaticWindows(void)
{
    memset(gCore, 0, sizeof(gCore));
    memset(gCnfg, 0, sizeof(gCnfg));
    memset(gObs, 0, sizeof(gObs));
    memset(gUnused, 0, sizeof(gUnused));
    memset(gTlmmFull, 0, sizeof(gTlmmFull));
    memset(gTlmmGpioOnly, 0, sizeof(gTlmmGpioOnly));

    /* Valid SPMI v7 arbiter with RTC (0x061), SDAM2 (0x071), PON_HLOS (0x013), REVID (0x701). */
    gCore[QCOM_SPMI_CORE_VERSION_OFF >> 2] = QCOM_SPMI_VERSION_V7_MIN | 0x00010000u;
    gCore[QCOM_SPMI_CORE_COUNT_OFF >> 2] = 4u;
    gCore[(QCOM_SPMI_APID_MAP_OFF + 0u) >> 2] = (0x061u << QCOM_SPMI_PPID_SHIFT) | 1u;
    gCore[(QCOM_SPMI_APID_MAP_OFF + 4u) >> 2] = (0x071u << QCOM_SPMI_PPID_SHIFT) | 1u;
    gCore[(QCOM_SPMI_APID_MAP_OFF + 8u) >> 2] = (0x013u << QCOM_SPMI_PPID_SHIFT) | 1u;
    gCore[(QCOM_SPMI_APID_MAP_OFF + 12u) >> 2] = (0x701u << QCOM_SPMI_PPID_SHIFT) | 1u;

    /* Always-done observer channels with non-zero RTC/REVID data words. */
    for (UINT32 apid = 0u; apid < 4u; ++apid) {
        const UINT32 base = (apid * QCOM_SPMI_OBS_STRIDE) >> 2;
        gObs[base + (QCOM_SPMI_OBS_STATUS >> 2)] = QCOM_SPMI_STATUS_DONE;
    }
    /* RTC RDATA / EN_CTL */
    gObs[(0u * QCOM_SPMI_OBS_STRIDE + QCOM_SPMI_OBS_RDATA0) >> 2] = 0x00000080u;
    /* SDAM2 restart reason raw = 0x0A -> code 0x05 */
    gObs[(1u * QCOM_SPMI_OBS_STRIDE + QCOM_SPMI_OBS_RDATA0) >> 2] = 0x0000000Au;
    /* PMIH010x REVID TYPE=0x51, MODEL=0x56 */
    gObs[(3u * QCOM_SPMI_OBS_STRIDE + QCOM_SPMI_OBS_RDATA0) >> 2] = 0x00005651u;

    /* TLMM idle high on SDA/SCL (12,13,52,53) and SC8541 INT (68) so bit-bang I2C NACKs cleanly. */
    const UINT32 idlePins[5] = { 12u, 13u, 52u, 53u, 68u };
    const UINT32 fullShift = (UINT32)(BOARD_TLMM_GPIO_BASE - BOARD_TLMM_BASE);
    for (UINT32 i = 0u; i < 5u; ++i) {
        const UINT32 off = idlePins[i] * BOARD_TLMM_GPIO_STRIDE + QCOM_TLMM_REG_IO;
        gTlmmFull[(fullShift + off) >> 2] = QCOM_TLMM_IO_IN;
        gTlmmGpioOnly[off >> 2] = QCOM_TLMM_IO_IN;
    }
}

static void addAllNubWindows(IOService *provider, bool fullTlmm)
{
    IODeviceMemory *mem;
    mem = IODeviceMemory::withBuffer(gCore, sizeof(gCore), QCOM_SOC_SPMI_CORE_BASE);
    provider->mockAddDeviceMemory(0u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gCnfg, sizeof(gCnfg), QCOM_SOC_SPMI0_CNFG_BASE);
    provider->mockAddDeviceMemory(1u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gObs, sizeof(gObs), QCOM_SOC_SPMI_OBSRVR_BASE);
    provider->mockAddDeviceMemory(2u, mem);
    mem->release();
    /* [3] CHNLS, [4] SE5, [5] SE11 supplied by nub, must NOT be mapped. */
    mem = IODeviceMemory::withBuffer(gUnused, sizeof(gUnused), QCOM_SOC_SPMI_CHNLS_BASE);
    provider->mockAddDeviceMemory(3u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gUnused, sizeof(gUnused), BOARD_BUS_SE5_I2C_BASE);
    provider->mockAddDeviceMemory(4u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gUnused, sizeof(gUnused), BOARD_BUS_SE11_I2C_BASE);
    provider->mockAddDeviceMemory(5u, mem);
    mem->release();
    if (fullTlmm) {
        mem = IODeviceMemory::withBuffer(gTlmmFull, sizeof(gTlmmFull), QCOM_SOC_TLMM_BASE);
    } else {
        mem = IODeviceMemory::withBuffer(gTlmmGpioOnly, sizeof(gTlmmGpioOnly),
                                         BOARD_TLMM_GPIO_BASE);
    }
    provider->mockAddDeviceMemory(6u, mem);
    mem->release();
}

static UINT32 propU32(IORegistryEntry *entry, const char *key, BOOL *found)
{
    OSObject *obj = entry->getProperty(key);
    OSNumber *num;
    if (found != 0) {
        *found = FALSE;
    }
    if (obj == 0) {
        return 0u;
    }
    num = OSDynamicCast(OSNumber, obj);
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
    PianoPowerBatteryService *svc;
    SInt32 score = 0;

    seedStaticWindows();
    bootArgsStoreReset();
    addAllNubWindows(&provider, true);
    svc = new PianoPowerBatteryService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    svc->release();
    provider.free();
}

static void testXnuStage1FullAndGpioOnly(void)
{
    for (int mode = 0; mode < 2; ++mode) {
        IOService provider;
        PianoPowerBatteryService *svc;
        SInt32 score = 0;
        BOOL found = FALSE;
        UINT32 val = 80u;

        seedStaticWindows();
        telemetryReset();
        CHECK(bootArgsStoreInit("piano-power=1", "") == TRUE);
        addAllNubWindows(&provider, mode == 0);
        svc = new PianoPowerBatteryService();
        CHECK(svc->init() == true);
        provider.mockResetMapCount();
        CHECK(svc->probe(&provider, &score) == svc && score == 1000);
        CHECK(svc->start(&provider) == true);
        /* Only [0], [1], [2], [6] mapped -> exactly 4 maps (CHNLS [3], SE5 [4], SE11 [5] skipped). */
        CHECK(provider.mockMapCount() == 4u);
        CHECK(svc->mockRegistered() == true);
        CHECK(svc->pollTimer() == nullptr);
        CHECK(propU32(svc, PIANO_PROP_POWER_STAGE, &found) == 1u && found == TRUE);
        CHECK(propU32(svc, PIANO_PROP_POWER_PUMP_DISABLED, &found) == 1u && found == TRUE);
        CHECK(propU32(svc, PIANO_PROP_POWER_PMIH_PRESENT, &found) == 1u && found == TRUE);
        CHECK(propU32(svc, PIANO_PROP_POWER_RTC_SECONDS, &found) == 0x80u && found == TRUE);
        CHECK(propU32(svc, PIANO_PROP_POWER_PON_REASON, &found) == 0x05u && found == TRUE);
        /* Charge limit PFN is NotReady in Stage 1. */
        CHECK(svc->callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, &val, 0, 0, 0) ==
              kIOReturnNotReady);
        svc->stop(&provider);
        CHECK(piano_power_stage() == DRV_STAGE_INERT);
        svc->release();
        provider.free();
    }
}

static void testXnuStage2And3(void)
{
    IOService provider;
    PianoPowerBatteryService *svc;
    TelemetrySnapshot snap = {};
    OSSymbol *sym;
    UINT32 pct = 80u;
    BOOL found = FALSE;

    /* Stage 2: init + charge limit PFN (no timer). */
    seedStaticWindows();
    telemetryReset();
    CHECK(bootArgsStoreInit("piano-power=2", "") == TRUE);
    addAllNubWindows(&provider, true);
    svc = new PianoPowerBatteryService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == true);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(svc->callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, &pct, 0, 0, 0) ==
          kIOReturnSuccess);
    CHECK(propU32(svc, PIANO_PROP_POWER_CHARGE_LIMIT, &found) == 80u && found == TRUE);
    svc->stop(&provider);
    svc->release();
    provider.free();

    /* Stage 3: periodic timer armed + mockFire() re-arms + OSSymbol overload + validation. */
    IOService p3;
    seedStaticWindows();
    telemetryReset();
    CHECK(bootArgsStoreInit("piano-power=3", "") == TRUE);
    addAllNubWindows(&p3, true);
    svc = new PianoPowerBatteryService();
    CHECK(svc->init() == true);
    p3.mockResetMapCount();
    CHECK(svc->start(&p3) == true);
    CHECK(p3.mockMapCount() == 4u);
    CHECK(svc->pollTimer() != nullptr && svc->pollTimer()->mockIsArmed() == true);
    CHECK(svc->pollTimer()->mockFire() == true);
    CHECK(svc->pollTimer()->mockIsArmed() == true);
    CHECK(svc->pollTimer()->mockFireCount() == 1u);

    sym = OSSymbol::withCString(CROSS_PFN_POWER_CHARGE_LIMIT);
    CHECK(sym != nullptr);
    pct = 50u;
    CHECK(svc->callPlatformFunction(sym, false, &pct, 0, 0, 0) == kIOReturnSuccess);
    CHECK(propU32(svc, PIANO_PROP_POWER_CHARGE_LIMIT, &found) == 50u && found == TRUE);
    pct = 100u;
    CHECK(svc->callPlatformFunction(sym, false, &pct, 0, 0, 0) == kIOReturnSuccess);
    CHECK(propU32(svc, PIANO_PROP_POWER_CHARGE_LIMIT, &found) == 100u && found == TRUE);
    pct = 0u;
    CHECK(svc->callPlatformFunction(sym, false, &pct, 0, 0, 0) == kIOReturnSuccess);
    CHECK(propU32(svc, PIANO_PROP_POWER_CHARGE_LIMIT, &found) == 100u && found == TRUE);
    sym->release();

    CHECK(svc->callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, 0, 0, 0, 0) ==
          kIOReturnBadArgument);
    pct = 1u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, &pct, 0, 0, 0) ==
          kIOReturnBadArgument);
    pct = 49u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, &pct, 0, 0, 0) ==
          kIOReturnBadArgument);
    pct = 101u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, &pct, 0, 0, 0) ==
          kIOReturnBadArgument);
    CHECK(svc->callPlatformFunction("piano-unknown-pfn", false, 0, 0, 0, 0) ==
          kIOReturnUnsupported);

    /* Truthful telemetry: no fabricated AC online or input watts when packs NACK. */
    CHECK(telemetryReadSnapshot(&snap) == TRUE);
    CHECK(snap.power.inputMeasured == FALSE && snap.power.contractMv == 0u &&
          snap.power.contractMa == 0u && snap.power.sourceKnown == FALSE &&
          snap.power.online == FALSE);

    svc->stop(&p3);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(piano_power_stage() == DRV_STAGE_INERT);
    CHECK(svc->callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, &pct, 0, 0, 0) ==
          kIOReturnNotReady);
    svc->release();
    p3.free();
}

static void testXnuStartFailure(void)
{
    IOService provider;
    PianoPowerBatteryService *svc;

    seedStaticWindows();
    CHECK(bootArgsStoreInit("piano-power=1", "") == TRUE);
    /* Missing TLMM [6]: rejected before creating any mapping. */
    IODeviceMemory *mem = IODeviceMemory::withBuffer(gCore, sizeof(gCore), QCOM_SOC_SPMI_CORE_BASE);
    provider.mockAddDeviceMemory(0u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gCnfg, sizeof(gCnfg), QCOM_SOC_SPMI0_CNFG_BASE);
    provider.mockAddDeviceMemory(1u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gObs, sizeof(gObs), QCOM_SOC_SPMI_OBSRVR_BASE);
    provider.mockAddDeviceMemory(2u, mem);
    mem->release();

    svc = new PianoPowerBatteryService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(piano_power_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

int main(void)
{
    testXnuStage0();
    testXnuStage1FullAndGpioOnly();
    testXnuStage2And3();
    testXnuStartFailure();

    if (gFailures != 0) {
        fprintf(stderr, "power_battery_xnu_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("power_battery_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
