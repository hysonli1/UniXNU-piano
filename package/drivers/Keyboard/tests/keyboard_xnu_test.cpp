/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* keyboard_xnu_test.cpp — ASan/UBSan host tests for PianoKeyboardService against
 * scripts/piano/mock_xnu.
 */
#include "types.h"
#include "KeyboardDriver.h"
#include "KeyboardHwAdapter.h"
#include "KeyboardHid.h"
#include "Wn8030Protocol.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "xnu/KeyboardXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSContainers.h>
#include <cstdio>
#include <cstring>

using namespace pianokeyboard;

static UINT8  gSe6[BOARD_BUS_QUP_SE_SIZE];
static UINT8  gSe13[BOARD_BUS_QUP_SE_SIZE];
static UINT32 gFullTlmm[0x202000u / 4u];
static UINT8  gCmdDb[0x1000u];
static UINT32 gRsc[0x2000u / 4u];

static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++gChecks;                                                           \
        if (!(cond)) {                                                       \
            ++gFailures;                                                     \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                    \
    } while (0)

static void seedHardware(BOOL lidOpen, BOOL tableNormal)
{
    std::memset(gSe6, 0, sizeof(gSe6));
    std::memset(gSe13, 0, sizeof(gSe13));
    std::memset(gFullTlmm, 0, sizeof(gFullTlmm));
    std::memset(gCmdDb, 0, sizeof(gCmdDb));
    std::memset(gRsc, 0, sizeof(gRsc));

    const UINT32 baseWord = (UINT32)(BOARD_TLMM_GPIO_BASE - BOARD_TLMM_BASE) >> 2;
    gFullTlmm[baseWord + ((BOARD_PIN_HALL_LID_GPIO * BOARD_TLMM_GPIO_STRIDE + 4u) >> 2)] =
        lidOpen ? 1u : 0u;
    gFullTlmm[baseWord + ((BOARD_PIN_HALL_TABLE_GPIO * BOARD_TLMM_GPIO_STRIDE + 4u) >> 2)] =
        tableNormal ? 1u : 0u;

    putLe32(gCmdDb + 4u, QCOM_RPMH_CMD_DB_MAGIC);
    putLe16(gCmdDb + 8u, 1u);
    putLe16(gCmdDb + 12u, 0x200u);
    putLe16(gCmdDb + 14u, 2u);
    std::memcpy(gCmdDb + 144u, "ldob11", 6u);
    putLe32(gCmdDb + 144u + 16u, 0x30000u);
    std::memcpy(gCmdDb + 144u + 24u, "ldob14", 6u);
    putLe32(gCmdDb + 144u + 24u + 16u, 0x40000u);

    gRsc[0] = 0x00030000u;
    gRsc[0xCu / 4u] = (3u << 12) | (4u << 27);
}

static void addAllWindows(IOService *provider, BOOL fullTlmm)
{
    IODeviceMemory *m = nullptr;
    m = IODeviceMemory::withBuffer(gSe6, sizeof(gSe6), BOARD_BUS_SE6_I2C_BASE);
    provider->mockAddDeviceMemory(0u, m); m->release();
    m = IODeviceMemory::withBuffer(gSe13, sizeof(gSe13), BOARD_BUS_SE13_I2C_BASE);
    provider->mockAddDeviceMemory(1u, m); m->release();
    if (fullTlmm) {
        m = IODeviceMemory::withBuffer(gFullTlmm, sizeof(gFullTlmm), QCOM_SOC_TLMM_BASE);
    } else {
        const UINT32 off = (UINT32)(BOARD_TLMM_GPIO_BASE - BOARD_TLMM_BASE);
        m = IODeviceMemory::withBuffer(reinterpret_cast<UINT8 *>(gFullTlmm) + off,
                                       kHwTlmmMinSpan, BOARD_TLMM_GPIO_BASE);
    }
    provider->mockAddDeviceMemory(2u, m); m->release();
    m = IODeviceMemory::withBuffer(gCmdDb, sizeof(gCmdDb), QCOM_SOC_CMD_DB_BASE);
    provider->mockAddDeviceMemory(3u, m); m->release();
    m = IODeviceMemory::withBuffer(gRsc, sizeof(gRsc), QCOM_SOC_APPS_RSC_DRV2_BASE);
    provider->mockAddDeviceMemory(4u, m); m->release();
}

