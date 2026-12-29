/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* policy_xnu_test.cpp — host ASan/UBSan test for xnu/PolicyXnu.cpp against
 * scripts/piano/mock_xnu IOKit shim. */
#include "types.h"
#include "PolicyService.h"
#include "BootMailbox.h"
#include "PolicyEngine.h"
#include "PolicyHwAdapter.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "PowerTelemetryContract.h"
#include "time/ArchTimer.h"
#include "xnu/PolicyXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSContainers.h>
#include <stdio.h>
#include <string.h>

static UINT32 gCore[QCOM_SOC_SPMI_CORE_SIZE / 4u];
static UINT32 gCnfg[0x1000 / 4u];
static UINT32 gObsrvr[0x1000 / 4u];
static UINT32 gChnls[0x4000 / 4u];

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

static void resetWindows(UINT32 owner)
{
    memset(gCore, 0, sizeof(gCore));
    memset(gCnfg, 0, sizeof(gCnfg));
    memset(gObsrvr, 0, sizeof(gObsrvr));
    memset(gChnls, 0, sizeof(gChnls));

    gCore[QCOM_SPMI_CORE_VERSION_OFF >> 2] = 0x70010000u;
    gCore[QCOM_SPMI_CORE_COUNT_OFF >> 2] = 2u;
    gCore[(QCOM_SPMI_APID_MAP_OFF + 4u) >> 2] =
        ((UINT32)pianopolicy::kSdam2Ppid << QCOM_SPMI_PPID_SHIFT) | 1u;
    gCnfg[1] = owner & QCOM_SPMI_OWNER_MASK;
    gObsrvr[(1u * QCOM_SPMI_OBS_STRIDE + QCOM_SPMI_OBS_STATUS) >> 2] =
        QCOM_SPMI_STATUS_DONE;
    gChnls[(1u * QCOM_SPMI_CHNL_STRIDE + QCOM_SPMI_CH_STATUS) >> 2] =
        QCOM_SPMI_STATUS_DONE;
}

static void addWindow(IOService *provider, unsigned int index, void *buf,
                      IOByteCount len, IOPhysicalAddress pa)
{
    IODeviceMemory *mem = IODeviceMemory::withBuffer(buf, len, pa);
    provider->mockAddDeviceMemory(index, mem);
    mem->release();
}

static void addAll4Windows(IOService *provider)
{
    addWindow(provider, 0u, gCore, sizeof(gCore), QCOM_SOC_SPMI_CORE_BASE);
    addWindow(provider, 1u, gCnfg, sizeof(gCnfg), QCOM_SOC_SPMI0_CNFG_BASE);
    addWindow(provider, 2u, gObsrvr, sizeof(gObsrvr), QCOM_SOC_SPMI_OBSRVR_BASE);
    addWindow(provider, 3u, gChnls, sizeof(gChnls), QCOM_SOC_SPMI_CHNLS_BASE);
}

static UINT32 propU32(IORegistryEntry *entry, const char *key, BOOL *found)
{
    if (found != nullptr) {
        *found = FALSE;
    }
    OSObject *obj = entry->getProperty(key);
    OSNumber *num = (obj != nullptr) ? OSDynamicCast(OSNumber, obj) : nullptr;
    if (num == nullptr) {
        return 0u;
    }
    if (found != nullptr) {
        *found = TRUE;
    }
    return (UINT32)num->unsigned32BitValue();
}

static const char *propStr(IORegistryEntry *entry, const char *key)
{
    OSObject *obj = entry->getProperty(key);
    OSString *str = (obj != nullptr) ? OSDynamicCast(OSString, obj) : nullptr;
    return (str != nullptr) ? str->getCStringNoCopy() : nullptr;
}

static void setEntryU32(IORegistryEntry *entry, const char *key, UINT32 value)
{
    OSNumber *num = OSNumber::withNumber((unsigned long long)value, 32u);
    if (num != nullptr) {
        (void)entry->setProperty(key, num);
        num->release();
    }
}

