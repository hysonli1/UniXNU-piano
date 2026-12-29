/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* adsp_xnu_test.cpp — host ASan/UBSan test for xnu/AdspXnu.cpp against mock_xnu. */
#include "types.h"
#include "AdspDriver.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "xnu/AdspXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSContainers.h>
#include <cstdio>
#include <cstring>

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

static constexpr UINT32 kFakeSmemSize   = 0x20000u;
static constexpr UINT32 kPartAdspOff    = 0x01000u;
static constexpr UINT32 kPartAdspSize   = 0x14000u;
static constexpr UINT32 kPartGlobalOff  = 0x16000u;
static constexpr UINT32 kPartGlobalSize = 0x02000u;
static constexpr UINT32 kGlinkFifoBytes = 16384u;

static UINT8  gSmem[kFakeSmemSize];
static UINT8  gTcsr[0x4000];
static UINT8  gIpcc[0x1000];
static UINT8  gAoss[0x1000];
static UINT8  gRsc[0x2000];
static UINT8  gCmdDb[0x2000];
static UINT8  gDtbElf[1024];
static UINT8  gAdspElf[1024];

static UINT32 gIpccWrites = 0u;
static UINT32 gRscWrites = 0u;
static UINT32 gFakeIpccRegs[0x100];
static UINT32 gFakeRscRegs[0x2000 / 4u];
static UINT32 gSmemInOff = 0u;
static UINT32 gSmemDescOff = 0u;
static UINT32 gSmemTxOff = 0u;
static UINT32 gSmemRxOff = 0u;
static UINT64 gNowUs = 2000000ULL;

static QcomGlink         gPeerGlink;
static QcomGlinkChannel *gPeerIpcrtr = 0;
static QcomGlinkChannel *gPeerPmic = 0;
static UINT8             gPeerIpcrtrBuf[8 * ADSP_MAX_MESSAGE];
static UINT8             gPeerPmicBuf[8 * ADSP_MAX_MESSAGE];
static BOOL              gPeerAuto = FALSE;

static void putLe16(UINT8 *p, UINT32 v) { p[0] = (UINT8)v; p[1] = (UINT8)(v >> 8); }
static void putLe32(UINT8 *p, UINT32 v) { putLe16(p, v); putLe16(p + 2u, v >> 16); }
static UINT32 getLe32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

static UINT32 smemAddItem(UINT32 partOff, UINT16 item, const void *data, UINT32 len)
{
    const UINT32 at = getLe32(gSmem + partOff + 12u);
    const UINT32 aligned = (len + 7u) & ~7u;
    putLe32(gSmem + partOff + at + 0u, 0xA5A5u | ((UINT32)item << 16));
    putLe32(gSmem + partOff + at + 4u, aligned);
    putLe32(gSmem + partOff + at + 8u, aligned - len);
    putLe32(gSmem + partOff + at + 12u, 0u);
    if (data != 0 && len != 0u) std::memcpy(gSmem + partOff + at + 16u, data, len);
    putLe32(gSmem + partOff + 12u, at + 16u + aligned);
    return partOff + at + 16u;
}

static void initSmp2pIn(UINT32 bits)
{
    volatile UINT32 *p = reinterpret_cast<volatile UINT32 *>(gSmem + gSmemInOff);
    std::memset(gSmem + gSmemInOff, 0, QCOM_SMP2P_ITEM_BYTES);
    p[0] = QCOM_SMP2P_MAGIC;
    p[1] = QCOM_SMP2P_VERSION | (QCOM_SMP2P_FEATURE_SSR_ACK << 8);
    p[2] = (UINT32)ADSP_SMEM_REMOTE_PID | ((UINT32)QCOM_SMEM_HOST_APPS << 16);
    p[3] = QCOM_SMP2P_MAX_ENTRIES | (1u << 16);
    std::memcpy(gSmem + gSmemInOff + 20u, "slave-kernel", 13u);
    p[9] = bits;
}

