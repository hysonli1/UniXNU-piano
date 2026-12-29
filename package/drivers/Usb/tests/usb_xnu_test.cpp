/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* usb_xnu_test.cpp — host ASan/UBSan test for xnu/UsbXnu.cpp against scripts/piano/mock_xnu.
 *
 * Verifies:
 *   - Stage 0 probe() returns nullptr / direct start() refuses, both with 0 maps;
 *   - Stage 1 maps exactly the 8 survey windows, is read-only (window contents unchanged
 *     outside the SPMI observer command register), publishes truthful properties;
 *   - Stage 1 refuses a missing window or the 0x3000-sized QMP window (DP PHY needs 0x4000)
 *     without mapping anything;
 *   - Stage 2 adds EUSB2/SMMU/SPMI CHNLS (11 maps), arms the 250 ms poll timer, mockFire()
 *     re-arms it, SMMU guard property is published; undersized EUSB2 fails pre-validation;
 *   - Stage 3 start, both callPlatformFunction overloads (const char * and OSSymbol *) for
 *     CROSS_PFN_USBC_SNAPSHOT, CROSS_PFN_ADSP_PORT_EVENT and CROSS_PFN_USB_HANDOFF (QUERY /
 *     ACQUIRE / RELEASE), argument validation, unknown-PFN delegation to IOService;
 *   - handoff disabled (locked) refuses ACQUIRE with kIOReturnNotPermitted;
 *   - stop()/free() clean release (timer gone, driver inert, maps released, pollNow false).
 */
#include "types.h"
#include "UsbDriver.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "AdspContract.h"
#include "xnu/UsbXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSContainers.h>
#include <stdio.h>
#include <string.h>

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

/* ---- raw nub windows (same sizes as the Bootstrap piano-usb nub) ------------------------- */
static UINT8 gDwc3[0x100000];
static UINT8 gEusb2[0x1000];
static UINT8 gQmp[0x4000];
static UINT8 gGcc[0x1F4200];
static UINT8 gTcsr[0x4000];
static UINT8 gSmmu[0x100000];
static UINT8 gTlmm[0x1000000];
static UINT8 gSe3[0x4000];
static UINT8 gSpmiCore[0x3000];
static UINT8 gSpmiCnfg[0x4000];
static UINT8 gSpmiObs[0x80000];
static UINT8 gSpmiChnls[0x400000];

static UINT32 *RegPtr(UINT8 *buf, UINT32 off)
{
    return (UINT32 *)(VOID *)(buf + off);
}

static UINT32 SumBuf(const UINT8 *buf, UINTN len)
{
    UINT32 s = 2166136261u;
    for (UINTN i = 0u; i < len; ++i) {
        s ^= buf[i];
        s *= 16777619u;
    }
    return s;
}