/* Stateful callback backend so XNU tests can exercise real write+readback round-trips. */
struct XnuFakeSpmi {
    UINT8  sdam[256];
    UINT32 wdata0;
    UINT32 chnlWrites;
    UINT32 owner;
};

static XnuFakeSpmi gXnuSpmi;

static UINT32 xnuSpmiRd(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    XnuFakeSpmi *s = static_cast<XnuFakeSpmi *>(ctx);
    (void)bus;
    if (window == QCOM_SPMI_WIN_CORE) {
        if (offset == QCOM_SPMI_CORE_VERSION_OFF) return 0x70010000u;
        if (offset == QCOM_SPMI_CORE_COUNT_OFF) return 2u;
        if (offset == QCOM_SPMI_APID_MAP_OFF + 4u) {
            return ((UINT32)pianopolicy::kSdam2Ppid << QCOM_SPMI_PPID_SHIFT) | 1u;
        }
        return 0u;
    }
    if (window == QCOM_SPMI_WIN_CNFG) {
        return (offset == 4u) ? s->owner : 1u;
    }
    if (window == QCOM_SPMI_WIN_OBSRVR) {
        if ((offset % QCOM_SPMI_OBS_STRIDE) == QCOM_SPMI_OBS_STATUS) {
            return QCOM_SPMI_STATUS_DONE;
        }
        if ((offset % QCOM_SPMI_OBS_STRIDE) == QCOM_SPMI_OBS_RDATA0) {
            return s->wdata0;
        }
        return 0u;
    }
    if (window == QCOM_SPMI_WIN_CHNLS &&
        (offset % QCOM_SPMI_CHNL_STRIDE) == QCOM_SPMI_CH_STATUS) {
        return QCOM_SPMI_STATUS_DONE;
    }
    return 0u;
}

static UINT8 gLastReadReg = 0u;

static UINT32 xnuSpmiRdTracked(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    XnuFakeSpmi *s = static_cast<XnuFakeSpmi *>(ctx);
    if (window == QCOM_SPMI_WIN_OBSRVR &&
        (offset % QCOM_SPMI_OBS_STRIDE) == QCOM_SPMI_OBS_RDATA0) {
        return (UINT32)s->sdam[gLastReadReg];
    }
    return xnuSpmiRd(ctx, bus, window, offset);
}

