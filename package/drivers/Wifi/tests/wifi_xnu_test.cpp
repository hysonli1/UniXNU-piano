/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* wifi_xnu_test.cpp — host ASan/UBSan test for xnu/WifiXnu.cpp against mock_xnu.
 *
 * Verifies:
 *   - Stage 0 probe() returns nullptr / direct start() refuses, both with 0 maps;
 *   - Stage 1 maps exactly the 12 survey windows, is read-only (window contents unchanged
 *     outside the SPMI observer window), registers, publishes properties, no timer;
 *   - probe/start refuse a missing or undersized nub window without mapping anything;
 *   - Stage 2 maps all 16 windows, arms the 250 ms poll timer, runs bring-up through the
 *     override ops, mockFire() re-arms the timer, properties report the link state;
 *   - Stage 3: MHI boot of the runtime firmware, QMI ready, passive scan, association;
 *     CROSS_PROP_WIFI_ASSOCIATED becomes 1 and CROSS_PFN_NULLETH_STAND_DOWN is invoked on
 *     the provider (and on the provider's parent when the provider declines); a repeated
 *     poll does not call again; disconnect clears the property; stop()/free() clean up.
 */
#include "types.h"
#include "WifiDriver.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "fs/Sha256.h"
#include "arbiter/QcomBusArbiter.h"
#include "wifi_fake.h"
#include "xnu/WifiXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSContainers.h>
#include <stdio.h>
#include <stdlib.h>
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

/* ============================================================================================
 * Override ops bound to the fake register file
 * ============================================================================================ */

struct XnuCtx {
    WifiFake *f;
    WifiFakeFirmware fw;
    WifiFirmwareIo fwIo;
    UINT8 digest[32];
    BOOL hasFw;
    UINT8 *arena;
    UINT64 arenaPhys;
    UINT32 arenaBytes;
};

static UINT32 XRd(VOID *ctx, UINT32 window, UINT32 offset)
{
    XnuCtx *c = (XnuCtx *)ctx;
    return WifiFakeRead(c->f, window, offset);
}

static VOID XWr(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value)
{
    XnuCtx *c = (XnuCtx *)ctx;
    WifiFakeWrite(c->f, window, offset, value);
}

static VOID XDelay(VOID *ctx, UINT32 us)
{
    XnuCtx *c = (XnuCtx *)ctx;
    c->f->clockUs += us;
}

static VOID XSleep(VOID *ctx, UINT32 ms)
{
    XnuCtx *c = (XnuCtx *)ctx;
    c->f->clockUs += ms * 1000u;
}

static UINT64 XNow(VOID *ctx)
{
    XnuCtx *c = (XnuCtx *)ctx;
    return c->f->clockUs;
}

static const UINT8 *XWindowMemory(VOID *ctx, UINT32 window, UINT32 *outBytes)
{
    XnuCtx *c = (XnuCtx *)ctx;
    if (window >= WIFI_WIN_COUNT) {
        if (outBytes != 0) {
            *outBytes = 0u;
        }
        return 0;
    }
    if (outBytes != 0) {
        *outBytes = c->f->bytes[window];
    }
    return c->f->w[window];
}

static BOOL XGetDmaArena(VOID *ctx, WifiDmaArena *out)
{
    XnuCtx *c = (XnuCtx *)ctx;
    if (c->arena == 0 || c->arenaBytes == 0u || out == 0) {
        return FALSE;
    }
    out->cpu = c->arena;
    out->bus = c->arenaPhys;
    out->bytes = c->arenaBytes;
    return TRUE;
}

static const WifiFirmwareIo *XFirmware(VOID *ctx)
{
    XnuCtx *c = (XnuCtx *)ctx;
    return (c->hasFw != (BOOL)0) ? &c->fwIo : 0;
}

static const UINT8 *XDigest(VOID *ctx)
{
    XnuCtx *c = (XnuCtx *)ctx;
    return (c->hasFw != (BOOL)0) ? c->digest : 0;
}

static WifiOps MakeOverrideOps(XnuCtx *c)
{
    WifiOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = c;
    ops.rd32 = &XRd;
    ops.wr32 = &XWr;
    ops.udelay = &XDelay;
    ops.msleep = &XSleep;
    ops.nowUs = &XNow;
    ops.windowMemory = &XWindowMemory;
    ops.getDmaArena = &XGetDmaArena;
    ops.firmware = &XFirmware;
    ops.firmwareDigest = &XDigest;
    return ops;
}

/* ============================================================================================
 * Provider with recorded platform-function calls
 * ============================================================================================ */

class RecordingProvider : public IOService {
public:
    UINT32 standDownCalls = 0u;
    bool serviceStandDown = true;

    IOReturn callPlatformFunction(const char *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override
    {
        if (functionName != nullptr &&
            strcmp(functionName, CROSS_PFN_NULLETH_STAND_DOWN) == 0) {
            standDownCalls++;
            return serviceStandDown ? kIOReturnSuccess : kIOReturnUnsupported;
        }
        return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2,
                                               param3, param4);
    }
};

/* ---- nub windows (same minimum sizes as the Bootstrap piano-wifi nub) ------------------- */

static VOID AddWindow(RecordingProvider *provider, UINT32 index, UINT8 *buf, UINT32 len)
{
    IODeviceMemory *mem = IODeviceMemory::withBuffer(buf, len);
    provider->mockAddDeviceMemory(index, mem);
    mem->release();
}

static VOID AddAllWindows(RecordingProvider *provider, WifiFake *f, int skipIndex,
                          UINT32 skipLength)
{
    for (UINT32 i = 0u; i < WIFI_WIN_COUNT; ++i) {
        UINT32 len = (skipIndex >= 0 && (UINT32)skipIndex == i) ? skipLength : f->bytes[i];
        AddWindow(provider, i, f->w[i], len);
    }
}

static UINT32 SumBuf(const UINT8 *buf, UINT32 len)
{
    UINT32 s = 2166136261u;
    for (UINT32 i = 0u; i < len; ++i) {
        s ^= buf[i];
        s *= 16777619u;
    }
    return s;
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

/* ============================================================================================
 * Stage 0 / Stage 1
 * ============================================================================================ */

static VOID TestStage0(VOID)
{
    WifiFake f;
    RecordingProvider provider;
    WifiService *svc;
    SInt32 score = 0;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, TRUE);
    bootArgsStoreReset();
    AddAllWindows(&provider, &f, -1, 0u);
    svc = new WifiService();
    CHECK(svc != nullptr && svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(svc->pollNow() == false);
    CHECK(wifi_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
    WifiFakeFree(&f);
}

static VOID TestStage1WindowOps(VOID)
{
    WifiFake f;
    RecordingProvider provider;
    WifiService *svc;
    SInt32 score = 0;
    BOOL found = FALSE;
    UINT32 sumGcc, sumTlmm, sumParf, sumPhy, sumDbi, sumSmmu;
    WifiSurvey survey;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, TRUE);
    bootArgsStoreInit("piano-wifi=1", "");
    AddAllWindows(&provider, &f, -1, 0u);
    sumGcc = SumBuf(f.w[WIFI_WIN_GCC], f.bytes[WIFI_WIN_GCC]);
    sumTlmm = SumBuf(f.w[WIFI_WIN_TLMM], f.bytes[WIFI_WIN_TLMM]);
    sumParf = SumBuf(f.w[WIFI_WIN_PARF], f.bytes[WIFI_WIN_PARF]);
    sumPhy = SumBuf(f.w[WIFI_WIN_PHY], f.bytes[WIFI_WIN_PHY]);
    sumDbi = SumBuf(f.w[WIFI_WIN_DM_CORE], f.bytes[WIFI_WIN_DM_CORE]);
    sumSmmu = SumBuf(f.w[WIFI_WIN_SMMU], f.bytes[WIFI_WIN_SMMU]);
    svc = new WifiService();
    CHECK(svc != nullptr && svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == svc && score == 1000);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 12u); /* survey windows only */
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->pollTimer() == nullptr); /* stage 1 has no timer */

    CHECK(PropU32(svc, "WifiStage", &found) == 1u && found);
    CHECK(PropU32(svc, "WifiBringupAttempted", &found) == 0u && found);
    CHECK(PropU32(svc, "WifiBringupOk", &found) == 0u && found);
    CHECK(PropU32(svc, CROSS_PROP_WIFI_ASSOCIATED, &found) == 0u && found);
    CHECK(PropU32(svc, "WifiLinkPhase", &found) == 0u && found);
    CHECK(PropU32(svc, "WifiEndpointOk", &found) == 0u && found);

    /* Read-only: no store outside the SPMI observer window. */
    CHECK(SumBuf(f.w[WIFI_WIN_GCC], f.bytes[WIFI_WIN_GCC]) == sumGcc);
    CHECK(SumBuf(f.w[WIFI_WIN_TLMM], f.bytes[WIFI_WIN_TLMM]) == sumTlmm);
    CHECK(SumBuf(f.w[WIFI_WIN_PARF], f.bytes[WIFI_WIN_PARF]) == sumParf);
    CHECK(SumBuf(f.w[WIFI_WIN_PHY], f.bytes[WIFI_WIN_PHY]) == sumPhy);
    CHECK(SumBuf(f.w[WIFI_WIN_DM_CORE], f.bytes[WIFI_WIN_DM_CORE]) == sumDbi);
    CHECK(SumBuf(f.w[WIFI_WIN_SMMU], f.bytes[WIFI_WIN_SMMU]) == sumSmmu);

    CHECK(wifi_get_survey(&survey) == TRUE);
    CHECK(survey.valid == TRUE);
    CHECK(survey.pciePowered == TRUE);
    CHECK(survey.parfDeviceType == WIFI_PARF_DEVICE_TYPE_RC);
    CHECK(survey.linkUp == TRUE);
    CHECK(survey.smmuRootFound == TRUE);
    CHECK(survey.cmdDbFoundMask == ((1u << WIFI_RAIL_COUNT) - 1u));
    CHECK(survey.spmiV7 == TRUE);

    CHECK(svc->pollNow() == true);
    CHECK(PropU32(svc, "WifiSurveyRuns", &found) == 2u && found);
    svc->stop(&provider);
    CHECK(svc->pollNow() == false);
    CHECK(wifi_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
    WifiFakeFree(&f);
}

static VOID TestStage1MissingWindow(VOID)
{
    WifiFake f;
    RecordingProvider provider;
    WifiService *svc;
    SInt32 score = 0;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, TRUE);
    bootArgsStoreInit("piano-wifi=1", "");
    /* Window 15 (SPMI OBSRVR) is undersized. */
    AddAllWindows(&provider, &f, WIFI_WIN_SPMI_OBS, 0x1000u);
    svc = new WifiService();
    CHECK(svc != nullptr && svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr); /* shape does not match the nub */
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    svc->release();
    provider.free();
    WifiFakeFree(&f);
}