static void SeedWindows(void)
{
    memset(gDwc3, 0, sizeof(gDwc3));
    memset(gEusb2, 0, sizeof(gEusb2));
    memset(gQmp, 0, sizeof(gQmp));
    memset(gGcc, 0, sizeof(gGcc));
    memset(gTcsr, 0, sizeof(gTcsr));
    memset(gSmmu, 0, sizeof(gSmmu));
    memset(gTlmm, 0, sizeof(gTlmm));
    memset(gSe3, 0, sizeof(gSe3));
    memset(gSpmiCore, 0, sizeof(gSpmiCore));
    memset(gSpmiCnfg, 0, sizeof(gSpmiCnfg));
    memset(gSpmiObs, 0, sizeof(gSpmiObs));
    memset(gSpmiChnls, 0, sizeof(gSpmiChnls));

    /* GCC: USB30 GDSC on, all branches running, PHY GDSC on. */
    *RegPtr(gGcc, USB_GCC_USB30_GDSC) = 0x80000000u;
    *RegPtr(gGcc, USB_GCC_MASTER_CLK) = 0x1u;
    *RegPtr(gGcc, USB_GCC_SLEEP_CLK) = 0x1u;
    *RegPtr(gGcc, USB_GCC_MOCK_UTMI_CLK) = 0x1u;
    *RegPtr(gGcc, USB_GCC_PHY_AUX_CLK) = 0x1u;
    *RegPtr(gGcc, USB_GCC_PHY_COM_AUX_CLK) = 0x1u;
    *RegPtr(gGcc, USB_GCC_PHY_PIPE_CLK) = 0x1u;
    *RegPtr(gGcc, USB_GCC_CFG_NOC_AXI_CLK) = 0x1u;
    *RegPtr(gGcc, USB_GCC_AGGRE_AXI_CLK) = 0x1u;
    *RegPtr(gGcc, USB_GCC_PHY_GDSC) = 0x80000000u;
    *RegPtr(gTcsr, USB_TCSR_USB2_CLKREF_OFF) = 0x1u;
    *RegPtr(gTcsr, USB_TCSR_USB3_CLKREF_OFF) = 0x1u;

    /* DWC3 core + xHCI capability registers. */
    *RegPtr(gDwc3, USB_DWC3_GSNPSID) = 0x5533D93Cu;
    *RegPtr(gDwc3, USB_DWC3_GCTL) =
        USB_DWC3_GCTL_PRTCAP(USB_DWC3_ROLE_DEVICE);
    *RegPtr(gDwc3, USB_DWC3_GVERSION) = 0x3139302Au;
    *RegPtr(gDwc3, USB_DWC3_GHWPARAMS0) = 64u << 8;
    *RegPtr(gDwc3, USB_DWC3_GHWPARAMS7) = 0x800u;
    *RegPtr(gDwc3, USB_DWC3_GTXFIFOSIZ0) = 0x40u;
    *RegPtr(gDwc3, USB_DWC3_DSTS) = USB_DWC3_DSTS_DEVCTRLHLT;
    *RegPtr(gDwc3, 0x00u) = 0x80u; /* CAPLENGTH 0x80 (byte), high bits reserved */
    *RegPtr(gDwc3, 0x04u) = (4u << 24) | 16u; /* 4 ports, 16 slots */
    *RegPtr(gDwc3, 0x08u) = 0u; /* no scratchpads */
    *RegPtr(gDwc3, 0x10u) = 1u; /* AC64 */
    *RegPtr(gDwc3, 0x14u) = 0x2000u;
    *RegPtr(gDwc3, 0x18u) = 0x1000u;
    *RegPtr(gDwc3, 0x80u + 0x08u) = 1u; /* PAGESIZE */

    /* Apps SMMU: 16 SMRs, 4 CBs, 2 table pages, 36-bit IAS, 4K pages. */
    *RegPtr(gSmmu, 0x20u) = 0x40000010u;
    *RegPtr(gSmmu, 0x24u) = 0x00000004u;
    *RegPtr(gSmmu, 0x28u) = 0x00001001u;

    /* TLMM GPIO 61 low (normal orientation). */
    *RegPtr(gTlmm, usbGpioCfgOffset(USB_ORIENTATION_GPIO)) = 0u;
    *RegPtr(gTlmm, usbGpioIoOffset(USB_ORIENTATION_GPIO)) = 0u;

    /* SPMI0 core: v7, 5 APIDs (REVID, charger, repeater, PMK, Type-C). The raw SPMI
     * observer channel has no responder here, so the survey reports those reads absent;
     * the observer command stores are the only memory stores stage 1 makes. */
    *RegPtr(gSpmiCore, 0x0000u) = 0x70000000u;
    *RegPtr(gSpmiCore, 0x0004u) = 5u;
    *RegPtr(gSpmiCore, 0x2000u + 0u) = (0x701u << 8) | 1u;
    *RegPtr(gSpmiCore, 0x2000u + 4u) = (0x716u << 8) | 1u;
    *RegPtr(gSpmiCore, 0x2000u + 8u) = (0x7FDu << 8) | 1u;
    *RegPtr(gSpmiCore, 0x2000u + 12u) = (0x061u << 8) | 1u;
    *RegPtr(gSpmiCore, 0x2000u + 16u) = (0x71Cu << 8) | 1u;
}