static VOID xnuSpmiWrTracked(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                             UINT32 value)
{
    XnuFakeSpmi *s = static_cast<XnuFakeSpmi *>(ctx);
    (void)bus;
    if (window == QCOM_SPMI_WIN_OBSRVR &&
        (offset % QCOM_SPMI_OBS_STRIDE) == QCOM_SPMI_OBS_CMD) {
        gLastReadReg = (UINT8)((value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK);
        return;
    }
    if (window == QCOM_SPMI_WIN_CHNLS) {
        const UINT32 chOff = offset % QCOM_SPMI_CHNL_STRIDE;
        if (chOff == QCOM_SPMI_CH_WDATA0) {
            s->wdata0 = value;
        } else if (chOff == QCOM_SPMI_CH_CMD) {
            const UINT8 reg =
                (UINT8)((value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK);
            s->sdam[reg] = (UINT8)(s->wdata0 & 0xFFu);
            s->chnlWrites++;
        }
    }
}

static void testXnuStage0ZeroMaps(void)
{
    IOService provider;
    SInt32 score = 999;
    PianoPolicyService *svc;

    resetWindows(QCOM_SPMI_EE_AP);
    bootArgsStoreReset();
    telemetryReset();
    addAll4Windows(&provider);

    svc = new PianoPolicyService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(score == 999);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(piano_policy_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

static void testXnuStage1And2WindowGating(void)
{
    IOService provider;
    QcomBusArbiter arb;
    BOOL found = FALSE;
    PianoPolicyService *svc;

    resetWindows(QCOM_SPMI_EE_AP);
    qcomBusArbiterReset(&arb);
    telemetryReset();
    addAll4Windows(&provider);

    /* Stage 1 with piano-mailbox=3 must map ONLY [0..2] (no CHNLS window). */
    CHECK(bootArgsStoreInit("piano-policy=1 piano-mailbox=3", "") == TRUE);
    svc = new PianoPolicyService();
    CHECK(svc->init() == true);
    svc->setArbiter(&arb);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 3u);
    CHECK(svc->hwAdapter()->chnlsBound() == false);
    CHECK(svc->hwAdapter()->writesEnabled() == false);
    CHECK(propU32(svc, PIANO_PROP_MAILBOX_WRITABLE, &found) == 0u && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_POLICY_OBSERVE_READY, &found) == 0u && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_MAILBOX_HAVE_ANDROID, &found) == 1u && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_MAILBOX_HAVE_MACOS, &found) == 1u && found == TRUE);
    CHECK(svc->mockRegistered() == true);
    svc->stop(&provider);
    CHECK(piano_policy_stage() == DRV_STAGE_INERT);
    svc->release();

    /* Stage 2 with piano-mailbox=3 also stays read-only with 3 mapped windows. */
    CHECK(bootArgsStoreInit("piano-policy=2 piano-mailbox=3", "") == TRUE);
    svc = new PianoPolicyService();
    CHECK(svc->init() == true);
    svc->setArbiter(&arb);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 3u);
    CHECK(svc->hwAdapter()->chnlsBound() == false);
    CHECK(propU32(svc, PIANO_PROP_MAILBOX_WRITABLE, &found) == 0u && found == TRUE);
    svc->stop(&provider);
    svc->release();

    /* Stage 3 with piano-mailbox=2 maps ONLY 3 windows and rejects writes. */
    CHECK(bootArgsStoreInit("piano-policy=3 piano-mailbox=2", "") == TRUE);
    svc = new PianoPolicyService();
    CHECK(svc->init() == true);
    svc->setArbiter(&arb);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 3u);
    CHECK(propU32(svc, PIANO_PROP_MAILBOX_WRITABLE, &found) == 0u && found == TRUE);
    const CallerCreds root = { TRUE, FALSE, FALSE, FALSE, FALSE };
    CHECK(svc->requestNextBoot(&root, "macos") == PIANO_MAILBOX_ERR_READ_ONLY);
    svc->stop(&provider);
    svc->release();
    provider.free();
}

static void testXnuStage3MmioEe1AndEe0(void)
{
    IOService provider;
    QcomBusArbiter arb;
    BOOL found = FALSE;
    PianoPolicyService *svc;
    const CallerCreds root = { TRUE, FALSE, FALSE, FALSE, FALSE };

    /* EE1 owner maps all 4 windows at Stage 3+3 but stays strictly read-only. */
    resetWindows(1u /* EE1 */);
    qcomBusArbiterReset(&arb);
    addAll4Windows(&provider);
    CHECK(bootArgsStoreInit("piano-policy=3 piano-mailbox=3", "") == TRUE);
    svc = new PianoPolicyService();
    CHECK(svc->init() == true);
    svc->setArbiter(&arb);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 4u);
    CHECK(propU32(svc, PIANO_PROP_MAILBOX_EE0_OWNED, &found) == 0u && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_MAILBOX_WRITABLE, &found) == 0u && found == TRUE);
    CHECK(svc->requestNextBoot(&root, "android") == PIANO_MAILBOX_ERR_READ_ONLY);
    CHECK(svc->hwAdapter()->chnlWrites() == 0u);
    svc->stop(&provider);
    svc->release();

    /* EE0 owner maps all 4 windows and enables writes. */
    resetWindows(QCOM_SPMI_EE_AP);
    svc = new PianoPolicyService();
    CHECK(svc->init() == true);
    svc->setArbiter(&arb);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 4u);
    CHECK(propU32(svc, PIANO_PROP_MAILBOX_EE0_OWNED, &found) == 1u && found == TRUE);
    CHECK(propU32(svc, PIANO_PROP_MAILBOX_WRITABLE, &found) == 1u && found == TRUE);
    svc->stop(&provider);
    svc->release();
    provider.free();
}