/* ============================================================================================
 * Stage 2
 * ============================================================================================ */

static VOID TestStage2(VOID)
{
    WifiFake f;
    XnuCtx c;
    RecordingProvider provider;
    WifiService *svc;
    SInt32 score = 0;
    BOOL found = FALSE;
    WifiOps ops;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    memset(&c, 0, sizeof(c));
    c.f = &f;
    bootArgsStoreInit("piano-wifi=2", "");
    AddAllWindows(&provider, &f, -1, 0u);
    ops = MakeOverrideOps(&c);
    svc = new WifiService();
    CHECK(svc != nullptr && svc->init() == true);
    svc->setPlatformOpsOverride(&ops);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == svc && score == 1000);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 16u); /* survey + ELBI/iATU/CONF/MEM */
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->pollTimer() != nullptr);
    CHECK(svc->pollTimer()->mockIsArmed());
    CHECK(svc->pollTimer()->mockTimeoutUs() == 250000u);

    CHECK(PropU32(svc, "WifiStage", &found) == 2u && found);
    CHECK(PropU32(svc, "WifiGen", &found) == 2u && found);
    CHECK(PropU32(svc, "WifiBringupOk", &found) == 1u && found);
    CHECK(PropU32(svc, "WifiEndpointOk", &found) == 1u && found);
    CHECK(PropU32(svc, "WifiEndpointId", &found) == WIFI_ENDPOINT_ID && found);
    CHECK(PropU32(svc, "WifiBarBytes", &found) == 0x00100000u && found);
    CHECK(PropU32(svc, "WifiSmmuBypassOk", &found) == 1u && found);
    CHECK(PropU32(svc, "WifiRailsVoted", &found) == 1u && found);
    CHECK(PropU32(svc, CROSS_PROP_WIFI_ASSOCIATED, &found) == 0u && found);
    CHECK(PropU32(svc, "WifiStandDownCalls", &found) == 0u && found);

    CHECK(svc->pollNow() == true);
    /* mockFire() runs the timer action, which re-arms the periodic source. */
    {
        const UINT32 fires = svc->pollTimer()->mockFireCount();
        svc->pollTimer()->mockFire();
        CHECK(svc->pollTimer()->mockFireCount() == fires + 1u);
        CHECK(svc->pollTimer()->mockIsArmed());
    }
    CHECK(svc->standDownCalls() == 0u);
    CHECK(provider.standDownCalls == 0u);
    CHECK(PropU32(svc, "WifiPollCount", &found) >= 2u && found);

    svc->stop(&provider);
    CHECK(svc->pollNow() == false);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(wifi_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
    WifiFakeFree(&f);
}