static void AddWindow(IOService *provider, UINT32 index, UINT8 *buf, UINT32 len)
{
    IODeviceMemory *mem = IODeviceMemory::withBuffer(buf, len);
    provider->mockAddDeviceMemory(index, mem);
    mem->release();
}

static void AddAllWindows(IOService *provider, int skipIndex, UINT32 skipLength)
{
    AddWindow(provider, USB_WIN_DWC3, gDwc3,
              (skipIndex == (int)USB_WIN_DWC3) ? skipLength : sizeof(gDwc3));
    AddWindow(provider, USB_WIN_EUSB2, gEusb2,
              (skipIndex == (int)USB_WIN_EUSB2) ? skipLength : sizeof(gEusb2));
    AddWindow(provider, USB_WIN_QMP, gQmp,
              (skipIndex == (int)USB_WIN_QMP) ? skipLength : sizeof(gQmp));
    AddWindow(provider, USB_WIN_GCC, gGcc,
              (skipIndex == (int)USB_WIN_GCC) ? skipLength : sizeof(gGcc));
    AddWindow(provider, USB_WIN_TCSR, gTcsr,
              (skipIndex == (int)USB_WIN_TCSR) ? skipLength : sizeof(gTcsr));
    AddWindow(provider, USB_WIN_SMMU, gSmmu,
              (skipIndex == (int)USB_WIN_SMMU) ? skipLength : sizeof(gSmmu));
    AddWindow(provider, USB_WIN_TLMM, gTlmm,
              (skipIndex == (int)USB_WIN_TLMM) ? skipLength : sizeof(gTlmm));
    AddWindow(provider, USB_WIN_SE3, gSe3,
              (skipIndex == (int)USB_WIN_SE3) ? skipLength : sizeof(gSe3));
    AddWindow(provider, USB_WIN_SPMI_CORE, gSpmiCore,
              (skipIndex == (int)USB_WIN_SPMI_CORE) ? skipLength : sizeof(gSpmiCore));
    AddWindow(provider, USB_WIN_SPMI_CNFG, gSpmiCnfg,
              (skipIndex == (int)USB_WIN_SPMI_CNFG) ? skipLength : sizeof(gSpmiCnfg));
    AddWindow(provider, USB_WIN_SPMI_OBS, gSpmiObs,
              (skipIndex == (int)USB_WIN_SPMI_OBS) ? skipLength : sizeof(gSpmiObs));
    AddWindow(provider, USB_WIN_SPMI_CHNLS, gSpmiChnls,
              (skipIndex == (int)USB_WIN_SPMI_CHNLS) ? skipLength : sizeof(gSpmiChnls));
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

static void TestStage0(void)
{
    IOService provider;
    UsbService *svc;
    SInt32 score = 0;

    SeedWindows();
    bootArgsStoreReset();
    AddAllWindows(&provider, -1, 0u);
    svc = new UsbService();
    CHECK(svc != nullptr && svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(svc->pollNow() == false);
    svc->release();
    provider.free();
}

static void TestStage1(void)
{
    IOService provider;
    UsbService *svc;
    SInt32 score = 0;
    BOOL found = FALSE;
    const UINT32 sumDwc3 = SumBuf(gDwc3, sizeof(gDwc3));
    const UINT32 sumGcc = SumBuf(gGcc, sizeof(gGcc));
    const UINT32 sumTcsr = SumBuf(gTcsr, sizeof(gTcsr));
    const UINT32 sumQmp = SumBuf(gQmp, sizeof(gQmp));
    const UINT32 sumSmmu = SumBuf(gSmmu, sizeof(gSmmu));
    const UINT32 sumTlmm = SumBuf(gTlmm, sizeof(gTlmm));
    const UINT32 sumCore = SumBuf(gSpmiCore, sizeof(gSpmiCore));
    const UINT32 sumCnfg = SumBuf(gSpmiCnfg, sizeof(gSpmiCnfg));
    const UINT32 sumChnls = SumBuf(gSpmiChnls, sizeof(gSpmiChnls));
    const UINT32 sumSe3 = SumBuf(gSe3, sizeof(gSe3));

    SeedWindows();
    CHECK(bootArgsStoreInit("piano-usb=1", "") == TRUE);
    AddAllWindows(&provider, -1, 0u);
    svc = new UsbService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == svc && score == 1000);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 8u); /* survey windows only */
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->pollTimer() == nullptr);   /* stage 1 has no timer */

    CHECK(propU32(svc, "UsbStage", &found) == 1u && found);
    CHECK(propU32(svc, "UsbDwc3Known", &found) == 1u && found);
    CHECK(propU32(svc, "UsbRole", &found) == 0u && found);
    CHECK(propU32(svc, "UsbOrientation", &found) == 1u && found);
    CHECK(propU32(svc, "UsbLoanState", &found) == 0u && found);
    CHECK(propU32(svc, "UsbLoanPinned", &found) == 0u && found);
    CHECK(propU32(svc, "UsbProbeOk", &found) == 1u && found);

    /* Read-only: no MMIO store outside the SPMI observer command register. */
    CHECK(SumBuf(gDwc3, sizeof(gDwc3)) == sumDwc3);
    CHECK(SumBuf(gGcc, sizeof(gGcc)) == sumGcc);
    CHECK(SumBuf(gTcsr, sizeof(gTcsr)) == sumTcsr);
    CHECK(SumBuf(gQmp, sizeof(gQmp)) == sumQmp);
    CHECK(SumBuf(gSmmu, sizeof(gSmmu)) == sumSmmu);
    CHECK(SumBuf(gTlmm, sizeof(gTlmm)) == sumTlmm);
    CHECK(SumBuf(gSpmiCore, sizeof(gSpmiCore)) == sumCore);
    CHECK(SumBuf(gSpmiCnfg, sizeof(gSpmiCnfg)) == sumCnfg);
    CHECK(SumBuf(gSpmiChnls, sizeof(gSpmiChnls)) == sumChnls);
    CHECK(SumBuf(gSe3, sizeof(gSe3)) == sumSe3);

    CHECK(svc->pollNow() == true);
    CHECK(propU32(svc, "UsbStage", &found) == 1u && found);
    CHECK(SumBuf(gDwc3, sizeof(gDwc3)) == sumDwc3); /* still read-only after a poll */

    svc->stop(&provider);
    CHECK(svc->pollNow() == false);
    svc->release();
    provider.free();
}

