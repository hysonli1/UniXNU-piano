/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* buttons_xnu_test.cpp — host ASan/UBSan test for xnu/ButtonsXnu.cpp against
 * scripts/piano/mock_xnu.
 *
 * The mapped SPMI0 OBSRVR window acts as a static always-done responder: STATUS (+0x08)
 * and RDATA0 (+0x18) sit at different offsets from CMD (+0x00), so volatile MMIO reads
 * execute end to end through QcomSpmiV7 + QcomBusArbiter + ButtonsHwAdapter while
 * tests update RDATA0/STATUS between pollOnce() calls. Full per-register survey values
 * are covered in buttons_test.cpp.
 */
#include "types.h"
#include "ButtonsDriver.h"
#include "ButtonsProtocol.h"
#include "ButtonsHwAdapter.h"
#include "BootArgsContract.h"
#include "xnu/ButtonsXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSContainers.h>
#include <cstdio>
#include <cstring>

static constexpr UINT32 kPonApid = 9u;
static constexpr UINT32 kGpioApid = 200u;

static UINT32 gXnuCore[QCOM_SPMI_CORE_BYTES / 4u];
static UINT32 gXnuCnfg[QCOM_SPMI_CNFG_BYTES / 4u];
static UINT32 gXnuObsrvr[QCOM_SPMI_OBS_BYTES / 4u];
static UINT32 gXnuIntr[QCOM_SPMI_INTR_BYTES / 4u];
static UINT32 gXnuCoreSnap[QCOM_SPMI_CORE_BYTES / 4u];
static UINT32 gXnuCnfgSnap[QCOM_SPMI_CNFG_BYTES / 4u];
static UINT32 gXnuIntrSnap[QCOM_SPMI_INTR_BYTES / 4u];
static QcomBusArbiter gXnuArbiter;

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

