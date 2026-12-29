/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* backlight_xnu_test.cpp — host ASan/UBSan test for xnu/BacklightXnu.cpp against the
 * scripts/piano/mock_xnu IOKit shim.
 *
 * The mapped SE windows are a static always-done GENI responder: M_IRQ_STATUS reads as
 * M_CMD_DONE_EN forever (the driver only ever writes M_IRQ_CLEAR, a different register)
 * and RX_FIFO reads as 0x21, a valid KTZ8866 device id. That makes every survey register
 * read succeed with 0x21, so the dual-IC survey/takeover path runs end to end through the
 * production volatile-MMIO adapter. The cycle-accurate fake GENI responder and KTZ8866
 * register-write trap live in backlight_test.cpp (driver + BacklightHwAdapter).
 *
 * Covered here:
 *   - stage 0 probe() returns nullptr with ZERO mapDeviceMemoryWithIndex calls, and a
 *     direct stage-0 start() also refuses without mapping;
 *   - stage 1/2 start() maps both GENI SE windows, initializes the adapter, surveys both
 *     KTZ8866s, publishes the properties and registers the service;
 *   - the optional TLMM window at index 2 is mapped and the GPIO 100 strap selects the
 *     panel variant;
 *   - stage 3 callPlatformFunction percent/code/power control, property refresh, argument
 *     and stage errors, OSSymbol and const-char* overloads;
 *   - stop() resets the driver, unbinds the ops and releases the mappings.
 */
#include "types.h"
#include "BacklightDriver.h"
#include "BacklightHwAdapter.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "xnu/BacklightXnu.h"
#include "FakeGeniSe.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSContainers.h>
#include <stdio.h>
#include <string.h>

static UINT32 gXnuSeRegs0[FAKE_GENI_SE_WORDS];
static UINT32 gXnuSeRegs1[FAKE_GENI_SE_WORDS];
/* Full Board TLMM controller window (0x0F000000, 0x202000 bytes); the GPIO control block
 * starts 0x100000 bytes in (0x0F100000), which is where the wrapper points QcomTlmm. */
static UINT32 gXnuTlmm[0x202000 / 4u];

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

/* 0x21 = valid KTZ8866 id, code (0x21 << 3) | (0x21 & 7) = 265, BL_EN bit 6 clear. */
#define XNU_FAKE_REG_BYTE 0x21u

static void xnuSeedSeWindow(UINT32 *regs)
{
    memset(regs, 0, sizeof(UINT32) * FAKE_GENI_SE_WORDS);
    regs[SE_GENI_FW_REVISION >> 2] =
        (UINT32)QCOM_GENI_PROTO_I2C << QCOM_GENI_FW_PROTO_SHIFT;
    /* Always-done status: the driver reads M_IRQ_STATUS and clears M_IRQ_CLEAR (0x618),
     * which is a different word, so this status word stays set for every transaction. */
    regs[SE_GENI_M_IRQ_STATUS >> 2] = QCOM_GENI_M_CMD_DONE_EN;
    regs[SE_GENI_RX_FIFO >> 2] = XNU_FAKE_REG_BYTE;
}

static void xnuResetFakes(UINT32 panelLevel)
{
    xnuSeedSeWindow(gXnuSeRegs0);
    xnuSeedSeWindow(gXnuSeRegs1);
    memset(gXnuTlmm, 0, sizeof gXnuTlmm);
    gXnuTlmm[((PIANO_BOARD_TLMM_GPIO_BASE - PIANO_BOARD_TLMM_BASE) +
              PIANO_BOARD_PIN_LCD_ID_GPIO * PIANO_BOARD_TLMM_GPIO_STRIDE + 4u) >> 2] =
        (panelLevel != 0u) ? 1u : 0u;
}

static void xnuAddSeWindows(IOService *provider)
{
    IODeviceMemory *mem;

    mem = IODeviceMemory::withBuffer(gXnuSeRegs0, (IOByteCount)sizeof gXnuSeRegs0,
                                     0x0098C000ULL);
    provider->mockAddDeviceMemory(0u, mem);
    mem->release();
    mem = IODeviceMemory::withBuffer(gXnuSeRegs1, (IOByteCount)sizeof gXnuSeRegs1,
                                     0x00880000ULL);
    provider->mockAddDeviceMemory(1u, mem);
    mem->release();
}