static void TestStage1RejectsInvalidWindows(void)
{
    IOService provider;
    UsbService *svc;

    /* Missing DWC3 window -> refuse before mapping anything. */
    SeedWindows();
    CHECK(bootArgsStoreInit("piano-usb=1", "") == TRUE);
    AddAllWindows(&provider, (int)USB_WIN_DWC3, 0x0u);
    provider.mockResetMapCount();
    svc = new UsbService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    svc->release();
    provider.free();

    /* QMP at the old 0x3000 size is refused: the DP PHY needs 0x4000. */
    SeedWindows();
    CHECK(bootArgsStoreInit("piano-usb=1", "") == TRUE);
    AddAllWindows(&provider, (int)USB_WIN_QMP, 0x3000u);
    provider.mockResetMapCount();
    svc = new UsbService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    svc->release();
    provider.free();
}

static void TestStage2(void)
{
    IOService provider;
    UsbService *svc;
    BOOL found = FALSE;

    SeedWindows();
    CHECK(bootArgsStoreInit("piano-usb=2", "") == TRUE);
    AddAllWindows(&provider, -1, 0u);
    svc = new UsbService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 11u); /* 8 survey + EUSB2 + SMMU + SPMI CHNLS */
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->pollTimer() != nullptr);
    CHECK(svc->pollTimer()->mockIsArmed());
    CHECK(svc->pollTimer()->mockTimeoutUs() ==
          (UInt64)UsbService::kPollIntervalMs * 1000ULL);
    CHECK(propU32(svc, "UsbStage", &found) == 2u && found);
    CHECK(propU32(svc, "UsbSmmuOk", &found) == 1u && found);
    CHECK(propU32(svc, "UsbLoanState", &found) == 0u && found); /* locked */
    CHECK(propU32(svc, "UsbLoanPinned", &found) == 0u && found);

    /* Raw host windows cannot model the self-clearing GCTL.CORESOFTRESET bit, so the
     * Stage 2 device init ends in a recorded failure; poll executes and stays in stage 2. */
    (void)svc->pollNow();
    CHECK(propU32(svc, "UsbStage", &found) == 2u && found);
    CHECK(svc->pollTimer()->mockFire() == true);
    CHECK(svc->pollTimer()->mockFireCount() == 1u);
    CHECK(svc->pollTimer()->mockIsArmed()); /* timer re-arms itself */
    CHECK(svc->pollTimer()->mockTimeoutUs() ==
          (UInt64)UsbService::kPollIntervalMs * 1000ULL);

    svc->stop(&provider);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(svc->pollNow() == false);
    svc->release();
    provider.free();
}