static UINT32 propU32(IORegistryEntry *entry, const char *key, BOOL *found)
{
    if (found != nullptr) {
        *found = FALSE;
    }
    OSNumber *n = OSDynamicCast(OSNumber, entry->getProperty(key));
    if (n == nullptr) {
        return 0u;
    }
    if (found != nullptr) {
        *found = TRUE;
    }
    return (UINT32)n->unsigned32BitValue();
}

static void makeAttachFrame(UINT8 attachByte, UINT8 out[kRxWireFrameBytes])
{
    UINT8 v[kWnVendor22Bytes] = {};
    v[0] = kReportIdVendor22;
    v[2] = kVendorRoute0;
    v[3] = kVendorRoute1;
    v[4] = kVendorKindAttach;
    v[5] = 4u;
    v[9] = attachByte;
    v[10] = sum8(v, 10u);
    std::memset(out, 0, kRxWireFrameBytes);
    out[2] = kFrameType39;
    std::memcpy(out + 3u, v, sizeof(v));
    finalizeWireFrame68(out);
}

/* Minimal bit-bang I2C responder backed by a fake TLMM buffer + fake RSC. */
struct XnuFakeRig {
    UINT32 tlmm[kHwTlmmMinSpan / 4u];
    UINT32 rsc[0x2000u / 4u];
    QcomBusArbiter arbiter;
    BOOL prevSda, prevScl, slaveLow, isRead;
    UINT8 shift;
    UINT32 bitIdx, state;

    void reset()
    {
        std::memset(tlmm, 0, sizeof(tlmm));
        std::memset(rsc, 0, sizeof(rsc));
        tlmm[(BOARD_PIN_HALL_LID_GPIO * BOARD_TLMM_GPIO_STRIDE + 4u) >> 2] = 1u;
        tlmm[(BOARD_PIN_HALL_TABLE_GPIO * BOARD_TLMM_GPIO_STRIDE + 4u) >> 2] = 1u;
        rsc[0] = 0x00030000u;
        rsc[0xCu / 4u] = (3u << 12) | (4u << 27);
        qcomBusArbiterReset(&arbiter);
        prevSda = TRUE; prevScl = TRUE; slaveLow = FALSE; isRead = FALSE;
        shift = 0u; bitIdx = 0u; state = 0u;
    }
    BOOL lineHigh(UINT32 gpio) const
    {
        const UINT32 cfg = tlmm[(gpio * BOARD_TLMM_GPIO_STRIDE) >> 2];
        const UINT32 io = tlmm[(gpio * BOARD_TLMM_GPIO_STRIDE + 4u) >> 2];
        return !((cfg & QCOM_TLMM_OE_BIT) != 0u && (io & QCOM_TLMM_IO_OUT) == 0u);
    }
    void tick()
    {
        const BOOL sda = lineHigh(BOARD_PIN_SE6_I2C_SDA_GPIO) && !slaveLow;
        const BOOL scl = lineHigh(BOARD_PIN_SE6_I2C_SCL_GPIO);
        if (prevScl && scl && prevSda && !sda) {
            state = 1u; shift = 0u; bitIdx = 0u; slaveLow = FALSE;
        } else if (prevScl && scl && !prevSda && sda) {
            state = 0u; slaveLow = FALSE;
        } else if (!prevScl && scl) {
            if (state == 1u || state == 2u) { shift = (UINT8)((shift << 1) | (sda ? 1u : 0u)); ++bitIdx; }
            else if (state == 5u) { state = sda ? 0u : 4u; bitIdx = 0u; }
        } else if (prevScl && !scl) {
            if (state == 1u && bitIdx == 8u) {
                isRead = ((shift & 1u) != 0u);
                slaveLow = ((shift >> 1) == kI2cAddr);
                state = slaveLow ? 3u : 0u;
            } else if (state == 2u && bitIdx == 8u) {
                slaveLow = TRUE; state = 3u;
            } else if (state == 3u) {
                if (!isRead) { slaveLow = FALSE; state = 2u; shift = 0u; bitIdx = 0u; }
                else { state = 4u; slaveLow = (((kBootId >> 7) & 1u) == 0u); bitIdx = 1u; }
            } else if (state == 4u) {
                if (bitIdx < 8u) { slaveLow = (((kBootId >> (7u - bitIdx)) & 1u) == 0u); ++bitIdx; }
                else { slaveLow = FALSE; state = 5u; }
            }
        }
        prevSda = lineHigh(BOARD_PIN_SE6_I2C_SDA_GPIO) && !slaveLow;
        prevScl = scl;
    }
};