static void buildElf(UINT8 *buf, UINT32 size)
{
    std::memset(buf, 0, size);
    buf[0] = 0x7Fu; buf[1] = 'E'; buf[2] = 'L'; buf[3] = 'F';
    buf[4] = QCOM_MDT_ELFCLASS32; buf[5] = QCOM_MDT_ELFDATA2LSB; buf[6] = 1u;
    putLe32(buf + 28u, QCOM_MDT_EHDR32);
    putLe16(buf + 40u, QCOM_MDT_EHDR32);
    putLe16(buf + 42u, QCOM_MDT_PHDR32);
    putLe16(buf + 44u, 3u);
    UINT8 *p0 = buf + QCOM_MDT_EHDR32;
    putLe32(p0 + 16u, QCOM_MDT_EHDR32 + 3u * QCOM_MDT_PHDR32);
    UINT8 *p1 = p0 + QCOM_MDT_PHDR32;
    putLe32(p1 + 4u, 256u); putLe32(p1 + 16u, 32u); putLe32(p1 + 24u, QCOM_MDT_TYPE_HASH);
    UINT8 *p2 = p1 + QCOM_MDT_PHDR32;
    putLe32(p2 + 0u, QCOM_MDT_PT_LOAD); putLe32(p2 + 4u, 512u);
    putLe32(p2 + 12u, 0x10000000u); putLe32(p2 + 16u, 64u); putLe32(p2 + 20u, 128u);
    putLe32(p2 + 24u, QCOM_MDT_RELOCATABLE);
}

static void seedWindows(void)
{
    std::memset(gSmem, 0, sizeof(gSmem));
    std::memset(gTcsr, 0, sizeof(gTcsr));
    std::memset(gIpcc, 0, sizeof(gIpcc));
    std::memset(gAoss, 0, sizeof(gAoss));
    std::memset(gRsc, 0, sizeof(gRsc));
    std::memset(gCmdDb, 0, sizeof(gCmdDb));
    std::memset(gFakeIpccRegs, 0, sizeof(gFakeIpccRegs));
    std::memset(gFakeRscRegs, 0, sizeof(gFakeRscRegs));
    gIpccWrites = 0u; gRscWrites = 0u; gPeerAuto = FALSE;
    gPeerIpcrtr = 0; gPeerPmic = 0; gNowUs = 2000000ULL;

    const UINT32 toc = kFakeSmemSize - 0x1000u;
    putLe32(gSmem + toc + 0u, 0x434F5424u);
    putLe32(gSmem + toc + 4u, 1u);
    putLe32(gSmem + toc + 8u, 2u);
    putLe32(gSmem + toc + 32u + 0u, kPartAdspOff);
    putLe32(gSmem + toc + 32u + 4u, kPartAdspSize);
    putLe32(gSmem + toc + 32u + 12u, (UINT32)QCOM_SMEM_HOST_APPS | ((UINT32)ADSP_SMEM_REMOTE_PID << 16));
    putLe32(gSmem + toc + 32u + 16u, 64u);
    putLe32(gSmem + kPartAdspOff + 0u, 0x54525024u);
    putLe32(gSmem + kPartAdspOff + 4u, (UINT32)QCOM_SMEM_HOST_APPS | ((UINT32)ADSP_SMEM_REMOTE_PID << 16));
    putLe32(gSmem + kPartAdspOff + 8u, kPartAdspSize);
    putLe32(gSmem + kPartAdspOff + 12u, 32u);
    putLe32(gSmem + kPartAdspOff + 16u, kPartAdspSize);

    putLe32(gSmem + toc + 80u + 0u, kPartGlobalOff);
    putLe32(gSmem + toc + 80u + 4u, kPartGlobalSize);
    putLe32(gSmem + toc + 80u + 12u, (UINT32)QCOM_SMEM_HOST_GLOBAL | ((UINT32)QCOM_SMEM_HOST_GLOBAL << 16));
    putLe32(gSmem + toc + 80u + 16u, 64u);
    putLe32(gSmem + kPartGlobalOff + 0u, 0x54525024u);
    putLe32(gSmem + kPartGlobalOff + 4u, (UINT32)QCOM_SMEM_HOST_GLOBAL | ((UINT32)QCOM_SMEM_HOST_GLOBAL << 16));
    putLe32(gSmem + kPartGlobalOff + 8u, kPartGlobalSize);
    putLe32(gSmem + kPartGlobalOff + 12u, 32u);
    putLe32(gSmem + kPartGlobalOff + 16u, kPartGlobalSize);

    gSmemInOff = smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_SMP2P_IN, 0, QCOM_SMP2P_ITEM_BYTES);
    initSmp2pIn(0u);
    (void)smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_SMP2P_OUT, 0, QCOM_SMP2P_ITEM_BYTES);
    gSmemDescOff = smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_GLINK_DESC, 0, 32u);
    gSmemTxOff = smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_GLINK_TX, 0, kGlinkFifoBytes);
    gSmemRxOff = smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_GLINK_RX, 0, kGlinkFifoBytes);
    const CHAR8 crash[] = "xnu_test_crash";
    (void)smemAddItem(kPartAdspOff, ADSP_SMEM_ITEM_CRASH_REASON, crash, sizeof(crash));

    volatile UINT32 *qmp = reinterpret_cast<volatile UINT32 *>(gAoss);
    qmp[0] = QCOM_QMP_MAGIC; qmp[1] = QCOM_QMP_VERSION; qmp[13] = 0x100u; qmp[14] = 0x40u;

    putLe32(gCmdDb + 4u, QCOM_RPMH_CMD_DB_MAGIC);
    putLe16(gCmdDb + 8u, 1u); putLe16(gCmdDb + 12u, 64u); putLe16(gCmdDb + 14u, 2u);
    std::memcpy(gCmdDb + 144u, "lcx.lvl", 7u);
    putLe32(gCmdDb + 160u, 0x30040u); putLe16(gCmdDb + 164u, 4u); putLe16(gCmdDb + 166u, 0u);
    std::memcpy(gCmdDb + 168u, "lmx.lvl", 7u);
    putLe32(gCmdDb + 184u, 0x30050u); putLe16(gCmdDb + 188u, 4u); putLe16(gCmdDb + 190u, 8u);
    putLe16(gCmdDb + 208u, 0u); putLe16(gCmdDb + 210u, 128u);
    putLe16(gCmdDb + 216u, 0u); putLe16(gCmdDb + 218u, 192u);

    gFakeRscRegs[0] = 0x00030000u;
    gFakeRscRegs[QCOM_RPMH_RSC_HW_CONFIG >> 2] = (3u << 12) | (4u << 27);
    std::memcpy(gRsc, gFakeRscRegs, sizeof(gRsc));
}