static void TestStage2RejectsShortEusb2(void)
{
    IOService provider;
    UsbService *svc;

    SeedWindows();
    CHECK(bootArgsStoreInit("piano-usb=2", "") == TRUE);
    AddAllWindows(&provider, (int)USB_WIN_EUSB2, 0x800u);
    provider.mockResetMapCount();
    svc = new UsbService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(svc->pollTimer() == nullptr);
    svc->release();
    provider.free();
}

static void TestStage3PlatformFunctions(void)
{
    IOService provider;
    UsbService *svc;
    BOOL found = FALSE;
    UsbcConnectorSnapshot snap;
    UsbcPortEvent ev;
    UsbHandoffRequest req;
    UsbLoanStatus loan;
    OSSymbol *sym;

    SeedWindows();
    CHECK(bootArgsStoreInit("piano-usb=3 piano-usb-mode=2 piano-usb-handoff=1", "") == TRUE);
    AddAllWindows(&provider, -1, 0u);
    svc = new UsbService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 11u);
    CHECK(svc->pollTimer() != nullptr && svc->pollTimer()->mockIsArmed());
    CHECK(propU32(svc, "UsbStage", &found) == 3u && found);
    CHECK(propU32(svc, "UsbDwc3Known", &found) == 1u && found);
    CHECK(propU32(svc, "UsbRole", &found) == 1u && found);      /* device */
    CHECK(propU32(svc, "UsbOrientation", &found) == 1u && found);
    CHECK(propU32(svc, "UsbLoanState", &found) == 1u && found); /* available */
    CHECK(propU32(svc, "UsbLoanPinned", &found) == 0u && found);

    /* A snapshot that says "device role" does not trigger a host loan. */
    memset(&snap, 0, sizeof(snap));
    snap.valid = TRUE;
    snap.connectorId = 0u;
    snap.connected = TRUE;
    snap.role = USBC_ROLE_DEVICE;
    snap.orientation = USBC_ORIENT_NORMAL;
    snap.updatedContinuousUs = 0u; /* stamped at receipt */
    snap.generation = 3u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_USBC_SNAPSHOT, false, &snap, nullptr, nullptr,
                                    nullptr) == kIOReturnSuccess);
    (void)svc->pollNow(); /* raw windows: no hardware reset model; stage stays ACTIVE */
    CHECK(propU32(svc, "UsbStage", &found) == 3u && found);
    CHECK(propU32(svc, "UsbLoanState", &found) == 1u && found);
    CHECK(propU32(svc, "UsbLoanPinned", &found) == 0u && found);
    CHECK(propU32(svc, "UsbRole", &found) == 1u && found);

    /* Port event (USB-only mux) is accepted. */
    memset(&ev, 0, sizeof(ev));
    ev.connectorId = 0u;
    ev.orientation = USBC_ORIENT_NORMAL;
    ev.muxMode = USBC_MUX_USB_ONLY;
    ev.generation = 3u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_ADSP_PORT_EVENT, false, &ev, nullptr, nullptr,
                                    nullptr) == kIOReturnSuccess);
    CHECK(propU32(svc, "UsbLoanState", &found) == 1u && found);

    /* HANDOFF QUERY fills the loan status struct. */
    memset(&req, 0, sizeof(req));
    req.version = USB_HANDOFF_VERSION;
    req.action = USB_HANDOFF_QUERY;
    memset(&loan, 0, sizeof(loan));
    CHECK(svc->callPlatformFunction(CROSS_PFN_USB_HANDOFF, false, &req, &loan, nullptr,
                                    nullptr) == kIOReturnSuccess);
    CHECK(loan.mode == 2u && loan.handoffAllowed && loan.state == USB_LOAN_DEVICE);
    CHECK(loan.pinned == FALSE && loan.loansStarted == 0u);

    /* A fresh snapshot that explicitly says "device" vetoes a manual host acquire. */
    req.action = USB_HANDOFF_ACQUIRE;
    req.budgetMs = 1000u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_USB_HANDOFF, false, &req, nullptr, nullptr,
                                    nullptr) == kIOReturnNotPermitted);
    /* RELEASE is always accepted (no host loan is active). */
    req.action = USB_HANDOFF_RELEASE;
    CHECK(svc->callPlatformFunction(CROSS_PFN_USB_HANDOFF, false, &req, nullptr, nullptr,
                                    nullptr) == kIOReturnSuccess);

    /* Argument validation. */
    CHECK(svc->callPlatformFunction(CROSS_PFN_USBC_SNAPSHOT, false, nullptr, nullptr,
                                    nullptr, nullptr) == kIOReturnBadArgument);
    CHECK(svc->callPlatformFunction(CROSS_PFN_ADSP_PORT_EVENT, false, nullptr, nullptr,
                                    nullptr, nullptr) == kIOReturnBadArgument);
    CHECK(svc->callPlatformFunction(CROSS_PFN_USB_HANDOFF, false, nullptr, nullptr,
                                    nullptr, nullptr) == kIOReturnBadArgument);
    req.action = USB_HANDOFF_QUERY;
    req.version = 99u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_USB_HANDOFF, false, &req, nullptr, nullptr,
                                    nullptr) == kIOReturnBadArgument);
    req.version = USB_HANDOFF_VERSION;
    req.action = 99u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_USB_HANDOFF, false, &req, nullptr, nullptr,
                                    nullptr) == kIOReturnBadArgument);
    /* Unknown platform functions are delegated to IOService (unsupported here). */
    CHECK(svc->callPlatformFunction("piano-no-such-pfn", false, nullptr, nullptr, nullptr,
                                    nullptr) == kIOReturnUnsupported);

    /* OSSymbol* overloads route to the same handlers, and an OSSymbol unknown name
     * delegates too. */
    sym = OSSymbol::withCString(CROSS_PFN_USBC_SNAPSHOT);
    CHECK(sym != nullptr);
    CHECK(svc->callPlatformFunction(sym, false, &snap, nullptr, nullptr, nullptr) ==
          kIOReturnSuccess);
    sym->release();
    sym = OSSymbol::withCString(CROSS_PFN_ADSP_PORT_EVENT);
    CHECK(sym != nullptr);
    CHECK(svc->callPlatformFunction(sym, false, &ev, nullptr, nullptr, nullptr) ==
          kIOReturnSuccess);
    sym->release();
    sym = OSSymbol::withCString(CROSS_PFN_USB_HANDOFF);
    CHECK(sym != nullptr);
    req.action = USB_HANDOFF_QUERY;
    memset(&loan, 0, sizeof(loan));
    CHECK(svc->callPlatformFunction(sym, false, &req, &loan, nullptr, nullptr) ==
          kIOReturnSuccess);
    CHECK(loan.state == USB_LOAN_DEVICE && loan.mode == 2u);
    sym->release();
    sym = OSSymbol::withCString("piano-no-such-pfn");
    CHECK(sym != nullptr);
    CHECK(svc->callPlatformFunction(sym, false, nullptr, nullptr, nullptr, nullptr) ==
          kIOReturnUnsupported);
    sym->release();
    CHECK(svc->callPlatformFunction((const OSSymbol *)nullptr, false, nullptr, nullptr,
                                    nullptr, nullptr) == kIOReturnBadArgument);

    /* Invalid (observer lost) snapshot is stored, but no loan starts without a witness. */
    snap.valid = FALSE;
    CHECK(svc->callPlatformFunction(CROSS_PFN_USBC_SNAPSHOT, false, &snap, nullptr, nullptr,
                                    nullptr) == kIOReturnSuccess);
    (void)svc->pollNow();
    CHECK(propU32(svc, "UsbStage", &found) == 3u && found);
    CHECK(propU32(svc, "UsbLoanState", &found) == 1u && found);
    CHECK(propU32(svc, "UsbLoanPinned", &found) == 0u && found);

    svc->stop(&provider);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(svc->pollNow() == false);
    svc->release();
    provider.free();
}