static UINT32 xrTlmmRd(VOID *ctx, UINT32 off)
{
    XnuFakeRig *r = static_cast<XnuFakeRig *>(ctx);
    UINT32 val = (off + 4u <= sizeof(r->tlmm)) ? r->tlmm[off >> 2] : 0u;
    if ((off & 0xFFCu) == QCOM_TLMM_REG_IO) {
        const UINT32 g = off / BOARD_TLMM_GPIO_STRIDE;
        if (g == BOARD_PIN_SE6_I2C_SDA_GPIO) {
            val = (val & ~1u) | ((r->lineHigh(g) && !r->slaveLow) ? 1u : 0u);
        } else if (g == BOARD_PIN_SE6_I2C_SCL_GPIO) {
            val = (val & ~1u) | (r->lineHigh(g) ? 1u : 0u);
        }
    }
    return val;
}
static VOID xrTlmmWr(VOID *ctx, UINT32 off, UINT32 val)
{
    XnuFakeRig *r = static_cast<XnuFakeRig *>(ctx);
    if (off + 4u <= sizeof(r->tlmm)) {
        r->tlmm[off >> 2] = val;
    }
    const UINT32 g = off / BOARD_TLMM_GPIO_STRIDE;
    if (g == BOARD_PIN_SE6_I2C_SDA_GPIO || g == BOARD_PIN_SE6_I2C_SCL_GPIO) {
        r->tick();
    }
}
static UINT32 xrRscRd(VOID *ctx, UINT32 off)
{
    XnuFakeRig *r = static_cast<XnuFakeRig *>(ctx);
    return (off + 4u <= sizeof(r->rsc)) ? r->rsc[off >> 2] : 0u;
}
static VOID xrRscWr(VOID *ctx, UINT32 off, UINT32 val)
{
    XnuFakeRig *r = static_cast<XnuFakeRig *>(ctx);
    if (off + 4u > sizeof(r->rsc)) {
        return;
    }
    const UINT32 tcs0 = QCOM_SOC_APPS_RSC_TCS_OFFSET;
    if (off >= tcs0 && ((off - tcs0) % QCOM_SOC_APPS_RSC_TCS_DISTANCE) == 0x24u) {
        const UINT32 slot = (off - tcs0) / QCOM_SOC_APPS_RSC_TCS_DISTANCE;
        const UINT32 base = tcs0 + slot * QCOM_SOC_APPS_RSC_TCS_DISTANCE;
        if ((val & QCOM_RPMH_TCS_AMC_TRIGGER) != 0u) {
            r->rsc[(base + 0x28u) >> 2] = 1u;
            const UINT32 en = r->rsc[(base + 0x2Cu) >> 2];
            for (UINT32 i = 0u; i < 4u; ++i) {
                if ((en & (1u << i)) != 0u) {
                    r->rsc[(base + 0x40u + i * 24u) >> 2] = 0x00010100u;
                }
            }
        } else if (val == 0u) {
            r->rsc[(base + 0x28u) >> 2] = 0u;
        }
    }
    r->rsc[off >> 2] = val;
}

static void testXnuStage0(void)
{
    IOService provider;
    seedHardware(TRUE, TRUE);
    addAllWindows(&provider, TRUE);
    bootArgsStoreReset();

    PianoKeyboardService *svc = new PianoKeyboardService();
    CHECK(svc->init() == true);
    SInt32 score = 999;
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    svc->release();
    provider.free();
}