static UINT32 ipccRd(VOID *, UINT32 off)
{
    return (off == QCOM_IPCC_REG_RECV_ID) ? QCOM_IPCC_RECV_NONE : gFakeIpccRegs[(off >> 2) & 0xFFu];
}
static VOID ipccWr(VOID *, UINT32 off, UINT32 val)
{
    gIpccWrites++;
    gFakeIpccRegs[(off >> 2) & 0xFFu] = val;
}
static UINT32 rscRd(VOID *, UINT32 off) { return gFakeRscRegs[(off >> 2) & 0x7FFu]; }
static VOID rscWr(VOID *, UINT32 off, UINT32 val)
{
    gRscWrites++;
    gFakeRscRegs[(off >> 2) & 0x7FFu] = val;
    const UINT32 tcsBase = QCOM_SOC_APPS_RSC_TCS_OFFSET;
    if (off >= tcsBase) {
        const UINT32 rel = off - tcsBase;
        const UINT32 slot = rel / QCOM_SOC_APPS_RSC_TCS_DISTANCE;
        const UINT32 soff = rel % QCOM_SOC_APPS_RSC_TCS_DISTANCE;
        if (slot < 3u && soff == 0x24u) {
            const UINT32 base = tcsBase + slot * QCOM_SOC_APPS_RSC_TCS_DISTANCE;
            if ((val & QCOM_RPMH_TCS_AMC_TRIGGER) != 0u) {
                for (UINT32 c = 0u; c < 4u; ++c)
                    gFakeRscRegs[(base + 0x34u + c * 24u + 12u) >> 2] = QCOM_RPMH_CMD_STATUS_DONE;
                gFakeRscRegs[(base + 0x28u) >> 2] = 1u;
            } else if (val == 0u) {
                gFakeRscRegs[(base + 0x28u) >> 2] = 0u;
            }
        }
    }
}
static INT64 scmRaw(VOID *, UINT64 fn, UINT64, UINT64 a0, UINT64, UINT64, UINT64,
                    UINT64 *x1, UINT64 *x6)
{
    if (x1) *x1 = 0u;
    if (x6) *x6 = 0u;
    if ((fn & 0xFFu) == QCOM_SCM_PAS_AUTH_AND_RESET && (UINT32)a0 == BOARD_PAS_ADSP_ID) {
        initSmp2pIn(ADSP_SMP2P_BIT_READY);
    }
    return 0;
}
static INT32 pasMap(VOID *, UINT64, UINT64) { return QCOM_OK; }
static VOID pasUnmap(VOID *, UINT64, UINT64) {}
static INT32 pasLoad(VOID *, UINT32, UINT64, UINT64, UINT64, QcomMdtReadFn, VOID *) { return QCOM_OK; }
static INT32 pasZero(VOID *, UINT64, UINT64) { return QCOM_OK; }
static INT32 openFw(VOID *, BOOL isDtb, AdspFirmwareImageDesc *out)
{
    std::memset(out, 0, sizeof(*out));
    out->mdtBuffer = isDtb ? gDtbElf : gAdspElf;
    out->mdtBufferSize = isDtb ? sizeof(gDtbElf) : sizeof(gAdspElf);
    return QCOM_OK;
}
static UINT64 nowUs(VOID *) { return gNowUs; }
static VOID peerKick(VOID *) {}
static VOID pollHook(VOID *, INT32 step)
{
    if (step == ADSP_STEP_LOAD_STATE) {
        volatile UINT32 *q = reinterpret_cast<volatile UINT32 *>(gAoss);
        if (q[9] == QCOM_QMP_UP) { q[10] = QCOM_QMP_UP; q[5] = QCOM_QMP_UP; }
        if (q[11] == QCOM_QMP_UP) { q[12] = QCOM_QMP_UP; }
        q[q[14] / 4u] = 0u;
    } else if ((step == ADSP_STEP_GLINK || step == ADSP_STEP_CHANNEL_UP) && gPeerAuto) {
        if (gPeerIpcrtr == 0) {
            QcomGlinkFifo tx, rx;
            const QcomGlinkClient cl = { 0, 0 };
            qcom_glink_desc_fifos(reinterpret_cast<volatile UINT32 *>(gSmem + gSmemDescOff),
                                  1u, gSmem + gSmemRxOff, kGlinkFifoBytes,
                                  gSmem + gSmemTxOff, kGlinkFifoBytes, &tx, &rx);
            qcom_glink_init(&gPeerGlink, tx, rx, peerKick, 0);
            gPeerIpcrtr = qcom_glink_channel(&gPeerGlink, "IPCRTR", ADSP_MAX_MESSAGE, 8u,
                                             gPeerIpcrtrBuf, &cl, 0, 1u);
            gPeerPmic = qcom_glink_channel(&gPeerGlink, "PMIC_RTR_ADSP_APPS", ADSP_MAX_MESSAGE, 8u,
                                           gPeerPmicBuf, &cl, 0, 0u);
        }
        (void)qcom_glink_poll(&gPeerGlink);
    }
}