static void TestStage3Locked(void)
{
    IOService provider;
    UsbService *svc;
    UsbHandoffRequest req;
    UsbLoanStatus loan;
    BOOL found = FALSE;
    UsbcConnectorSnapshot snap;
    UsbcPortEvent ev;

    SeedWindows();
    /* Mode 2 but handoff param defaults to 0: the controller stays locked to device. */
    CHECK(bootArgsStoreInit("piano-usb=3 piano-usb-mode=2", "") == TRUE);
    AddAllWindows(&provider, -1, 0u);
    svc = new UsbService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 11u);
    CHECK(propU32(svc, "UsbLoanState", &found) == 0u && found); /* locked */
    CHECK(propU32(svc, "UsbRole", &found) == 1u && found);      /* device */

    memset(&req, 0, sizeof(req));
    req.version = USB_HANDOFF_VERSION;
    req.action = USB_HANDOFF_ACQUIRE;
    req.budgetMs = 1000u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_USB_HANDOFF, false, &req, nullptr, nullptr,
                                    nullptr) == kIOReturnNotPermitted);
    req.action = USB_HANDOFF_QUERY;
    CHECK(svc->callPlatformFunction(CROSS_PFN_USB_HANDOFF, false, &req, &loan, nullptr,
                                    nullptr) == kIOReturnSuccess);
    CHECK(loan.state == USB_LOAN_LOCKED && loan.handoffAllowed == FALSE);
    CHECK(propU32(svc, "UsbLoanPinned", &found) == 0u && found);

    /* Even a host-role snapshot cannot lend the controller while locked. */
    memset(&snap, 0, sizeof(snap));
    snap.valid = TRUE;
    snap.connected = TRUE;
    snap.role = USBC_ROLE_HOST;
    snap.updatedContinuousUs = 0u;
    snap.generation = 4u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_USBC_SNAPSHOT, false, &snap, nullptr, nullptr,
                                    nullptr) == kIOReturnSuccess);
    (void)svc->pollNow();
    CHECK(propU32(svc, "UsbStage", &found) == 3u && found);
    CHECK(propU32(svc, "UsbLoanState", &found) == 0u && found);
    memset(&ev, 0, sizeof(ev));
    ev.muxMode = USBC_MUX_USB_ONLY;
    ev.generation = 4u;
    CHECK(svc->callPlatformFunction(CROSS_PFN_ADSP_PORT_EVENT, false, &ev, nullptr, nullptr,
                                    nullptr) == kIOReturnSuccess);
    (void)svc->pollNow();
    CHECK(propU32(svc, "UsbLoanPinned", &found) == 0u && found);

    svc->stop(&provider);
    svc->release();
    provider.free();
}

int main(void)
{
    TestStage0();
    TestStage1();
    TestStage1RejectsInvalidWindows();
    TestStage2();
    TestStage2RejectsShortEusb2();
    TestStage3PlatformFunctions();
    TestStage3Locked();

    if (gFailures != 0) {
        printf("FAIL: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("PASS: %d checks\n", gChecks);
    return 0;
}