static void testXnuStage3ControlAndMailboxRoundTrip(void)
{
    IOService provider;
    IOService kbEntry;
    IOService dispEntry;
    IOService thermEntry;
    QcomBusArbiter arb;
    PianoPolicyService *svc;
    PolicyInputs in = {};
    PolicyOutputs out = {};
    CHAR8 obsBuf[512];
    PolicyObserveRequest obsReq = {};
    const CallerCreds consoleCreds = { FALSE, TRUE, FALSE, FALSE, FALSE };
    const CallerCreds unprivCreds  = { FALSE, FALSE, FALSE, FALSE, FALSE };

    memset(&gXnuSpmi, 0, sizeof(gXnuSpmi));
    gXnuSpmi.owner = QCOM_SPMI_EE_AP;
    gLastReadReg = 0u;
    qcomBusArbiterReset(&arb);
    telemetryReset();
    archTimerHostSetTicks(0u);
    CHECK(bootArgsStoreInit("piano-policy=3 piano-mailbox=3", "") == TRUE);

    pianopolicy::HwAdapterIo io = {};
    io.spmi.ctx = &gXnuSpmi;
    io.spmi.rd32 = &xnuSpmiRdTracked;
    io.spmi.wr32 = &xnuSpmiWrTracked;
    io.hasChnls = TRUE;
    io.allowWrites = TRUE;
    io.arbiter = &arb;

    svc = new PianoPolicyService();
    CHECK(svc->init() == true);
    svc->setSpmiIo(&io);
    CHECK(svc->start(&provider) == true);

    /* Dual-boot requests via string names + property publication + power-off clear. */
    CHECK(svc->requestNextBoot(&unprivCreds, "macos") == PIANO_MAILBOX_ERR_PERM);
    CHECK(svc->requestNextBoot(&consoleCreds, "linux") == PIANO_MAILBOX_ERR_INVALID_TARGET);
    CHECK(svc->requestNextBoot(&consoleCreds, "macos") == PIANO_MAILBOX_OK);
    CHECK(propStr(svc, PIANO_PROP_MAILBOX_PENDING) != nullptr &&
          strcmp(propStr(svc, PIANO_PROP_MAILBOX_PENDING), "macos") == 0);
    CHECK(svc->clearPendingBoot(&consoleCreds) == PIANO_MAILBOX_OK);
    CHECK(svc->getProperty(PIANO_PROP_MAILBOX_PENDING) == nullptr);
    CHECK(svc->requestNextBoot(&consoleCreds, "fastboot") == PIANO_MAILBOX_OK);
    CHECK(propStr(svc, PIANO_PROP_MAILBOX_PENDING) != nullptr &&
          strcmp(propStr(svc, PIANO_PROP_MAILBOX_PENDING), "fastboot") == 0);
    CHECK(svc->handleSystemWillPowerOff() == true);
    CHECK(svc->getProperty(PIANO_PROP_MAILBOX_PENDING) == nullptr);
    CHECK(gXnuSpmi.sdam[0x50] == 0u && gXnuSpmi.sdam[0x51] == 0u);

    /* Cross-driver IORegistry property ingestion (no L3 includes). */
    setEntryU32(&kbEntry, CROSS_PROP_KEYBOARD_HALL, 1u);      /* open */
    setEntryU32(&kbEntry, CROSS_PROP_KEYBOARD_ATTACHED, 1u);
    setEntryU32(&dispEntry, CROSS_PROP_DISPLAY_POWER, 1u);    /* on */
    setEntryU32(&thermEntry, CROSS_PROP_THERMAL_STATE, 0u);   /* normal */
    CHECK(svc->ingestInputsFromEntries(&kbEntry, &dispEntry, &thermEntry, &in) == true);
    CHECK(in.lidKnown == TRUE && in.lidClosed == FALSE && in.keyboardAttached == TRUE);
    CHECK(in.displayKnown == TRUE && in.displayOn == TRUE);
    CHECK(in.thermalKnown == TRUE && in.thermalPressure == 0u);
    in.sleepCapable = TRUE;
    in.wakeMask = PIANO_WAKE_LID | PIANO_WAKE_POWER_KEY;
    CHECK(svc->evaluatePolicy(&in, 100u, &out) == true);

    /* callPlatformFunction (const char* and OSSymbol*). */
    CHECK(svc->callPlatformFunction(CROSS_PFN_SLEEP_CANCEL, false, 0, 0, 0, 0) ==
          kIOReturnSuccess);
    UINT32 boostMs = 2000u;
    OSSymbol *perfSym = OSSymbol::withCString(CROSS_PFN_PERF_INPUT);
    CHECK(perfSym != nullptr);
    CHECK(svc->callPlatformFunction(perfSym, false, &boostMs, 0, 0, 0) == kIOReturnSuccess);
    perfSym->release();
    UINT32 heldMs = 100u;
    PolicyOutputs keyOut = {};
    CHECK(svc->callPlatformFunction(PIANO_PFN_POLICY_POWER_KEY, false, &heldMs, &keyOut,
                                    0, 0) == kIOReturnSuccess);

    /* PIANO_PFN_POLICY_OBSERVE: root-only read-only gating. */
    CHECK(svc->callPlatformFunction(PIANO_PFN_POLICY_OBSERVE, false, 0, 0, 0, 0) ==
          kIOReturnBadArgument);
    obsReq = { FALSE, FALSE, obsBuf, (UINT32)sizeof(obsBuf), 0u };
    CHECK(svc->callPlatformFunction(PIANO_PFN_POLICY_OBSERVE, false, &obsReq, 0, 0, 0) ==
          kIOReturnNotPermitted);
    obsReq = { TRUE, TRUE, obsBuf, (UINT32)sizeof(obsBuf), 0u };
    CHECK(svc->callPlatformFunction(PIANO_PFN_POLICY_OBSERVE, false, &obsReq, 0, 0, 0) ==
          kIOReturnNotPermitted);
    obsReq = { TRUE, FALSE, obsBuf, (UINT32)sizeof(obsBuf), 0u };
    CHECK(svc->callPlatformFunction(PIANO_PFN_POLICY_OBSERVE, false, &obsReq, 0, 0, 0) ==
          kIOReturnSuccess);
    CHECK(obsReq.outLen > 0u && strstr(obsBuf, "board=piano\n") != nullptr);
    CHECK(svc->callPlatformFunction("piano-unknown-policy-fn", false, 0, 0, 0, 0) ==
          kIOReturnUnsupported);

    svc->stop(&provider);
    CHECK(piano_policy_stage() == DRV_STAGE_INERT);
    CHECK(svc->callPlatformFunction(CROSS_PFN_SLEEP_CANCEL, false, 0, 0, 0, 0) ==
          kIOReturnNotReady);
    svc->release();
    kbEntry.free();
    dispEntry.free();
    thermEntry.free();
    provider.free();

    /* Undersized mandatory window fails cleanly with ZERO maps. */
    IOService badProvider;
    static UINT32 tiny[16];
    addWindow(&badProvider, 0u, tiny, sizeof(tiny), QCOM_SOC_SPMI_CORE_BASE);
    CHECK(bootArgsStoreInit("piano-policy=1", "") == TRUE);
    svc = new PianoPolicyService();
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
    testXnuStage0ZeroMaps();
    testXnuStage1And2WindowGating();
    testXnuStage3MmioEe1AndEe0();
    testXnuStage3ControlAndMailboxRoundTrip();

    if (gFailures != 0) {
        fprintf(stderr, "policy_xnu_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("policy_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