static void testXnuStage1(void)
{
    /* Full TLMM controller window (0x0F000000, shifted by 0x100000). */
    IOService provider;
    seedHardware(TRUE, TRUE);
    addAllWindows(&provider, TRUE);
    CHECK(bootArgsStoreInit("piano-kb=1", ""));

    PianoKeyboardService *svc = new PianoKeyboardService();
    CHECK(svc->init() == true);
    SInt32 score = 0;
    CHECK(svc->probe(&provider, &score) == svc && score == 1000);
    CHECK(svc->start(&provider) == true);
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->hwAdapter()->tlmmWriteCount() == 0u);
    CHECK(svc->hwAdapter()->rpmhWriteCount() == 0u);

    BOOL found = FALSE;
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_STAGE, &found) == (UINT32)DRV_STAGE_SURVEY && found);
    CHECK(propU32(svc, CROSS_PROP_KEYBOARD_HALL, &found) == 1u && found);
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_TABLE_HALL, &found) == 1u && found);
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_SUPPRESSED, &found) == 0u && found);
    CHECK(propU32(svc, "VendorID", &found) == kHidVendorId && found);
    CHECK(propU32(svc, "ProductID", &found) == kHidProductId && found);
    CHECK(OSDynamicCast(OSData, svc->getProperty(PIANO_PROP_KEYBOARD_HID_DESC_KB)) != nullptr);
    CHECK(OSDynamicCast(OSData, svc->getProperty(PIANO_PROP_KEYBOARD_HID_DESC_CONSUMER)) != nullptr);
    CHECK(OSDynamicCast(OSData, svc->getProperty(PIANO_PROP_KEYBOARD_HID_DESC_TOUCHPAD)) != nullptr);

    svc->stop(&provider);
    CHECK(piano_keyboard_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();

    /* GPIO-only TLMM window with lid closed & table folded. */
    IOService p2;
    seedHardware(FALSE, FALSE);
    addAllWindows(&p2, FALSE);
    svc = new PianoKeyboardService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&p2) == true);
    CHECK(propU32(svc, CROSS_PROP_KEYBOARD_HALL, &found) == 0u && found);
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_TABLE_HALL, &found) == 0u && found);
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_SUPPRESSED, &found) == 1u && found);
    svc->stop(&p2);
    svc->release();
    p2.free();
}

static void testXnuStage2And3(void)
{
    static XnuFakeRig rig;
    rig.reset();
    seedHardware(TRUE, TRUE);

    IOService provider;
    addAllWindows(&provider, TRUE);
    HwAdapterIo io = {};
    io.tlmm = { &rig, xrTlmmRd, xrTlmmWr, 0 };
    io.tlmmSize = sizeof(rig.tlmm);
    io.cmdDb = gCmdDb;
    io.cmdDbSize = sizeof(gCmdDb);
    io.rsc = { &rig, xrRscRd, xrRscWr, 0 };
    io.rscSize = sizeof(rig.rsc);
    io.arbiter = &rig.arbiter;
    io.skipBootDelays = TRUE;

    /* Stage 2: probe succeeds, Stage 3 PFNs refused with kIOReturnNotReady. */
    CHECK(bootArgsStoreInit("piano-kb=2", ""));
    PianoKeyboardService *svc = new PianoKeyboardService();
    CHECK(svc->init() == true);
    svc->setRegisterIo(&io);
    CHECK(svc->start(&provider) == true);
    CHECK(piano_keyboard_stage() == DRV_STAGE_INIT);
    UINT32 val = 50u;
    CHECK(svc->callPlatformFunction(PIANO_PFN_KEYBOARD_SET_BACKLIGHT, false, &val, 0, 0, 0) ==
          kIOReturnNotReady);
    svc->stop(&provider);
    svc->release();

    /* Stage 3: handleFrame, pollOnce, hall suppression, sleep, PFNs. */
    rig.reset();
    CHECK(bootArgsStoreInit("piano-kb=3 piano-kb-bl-timeout=5", ""));
    svc = new PianoKeyboardService();
    CHECK(svc->init() == true);
    svc->setRegisterIo(&io);
    CHECK(svc->start(&provider) == true);
    CHECK(piano_keyboard_stage() == DRV_STAGE_ACTIVE);

    UINT8 wire[kRxWireFrameBytes] = {};
    makeAttachFrame(0x23u, wire);
    CHECK(svc->handleFrame(wire, kRxWireFrameBytes, 1000u) == TRUE);
    BOOL found = FALSE;
    CHECK(propU32(svc, CROSS_PROP_KEYBOARD_ATTACHED, &found) == 1u && found);

    UINT8 key[kWnKeyboardBytes] = { kReportIdKeyboard, 0x02u, 0u, 0x05u, 0, 0, 0, 0, 0 };
    std::memset(wire, 0, sizeof(wire));
    wire[2] = kFrameType4A;
    std::memcpy(wire + 3u, key, sizeof(key));
    finalizeWireFrame68(wire);
    CHECK(svc->handleFrame(wire, kRxWireFrameBytes, 1200u) == TRUE);
    UINT8 rep9[9] = {}, rep8[8] = {};
    CHECK(svc->latestKeyboardReport(rep9, rep8) && rep9[3] == 0x05u && rep8[2] == 0x05u);

    /* PFNs (char* and OSSymbol*). */
    val = 70u;
    CHECK(svc->callPlatformFunction(PIANO_PFN_KEYBOARD_SET_BACKLIGHT, false, &val, 0, 0, 0) ==
          kIOReturnSuccess);
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_BACKLIGHT, &found) == 70u && found);

    OSSymbol *capsSym = OSSymbol::withCString(PIANO_PFN_KEYBOARD_SET_CAPS_LED);
    val = 1u;
    CHECK(svc->callPlatformFunction(capsSym, false, &val, 0, 0, 0) == kIOReturnSuccess);
    capsSym->release();
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_CAPS_LED, &found) == 1u && found);

    CHECK(svc->callPlatformFunction(PIANO_PFN_KEYBOARD_SET_SLEEP, false, nullptr, 0, 0, 0) ==
          kIOReturnBadArgument);
    CHECK(svc->callPlatformFunction("piano-unknown-pfn", false, &val, 0, 0, 0) ==
          kIOReturnUnsupported);

    /* Sleep state via wrapper method. */
    CHECK(svc->setSleepState(TRUE, 2000u) == TRUE);
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_SLEEPING, &found) == 1u && found);
    CHECK(svc->setSleepState(FALSE, 2500u) == TRUE);
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_SLEEPING, &found) == 0u && found);

    /* Hall suppression through pollOnce. */
    rig.tlmm[(BOARD_PIN_HALL_LID_GPIO * BOARD_TLMM_GPIO_STRIDE + 4u) >> 2] = 0u;
    CHECK(svc->pollOnce(3000u) == TRUE);
    CHECK(propU32(svc, CROSS_PROP_KEYBOARD_HALL, &found) == 0u && found);
    CHECK(propU32(svc, PIANO_PROP_KEYBOARD_SUPPRESSED, &found) == 1u && found);

    svc->stop(&provider);
    CHECK(svc->callPlatformFunction(PIANO_PFN_KEYBOARD_SET_BACKLIGHT, false, &val, 0, 0, 0) ==
          kIOReturnNotReady);
    svc->release();
    provider.free();
}