static void xnuAddTlmmWindow(IOService *provider)
{
    IODeviceMemory *mem = IODeviceMemory::withBuffer(
        gXnuTlmm, (IOByteCount)sizeof gXnuTlmm, 0x0F000000ULL);

    provider->mockAddDeviceMemory(2u, mem);
    mem->release();
}

static UINT32 xnuPropertyU32(IORegistryEntry *entry, const char *key, BOOL *found)
{
    OSObject *object = entry->getProperty(key);
    OSNumber *number;

    if (found != 0) {
        *found = FALSE;
    }
    if (object == 0) {
        return 0u;
    }
    number = OSDynamicCast(OSNumber, object);
    if (number == 0) {
        return 0u;
    }
    if (found != 0) {
        *found = TRUE;
    }
    return (UINT32)number->unsigned32BitValue();
}

static void testXnuStage0(void)
{
    IOService provider;
    PianoBacklightService *svc;
    SInt32 score = 1234;

    xnuResetFakes(1u);
    pianoBootArgsStoreReset();
    xnuAddSeWindows(&provider);
    svc = new PianoBacklightService();
    CHECK(svc != nullptr);
    CHECK(svc->init() == true);
    provider.mockResetMapCount();

    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(score == 1234);
    CHECK(gXnuSeRegs0[SE_GENI_M_IRQ_EN >> 2] == 0u);
    CHECK(gXnuSeRegs1[SE_GENI_M_IRQ_EN >> 2] == 0u);
    CHECK(piano_backlight_get_code() == 0u);
    CHECK(piano_backlight_is_lit() == FALSE);

    /* Even a direct start() at stage 0 must refuse before mapping anything. */
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(gXnuSeRegs0[SE_GENI_M_IRQ_EN >> 2] == 0u);
    CHECK(gXnuSeRegs1[SE_GENI_M_IRQ_EN >> 2] == 0u);

    svc->release();
    provider.free();
}

static void testXnuStage1(void)
{
    IOService provider;
    PianoBacklightService *svc;
    SInt32 score = 0;
    UINT32 value;
    UINT32 percent = 50u;
    BOOL found = FALSE;
    OSSymbol *symbol;

    xnuResetFakes(1u);
    CHECK(pianoBootArgsStoreInit("piano-backlight=1", "") == TRUE);
    xnuAddSeWindows(&provider);
    svc = new PianoBacklightService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();

    CHECK(svc->probe(&provider, &score) == svc);
    CHECK(score == 1000);
    CHECK(provider.mockMapCount() == 0u); /* probe never maps */
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 2u); /* both GENI SE windows */
    CHECK(svc->mockRegistered() == true);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_SURVEY);
    /* The survey ran through qcom_geni_i2c on both SEs and found code 265, dark. */
    CHECK(gXnuSeRegs0[SE_GENI_M_IRQ_EN >> 2] == QCOM_GENI_I2C_M_IRQ_WANTED);
    CHECK(gXnuSeRegs1[SE_GENI_M_IRQ_EN >> 2] == QCOM_GENI_I2C_M_IRQ_WANTED);
    CHECK(gXnuSeRegs0[SE_GENI_TX_TRANS_LEN >> 2] == 1u);
    CHECK(gXnuSeRegs1[SE_GENI_TX_TRANS_LEN >> 2] == 1u);
    CHECK(piano_backlight_get_code() == 265u);
    CHECK(piano_backlight_is_lit() == FALSE);

    value = xnuPropertyU32(svc, PIANO_PROP_DISPLAY_POWER, &found);
    CHECK(found == TRUE && value == 0u);
    value = xnuPropertyU32(svc, PIANO_PROP_BACKLIGHT_CODE, &found);
    CHECK(found == TRUE && value == 265u);
    value = xnuPropertyU32(svc, PIANO_PROP_BACKLIGHT_PANEL, &found);
    CHECK(found == TRUE && value == (UINT32)PIANO_PANEL_UNKNOWN); /* no TLMM window */

    /* Stage 1 is not active: known PFNs are NotReady, unknown ones Unsupported. */
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_PERCENT, false, &percent, 0, 0, 0) ==
          kIOReturnNotReady);
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_CODE, false, &percent, 0, 0, 0) ==
          kIOReturnNotReady);
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_POWER, false, &percent, 0, 0, 0) ==
          kIOReturnNotReady);
    CHECK(svc->callPlatformFunction("piano-not-a-function", false, 0, 0, 0, 0) ==
          kIOReturnUnsupported);
    symbol = OSSymbol::withCString(PIANO_PFN_BACKLIGHT_SET_PERCENT);
    CHECK(symbol != nullptr);
    CHECK(svc->callPlatformFunction(symbol, false, &percent, 0, 0, 0) == kIOReturnNotReady);
    symbol->release();
    CHECK(gXnuSeRegs0[SE_GENI_TX_TRANS_LEN >> 2] == 1u); /* still only survey reads */
    CHECK(gXnuSeRegs1[SE_GENI_TX_TRANS_LEN >> 2] == 1u);

    svc->stop(&provider);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_backlight_set_percent(50u) == FALSE);
    CHECK(piano_backlight_set_code(100u) == FALSE);
    CHECK(piano_backlight_set_power(TRUE) == FALSE);
    CHECK(gXnuSeRegs0[SE_GENI_TX_TRANS_LEN >> 2] == 1u);
    CHECK(gXnuSeRegs1[SE_GENI_TX_TRANS_LEN >> 2] == 1u);
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_PERCENT, false, &percent, 0, 0, 0) ==
          kIOReturnNotReady);

    svc->release();
    provider.free();
}