static VOID xnuSeedSpmi(UINT32 version, UINT8 ponByte, UINT8 gpioByte)
{
    std::memset(gXnuCore, 0, sizeof(gXnuCore));
    std::memset(gXnuCnfg, 0, sizeof(gXnuCnfg));
    std::memset(gXnuObsrvr, 0, sizeof(gXnuObsrvr));
    std::memset(gXnuIntr, 0, sizeof(gXnuIntr));

    gXnuCore[0] = version;
    gXnuCore[1] = 0x80000000u | 256u;
    gXnuCore[(QCOM_SPMI_APID_MAP_OFF / 4u) + 4u] =
        (1u << 31) | ((UINT32)piano_buttons::kPonPpid << 8);
    gXnuCnfg[4u] = 3u;
    gXnuCore[(QCOM_SPMI_APID_MAP_OFF / 4u) + kPonApid] =
        (1u << 31) | ((UINT32)piano_buttons::kPonPpid << 8);
    gXnuCnfg[kPonApid] = 0u;
    gXnuCore[(QCOM_SPMI_APID_MAP_OFF / 4u) + kGpioApid] =
        (1u << 31) | ((UINT32)piano_buttons::kVolUpGpioPpid << 8);
    gXnuCnfg[kGpioApid] = 0u;

    gXnuObsrvr[((kPonApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_STATUS) >> 2] =
        QCOM_SPMI_STATUS_DONE;
    gXnuObsrvr[((kPonApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_RDATA0) >> 2] =
        ponByte;
    gXnuObsrvr[((kGpioApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_STATUS) >> 2] =
        QCOM_SPMI_STATUS_DONE;
    gXnuObsrvr[((kGpioApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_RDATA0) >> 2] =
        gpioByte;

    std::memcpy(gXnuCoreSnap, gXnuCore, sizeof(gXnuCore));
    std::memcpy(gXnuCnfgSnap, gXnuCnfg, sizeof(gXnuCnfg));
    std::memcpy(gXnuIntrSnap, gXnuIntr, sizeof(gXnuIntr));
    qcomBusArbiterReset(&gXnuArbiter);
}

static VOID xnuSetRtBytes(UINT8 ponByte, UINT8 gpioByte)
{
    gXnuObsrvr[((kPonApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_RDATA0) >> 2] = ponByte;
    gXnuObsrvr[((kGpioApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_RDATA0) >> 2] = gpioByte;
}

static VOID xnuAddWindows(IOService *provider, BOOL includeIntr)
{
    IODeviceMemory *mem;

    mem = IODeviceMemory::withBuffer(gXnuCore, sizeof(gXnuCore), QCOM_SOC_SPMI_CORE_BASE);
    provider->mockAddDeviceMemory(0u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuCnfg, sizeof(gXnuCnfg), QCOM_SOC_SPMI0_CNFG_BASE);
    provider->mockAddDeviceMemory(1u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuObsrvr, sizeof(gXnuObsrvr), QCOM_SOC_SPMI_OBSRVR_BASE);
    provider->mockAddDeviceMemory(2u, mem);
    mem->release();
    if (includeIntr != FALSE) {
        mem = IODeviceMemory::withBuffer(gXnuIntr, sizeof(gXnuIntr), QCOM_SOC_SPMI0_INTR_BASE);
        provider->mockAddDeviceMemory(3u, mem);
        mem->release();
    }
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

static VOID verifyReadOnlyWindows(VOID)
{
    CHECK(std::memcmp(gXnuCore, gXnuCoreSnap, sizeof(gXnuCore)) == 0);
    CHECK(std::memcmp(gXnuCnfg, gXnuCnfgSnap, sizeof(gXnuCnfg)) == 0);
    CHECK(std::memcmp(gXnuIntr, gXnuIntrSnap, sizeof(gXnuIntr)) == 0);

    for (UINT32 apid = 0u; apid < 256u; ++apid) {
        const UINT32 baseWord = (apid * QCOM_SPMI_OBS_STRIDE) >> 2;
        const UINT32 cmd = gXnuObsrvr[baseWord];
        if (cmd != 0u) {
            CHECK((cmd >> QCOM_SPMI_CMD_OPCODE_SHIFT) == QCOM_SPMI_OP_EXT_READL);
        }
        CHECK(gXnuObsrvr[baseWord + 1u] == 0u); /* +0x04 */
        CHECK(gXnuObsrvr[baseWord + 3u] == 0u); /* +0x0C */
        CHECK(gXnuObsrvr[baseWord + 4u] == 0u); /* +0x10 */
        CHECK(gXnuObsrvr[baseWord + 5u] == 0u); /* +0x14 */
        CHECK(gXnuObsrvr[baseWord + 7u] == 0u); /* +0x1C */
    }
}

static VOID testStage0(VOID)
{
    IOService provider;
    PianoButtonsService *svc;
    SInt32 score = 999;

    xnuSeedSpmi(0x70010000u, 0x00u, 0x01u);
    xnuAddWindows(&provider, TRUE);
    bootArgsStoreReset();

    svc = new PianoButtonsService();
    CHECK(svc->init() == true);
    svc->setArbiter(&gXnuArbiter);
    provider.mockResetMapCount();

    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(piano_buttons_stage() == DRV_STAGE_INERT);
    CHECK(svc->pollOnce(0u) == FALSE);

    svc->release();
    provider.free();
}

static VOID testStage1WindowsAndMetadata(VOID)
{
    BOOL found = FALSE;

    /* 4 windows (with optional INTR window 3). */
    {
        IOService provider;
        xnuSeedSpmi(0x70010000u, 0x00u, 0x01u);
        xnuAddWindows(&provider, TRUE);
        CHECK(bootArgsStoreInit("piano-buttons=1", "") == TRUE);

        PianoButtonsService *svc = new PianoButtonsService();
        CHECK(svc->init() == true);
        svc->setArbiter(&gXnuArbiter);
        SInt32 score = 0;
        CHECK(svc->probe(&provider, &score) == svc && score == 1000);
        CHECK(svc->start(&provider) == true);
        CHECK(svc->hasIntrWindow() == TRUE);
        CHECK(provider.mockMapCount() == 4u);
        CHECK(svc->mockRegistered() == true);
        CHECK(piano_buttons_stage() == DRV_STAGE_SURVEY);
        CHECK(svc->pollOnce(0u) == FALSE);

        OSData *desc = OSDynamicCast(OSData, svc->getProperty(PIANO_PROP_BUTTONS_HID_DESC));
        CHECK(desc != nullptr && desc->getLength() == PIANO_BUTTONS_HID_DESC_BYTES);
        if (desc != nullptr) {
            CHECK(std::memcmp(desc->getBytesNoCopy(), piano_buttons::kButtonsHidDescriptor,
                              PIANO_BUTTONS_HID_DESC_BYTES) == 0);
        }
        CHECK(propU32(svc, "VendorID", &found) == piano_buttons::kHidVendorId && found);
        CHECK(propU32(svc, "ProductID", &found) == piano_buttons::kHidProductId && found);
        CHECK(propU32(svc, "PrimaryUsagePage", &found) == 0x0Cu && found);
        CHECK(propU32(svc, "PrimaryUsage", &found) == 0x01u && found);
        CHECK(propU32(svc, PIANO_PROP_BUTTONS_SURVEY_VALID, &found) == 1u && found);
        CHECK(propU32(svc, PIANO_PROP_BUTTONS_PON_APID, &found) == kPonApid && found);
        CHECK(propU32(svc, PIANO_PROP_BUTTONS_GPIO_APID, &found) == kGpioApid && found);
        CHECK(propU32(svc, PIANO_PROP_BUTTONS_IDLE_MS, &found) == 40u && found);
        CHECK(propU32(svc, PIANO_PROP_BUTTONS_STAGE, &found) == 1u && found);
        verifyReadOnlyWindows();

        svc->stop(&provider);
        CHECK(piano_buttons_stage() == DRV_STAGE_INERT);
        svc->release();
        provider.free();
    }

    /* 3 windows (optional INTR window 3 omitted). */
    {
        IOService provider;
        xnuSeedSpmi(0x70010000u, 0x00u, 0x01u);
        xnuAddWindows(&provider, FALSE);
        CHECK(bootArgsStoreInit("piano-buttons=1", "") == TRUE);

        PianoButtonsService *svc = new PianoButtonsService();
        CHECK(svc->init() == true);
        svc->setArbiter(&gXnuArbiter);
        CHECK(svc->start(&provider) == true);
        CHECK(svc->hasIntrWindow() == FALSE);
        CHECK(provider.mockMapCount() == 3u);
        CHECK(svc->mockRegistered() == true);
        verifyReadOnlyWindows();

        svc->stop(&provider);
        svc->release();
        provider.free();
    }
}

static VOID testStage2Failures(VOID)
{
    /* v5 arbiter fails stage 2 cleanly with zero registration. */
    {
        IOService provider;
        xnuSeedSpmi(0x50000000u, 0x00u, 0x01u);
        xnuAddWindows(&provider, TRUE);
        CHECK(bootArgsStoreInit("piano-buttons=2", "") == TRUE);

        PianoButtonsService *svc = new PianoButtonsService();
        CHECK(svc->init() == true);
        svc->setArbiter(&gXnuArbiter);
        CHECK(svc->start(&provider) == false);
        CHECK(svc->mockRegistered() == false);
        CHECK(piano_buttons_stage() == DRV_STAGE_INERT);
        svc->release();
        provider.free();
    }

    /* Missing PPID fails stage 2 cleanly. */
    {
        IOService provider;
        xnuSeedSpmi(0x70010000u, 0x00u, 0x01u);
        gXnuCore[(QCOM_SPMI_APID_MAP_OFF / 4u) + kGpioApid] = 0u;
        xnuAddWindows(&provider, TRUE);
        CHECK(bootArgsStoreInit("piano-buttons=2", "") == TRUE);

        PianoButtonsService *svc = new PianoButtonsService();
        CHECK(svc->init() == true);
        svc->setArbiter(&gXnuArbiter);
        CHECK(svc->start(&provider) == false);
        CHECK(svc->mockRegistered() == false);
        CHECK(piano_buttons_stage() == DRV_STAGE_INERT);
        svc->release();
        provider.free();
    }

    /* Missing window 2 releases maps 0 and 1 cleanly. */
    {
        IOService provider;
        xnuSeedSpmi(0x70010000u, 0x00u, 0x01u);
        IODeviceMemory *mem =
            IODeviceMemory::withBuffer(gXnuCore, sizeof(gXnuCore), QCOM_SOC_SPMI_CORE_BASE);
        provider.mockAddDeviceMemory(0u, mem);
        mem->release();
        mem = IODeviceMemory::withBuffer(gXnuCnfg, sizeof(gXnuCnfg), QCOM_SOC_SPMI0_CNFG_BASE);
        provider.mockAddDeviceMemory(1u, mem);
        mem->release();
        CHECK(bootArgsStoreInit("piano-buttons=2", "") == TRUE);

        PianoButtonsService *svc = new PianoButtonsService();
        CHECK(svc->init() == true);
        svc->setArbiter(&gXnuArbiter);
        provider.mockResetMapCount();
        CHECK(svc->start(&provider) == false);
        CHECK(provider.mockMapCount() == 2u);
        CHECK(svc->mockRegistered() == false);
        svc->release();
        provider.free();
    }

    /* Undersized window 0 is rejected before creating any mapping. */
    {
        IOService provider;
        xnuSeedSpmi(0x70010000u, 0x00u, 0x01u);
        static UINT32 smallCore[0x100u / 4u];
        IODeviceMemory *mem =
            IODeviceMemory::withBuffer(smallCore, sizeof(smallCore), QCOM_SOC_SPMI_CORE_BASE);
        provider.mockAddDeviceMemory(0u, mem);
        mem->release();
        mem = IODeviceMemory::withBuffer(gXnuCnfg, sizeof(gXnuCnfg), QCOM_SOC_SPMI0_CNFG_BASE);
        provider.mockAddDeviceMemory(1u, mem);
        mem->release();
        mem = IODeviceMemory::withBuffer(gXnuObsrvr, sizeof(gXnuObsrvr), QCOM_SOC_SPMI_OBSRVR_BASE);
        provider.mockAddDeviceMemory(2u, mem);
        mem->release();
        CHECK(bootArgsStoreInit("piano-buttons=2", "") == TRUE);

        PianoButtonsService *svc = new PianoButtonsService();
        CHECK(svc->init() == true);
        svc->setArbiter(&gXnuArbiter);
        provider.mockResetMapCount();
        CHECK(svc->start(&provider) == false);
        CHECK(provider.mockMapCount() == 0u);
        CHECK(svc->mockRegistered() == false);
        svc->release();
        provider.free();
    }
}

static VOID testStage3EndToEnd(VOID)
{
    IOService provider;
    BOOL found = FALSE;
    UINT32 repLen = 0u;
    const UINT8 *rep;

    /* Boot with Power held down (0x80) to verify first-release arming end to end. */
    xnuSeedSpmi(0x70010000u, 0x80u, 0x01u);
    xnuAddWindows(&provider, TRUE);
    CHECK(bootArgsStoreInit("piano-buttons=3 piano-buttons-idle=80", "") == TRUE);

    PianoButtonsService *svc = new PianoButtonsService();
    CHECK(svc->init() == true);
    svc->setArbiter(&gXnuArbiter);
    CHECK(svc->start(&provider) == true);
    CHECK(piano_buttons_stage() == DRV_STAGE_ACTIVE);

    /* Held Power at boot settles without being reported. */
    CHECK(svc->pollOnce(0u) == TRUE && svc->latestKeyMask() == 0u);
    CHECK(svc->pollOnce(32u) == TRUE && svc->latestKeyMask() == 0u);

    /* Release arms all keys; hold keeps polling at 10 ms then drops to 80 ms after 1000 ms. */
    xnuSetRtBytes(0x00u, 0x01u);
    CHECK(svc->pollOnce(100u) == TRUE && svc->latestKeyMask() == 0u);
    CHECK(svc->pollOnce(132u) == TRUE && svc->latestKeyMask() == 0u);
    CHECK(svc->nextPollMs() == 10u);
    CHECK(svc->pollOnce(1099u) == TRUE && svc->nextPollMs() == 10u);
    CHECK(svc->pollOnce(1100u) == TRUE && svc->nextPollMs() == 80u);
    CHECK(propU32(svc, PIANO_PROP_BUTTONS_NEXT_POLL_MS, &found) == 80u && found);

    /* Power press & property refresh. */
    xnuSetRtBytes(0x80u, 0x01u);
    CHECK(svc->pollOnce(1200u) == TRUE && svc->latestKeyMask() == 0u);
    CHECK(svc->pollOnce(1232u) == TRUE && svc->latestKeyMask() == PIANO_BTN_POWER);
    rep = svc->latestHidReport(&repLen);
    CHECK(rep != nullptr && repLen == 1u && rep[0] == PIANO_BTN_POWER);
    CHECK(propU32(svc, PIANO_PROP_BUTTONS_KEY_MASK, &found) == PIANO_BTN_POWER && found);
    OSData *repProp = OSDynamicCast(OSData, svc->getProperty(PIANO_PROP_BUTTONS_REPORT));
    CHECK(repProp != nullptr && repProp->getLength() == 1u);
    if (repProp != nullptr) {
        CHECK(*static_cast<const UINT8 *>(repProp->getBytesNoCopy()) == PIANO_BTN_POWER);
    }

    /* Bus fault longer than 32 ms releases stuck Power key. */
    gXnuObsrvr[((kPonApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_STATUS) >> 2] =
        QCOM_SPMI_STATUS_FAILURE;
    CHECK(svc->pollOnce(1300u) == TRUE && svc->lastPollResult()->busValid == FALSE);
    CHECK(svc->latestKeyMask() == PIANO_BTN_POWER);
    CHECK(svc->pollOnce(1332u) == TRUE && svc->latestKeyMask() == 0u);
    gXnuObsrvr[((kPonApid * QCOM_SPMI_OBS_STRIDE) + QCOM_SPMI_OBS_STATUS) >> 2] =
        QCOM_SPMI_STATUS_DONE;

    /* Vol- (RESIN 0x40) and Vol+ (GPIO6 active low 0x00) chord. */
    xnuSetRtBytes(0x40u, 0x00u);
    CHECK(svc->pollOnce(1400u) == TRUE && svc->latestKeyMask() == 0u);
    CHECK(svc->pollOnce(1432u) == TRUE &&
          svc->latestKeyMask() == (PIANO_BTN_VOLUME_DOWN | PIANO_BTN_VOLUME_UP));

    verifyReadOnlyWindows();
    CHECK(gXnuArbiter.spmiLock.ownerTag == 0u);

    svc->stop(&provider);
    CHECK(piano_buttons_stage() == DRV_STAGE_INERT);
    CHECK(svc->latestHidReport(&repLen) == nullptr && repLen == 0u);
    svc->release();
    provider.free();
}

int main(void)
{
    testStage0();
    testStage1WindowsAndMetadata();
    testStage2Failures();
    testStage3EndToEnd();

    if (gFailures != 0) {
        std::printf("buttons_xnu_test: FAIL (%d/%d failed)\n", gFailures, gChecks);
        return 1;
    }
    std::printf("buttons_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
