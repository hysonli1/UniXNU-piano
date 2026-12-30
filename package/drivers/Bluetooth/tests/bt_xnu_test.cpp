/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* bt_xnu_test.cpp — host ASan/UBSan test for xnu/BtXnu.cpp against scripts/piano/mock_xnu.
 *
 * Stage 0: probe() declines with ZERO mapDeviceMemoryWithIndex() calls.
 * Stage 1: the 8 read-only survey windows are mapped (11 total in the BoardNub, the
 *          cmd-db / RSC / CHNLS windows stay unmapped), the survey runs over the mapped
 *          memory, properties are published, and the service registers.
 * Stage 3: with an injected BtOps board model the full ladder reaches ACTIVE, publishes
 *          "piano-bt-ready" = 1, sleeps and wakes through the wrapper, and tears down.
 */
#include "types.h"
#include "BootArgsContract.h"
#include "BtDriver.h"
#include "BtProtocol.h"
#include "BtHardware.h"
#include "arbiter/QcomBusArbiter.h"
#include "bt_fake_board.h"
#include "xnu/BtXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSContainers.h>
#include <cstdio>
#include <cstring>

static btfake::FakeBoard gXnuBoard;
static QcomBusArbiter gXnuArb;
static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++gChecks;                                                             \
        if (!(cond)) {                                                         \
            ++gFailures;                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                      \
    } while (0)

static VOID AddWindows(IOService *provider)
{
    IODeviceMemory *mem;

    mem = IODeviceMemory::withBuffer(gXnuBoard.se, sizeof(gXnuBoard.se), BOARD_BUS_SE14_4UART_BASE);
    provider->mockAddDeviceMemory(0u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.wrap, sizeof(gXnuBoard.wrap), BOARD_BUS_QUP_WRAP2_BASE);
    provider->mockAddDeviceMemory(1u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.gcc, sizeof(gXnuBoard.gcc), QCOM_SOC_GCC_BASE);
    provider->mockAddDeviceMemory(2u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.tlmm, sizeof(gXnuBoard.tlmm), QCOM_SOC_TLMM_BASE);
    provider->mockAddDeviceMemory(3u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.smmu, sizeof(gXnuBoard.smmu), QCOM_SOC_APPS_SMMU_BASE);
    provider->mockAddDeviceMemory(4u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.cmdDb, sizeof(gXnuBoard.cmdDb), QCOM_SOC_CMD_DB_BASE);
    provider->mockAddDeviceMemory(5u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.rsc, sizeof(gXnuBoard.rsc), QCOM_SOC_APPS_RSC_DRV2_BASE);
    provider->mockAddDeviceMemory(6u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.spmiCore, sizeof(gXnuBoard.spmiCore),
                                     QCOM_SOC_SPMI_CORE_BASE);
    provider->mockAddDeviceMemory(7u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.spmiCnfg, sizeof(gXnuBoard.spmiCnfg),
                                     QCOM_SOC_SPMI0_CNFG_BASE);
    provider->mockAddDeviceMemory(8u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.spmiObs, sizeof(gXnuBoard.spmiObs),
                                     QCOM_SOC_SPMI_OBSRVR_BASE);
    provider->mockAddDeviceMemory(9u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuBoard.spmiChnls, sizeof(gXnuBoard.spmiChnls),
                                     QCOM_SOC_SPMI_CHNLS_BASE);
    provider->mockAddDeviceMemory(10u, mem);
    mem->release();
}

static UINT32 PropU32(IORegistryEntry *entry, const char *key, BOOL *found)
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

static VOID TestStage0ZeroMaps(VOID)
{
    IOService provider;
    BluetoothService *svc;
    SInt32 score = 0;

    bootArgsStoreReset();
    gXnuBoard.reset();
    qcomBusArbiterReset(qcomBusArbiterGlobal());
    AddWindows(&provider);

    svc = new BluetoothService();
    CHECK(svc != nullptr);
    CHECK(svc->init() == true);
    provider.mockResetMapCount();

    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(bt_stage() == DRV_STAGE_INERT);
    CHECK(svc->btReady() == false);
    CHECK(svc->hasWindow(0u) == false);

    svc->release();
    provider.free();
}