static void testXnuStage1WithTlmm(void)
{
    IOService provider;
    PianoBacklightService *svc;
    UINT32 value;
    BOOL found = FALSE;

    xnuResetFakes(0u); /* LCD_ID strap low -> CSOT */
    CHECK(pianoBootArgsStoreInit("piano-backlight=1", "") == TRUE);
    xnuAddSeWindows(&provider);
    xnuAddTlmmWindow(&provider);
    svc = new PianoBacklightService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 3u); /* two SE windows + TLMM */
    CHECK(svc->mockRegistered() == true);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_SURVEY);
    CHECK(piano_backlight_panel_variant() == PIANO_PANEL_CSOT);
    value = xnuPropertyU32(svc, PIANO_PROP_BACKLIGHT_PANEL, &found);
    CHECK(found == TRUE && value == (UINT32)PIANO_PANEL_CSOT);
    CHECK(piano_backlight_get_code() == 265u);

    svc->stop(&provider);
    CHECK(piano_backlight_panel_variant() == PIANO_PANEL_UNKNOWN);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INERT);
    svc->release();
    provider.free();

    /* A GPIO-only window already at 0x0F100000 is accepted without the +0x100000 shift. */
    {
        IOService gpioOnlyProvider;
        IODeviceMemory *mem;

        xnuResetFakes(1u); /* BOE strap at GPIO 100 of the GPIO block */
        xnuAddSeWindows(&gpioOnlyProvider);
        mem = IODeviceMemory::withBuffer(
            &gXnuTlmm[(PIANO_BOARD_TLMM_GPIO_BASE - PIANO_BOARD_TLMM_BASE) >> 2],
            (IOByteCount)((PIANO_BOARD_PIN_LCD_ID_GPIO + 1u) * PIANO_BOARD_TLMM_GPIO_STRIDE),
            0x0F100000ULL);
        gpioOnlyProvider.mockAddDeviceMemory(2u, mem);
        mem->release();
        svc = new PianoBacklightService();
        CHECK(svc->init() == true);
        gpioOnlyProvider.mockResetMapCount();
        CHECK(svc->start(&gpioOnlyProvider) == true);
        CHECK(gpioOnlyProvider.mockMapCount() == 3u);
        CHECK(piano_backlight_panel_variant() == PIANO_PANEL_BOE_NT36532E);
        svc->stop(&gpioOnlyProvider);
        svc->release();
        gpioOnlyProvider.free();
    }
}