/* ============================================================================================
 * Stage 3
 * ============================================================================================ */

static VOID BuildFirmware(XnuCtx *c)
{
    UINT32 bytes = 0u;
    UINT8 *fw = WifiFakeMakeFirmware(8192u, &bytes);
    c->fw.data = fw;
    c->fw.bytes = bytes;
    c->fwIo.ctx = &c->fw;
    c->fwIo.sizeFn = &WifiFakeFwSize;
    c->fwIo.readFn = &WifiFakeFwRead;
    c->hasFw = TRUE;
    sha256_buffer(fw, (BYTES)bytes, c->digest);
}

static VOID FeedQmiReady(VOID)
{
    UINT8 msg[WIFI_LINK_MSG_MAX];
    UINT32 n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_QMI_READY, 0u, 0u,
                                  0u, 0u, 0, 0u);
    CHECK(n == WIFI_MSG_HEADER_BYTES);
    CHECK(wifi_link_feed(msg, n) == TRUE);
}

static VOID DriveAssociate(UINT32 channel, UINT32 band, UINT32 aid)
{
    WifiLinkStatus ls;
    WifiScanEntry e;
    UINT8 msg[WIFI_LINK_MSG_MAX];
    UINT32 n;

    memset(&ls, 0, sizeof(ls));
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_READY);
    CHECK(wifi_link_scan(WIFI_LINK_BAND_ALL) == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_SCANNING);
    memset(&e, 0, sizeof(e));
    e.band = band;
    e.channel = channel;
    e.rssi = -40;
    e.ssidLen = 4u;
    memcpy(e.ssid, "Test", 4u);
    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_SCAN_DONE, ls.scanSeq, 0u,
                           0u, 0u, &e, 1u);
    CHECK(n == WIFI_MSG_HEADER_BYTES + WIFI_SCAN_ENTRY_BYTES);
    CHECK(wifi_link_feed(msg, n) == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.scanCount == 1u);
    CHECK(wifi_link_associate(0u) == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_ASSOCIATING);
    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_ASSOC_DONE, ls.assocSeq, 0u,
                           aid, (band << 16) | (channel & 0xFFFFu), 0, 0u);
    CHECK(wifi_link_feed(msg, n) == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_ASSOCIATED);
    CHECK(ls.associated == TRUE);
}