static void testXnuStartFailure(void)
{
    IOService provider;
    seedHardware(TRUE, TRUE);
    CHECK(bootArgsStoreInit("piano-kb=1", ""));

    /* Missing SE13 window -> start() fails cleanly, never registers. */
    IODeviceMemory *m = IODeviceMemory::withBuffer(gSe6, sizeof(gSe6), BOARD_BUS_SE6_I2C_BASE);
    provider.mockAddDeviceMemory(0u, m); m->release();
    PianoKeyboardService *svc = new PianoKeyboardService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == false);
    CHECK(svc->mockRegistered() == false);
    CHECK(piano_keyboard_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();

    /* Undersized TLMM window -> fails without registering. */
    IOService p2;
    UINT8 tinyTlmm[0x1000] = {};
    m = IODeviceMemory::withBuffer(gSe6, sizeof(gSe6), BOARD_BUS_SE6_I2C_BASE);
    p2.mockAddDeviceMemory(0u, m); m->release();
    m = IODeviceMemory::withBuffer(gSe13, sizeof(gSe13), BOARD_BUS_SE13_I2C_BASE);
    p2.mockAddDeviceMemory(1u, m); m->release();
    m = IODeviceMemory::withBuffer(tinyTlmm, sizeof(tinyTlmm), BOARD_TLMM_GPIO_BASE);
    p2.mockAddDeviceMemory(2u, m); m->release();
    svc = new PianoKeyboardService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&p2) == false);
    CHECK(svc->mockRegistered() == false);
    svc->release();
    p2.free();
}

int main(void)
{
    testXnuStage0();
    testXnuStage1();
    testXnuStage2And3();
    testXnuStartFailure();

    if (gFailures != 0) {
        std::fprintf(stderr, "keyboard_xnu_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    std::printf("keyboard_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