static void testXnuStage2(void)
{
    IOService provider;
    PianoBacklightService *svc;
    SInt32 score = 0;
    UINT32 code = 100u;

    xnuResetFakes(1u);
    CHECK(pianoBootArgsStoreInit("piano-backlight=2", "") == TRUE);
    xnuAddSeWindows(&provider);
    svc = new PianoBacklightService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == svc);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 2u);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INIT);
    CHECK(piano_backlight_get_code() == 265u);
    CHECK(piano_backlight_is_lit() == FALSE);
    CHECK(gXnuSeRegs0[SE_GENI_TX_TRANS_LEN >> 2] == 1u); /* no brightness write */
    CHECK(gXnuSeRegs1[SE_GENI_TX_TRANS_LEN >> 2] == 1u);
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_CODE, false, &code, 0, 0, 0) ==
          kIOReturnNotReady);
    CHECK(gXnuSeRegs0[SE_GENI_TX_TRANS_LEN >> 2] == 1u);
    svc->stop(&provider);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

static void testXnuStage3(void)
{
    IOService provider;
    PianoBacklightService *svc;
    SInt32 score = 0;
    UINT32 value;
    BOOL found = FALSE;
    OSSymbol *symbol;
    UINT32 percent;

    xnuResetFakes(1u);
    CHECK(pianoBootArgsStoreInit("piano-backlight=3 piano-backlight-boot=50", "") == TRUE);
    xnuAddSeWindows(&provider);
    svc = new PianoBacklightService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == svc);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 2u);
    CHECK(svc->mockRegistered() == true);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_ACTIVE);
    CHECK(piano_backlight_get_code() == 1024u);
    CHECK(piano_backlight_is_lit() == TRUE);
    /* boot=50 wrote the code first, then BL_EN bit 6 (0x21 sinks -> 0x61) on both ICs. */
    CHECK(gXnuSeRegs0[SE_GENI_TX_FIFO >> 2] == 0x61u);
    CHECK(gXnuSeRegs1[SE_GENI_TX_FIFO >> 2] == 0x61u);
    CHECK(gXnuSeRegs0[SE_GENI_TX_TRANS_LEN >> 2] == 2u);

    value = xnuPropertyU32(svc, PIANO_PROP_BACKLIGHT_CODE, &found);
    CHECK(found == TRUE && value == 1024u);
    value = xnuPropertyU32(svc, PIANO_PROP_DISPLAY_POWER, &found);
    CHECK(found == TRUE && value == 1u);
    value = xnuPropertyU32(svc, PIANO_PROP_BACKLIGHT_PANEL, &found);
    CHECK(found == TRUE && value == (UINT32)PIANO_PANEL_UNKNOWN);

    /* set-percent: 100 % -> 2047 and the code property is refreshed. */
    value = 100u;
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_PERCENT, false, &value, 0, 0, 0) ==
          kIOReturnSuccess);
    CHECK(piano_backlight_get_code() == 2047u);
    value = xnuPropertyU32(svc, PIANO_PROP_BACKLIGHT_CODE, &found);
    CHECK(found == TRUE && value == 2047u);

    /* set-code: 32 -> code 32 and the property follows. */
    value = 32u;
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_CODE, false, &value, 0, 0, 0) ==
          kIOReturnSuccess);
    CHECK(piano_backlight_get_code() == 32u);
    value = xnuPropertyU32(svc, PIANO_PROP_BACKLIGHT_CODE, &found);
    CHECK(found == TRUE && value == 32u);

    /* set-power: off clears bit 6 only (0x21), on restores it (0x61). */
    value = 0u;
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_POWER, false, &value, 0, 0, 0) ==
          kIOReturnSuccess);
    CHECK(piano_backlight_is_lit() == FALSE);
    CHECK(gXnuSeRegs0[SE_GENI_TX_FIFO >> 2] == 0x21u);
    CHECK(gXnuSeRegs1[SE_GENI_TX_FIFO >> 2] == 0x21u);
    value = xnuPropertyU32(svc, PIANO_PROP_DISPLAY_POWER, &found);
    CHECK(found == TRUE && value == 0u);
    value = 1u;
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_POWER, false, &value, 0, 0, 0) ==
          kIOReturnSuccess);
    CHECK(piano_backlight_is_lit() == TRUE);
    CHECK(gXnuSeRegs0[SE_GENI_TX_FIFO >> 2] == 0x61u);
    value = xnuPropertyU32(svc, PIANO_PROP_DISPLAY_POWER, &found);
    CHECK(found == TRUE && value == 1u);

    /* OSSymbol overload drives the same path. */
    symbol = OSSymbol::withCString(PIANO_PFN_BACKLIGHT_SET_PERCENT);
    CHECK(symbol != nullptr);
    percent = 50u;
    CHECK(svc->callPlatformFunction(symbol, false, &percent, 0, 0, 0) == kIOReturnSuccess);
    symbol->release();
    CHECK(piano_backlight_get_code() == 1024u);

    /* Null argument and unknown function name. */
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_PERCENT, false, 0, 0, 0, 0) ==
          kIOReturnBadArgument);
    CHECK(svc->callPlatformFunction("piano-not-a-function", false, 0, 0, 0, 0) ==
          kIOReturnUnsupported);

    svc->stop(&provider);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_backlight_set_code(100u) == FALSE);
    CHECK(svc->callPlatformFunction(PIANO_PFN_BACKLIGHT_SET_PERCENT, false, &percent, 0, 0, 0) ==
          kIOReturnNotReady);
    svc->release();
    provider.free();
}