static VOID TestStage1MapsAndSurvey(VOID)
{
    IOService provider;
    BluetoothService *svc;
    SInt32 score = 0;
    BOOL found = FALSE;

    bootArgsStoreReset();
    CHECK(bootArgsStoreInit("piano-bt=1", "") != FALSE);
    gXnuBoard.reset();
    qcomBusArbiterReset(qcomBusArbiterGlobal());
    AddWindows(&provider);

    svc = new BluetoothService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();

    CHECK(svc->probe(&provider, &score) == (IOService *)svc);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(score == 1000);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 8u);
    CHECK(svc->hasWindow(0u) != false && svc->hasWindow(1u) != false);
    CHECK(svc->hasWindow(2u) != false && svc->hasWindow(3u) != false);
    CHECK(svc->hasWindow(4u) != false && svc->hasWindow(7u) != false);
    CHECK(svc->hasWindow(8u) != false && svc->hasWindow(9u) != false);
    CHECK(svc->hasWindow(5u) == false && svc->hasWindow(6u) == false);
    CHECK(svc->hasWindow(10u) == false);
    CHECK(svc->stage() == DRV_STAGE_SURVEY);
    CHECK(svc->btReady() == false);
    CHECK(svc->mockRegistered() != false);
    CHECK(PropU32(svc, CROSS_PROP_BT_READY, &found) == 0u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-stage", &found) == 1u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-survey-valid", &found) == 1u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-uart-loopback", &found) == 0u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-uart-spi", &found) == 461u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-uart-intid", &found) == 493u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-window-count", &found) == 11u && found != FALSE);
    {
        const BtSurvey *sv = svc->survey();
        CHECK(sv->valid != FALSE);
        CHECK(sv->btEnFound != FALSE && sv->btEnOwner == 0u);
        CHECK(sv->smmuMatches == 1u && sv->smmuSlot == 5u);
        CHECK(sv->spmiV7 != FALSE);
        CHECK(sv->rcgHz == 7372800u);
    }

    svc->stop(&provider);
    CHECK(svc->stage() == DRV_STAGE_INERT);
    CHECK(bt_stage() == DRV_STAGE_INERT);
    CHECK(svc->hasWindow(0u) == false);
    CHECK(PropU32(svc, CROSS_PROP_BT_READY, &found) == 0u && found != FALSE);
    svc->release();
    provider.free();
}

static VOID TestStage3ThroughWrapper(VOID)
{
    IOService provider;
    BluetoothService *svc;
    BtOps ops;
    BOOL found = FALSE;

    bootArgsStoreReset();
    CHECK(bootArgsStoreInit("piano-bt=3", "") != FALSE);
    gXnuBoard.reset();
    qcomBusArbiterReset(&gXnuArb);
    ops = gXnuBoard.makeOps(&gXnuArb);

    svc = new BluetoothService();
    CHECK(svc->init() == true);
    svc->setOpsOverride(&ops);
    provider.mockResetMapCount();

    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 0u); /* the override skips mapping */
    CHECK(svc->stage() == DRV_STAGE_ACTIVE);
    CHECK(svc->btReady() != false);
    CHECK(svc->mockRegistered() != false);
    CHECK(PropU32(svc, CROSS_PROP_BT_READY, &found) == 1u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-stage", &found) == 3u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-controller-ready", &found) == 1u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-firmware-ready", &found) == 1u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-uart-loopback", &found) == 1u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-baud", &found) == 3200000u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-serial-clock-hz", &found) == 51200000u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-address-verified", &found) == 1u && found != FALSE);
    CHECK(gXnuBoard.tlmmWrites[16] == 0u && gXnuBoard.tlmmWrites[18] == 0u);
    CHECK(gXnuBoard.logContainsAddress(gXnuBoard.controllerAddress) == FALSE);

    /* Wrapper-level sleep/wake republishes the ready property. */
    CHECK(svc->sleepRadio() != false);
    CHECK(svc->btReady() == false);
    CHECK(PropU32(svc, CROSS_PROP_BT_READY, &found) == 0u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-sleeping", &found) == 1u && found != FALSE);
    CHECK(gXnuArb.wcn.activeMask == 0u);
    CHECK(svc->wakeRadio() != false);
    CHECK(svc->btReady() != false);
    CHECK(PropU32(svc, CROSS_PROP_BT_READY, &found) == 1u && found != FALSE);
    CHECK(PropU32(svc, "piano-bt-sleeping", &found) == 0u && found != FALSE);
    CHECK(gXnuBoard.logContainsAddress(gXnuBoard.controllerAddress) == FALSE);

    svc->stop(&provider);
    CHECK(svc->stage() == DRV_STAGE_INERT);
    CHECK(gXnuArb.wcn.activeMask == 0u);
    CHECK(PropU32(svc, CROSS_PROP_BT_READY, &found) == 0u && found != FALSE);
    svc->release();
    provider.free();

    /* Without an injected reader the normal path never reaches ACTIVE (fails closed). */
    bootArgsStoreReset();
    CHECK(bootArgsStoreInit("piano-bt=3", "") != FALSE);
    gXnuBoard.reset();
    qcomBusArbiterReset(qcomBusArbiterGlobal());
    {
        IOService provider2;
        BluetoothService *svc2 = new BluetoothService();
        CHECK(svc2->init() == true);
        AddWindows(&provider2);
        CHECK(svc2->start(&provider2) == false);
        CHECK(svc2->stage() == DRV_STAGE_INERT);
        CHECK(svc2->mockRegistered() == false);
        CHECK(gXnuArb.wcn.activeMask == 0u);
        svc2->release();
        provider2.free();
    }
}

int main(void)
{
    TestStage0ZeroMaps();
    TestStage1MapsAndSurvey();
    TestStage3ThroughWrapper();

    if (gFailures != 0) {
        std::printf("bt_xnu_test: FAIL (%d/%d failed)\n", gFailures, gChecks);
        return 1;
    }
    std::printf("bt_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