static AdspPlatformOps makeOverride(void)
{
    AdspPlatformOps o = {};
    o.mmio.ipccIoOverride = { 0, ipccRd, ipccWr, 0 };
    o.mmio.rscIoOverride = { 0, rscRd, rscWr, 0 };
    o.mmio.nowContinuousUs = nowUs;
    o.openFirmware = openFw;
    o.pasOps = { 0, pasMap, pasUnmap, pasLoad, pasZero, 0 };
    o.qmpTimeoutMs = 200u;
    o.rpmhTimeoutUs = 10000u;
    o.readyTimeoutMs = 50u;
    o.glinkTxFifoBytes = kGlinkFifoBytes;
    o.pollHook = pollHook;
    return o;
}

static void addAllWindows(IOService *p)
{
    struct { VOID *buf; UINT32 len; UINT64 phys; } w[6] = {
        { gSmem,  sizeof(gSmem),  QCOM_SOC_SMEM_BASE },
        { gTcsr,  sizeof(gTcsr),  QCOM_SOC_TCSR_MUTEX_BASE },
        { gIpcc,  sizeof(gIpcc),  QCOM_SOC_IPCC_BASE },
        { gAoss,  sizeof(gAoss),  QCOM_SOC_AOSS_QMP_BASE },
        { gRsc,   sizeof(gRsc),   QCOM_SOC_APPS_RSC_DRV2_BASE },
        { gCmdDb, sizeof(gCmdDb), QCOM_SOC_CMD_DB_BASE },
    };
    for (unsigned int i = 0u; i < 6u; ++i) {
        IODeviceMemory *m = IODeviceMemory::withBuffer(w[i].buf, w[i].len, w[i].phys);
        p->mockAddDeviceMemory(i, m);
        m->release();
    }
}