static void testXnuStartFailure(void)
{
    IOService provider;
    PianoBacklightService *svc;

    /* Only one SE window: start() must fail cleanly and never register. */
    xnuResetFakes(1u);
    CHECK(pianoBootArgsStoreInit("piano-backlight=1", "") == TRUE);
    {
        IODeviceMemory *mem = IODeviceMemory::withBuffer(
            gXnuSeRegs0, (IOByteCount)sizeof gXnuSeRegs0, 0x0098C000ULL);
        provider.mockAddDeviceMemory(0u, mem);
        mem->release();
    }
    svc = new PianoBacklightService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 1u); /* index 0 mapped, then released by stop() */
    CHECK(svc->mockRegistered() == false);
    CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INERT);
    CHECK(piano_backlight_get_code() == 0u);
    svc->release();
    provider.free();

    /* A sub-0x4000 window is rejected before any mapping is created. */
    xnuResetFakes(1u);
    {
        IOService smallProvider;
        UINT32 small[0x1000 / 4u] = {0};
        IODeviceMemory *mem = IODeviceMemory::withBuffer(
            small, (IOByteCount)sizeof small, 0x0098C000ULL);
        smallProvider.mockAddDeviceMemory(0u, mem);
        mem->release();
        mem = IODeviceMemory::withBuffer(
            gXnuSeRegs1, (IOByteCount)sizeof gXnuSeRegs1, 0x00880000ULL);
        smallProvider.mockAddDeviceMemory(1u, mem);
        mem->release();
        svc = new PianoBacklightService();
        CHECK(svc->init() == true);
        smallProvider.mockResetMapCount();
        CHECK(svc->start(&smallProvider) == false);
        CHECK(smallProvider.mockMapCount() == 0u);
        CHECK(svc->mockRegistered() == false);
        CHECK(piano_backlight_stage() == PIANO_DRV_STAGE_INERT);
        CHECK(gXnuSeRegs1[SE_GENI_M_IRQ_EN >> 2] == 0u);
        svc->release();
        smallProvider.free();
    }
}

int main(void)
{
    testXnuStage0();
    testXnuStage1();
    testXnuStage1WithTlmm();
    testXnuStage2();
    testXnuStage3();
    testXnuStartFailure();

    if (gFailures != 0) {
        fprintf(stderr, "backlight_xnu_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("backlight_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