static VOID TestStage3Association(VOID)
{
    WifiFake f;
    XnuCtx c;
    RecordingProvider provider;
    RecordingProvider target;
    WifiService *svc;
    SInt32 score = 0;
    BOOL found = FALSE;
    WifiOps ops;
    WifiStatus st;
    UINT32 i;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    memset(&c, 0, sizeof(c));
    c.f = &f;
    if (posix_memalign((void **)&c.arena, 4096, 0x40000u) != 0) {
        abort();
    }
    memset(c.arena, 0, 0x40000u);
    c.arenaPhys = 0x80000000ULL;
    c.arenaBytes = 0x40000u;
    BuildFirmware(&c);
    bootArgsStoreInit("piano-wifi=3", "");
    AddAllWindows(&provider, &f, -1, 0u);
    ops = MakeOverrideOps(&c);
    svc = new WifiService();
    CHECK(svc != nullptr && svc->init() == true);
    svc->setPlatformOpsOverride(&ops);
    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == svc && score == 1000);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 16u);
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->pollTimer() != nullptr);
    CHECK(svc->pollTimer()->mockIsArmed());

    CHECK(PropU32(svc, CROSS_PROP_WIFI_ASSOCIATED, &found) == 0u && found);
    CHECK(PropU32(svc, "WifiBranchOk", &found) == 0u && !found); /* unknown key */
    CHECK(PropU32(svc, "WifiBringupOk", &found) == 1u && found);
    CHECK(PropU32(svc, "WifiMhiError", &found) == 0u && found);

    for (i = 0u; i < 4u; ++i) {
        CHECK(svc->pollNow() == true);
    }
    memset(&st, 0, sizeof(st));
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupOk == TRUE);
    CHECK(st.mhiPhase == WIFI_MHI_PHASE_DONE);

    FeedQmiReady();
    DriveAssociate(36u, 1u, 0xC001u);
    CHECK(svc->pollNow() == true);
    CHECK(svc->standDownCalls() == 1u);
    CHECK(provider.standDownCalls == 1u);
    CHECK(PropU32(svc, CROSS_PROP_WIFI_ASSOCIATED, &found) == 1u && found);
    CHECK(PropU32(svc, "WifiAssociated", &found) == 1u && found);
    CHECK(PropU32(svc, "WifiStandDownCalls", &found) == 1u && found);

    /* A repeated poll does not invoke the stand-down again. */
    CHECK(svc->pollNow() == true);
    CHECK(provider.standDownCalls == 1u);
    CHECK(svc->standDownCalls() == 1u);

    /* Disconnect clears the property; a later association calls stand-down again. */
    CHECK(wifi_link_disconnect() == TRUE);
    CHECK(svc->pollNow() == true);
    CHECK(PropU32(svc, CROSS_PROP_WIFI_ASSOCIATED, &found) == 0u && found);
    CHECK(PropU32(svc, "WifiAssociated", &found) == 0u && found);
    CHECK(svc->standDownCalls() == 1u);

    /* If the provider declines the stand-down, the provider's parent is tried once. */
    provider.serviceStandDown = false;
    provider.mockSetProvider(&target);
    DriveAssociate(6u, 0u, 0xC002u);
    CHECK(svc->pollNow() == true);
    CHECK(provider.standDownCalls == 2u);
    CHECK(target.standDownCalls == 1u);
    CHECK(svc->standDownCalls() == 2u);
    CHECK(PropU32(svc, CROSS_PROP_WIFI_ASSOCIATED, &found) == 1u && found);
    CHECK(PropU32(svc, "WifiChannel", &found) == 6u && found);
    CHECK(PropU32(svc, "WifiBand", &found) == 0u && found);
    CHECK(PropU32(svc, "WifiAssociated", &found) == 1u && found);

    svc->stop(&provider);
    CHECK(svc->pollNow() == false);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(wifi_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
    free(c.fw.data);
    free(c.arena);
    WifiFakeFree(&f);
}

int main(void)
{
    TestStage0();
    TestStage1WindowOps();
    TestStage1MissingWindow();
    TestStage2();
    TestStage3Association();

    if (gFailures != 0) {
        printf("FAIL: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("PASS: %d checks\n", gChecks);
    return 0;
}