static UINT32 propU32(IOService *svc, const char *key, BOOL *found)
{
    OSObject *obj = svc->getProperty(key);
    OSNumber *num = (obj != nullptr) ? OSDynamicCast(OSNumber, obj) : nullptr;
    if (found != nullptr) *found = (num != nullptr) ? TRUE : FALSE;
    return (num != nullptr) ? (UINT32)num->unsigned32BitValue() : 0u;
}

static void testStage0(void)
{
    IOService provider;
    SInt32 score = 0;
    addAllWindows(&provider);
    CHECK(bootArgsStoreInit("piano-adsp=0", "") == TRUE);
    AdspService *svc = new AdspService();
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

static void testStartFailureMissingWindow(void)
{
    IOService provider;
    seedWindows();
    CHECK(bootArgsStoreInit("piano-adsp=1", "") == TRUE);
    /* Add only 5 windows (missing [5] cmd-db). */
    IODeviceMemory *m = IODeviceMemory::withBuffer(gSmem, sizeof(gSmem), QCOM_SOC_SMEM_BASE);
    provider.mockAddDeviceMemory(0u, m); m->release();
    m = IODeviceMemory::withBuffer(gTcsr, sizeof(gTcsr), QCOM_SOC_TCSR_MUTEX_BASE);
    provider.mockAddDeviceMemory(1u, m); m->release();
    m = IODeviceMemory::withBuffer(gIpcc, sizeof(gIpcc), QCOM_SOC_IPCC_BASE);
    provider.mockAddDeviceMemory(2u, m); m->release();
    m = IODeviceMemory::withBuffer(gAoss, sizeof(gAoss), QCOM_SOC_AOSS_QMP_BASE);
    provider.mockAddDeviceMemory(3u, m); m->release();
    m = IODeviceMemory::withBuffer(gRsc, sizeof(gRsc), QCOM_SOC_APPS_RSC_DRV2_BASE);
    provider.mockAddDeviceMemory(4u, m); m->release();

    AdspService *svc = new AdspService();
    CHECK(svc->init() == true);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    svc->release();
    provider.free();
}

static void testStage1Survey(void)
{
    IOService provider;
    seedWindows();
    addAllWindows(&provider);
    CHECK(bootArgsStoreInit("piano-adsp=1", "") == TRUE);
    AdspPlatformOps ov = makeOverride();
    AdspService *svc = new AdspService();
    CHECK(svc->init() == true);
    svc->setPlatformOpsOverride(&ov);
    provider.mockResetMapCount();
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 6u);
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->pollTimer() == nullptr);
    CHECK(gIpccWrites == 0u && gRscWrites == 0u);

    BOOL found = FALSE;
    CHECK(propU32(svc, PROP_ADSP_STAGE, &found) == 0u && found == TRUE);
    CHECK(propU32(svc, PROP_ADSP_UP, &found) == 0u && found == TRUE);
    CHECK(propU32(svc, PROP_ADSP_FATAL, &found) == 0u && found == TRUE);
    CHECK(propU32(svc, PROP_ADSP_FATAL_REPORTS, &found) == 0u && found == TRUE);
    CHECK(propU32(svc, PROP_ADSP_CHARGER_PD, &found) == 0u && found == TRUE);
    CHECK(propU32(svc, PROP_ADSP_LINK_GEN, &found) == 0u && found == TRUE);
    CHECK(propU32(svc, PROP_ADSP_QUIET_MASK, &found) == 0u && found == TRUE);

    AdspHealthSnapshot h = {};
    OSSymbol *sym = OSSymbol::withCString(CROSS_PFN_ADSP_HEALTH);
    CHECK(svc->callPlatformFunction(sym, false, &h, 0, 0, 0) == kIOReturnSuccess);
    CHECK(h.version == ADSP_CONTRACT_VERSION && h.dspUp == FALSE);
    sym->release();

    UsbcConnectorSnapshot usbc = {};
    CHECK(svc->callPlatformFunction(CROSS_PFN_USBC_SNAPSHOT, false, &usbc, 0, 0, 0) ==
          kIOReturnNotReady);
    CHECK(svc->callPlatformFunction(CROSS_PFN_ADSP_HEALTH, false, 0, 0, 0, 0) ==
          kIOReturnBadArgument);

    svc->stop(&provider);
    CHECK(adsp_stage() == DRV_STAGE_INERT);
    svc->release();
    provider.free();
}

static void testStage2StopAndStage3Lifecycle(void)
{
    /* Stage 2 with stop=6 halts at step 5. */
    {
        IOService p;
        seedWindows();
        addAllWindows(&p);
        CHECK(bootArgsStoreInit("piano-adsp=2 piano-adsp-stop=6", "") == TRUE);
        AdspPlatformOps ov = makeOverride();
        AdspService *svc = new AdspService();
        CHECK(svc->init() == true);
        svc->setPlatformOpsOverride(&ov);
        CHECK(svc->start(&p) == true);
        CHECK(svc->pollTimer() == nullptr);
        BOOL found = FALSE;
        CHECK(propU32(svc, PROP_ADSP_STAGE, &found) == 5u && found == TRUE);
        svc->stop(&p);
        svc->release();
        p.free();
    }

    /* Stage 3 active: timer armed, mockFire(), all PFN overloads, sleep/wake, fatal latch. */
    {
        IOService p;
        seedWindows();
        addAllWindows(&p);
        gPeerAuto = TRUE;
        CHECK(bootArgsStoreInit("piano-adsp=3", "") == TRUE);
        AdspPlatformOps ov = makeOverride();
        AdspService *svc = new AdspService();
        CHECK(svc->init() == true);
        svc->setPlatformOpsOverride(&ov);
        CHECK(svc->start(&p) == true);
        CHECK(svc->pollTimer() != nullptr && svc->pollTimer()->mockIsArmed() == true);
        CHECK(svc->pollTimer()->mockFire() == true);
        CHECK(svc->pollTimer()->mockIsArmed() == true);
        CHECK(svc->pollTimer()->mockFireCount() == 1u);

        /* Complete peer QRTR HELLO so PianoAdspUp becomes 1. */
        UINT8 hello[52] = {};
        putLe32(hello + 0u, ADSP_QRTR_VERSION);
        putLe32(hello + 4u, ADSP_QRTR_HELLO);
        putLe32(hello + 8u, 7u);
        putLe32(hello + 12u, ADSP_QRTR_PORT_CTRL);
        putLe32(hello + 20u, 20u);
        putLe32(hello + 24u, ADSP_QRTR_LOCAL_NODE);
        putLe32(hello + 28u, ADSP_QRTR_PORT_CTRL);
        putLe32(hello + 32u, ADSP_QRTR_HELLO);
        for (UINT32 round = 0u; round < 6u; ++round) {
            CHECK(qcom_glink_poll(&gPeerGlink) >= 0);
            CHECK(svc->pollNow() == true);
        }
        CHECK(qcom_glink_poll(&gPeerGlink) >= 0);
        CHECK(qcom_glink_send(&gPeerGlink, gPeerIpcrtr, hello, sizeof(hello)) == QcomGlinkOk);
        CHECK(svc->pollNow() == true);

        BOOL found = FALSE;
        CHECK(propU32(svc, PROP_ADSP_STAGE, &found) == 20u && found == TRUE);
        CHECK(propU32(svc, PROP_ADSP_UP, &found) == 1u && found == TRUE);

        /* Send AltMode notify + UCSI status response from peer over PMIC GLINK. */
        UINT8 pan[32] = {};
        putLe32(pan + 0u, ADSP_PMIC_OWNER_ALTMODE);
        putLe32(pan + 4u, ADSP_PMIC_TYPE_NOTIFY);
        putLe32(pan + 8u, ((UINT32)ADSP_ALTMODE_SVID_DP << 16) | ADSP_ALTMODE_OP_NOTIFY);
        pan[12] = 0u; pan[13] = 0u; pan[14] = 2u; pan[20] = 0x43u;
        CHECK(qcom_glink_poll(&gPeerGlink) >= 0);
        CHECK(qcom_glink_send(&gPeerGlink, gPeerPmic, pan, sizeof(pan)) == QcomGlinkOk);

        UINT8 ucsi[ADSP_UCSI_RESP_V1_BYTES] = {};
        putLe32(ucsi + 0u, ADSP_PMIC_OWNER_UCSI);
        putLe32(ucsi + 4u, ADSP_PMIC_TYPE_REQ_RESP);
        putLe32(ucsi + 8u, ADSP_UCSI_OP_READ);
        putLe16(ucsi + 12u, 0x0110u);
        putLe32(ucsi + 16u, ADSP_UCSI_CCI_CMD_COMPLETE | (9u << 8));
        ucsi[20] = ADSP_UCSI_CMD_GET_CONN_STATUS;
        ucsi[22] = 1u;
        putLe32(ucsi + 28u, (5u << 16) | BIT(19) | (2u << 29)); /* Type-C 3A, connected, UFP partner -> HOST */
        CHECK(qcom_glink_send(&gPeerGlink, gPeerPmic, ucsi, sizeof(ucsi)) == QcomGlinkOk);
        CHECK(svc->pollNow() == true);

        UsbcPortEvent pe = {};
        OSSymbol *peSym = OSSymbol::withCString(CROSS_PFN_ADSP_PORT_EVENT);
        BOOL doAck = TRUE;
        CHECK(svc->callPlatformFunction(peSym, false, &pe, &doAck, 0, 0) == kIOReturnSuccess);
        CHECK(pe.muxMode == USBC_MUX_DP_4LANE && pe.hpdAsserted == TRUE);
        CHECK(svc->callPlatformFunction(CROSS_PFN_ADSP_PORT_EVENT, false, 0, 0, 0, 0) ==
              kIOReturnSuccess);
        peSym->release();

        UsbcConnectorSnapshot snap = {};
        OSSymbol *usbcSym = OSSymbol::withCString(CROSS_PFN_USBC_SNAPSHOT);
        CHECK(svc->callPlatformFunction(usbcSym, false, &snap, 0, 0, 0) == kIOReturnSuccess);
        CHECK(snap.valid == TRUE && snap.connected == TRUE && snap.role == USBC_ROLE_HOST &&
              snap.contractMv == 5000u && snap.contractMa == 3000u);
        CHECK(svc->callPlatformFunction(CROSS_PFN_USBC_SNAPSHOT, false, 0, 0, 0, 0) ==
              kIOReturnBadArgument);
        usbcSym->release();

        /* Sleep / IOPlatformWakeAction toggle quietMask bit 0. */
        CHECK(svc->callPlatformFunction("IOPlatformSleepAction", false, 0, 0, 0, 0) ==
              kIOReturnSuccess);
        CHECK((propU32(svc, PROP_ADSP_QUIET_MASK, &found) & ADSP_QUIET_SLEEP) != 0u);
        OSSymbol *wakeSym = OSSymbol::withCString("IOPlatformWakeAction");
        CHECK(svc->callPlatformFunction(wakeSym, false, 0, 0, 0, 0) == kIOReturnSuccess);
        CHECK((propU32(svc, PROP_ADSP_QUIET_MASK, &found) & ADSP_QUIET_SLEEP) == 0u);
        wakeSym->release();

        /* Unknown PFN falls through to IOService -> kIOReturnUnsupported. */
        CHECK(svc->callPlatformFunction("piano-adsp-unknown", false, 0, 0, 0, 0) ==
              kIOReturnUnsupported);

        /* Fatal latch updates PianoAdspFatal / PianoAdspUp / PianoAdspFatalReports. */
        initSmp2pIn(ADSP_SMP2P_BIT_READY | ADSP_SMP2P_BIT_FATAL);
        CHECK(svc->pollNow() == false);
        CHECK(propU32(svc, PROP_ADSP_FATAL, &found) == 1u);
        CHECK(propU32(svc, PROP_ADSP_UP, &found) == 0u);
        CHECK(propU32(svc, PROP_ADSP_FATAL_REPORTS, &found) == 1u);

        svc->stop(&p);
        CHECK(svc->pollTimer() == nullptr);
        CHECK(svc->callPlatformFunction(CROSS_PFN_ADSP_HEALTH, false, &snap, 0, 0, 0) ==
              kIOReturnNotReady);
        svc->release();
        p.free();
    }
}

int main(void)
{
    buildElf(gDtbElf, sizeof(gDtbElf));
    buildElf(gAdspElf, sizeof(gAdspElf));
    QcomScmOps scm = {};
    scm.rawSmc = scmRaw;
    CHECK(qcomScmSetOps(&scm) == QCOM_OK);

    testStage0();
    testStartFailureMissingWindow();
    testStage1Survey();
    testStage2StopAndStage3Lifecycle();

    adsp_reset();
    adsp_bind_ops(0);
    qcomScmSetOps(0);

    if (gFailures != 0) {
        std::fprintf(stderr, "adsp_xnu_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    std::printf("adsp_xnu_test: PASS: %d checks\n", gChecks);
    return 0;
}
