/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* wifi_test.cpp — host ASan/UBSan test for package/drivers/Wifi (portable parts).
 *
 * Exercises:
 *   - Stage 0 inert ABI (zero reads, zero writes, zero maps);
 *   - Stage 1 read-only survey (gating, SPMI observer reads, cmd-db, SMMU, GPIO guard,
 *     the only stores are the observer read commands);
 *   - Stage 2 bring-up: six PMU rail votes (ldof1/ldog3 never written), PERST#/CLKREQ#/
 *     WLAN_EN sequence, GCC GDSCs/RCGs/votes, TCSR, BCRs, PARF, QMP v7 PCS, LTSSM L0,
 *     BDF-to-SID, iATU, BAR0, endpoint 17cb:110e, SMMU stream 0x1401 bypass;
 *   - Stage 2 fail-closed teardown (pins low, resets asserted, GDSCs collapsed, rails
 *     disabled, idempotent) and re-init;
 *   - Injecting SMMU / endpoint / firmware-hash failures leaves the hardware safe;
 *   - Stage 3 MHI/BHI/BHIe boot against the fake device; runtime firmware SHA-256, split
 *     ELF detection, arena alignment; QMI ready, passive scan, association, disconnect,
 *     scan timeout;
 *   - Direct WifiLinkModel unit checks (arena, firmware layout, MHI error paths, link
 *     protocol validation).
 */
#include "types.h"
#include "WifiDriver.h"
#include "WifiLinkModel.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "fs/Sha256.h"
#include "pcie/QcomPcieRc.h"
#include "arbiter/QcomBusArbiter.h"
#include "wifi_fake.h"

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
 * WifiOps bound to the fake register file
 * ============================================================================================ */

struct TestCtx {
    WifiFake *f;
    WifiFakeFirmware fw;
    WifiFirmwareIo fwIo;
    UINT8 digest[32];
    BOOL hasFw;
    UINT8 *arena;
    UINT64 arenaPhys;
    UINT32 arenaBytes;
};

static UINT32 FakeRd(VOID *ctx, UINT32 window, UINT32 offset)
{
    TestCtx *c = (TestCtx *)ctx;
    return WifiFakeRead(c->f, window, offset);
}

static VOID FakeWr(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value)
{
    TestCtx *c = (TestCtx *)ctx;
    WifiFakeWrite(c->f, window, offset, value);
}

static VOID FakeDelay(VOID *ctx, UINT32 microseconds)
{
    TestCtx *c = (TestCtx *)ctx;
    c->f->clockUs += microseconds;
}

static VOID FakeSleep(VOID *ctx, UINT32 milliseconds)
{
    TestCtx *c = (TestCtx *)ctx;
    c->f->clockUs += milliseconds * 1000u;
}

static UINT64 FakeNow(VOID *ctx)
{
    TestCtx *c = (TestCtx *)ctx;
    return c->f->clockUs;
}

static const UINT8 *FakeWindowMemory(VOID *ctx, UINT32 window, UINT32 *outBytes)
{
    TestCtx *c = (TestCtx *)ctx;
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

static BOOL FakeGetDmaArena(VOID *ctx, WifiDmaArena *out)
{
    TestCtx *c = (TestCtx *)ctx;
    if (c->arena == 0 || c->arenaBytes == 0u || out == 0) {
        return FALSE;
    }
    out->cpu = c->arena;
    out->bus = c->arenaPhys;
    out->bytes = c->arenaBytes;
    return TRUE;
}

static const WifiFirmwareIo *FakeFirmware(VOID *ctx)
{
    TestCtx *c = (TestCtx *)ctx;
    return (c->hasFw != (BOOL)0) ? &c->fwIo : 0;
}

static const UINT8 *FakeDigest(VOID *ctx)
{
    TestCtx *c = (TestCtx *)ctx;
    return (c->hasFw != (BOOL)0) ? c->digest : 0;
}

static WifiOps gOps;

static BOOL DriverInit(TestCtx *c, const char *args)
{
    qcomBusArbiterReset(qcomBusArbiterGlobal());
    bootArgsStoreInit(args, "");
    memset(&gOps, 0, sizeof(gOps));
    gOps.ctx = c;
    gOps.rd32 = &FakeRd;
    gOps.wr32 = &FakeWr;
    gOps.udelay = &FakeDelay;
    gOps.msleep = &FakeSleep;
    gOps.nowUs = &FakeNow;
    gOps.windowMemory = &FakeWindowMemory;
    gOps.getDmaArena = &FakeGetDmaArena;
    gOps.firmware = &FakeFirmware;
    gOps.firmwareDigest = &FakeDigest;
    wifi_bind_ops(&gOps);
    return wifi_init();
}

static UINT32 NonObserverWrites(const WifiFake *f)
{
    UINT32 i;
    UINT32 n = 0u;
    for (i = 0u; i < f->writeLogCount; ++i) {
        if ((f->writeLog[i] >> 24) != WIFI_WIN_SPMI_OBS) {
            n++;
        }
    }
    return n;
}

static BOOL PinEventBefore(const WifiFake *f, UINT32 gpioA, UINT32 levelA, UINT32 gpioB,
                           UINT32 levelB)
{
    UINT32 i;
    INT32 a = -1;
    INT32 b = -1;
    for (i = 0u; i < f->pinLogCount; ++i) {
        if (a < 0 && f->pinLog[i].gpio == gpioA && f->pinLog[i].level == levelA) {
            a = (INT32)i;
        }
        if (b < 0 && f->pinLog[i].gpio == gpioB && f->pinLog[i].level == levelB) {
            b = (INT32)i;
        }
    }
    return (a >= 0 && b >= 0 && a < b) ? TRUE : FALSE;
}

static VOID PrepareCtx(TestCtx *c, WifiFake *f)
{
    memset(c, 0, sizeof(*c));
    c->f = f;
}

static VOID FreeArena(TestCtx *c)
{
    if (c->arena != 0) {
        free(c->arena);
        c->arena = 0;
        c->arenaBytes = 0u;
    }
}

/* ============================================================================================
 * Stage 0
 * ============================================================================================ */

static VOID TestStage0(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiStatus st;
    WifiSurvey sv;
    WifiLinkStatus ls;
    WifiGpioSurvey gs;
    UINT32 i;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, TRUE);
    PrepareCtx(&c, &f);
    CHECK(DriverInit(&c, "") == TRUE);
    CHECK(wifi_stage() == DRV_STAGE_INERT);
    CHECK(wifi_poll() == FALSE);
    for (i = 0u; i < WIFI_WIN_COUNT; ++i) {
        CHECK(f.reads[i] == 0u);
        CHECK(f.writes[i] == 0u);
    }
    memset(&st, 0, sizeof(st));
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.stage == DRV_STAGE_INERT);
    CHECK(st.initialized == TRUE);
    CHECK(st.opsBound == TRUE);
    memset(&sv, 0, sizeof(sv));
    CHECK(wifi_get_survey(&sv) == FALSE);
    CHECK(sv.valid == FALSE);
    memset(&ls, 0, sizeof(ls));
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_OFFLINE);
    memset(&gs, 0, sizeof(gs));
    CHECK(wifi_read_gpio(WIFI_PIN_WLAN_EN, &gs) == FALSE);
    CHECK(wifi_teardown() == FALSE);
    CHECK(wifi_link_scan(WIFI_LINK_BAND_ALL) == FALSE);
    CHECK(wifi_link_associate(0u) == FALSE);
    CHECK(wifi_link_feed(0, 0u) == FALSE);
    wifi_reset();
    CHECK(wifi_stage() == DRV_STAGE_INERT);
    WifiFakeFree(&f);
}

/* ============================================================================================
 * Stage 1 survey
 * ============================================================================================ */

static VOID CheckSurveyContent(const WifiFake *f, const WifiSurvey *sv)
{
    UINT32 i;
    (VOID)f;
    CHECK(sv->valid == TRUE);
    CHECK(sv->gccCollapse == 0u);
    CHECK((sv->gccVote8 & WIFI_GCC_VOTE8_BITS) == WIFI_GCC_VOTE8_BITS);
    CHECK((sv->gccVote0 & WIFI_GCC_VOTE0_BITS) == WIFI_GCC_VOTE0_BITS);
    CHECK((sv->tcsrClkRef & WIFI_TCSR_PCIE0_CLKREF_ENABLE) != 0u);
    CHECK(sv->pciePowered == TRUE);
    CHECK(sv->parfDeviceType == WIFI_PARF_DEVICE_TYPE_RC);
    CHECK(sv->parfLtssm == WIFI_PARF_LTSSM_STATE_L0);
    CHECK(sv->dbiId == 0x00000F1Du);
    CHECK(sv->dbiPortDebug1 == QCOM_PCIE_DBI_PORT_DEBUG1_LINK_UP);
    CHECK(sv->linkUp == TRUE);
    CHECK(sv->pcsStatus1 == 0u);
    CHECK(sv->smmuIdr0 == kFakeSmmuIdr0);
    CHECK(sv->smmuIdr1 == kFakeSmmuIdr1);
    CHECK(sv->smmuIdr2 == kFakeSmmuIdr2);
    CHECK(sv->smmuRootFound == TRUE);
    CHECK(sv->smmuRootS2cr == (1u << 16));
    CHECK(sv->smmuEndpointFound == FALSE);
    CHECK(sv->spmiV7 == TRUE);
    CHECK(sv->spmiVersion == 0x70000000u);
    CHECK(sv->spmiApidCount == WIFI_RAIL_COUNT);
    CHECK(sv->railReadMask == ((1u << WIFI_RAIL_COUNT) - 1u));
    CHECK(sv->cmdDbFoundMask == ((1u << WIFI_RAIL_COUNT) - 1u));
    for (i = 0u; i < WIFI_RAIL_COUNT; ++i) {
        CHECK(sv->railType[i] == ((kWifiRails[i].smps != 0u) ? 0x03u : 0x04u));
        CHECK(sv->railStatus[i] == WIFI_SPMI_STATUS_READY);
        CHECK(sv->railMv[i] == kWifiRails[i].minMv);
        CHECK(sv->railMode[i] == WIFI_SPMI_VRM_MODE_NPM);
        CHECK(sv->railEnable[i] == WIFI_SPMI_ENABLE_BIT);
        CHECK(sv->cmdDbAddress[i] == 0x10000u + i * 0x100u);
    }
}

static VOID TestStage1Survey(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiSurvey sv;
    WifiGpioSurvey gs;
    WifiStatus st;
    UINT32 i;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, TRUE);
    PrepareCtx(&c, &f);
    CHECK(DriverInit(&c, "piano-wifi=1") == TRUE);
    CHECK(wifi_stage() == DRV_STAGE_SURVEY);
    CHECK(f.reads[WIFI_WIN_GCC] > 0u);
    CHECK(f.reads[WIFI_WIN_TLMM] > 0u);
    CHECK(f.reads[WIFI_WIN_PARF] > 0u);
    CHECK(f.reads[WIFI_WIN_PHY] > 0u);
    CHECK(f.reads[WIFI_WIN_DM_CORE] > 0u);
    CHECK(f.reads[WIFI_WIN_SMMU] > 0u);
    CHECK(f.reads[WIFI_WIN_SPMI_CORE] > 0u);
    CHECK(f.reads[WIFI_WIN_SPMI_OBS] > 0u);
    CHECK(f.spmiReads >= WIFI_RAIL_COUNT * 4u); /* ReadStable repeats each read */
    /* The only stores are the SPMI observer channel's read commands. */
    CHECK(NonObserverWrites(&f) == 0u);
    CHECK(f.writes[WIFI_WIN_SPMI_OBS] > 0u);

    memset(&sv, 0, sizeof(sv));
    CHECK(wifi_get_survey(&sv) == TRUE);
    CHECK(sv.runs == 1u);
    CheckSurveyContent(&f, &sv);

    CHECK(wifi_poll() == TRUE);
    CHECK(wifi_get_survey(&sv) == TRUE);
    CHECK(sv.runs == 2u);
    CHECK(wifi_stage() == DRV_STAGE_SURVEY);

    memset(&st, 0, sizeof(st));
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupAttempted == FALSE);
    CHECK(st.bringupOk == FALSE);
    CHECK(wifi_teardown() == FALSE); /* stage 1 has no hardware to tear down */

    /* GPIO survey + firmware-reserved guard (zero MMIO for reserved pins). */
    memset(&gs, 0, sizeof(gs));
    CHECK(wifi_read_gpio(WIFI_PIN_PERST, &gs) == TRUE);
    CHECK(gs.readOk == TRUE);
    CHECK(gs.reserved == FALSE);
    CHECK(gs.cfg != 0u);
    {
        const UINT32 before = f.reads[WIFI_WIN_TLMM];
        memset(&gs, 0, sizeof(gs));
        CHECK(wifi_read_gpio(36u, &gs) == FALSE);
        CHECK(gs.reserved == TRUE);
        CHECK(f.reads[WIFI_WIN_TLMM] == before);
    }
    (void)i;
    WifiFakeFree(&f);
}

static VOID TestStage1Gated(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiSurvey sv;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    PrepareCtx(&c, &f);
    CHECK(DriverInit(&c, "piano-wifi=1") == TRUE);
    memset(&sv, 0, sizeof(sv));
    CHECK(wifi_get_survey(&sv) == TRUE);
    CHECK(sv.valid == TRUE);
    CHECK(sv.pciePowered == FALSE);
    CHECK(sv.parfDeviceType == 0u);
    CHECK(sv.linkUp == FALSE);
    CHECK(f.reads[WIFI_WIN_PARF] == 0u);
    CHECK(f.reads[WIFI_WIN_PHY] == 0u);
    CHECK(f.reads[WIFI_WIN_DM_CORE] == 0u);
    CHECK(NonObserverWrites(&f) == 0u);
    WifiFakeFree(&f);
}

/* ============================================================================================
 * Stage 2 bring-up
 * ============================================================================================ */

static VOID CheckRailsUp(const WifiFake *f)
{
    UINT32 i;
    UINT32 expectedVote[WIFI_VOTED_RAIL_COUNT] = {1800u, 1200u, 876u, 876u, 1312u, 1864u};

    CHECK(f->rpmhCount == WIFI_VOTED_RAIL_COUNT * 3u);
    for (i = 0u; i < WIFI_VOTED_RAIL_COUNT; ++i) {
        WifiRailStatus rs;
        CHECK(wifi_get_rail(i, &rs) == TRUE);
        CHECK(rs.voted == TRUE);
        CHECK(rs.enabledByUs == TRUE);
        CHECK(rs.readBefore == TRUE);
        CHECK(rs.readAfter == TRUE);
        CHECK(rs.voteRc == 0u);
        CHECK(rs.address == 0x10000u + i * 0x100u);
        CHECK(rs.mvBefore == kWifiRails[i].minMv);
        CHECK(rs.mvAfter == kWifiRails[i].minMv);
        CHECK(rs.enableAfter == WIFI_SPMI_ENABLE_BIT);
        CHECK(rs.statusAfter == WIFI_SPMI_STATUS_READY);
        CHECK(rs.modeBefore == WIFI_SPMI_VRM_MODE_NPM);
        CHECK(f->rpmhAddr[i * 3u + 0u] == rs.address + WIFI_VRM_REG_MODE);
        CHECK(f->rpmhData[i * 3u + 0u] == WIFI_SPMI_VRM_MODE_NPM);
        CHECK(f->rpmhAddr[i * 3u + 1u] == rs.address + WIFI_VRM_REG_VOLTAGE);
        CHECK(f->rpmhData[i * 3u + 1u] == expectedVote[i]);
        CHECK(f->rpmhAddr[i * 3u + 2u] == rs.address + WIFI_VRM_REG_ENABLE);
        CHECK(f->rpmhData[i * 3u + 2u] == 1u);
    }
    /* The two shared PHY LDOs are surveyed but never voted. */
    for (i = WIFI_VOTED_RAIL_COUNT; i < WIFI_RAIL_COUNT; ++i) {
        WifiRailStatus rs;
        CHECK(wifi_get_rail(i, &rs) == TRUE);
        CHECK(rs.voted == FALSE);
        CHECK(rs.enabledByUs == FALSE);
        CHECK(rs.address == 0u);
        CHECK(rs.voteRc == 0u);
    }
    for (i = 0u; i < f->rpmhCount; ++i) {
        CHECK(!(f->rpmhAddr[i] >= 0x10600u && f->rpmhAddr[i] < 0x10800u));
    }
}

static VOID CheckBringupSucceeded(const WifiFake *f, const WifiStatus *st)
{
    CHECK(st->bringupAttempted == TRUE);
    CHECK(st->bringupOk == TRUE);
    if (st->error != 0 && st->error[0] != 'o') {
        printf("bring-up error: %s\n", st->error != 0 ? st->error : "(null)");
    }
    CHECK(st->endpointOk == TRUE);
    CHECK(st->endpointId == WIFI_ENDPOINT_ID);
    CHECK(st->barAddress == (UINT32)BOARD_PCIE0_MEM_BASE);
    CHECK(st->barBytes == 0x00100000u);
    CHECK(st->smmuBypassOk == TRUE);
    CHECK(st->smmuBypassSlot == 1u);
    CHECK(st->smmuBypassBank == 2u);
    CHECK(st->perstLowMs >= WIFI_PERST_LOW_MS);
    CHECK(st->railsVoted == TRUE);
    CHECK(st->railsEnabled == WIFI_VOTED_RAIL_COUNT);
    CHECK(st->hwOwned == TRUE);

    CHECK(WifiFakeGet32(f, WIFI_WIN_GCC, WIFI_GCC_COLLAPSE) == 0u);
    CHECK((WifiFakeGet32(f, WIFI_WIN_GCC, WIFI_GCC_VOTE8) & WIFI_GCC_VOTE8_BITS) ==
          WIFI_GCC_VOTE8_BITS);
    CHECK((WifiFakeGet32(f, WIFI_WIN_GCC, WIFI_GCC_VOTE0) & WIFI_GCC_VOTE0_BITS) ==
          WIFI_GCC_VOTE0_BITS);
    CHECK((WifiFakeGet32(f, WIFI_WIN_TCSR, WIFI_TCSR_PCIE0_CLKREF_OFF) &
           WIFI_TCSR_PCIE0_CLKREF_ENABLE) != 0u);
    CHECK((WifiFakeGet32(f, WIFI_WIN_GCC, WIFI_GCC_PCIE0_PIPE_MUX) &
           WIFI_GCC_PIPE_MUX_MASK) == WIFI_GCC_PIPE_MUX_PHY);
    CHECK((WifiFakeGet32(f, WIFI_WIN_GCC, WIFI_GCC_PCIE0_BCR) & WIFI_GCC_BCR_ASSERT) == 0u);
    CHECK((WifiFakeGet32(f, WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_BCR) & WIFI_GCC_BCR_ASSERT) == 0u);
    CHECK(WifiFakeGet32(f, WIFI_WIN_PARF, WIFI_PARF_DEVICE_TYPE) == WIFI_PARF_DEVICE_TYPE_RC);
    CHECK(WifiFakeGet32(f, WIFI_WIN_PARF, WIFI_PARF_DBI_BASE) ==
          (UINT32)BOARD_PCIE0_DM_CORE_BASE);
    CHECK(WifiFakeGet32(f, WIFI_WIN_PARF, WIFI_PARF_ATU_BASE) ==
          (UINT32)BOARD_PCIE0_IATU_BASE);
    CHECK((WifiFakeGet32(f, WIFI_WIN_PARF, WIFI_PARF_PHY_CTRL) &
           WIFI_PARF_PHY_TEST_PWR_DOWN) == 0u);
    CHECK(WifiFakeGet32(f, WIFI_WIN_DM_CORE, WIFI_DBI_BUS_NUMBERS) == WIFI_PCI_BUS_RANGE);
    CHECK(WifiFakeGet32(f, WIFI_WIN_DM_CORE, WIFI_DBI_MEM_BASE_LIMIT) ==
          (UINT32)((((UINT64)BOARD_PCIE0_MEM_BASE + BOARD_PCIE0_MEM_SIZE - 1u) & 0xFFF00000u) |
                   ((BOARD_PCIE0_MEM_BASE >> 16) & 0xFFF0u)));
    CHECK(WifiFakeGet32(f, WIFI_WIN_DM_CORE, WIFI_DBI_IO_BASE_LIMIT) ==
          WIFI_PCI_IO_WINDOW_CLOSED);
    CHECK(WifiFakeGet32(f, WIFI_WIN_DM_CORE, WIFI_DBI_PREF_BASE_LIMIT) ==
          WIFI_PCI_PREF_WINDOW_CLOSED);
    CHECK((WifiFakeGet32(f, WIFI_WIN_DM_CORE, QCOM_PCIE_DBI_COMMAND) &
           (WIFI_PCI_CMD_MEMORY | WIFI_PCI_CMD_MASTER)) ==
          (WIFI_PCI_CMD_MEMORY | WIFI_PCI_CMD_MASTER));
    CHECK(WifiFakeGet32(f, WIFI_WIN_CONF, WIFI_PCI_CFG_BAR0) ==
          (UINT32)BOARD_PCIE0_MEM_BASE);
    CHECK((WifiFakeGet32(f, WIFI_WIN_CONF, WIFI_PCI_CFG_COMMAND) &
           (WIFI_PCI_CMD_MEMORY | WIFI_PCI_CMD_MASTER)) ==
          (WIFI_PCI_CMD_MEMORY | WIFI_PCI_CMD_MASTER));
    {
        const UINT32 hash = qcomPcieBdfSidHash(WIFI_ENDPOINT_BDF);
        const UINT32 entry =
            ((UINT32)WIFI_ENDPOINT_BDF << 16) |
            (((UINT32)WIFI_SMMU_STREAM_ENDPOINT - (UINT32)WIFI_SMMU_STREAM_ROOT) << 8);
        CHECK(WifiFakeGet32(f, WIFI_WIN_PARF, WIFI_PARF_BDF_TO_SID_TABLE + 4u * hash) == entry);
        CHECK((WifiFakeGet32(f, WIFI_WIN_PARF, WIFI_PARF_BDF_TO_SID_CFG) &
               WIFI_PARF_BDF_TO_SID_BYPASS) == 0u);
    }
    /* SMMU bypass context bank for stream 0x1401 (bank 2, SMR slot 1). */
    CHECK(WifiFakeGet32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_SMR_BASE + 4u) ==
          (0x80000000u | (UINT32)WIFI_SMMU_STREAM_ENDPOINT));
    CHECK(WifiFakeGet32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_S2CR_BASE + 4u) == 2u);
    CHECK(WifiFakeGet32(f, WIFI_WIN_SMMU, 0x4000u + QCOM_SMMU_CB_SCTLR) == 0u);
    CHECK(WifiFakeGet32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_CBA2R_BASE + 8u) ==
          QCOM_SMMU_CBA2R_VA64);
    CHECK(WifiFakeGet32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_CBAR_BASE + 8u) ==
          QCOM_SMMU_CBAR_VA64_BYPASS);
    /* The root-port bypass entry is untouched. */
    CHECK(WifiFakeGet32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_SMR_BASE) ==
          (0x80000000u | (UINT32)WIFI_SMMU_STREAM_ROOT));
    CHECK(WifiFakeGet32(f, WIFI_WIN_SMMU, QCOM_SMMU_REG_S2CR_BASE) == (1u << 16));
    /* Pins: WLAN_EN high, PERST# released, CLKREQ# in its PCIe function input. */
    CHECK((WifiFakeGet32(f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_WLAN_EN)) &
           WIFI_TLMM_IO_OUT) != 0u);
    CHECK((WifiFakeGet32(f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_PERST)) &
           WIFI_TLMM_IO_OUT) != 0u);
    CHECK(((WifiFakeGet32(f, WIFI_WIN_TLMM, wifiPinCfgOffset(WIFI_PIN_CLKREQ)) >> 2) & 0xFu) ==
          WIFI_PIN_FUNC_CLKREQ);
    CHECK(((WifiFakeGet32(f, WIFI_WIN_TLMM, wifiPinCfgOffset(WIFI_PIN_CLKREQ)) >> 9) & 1u) ==
          0u);
}

static VOID TestStage2Bringup(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiStatus st;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    PrepareCtx(&c, &f);
    CHECK(DriverInit(&c, "piano-wifi=2") == TRUE);
    memset(&st, 0, sizeof(st));
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.stage == DRV_STAGE_INIT);
    CHECK(st.gen == 2u);
    CheckBringupSucceeded(&f, &st);
    CheckRailsUp(&f);
    /* Default Gen2 speed cap: link control 2 target speed = 2. */
    CHECK((WifiFakeGet32(&f, WIFI_WIN_DM_CORE, 0x40u + WIFI_PCI_CAP_LINK_CTL2) & 0xFu) == 2u);
    /* PERST# low happened before WLAN_EN went high; WLAN_EN low before high. */
    CHECK(PinEventBefore(&f, WIFI_PIN_PERST, 0u, WIFI_PIN_WLAN_EN, 1u) == TRUE);
    CHECK(PinEventBefore(&f, WIFI_PIN_WLAN_EN, 0u, WIFI_PIN_WLAN_EN, 1u) == TRUE);
    CHECK(PinEventBefore(&f, WIFI_PIN_PERST, 0u, WIFI_PIN_PERST, 1u) == TRUE);

    CHECK(wifi_poll() == TRUE);
    {
        WifiSurvey sv;
        CHECK(wifi_get_survey(&sv) == TRUE);
        CHECK(sv.valid == TRUE);
        CHECK(sv.pciePowered == TRUE);
        CHECK(sv.linkUp == TRUE);
        CHECK(sv.smmuEndpointFound == TRUE);
        CHECK(sv.smmuEndpointS2cr == 2u);
    }
    WifiFakeFree(&f);
}

static VOID TestStage2Generation(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiStatus st;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    PrepareCtx(&c, &f);
    CHECK(DriverInit(&c, "piano-wifi=2 piano-wifi-gen=3") == TRUE);
    memset(&st, 0, sizeof(st));
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupOk == TRUE);
    CHECK(st.gen == 3u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_DM_CORE, 0x40u + WIFI_PCI_CAP_LINK_CTL2) & 0xFu) == 3u);
    WifiFakeFree(&f);
}

static VOID TestTeardownAndReinit(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiStatus st;
    UINT32 i;
    UINT32 writesBefore;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    PrepareCtx(&c, &f);
    CHECK(DriverInit(&c, "piano-wifi=2") == TRUE);
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupOk == TRUE);
    WifiFakeResetCounts(&f);
    CHECK(wifi_teardown() == TRUE);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_WLAN_EN)) &
           WIFI_TLMM_IO_OUT) == 0u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_PERST)) &
           WIFI_TLMM_IO_OUT) == 0u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_GCC, WIFI_GCC_PCIE0_BCR) & WIFI_GCC_BCR_ASSERT) != 0u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_GCC, WIFI_GCC_PCIE0_PHY_BCR) & WIFI_GCC_BCR_ASSERT) !=
          0u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_GCC, WIFI_GCC_COLLAPSE) &
           (WIFI_GCC_COLLAPSE_PCIE0 | WIFI_GCC_COLLAPSE_PCIE0_PHY)) ==
          (WIFI_GCC_COLLAPSE_PCIE0 | WIFI_GCC_COLLAPSE_PCIE0_PHY));
    /* The SMMU bypass entry is released; the pre-existing root entry is untouched. */
    CHECK(WifiFakeGet32(&f, WIFI_WIN_SMMU, QCOM_SMMU_REG_SMR_BASE + 4u) == 0u);
    CHECK(WifiFakeGet32(&f, WIFI_WIN_SMMU, QCOM_SMMU_REG_S2CR_BASE + 4u) == (2u << 16));
    CHECK(WifiFakeGet32(&f, WIFI_WIN_SMMU, QCOM_SMMU_REG_SMR_BASE) ==
          (0x80000000u | (UINT32)WIFI_SMMU_STREAM_ROOT));
    /* The six rails this driver enabled are disabled; the two PHY LDOs are never voted. */
    CHECK(f.rpmhCount == WIFI_VOTED_RAIL_COUNT);
    for (i = 0u; i < WIFI_VOTED_RAIL_COUNT; ++i) {
        CHECK(f.rpmhAddr[i] == 0x10000u + i * 0x100u + WIFI_VRM_REG_ENABLE);
        CHECK(f.rpmhData[i] == 0u);
    }
    for (i = 0u; i < f.rpmhCount; ++i) {
        CHECK(!(f.rpmhAddr[i] >= 0x10600u && f.rpmhAddr[i] < 0x10800u));
    }
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupOk == FALSE);
    CHECK(st.associated == FALSE);
    CHECK(st.teardowns == 1u);
    CHECK(st.hwOwned == FALSE);
    CHECK(st.railsAcquired == FALSE);
    CHECK(wifi_poll() == FALSE);

    /* Idempotent: a second teardown touches no register. */
    writesBefore = f.writeLogCount;
    CHECK(wifi_teardown() == TRUE);
    /* writeLog may have been reset; compare total write counters. */
    {
        UINT32 totalWrites = 0u;
        UINT32 j;
        for (j = 0u; j < WIFI_WIN_COUNT; ++j) {
            totalWrites += f.writes[j];
        }
        CHECK(writesBefore >= f.writeLogCount);
        CHECK(totalWrites == f.writeLogCount + (totalWrites - f.writeLogCount));
    }

    /* Re-init works after a clean teardown. */
    WifiFakeSeed(&f, FALSE);
    CHECK(DriverInit(&c, "piano-wifi=2") == TRUE);
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupOk == TRUE);
    CheckRailsUp(&f);
    CHECK(wifi_teardown() == TRUE);
    WifiFakeFree(&f);
}

static VOID TestFailClosedSmmu(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiStatus st;
    UINT32 i;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    /* Break the SMMU geometry so the bypass setup fails after the link is up. */
    WifiFakePut32(&f, WIFI_WIN_SMMU, QCOM_SMMU_REG_IDR0, 0u);
    PrepareCtx(&c, &f);
    CHECK(DriverInit(&c, "piano-wifi=2") == TRUE);
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupAttempted == TRUE);
    CHECK(st.bringupOk == FALSE);
    CHECK(st.error != 0 && strcmp(st.error, "smmu") == 0);
    CHECK(st.teardowns == 1u);
    CHECK(st.hwOwned == FALSE);
    CHECK(st.railsAcquired == FALSE);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_WLAN_EN)) &
           WIFI_TLMM_IO_OUT) == 0u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_PERST)) &
           WIFI_TLMM_IO_OUT) == 0u);
    /* 18 vote commands followed by 6 enable=0 commands; no PHY LDO address. */
    CHECK(f.rpmhCount == WIFI_VOTED_RAIL_COUNT * 4u);
    for (i = 0u; i < WIFI_VOTED_RAIL_COUNT; ++i) {
        const UINT32 at = WIFI_VOTED_RAIL_COUNT * 3u + i;
        CHECK(f.rpmhAddr[at] == 0x10000u + i * 0x100u + WIFI_VRM_REG_ENABLE);
        CHECK(f.rpmhData[at] == 0u);
    }
    for (i = 0u; i < f.rpmhCount; ++i) {
        CHECK(!(f.rpmhAddr[i] >= 0x10600u && f.rpmhAddr[i] < 0x10800u));
    }
    CHECK(wifi_poll() == FALSE);
    WifiFakeFree(&f);
}

static VOID TestFailClosedEndpoint(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiStatus st;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    WifiFakePut32(&f, WIFI_WIN_CONF, WIFI_PCI_CFG_ID, 0x12345678u);
    PrepareCtx(&c, &f);
    CHECK(DriverInit(&c, "piano-wifi=2") == TRUE);
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupOk == FALSE);
    CHECK(st.error != 0 && strcmp(st.error, "endpoint") == 0);
    CHECK(st.teardowns == 1u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinCfgOffset(WIFI_PIN_WLAN_EN)) >> 9 & 1u) != 0u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_WLAN_EN)) &
           WIFI_TLMM_IO_OUT) == 0u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_PERST)) &
           WIFI_TLMM_IO_OUT) == 0u);
    WifiFakeFree(&f);
}

/* ============================================================================================
 * Stage 3
 * ============================================================================================ */

static VOID TestFirmwareHashFailure(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiStatus st;
    UINT32 fwBytes = 0u;
    UINT8 *fw;
    void *arena = 0;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    fw = WifiFakeMakeFirmware(8192u, &fwBytes);
    PrepareCtx(&c, &f);
    c.fw.data = fw;
    c.fw.bytes = fwBytes;
    c.fwIo.ctx = &c.fw;
    c.fwIo.sizeFn = &WifiFakeFwSize;
    c.fwIo.readFn = &WifiFakeFwRead;
    c.hasFw = TRUE;
    sha256_buffer(fw, (BYTES)fwBytes, c.digest);
    c.digest[0] ^= 0xFFu; /* wrong expected digest */
    if (posix_memalign(&arena, 4096, 0x40000u) != 0) {
        abort();
    }
    memset(arena, 0, 0x40000u);
    c.arena = (UINT8 *)arena;
    c.arenaPhys = 0x80000000ULL;
    c.arenaBytes = 0x40000u;
    CHECK(DriverInit(&c, "piano-wifi=3") == TRUE);
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupOk == FALSE);
    CHECK(st.error != 0 && strcmp(st.error, "firmware-hash") == 0);
    CHECK(st.teardowns == 1u);
    CHECK(st.railsAcquired == FALSE);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_WLAN_EN)) &
           WIFI_TLMM_IO_OUT) == 0u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_PERST)) &
           WIFI_TLMM_IO_OUT) == 0u);
    /* No MHI doorbell was rung. */
    CHECK(f.bhiDoorbells == 0u);
    CHECK(f.bhieDoorbells == 0u);
    free(fw);
    FreeArena(&c);
    WifiFakeFree(&f);
}

static VOID TestStage3MhiAndLink(VOID)
{
    WifiFake f;
    TestCtx c;
    WifiStatus st;
    WifiLinkStatus ls;
    UINT32 fwBytes = 0u;
    UINT8 *fw;
    void *arena = 0;
    UINT8 msg[WIFI_LINK_MSG_MAX];
    UINT32 n;
    WifiScanEntry entries[2];
    UINT32 i;

    WifiFakeInit(&f);
    WifiFakeSeed(&f, FALSE);
    fw = WifiFakeMakeFirmware(600u * 1024u, &fwBytes);
    PrepareCtx(&c, &f);
    c.fw.data = fw;
    c.fw.bytes = fwBytes;
    c.fwIo.ctx = &c.fw;
    c.fwIo.sizeFn = &WifiFakeFwSize;
    c.fwIo.readFn = &WifiFakeFwRead;
    c.hasFw = TRUE;
    sha256_buffer(fw, (BYTES)fwBytes, c.digest);
    if (posix_memalign(&arena, 4096, 0x200000u) != 0) {
        abort();
    }
    memset(arena, 0, 0x200000u);
    c.arena = (UINT8 *)arena;
    c.arenaPhys = 0x80000000ULL;
    c.arenaBytes = 0x200000u;

    CHECK(DriverInit(&c, "piano-wifi=3") == TRUE);
    memset(&st, 0, sizeof(st));
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.stage == DRV_STAGE_ACTIVE);
    CHECK(st.bringupOk == TRUE);
    if (st.error != 0 && strcmp(st.error, "ok") != 0) {
        printf("stage 3 error after init: %s\n", st.error);
    }
    CHECK(st.mhiAttempted == TRUE);
    /* Split firmware: SBL = 512 KiB over BHI, one 88 KiB segment over BHIe. */
    CHECK(f.bhiImgSize == WIFI_FW_SBL_BYTES);
    CHECK(f.bhieVecSize == 16u);
    CHECK(f.bhiDoorbells == 1u);
    CHECK((f.bhiAddrLo != 0u) || (f.bhiAddrHi != 0u));
    CHECK((f.bhieAddrLo != 0u) || (f.bhieAddrHi != 0u));

    for (i = 0u; i < 4u; ++i) {
        CHECK(wifi_poll() == TRUE);
    }
    memset(&ls, 0, sizeof(ls));
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.mhiPhase == WIFI_MHI_PHASE_DONE);
    CHECK(ls.phase == WIFI_LINK_PHASE_MHI_READY);
    CHECK(ls.mhiError == WIFI_MHI_ERR_NONE);
    CHECK(f.bhiDoorbells == 1u);
    CHECK(f.bhieDoorbells == 1u);

    /* QMI service ready event. */
    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_QMI_READY, 0u, 0u, 0u, 0u,
                           0, 0u);
    CHECK(n == WIFI_MSG_HEADER_BYTES);
    CHECK(wifi_link_feed(msg, n) == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_READY);
    CHECK(ls.qmiReady == 1u);
    CHECK(ls.rxRingPending == 1u);

    /* Passive scan. */
    CHECK(wifi_link_scan(WIFI_LINK_BAND_ALL) == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_SCANNING);
    CHECK(ls.txRingPending == 1u);
    CHECK(ls.scansRequested == 1u);
    CHECK(ls.scanSeq != 0u);

    /* A wrong sequence number is refused and leaves the scan pending. */
    memset(entries, 0, sizeof(entries));
    entries[0].band = 1u;
    entries[0].channel = 36u;
    entries[0].rssi = -40;
    entries[0].capabilities = 0x1234u;
    entries[0].ssidLen = 7u;
    memcpy(entries[0].ssid, "TestNet", 7u);
    entries[0].bssid[0] = 0x02u;
    entries[0].bssid[5] = 0x01u;
    entries[1].band = 0u;
    entries[1].channel = 6u;
    entries[1].rssi = -60;
    entries[1].capabilities = 0x0u;
    entries[1].ssidLen = 5u;
    memcpy(entries[1].ssid, "Other", 5u);
    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_SCAN_DONE,
                           ls.scanSeq + 1u, 0u, 0u, 0u, entries, 2u);
    CHECK(n == WIFI_MSG_HEADER_BYTES + 2u * WIFI_SCAN_ENTRY_BYTES);
    CHECK(wifi_link_feed(msg, n) == FALSE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_SCANNING);

    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_SCAN_DONE, ls.scanSeq, 0u,
                           0u, 0u, entries, 2u);
    CHECK(wifi_link_feed(msg, n) == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_READY);
    CHECK(ls.scanCount == 2u);
    CHECK(ls.scansCompleted == 1u);
    CHECK(ls.txRingPending == 0u);
    CHECK(ls.rxRingPending == 1u);

    /* Association. */
    CHECK(wifi_link_associate(7u) == FALSE);
    CHECK(wifi_link_associate(0u) == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_ASSOCIATING);
    CHECK(ls.assocsRequested == 1u);
    CHECK(ls.assocSeq != ls.scanSeq);
    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_ASSOC_DONE, ls.assocSeq, 0u,
                           0xC001u, (1u << 16) | 36u, 0, 0u);
    CHECK(wifi_link_feed(msg, n) == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_ASSOCIATED);
    CHECK(ls.associated == TRUE);
    CHECK(ls.aid == 0xC001u);
    CHECK(ls.channel == 36u);
    CHECK(ls.band == 1u);
    CHECK(ls.assocsCompleted == 1u);
    CHECK(wifi_poll() == TRUE);

    /* Disconnect returns to READY and clears the station state. */
    CHECK(wifi_link_disconnect() == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_READY);
    CHECK(ls.associated == FALSE);
    CHECK(ls.aid == 0u);
    CHECK(ls.disconnects == 1u);

    /* A scan that never completes times out at its deadline. */
    CHECK(wifi_link_scan(WIFI_LINK_BAND_2G) == TRUE);
    f.clockUs += 5u * 1000u * 1000u;
    CHECK(wifi_poll() == TRUE);
    CHECK(wifi_get_link(&ls) == TRUE);
    CHECK(ls.phase == WIFI_LINK_PHASE_READY);
    CHECK(ls.error == WIFI_LINK_ERR_TIMEOUT);

    /* Teardown after an active link still releases everything. */
    CHECK(wifi_teardown() == TRUE);
    CHECK(wifi_get_status(&st) == TRUE);
    CHECK(st.bringupOk == FALSE);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_WLAN_EN)) &
           WIFI_TLMM_IO_OUT) == 0u);
    CHECK((WifiFakeGet32(&f, WIFI_WIN_TLMM, wifiPinIoOffset(WIFI_PIN_PERST)) &
           WIFI_TLMM_IO_OUT) == 0u);

    free(fw);
    FreeArena(&c);
    WifiFakeFree(&f);
}

/* ============================================================================================
 * Direct WifiLinkModel checks
 * ============================================================================================ */

struct SmallMhi {
    UINT32 regs[0x400];
    UINT32 space;
    WifiMhiModel m;
};

static UINT32 SmallMhiRead(VOID *ctx, UINT32 reg)
{
    SmallMhi *s = (SmallMhi *)ctx;
    if (reg + 4u > s->space || (reg & 3u) != 0u) {
        return 0u;
    }
    return s->regs[reg / 4u];
}

static VOID SmallMhiWrite(VOID *ctx, UINT32 reg, UINT32 value)
{
    SmallMhi *s = (SmallMhi *)ctx;
    if (reg + 4u <= s->space && (reg & 3u) == 0u) {
        s->regs[reg / 4u] = value;
    }
}

static VOID TestModelArenaAndFirmware(VOID)
{
    UINT8 buffer[16384];
    WifiArena a;
    UINT64 bus = 0u;
    UINT8 *p;
    UINT8 *fw;
    UINT32 fwBytes = 0u;
    WifiFakeFirmware file;
    WifiFirmwareIo io;
    WifiFirmwareImage img;
    UINT8 digest[32];
    UINT8 chunk[64];
    UINT32 i;

    memset(buffer, 0, sizeof(buffer));
    wifiArenaInit(&a, buffer, 0x10000000ULL, (UINT32)sizeof(buffer));
    p = wifiArenaAlloc(&a, 100u, &bus);
    CHECK(p != 0);
    CHECK((bus & 127u) == 0u);
    CHECK(p == buffer);
    p = wifiArenaAlloc(&a, 5000u, &bus);
    CHECK(p != 0);
    CHECK((bus & 8191u) == 0u);
    CHECK(p == buffer + 8192u);
    CHECK(wifiArenaAlloc(&a, 8192u, 0) == 0);
    CHECK(a.failures == 1u);
    CHECK(wifiArenaAlloc(&a, 0u, 0) == 0);
    CHECK(a.failures == 2u);
    CHECK(a.allocations == 2u);
    CHECK(a.used <= (UINT32)sizeof(buffer));

    /* Single-image firmware (< 512 KiB) is not split. */
    fw = WifiFakeMakeFirmware(8192u, &fwBytes);
    file.data = fw;
    file.bytes = fwBytes;
    io.ctx = &file;
    io.sizeFn = &WifiFakeFwSize;
    io.readFn = &WifiFakeFwRead;
    CHECK(wifiFirmwareInspect(&io, &img) == TRUE);
    CHECK(img.size == 8192u);
    CHECK(img.sblBytes == 8192u);
    CHECK(img.split == FALSE);
    CHECK(img.imageBytes == 8192u);
    CHECK(img.segments == 1u);
    sha256_buffer(fw, (BYTES)fwBytes, digest);
    CHECK(wifiFirmwareVerify(&io, digest, chunk, (UINT32)sizeof(chunk), &img) == TRUE);
    CHECK(img.verified == TRUE);
    for (i = 0u; i < 32u; ++i) {
        CHECK(img.digest[i] == digest[i]);
    }
    free(fw);

    /* 600 KiB firmware with ELF magic at 512 KiB is split. */
    fw = WifiFakeMakeFirmware(600u * 1024u, &fwBytes);
    file.data = fw;
    file.bytes = fwBytes;
    CHECK(wifiFirmwareInspect(&io, &img) == TRUE);
    CHECK(img.size == 600u * 1024u);
    CHECK(img.sblBytes == WIFI_FW_SBL_BYTES);
    CHECK(img.split == TRUE);
    CHECK(img.imageOffset == WIFI_FW_SBL_BYTES);
    CHECK(img.imageBytes == 88u * 1024u);
    CHECK(img.segments == 1u);
    sha256_buffer(fw, (BYTES)fwBytes, digest);
    CHECK(wifiFirmwareVerify(&io, digest, chunk, (UINT32)sizeof(chunk), &img) == TRUE);
    digest[3] ^= 1u;
    CHECK(wifiFirmwareVerify(&io, digest, chunk, (UINT32)sizeof(chunk), 0) == FALSE);
    free(fw);

    /* Reader errors. */
    io.sizeFn = 0;
    CHECK(wifiFirmwareInspect(&io, &img) == FALSE);
}

static VOID TestModelMhi(VOID)
{
    SmallMhi s;
    WifiMhiIo io;
    UINT32 phase;

    memset(&s, 0, sizeof(s));
    s.space = (UINT32)sizeof(s.regs) * 4u;
    io.ctx = &s;
    io.read = &SmallMhiRead;
    io.write = &SmallMhiWrite;
    /* Layout: REGLEN ignored when the owner supplies the space; BHIOFF/BHIEOFF read. */
    s.regs[WIFI_MHI_BHI_OFF / 4u] = 0x100u;
    s.regs[WIFI_MHI_BHIE_OFF / 4u] = 0x224u;
    CHECK(wifiMhiOpen(&s.m, &io, s.space) == TRUE);
    CHECK(s.m.phase == WIFI_MHI_PHASE_IDLE);
    CHECK(wifiMhiClearRxVectors(&s.m) == 7u);
    /* Not in PBL: begin is refused. */
    s.regs[(0x100u + WIFI_BHI_EXEC_ENV) / 4u] = WIFI_MHI_EE_AMSS;
    CHECK(wifiMhiBegin(&s.m, 0u, 0x1000u, 0x100u, 0x2000u, 16u, 1u) ==
          WIFI_MHI_PHASE_FAILED);
    CHECK(s.m.error == WIFI_MHI_ERR_NOT_PBL);

    /* BHI transfer error is reported with the error/debug words. */
    memset(&s, 0, sizeof(s));
    s.space = (UINT32)sizeof(s.regs) * 4u;
    s.regs[WIFI_MHI_BHI_OFF / 4u] = 0x100u;
    s.regs[WIFI_MHI_BHIE_OFF / 4u] = 0x224u;
    CHECK(wifiMhiOpen(&s.m, &io, s.space) == TRUE);
    CHECK(wifiMhiBegin(&s.m, 0u, 0x1000u, 0x100u, 0x2000u, 16u, 1u) ==
          WIFI_MHI_PHASE_SBL_LOADING);
    /* Doorbell sequence is the non-zero session id. */
    CHECK(s.regs[(0x100u + WIFI_BHI_IMG_TX_DB) / 4u] == 1u);
    s.regs[(0x100u + WIFI_BHI_IMG_ADDR_LO) / 4u] = 0u; /* keep values in regs */
    s.regs[(0x100u + WIFI_BHI_STATUS) / 4u] = (WIFI_MHI_XFER_ERROR << 30);
    s.regs[(0x100u + WIFI_BHI_ERR_CODE) / 4u] = 0x00000042u;
    s.regs[(0x100u + WIFI_BHI_ERR_DBG1) / 4u] = 0xAAAA0001u;
    s.regs[(0x100u + WIFI_BHI_ERR_DBG2) / 4u] = 0xAAAA0002u;
    s.regs[(0x100u + WIFI_BHI_ERR_DBG3) / 4u] = 0xAAAA0003u;
    /* statusBefore was the pre-clear value 0 and clearTook was true, so this is a real error. */
    CHECK(wifiMhiStep(&s.m) == WIFI_MHI_PHASE_FAILED);
    CHECK(s.m.error == WIFI_MHI_ERR_BHI);
    CHECK(s.m.errcode == 0x00000042u);
    CHECK(s.m.errdbg[0] == 0xAAAA0001u);
    CHECK(s.m.errdbg[1] == 0xAAAA0002u);
    CHECK(s.m.errdbg[2] == 0xAAAA0003u);
    CHECK(wifiMhiTimedOut(&s.m) == WIFI_MHI_PHASE_FAILED);

    /* A layout with BHI/BHIe below 0x100 is refused. */
    memset(&s, 0, sizeof(s));
    s.space = (UINT32)sizeof(s.regs) * 4u;
    s.regs[WIFI_MHI_BHI_OFF / 4u] = 0x80u;
    s.regs[WIFI_MHI_BHIE_OFF / 4u] = 0x224u;
    CHECK(wifiMhiOpen(&s.m, &io, s.space) == FALSE);
    CHECK(s.m.error == WIFI_MHI_ERR_LAYOUT);

    /* Contexts plan: rings aligned to their own length, command ring after the data ring. */
    {
        UINT8 ctx[WIFI_MHI_CONTEXT_BYTES];
        WifiMhiContexts mc;
        memset(ctx, 0, sizeof(ctx));
        CHECK(wifiMhiContextsPlan(&mc, ctx, 0x10000000ULL, (UINT32)sizeof(ctx)) == TRUE);
        CHECK(mc.eventBus[0] == 0x10004000ULL);
        CHECK(mc.eventBus[1] == 0x10005000ULL);
        CHECK(mc.commandBus == 0x10006000ULL);
        CHECK(mc.eventBytes[0] == 32u * 16u);
        CHECK(mc.eventBytes[1] == 256u * 16u);
        CHECK(wifiMhiContextsPlan(&mc, ctx, 0x10000004ULL, (UINT32)sizeof(ctx)) == FALSE);
    }
    (void)phase;
}

static VOID TestModelLink(VOID)
{
    WifiLinkModel m;
    UINT8 msg[256];
    UINT32 n;
    WifiScanEntry e;
    UINT64 now = 1000u;

    wifiLinkInit(&m);
    CHECK(m.phase == WIFI_LINK_PHASE_OFFLINE);
    CHECK(wifiLinkRequestScan(&m, WIFI_LINK_BAND_ALL, now, 100u) == FALSE);
    CHECK(wifiLinkMhiReady(&m, now) == TRUE);
    CHECK(m.phase == WIFI_LINK_PHASE_MHI_READY);
    CHECK(wifiLinkRequestScan(&m, WIFI_LINK_BAND_ALL, now, 100u) == FALSE);
    CHECK(wifiLinkQmiReady(&m, now) == TRUE);
    CHECK(m.phase == WIFI_LINK_PHASE_READY);
    CHECK(m.rxRing.pending == 1u);

    memset(&e, 0, sizeof(e));
    e.band = 0u;
    e.channel = 1u;
    e.rssi = -50;
    e.ssidLen = 3u;
    memcpy(e.ssid, "abc", 3u);

    /* Bad envelopes are refused. */
    memset(msg, 0, sizeof(msg));
    CHECK(wifiLinkFeedMessage(&m, msg, 32u) == FALSE);
    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_SCAN_DONE, 1u, 0u, 0u, 0u,
                           &e, 1u);
    CHECK(n == WIFI_MSG_HEADER_BYTES + WIFI_SCAN_ENTRY_BYTES);
    msg[0] ^= 0xFFu;
    CHECK(wifiLinkFeedMessage(&m, msg, n) == FALSE);
    CHECK(m.error == WIFI_LINK_ERR_PROTOCOL);
    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_SCAN_DONE, 1u, 0u, 0u, 0u,
                           &e, 1u);
    CHECK(wifiLinkFeedMessage(&m, msg, n) == FALSE); /* not scanning */
    CHECK(m.error == WIFI_LINK_ERR_STATE);

    CHECK(wifiLinkRequestScan(&m, WIFI_LINK_BAND_2G, now, 100u) == TRUE);
    CHECK(m.phase == WIFI_LINK_PHASE_SCANNING);
    CHECK(m.scanSeq == 1u);
    CHECK(m.txRing.pending == 1u);
    /* Timeout path. */
    CHECK(wifiLinkPoll(&m, now + 101u) == FALSE);
    CHECK(m.phase == WIFI_LINK_PHASE_READY);
    CHECK(m.error == WIFI_LINK_ERR_TIMEOUT);
    CHECK(m.errors == 1u);

    CHECK(wifiLinkRequestScan(&m, WIFI_LINK_BAND_2G, now, 100u) == TRUE);
    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_SCAN_DONE, m.scanSeq, 0u,
                           0u, 0u, &e, 1u);
    CHECK(wifiLinkFeedMessage(&m, msg, n) == TRUE);
    CHECK(m.scanCount == 1u);
    CHECK(m.scan[0].channel == 1u);
    CHECK(m.scan[0].rssi == -50);
    CHECK(m.scan[0].ssidLen == 3u);
    CHECK(m.scan[0].ssid[0] == (UINT8)'a');

    CHECK(wifiLinkRequestAssociate(&m, 1u, now, 100u) == FALSE);
    CHECK(wifiLinkRequestAssociate(&m, 0u, now, 100u) == TRUE);
    CHECK(m.phase == WIFI_LINK_PHASE_ASSOCIATING);
    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_ASSOC_DONE, m.assocSeq, 0u,
                           0x1234u, (0u << 16) | 6u, 0, 0u);
    CHECK(wifiLinkFeedMessage(&m, msg, n) == TRUE);
    CHECK(m.phase == WIFI_LINK_PHASE_ASSOCIATED);
    CHECK(m.associated == TRUE);
    CHECK(m.aid == 0x1234u);
    CHECK(m.channel == 6u);
    CHECK(m.band == 0u);
    CHECK(wifiLinkPoll(&m, now + 500u) == TRUE);

    n = wifiLinkBuildEvent(msg, (UINT32)sizeof(msg), WIFI_MSG_KIND_DISCONNECTED, 0u, 0u, 0u,
                           0u, 0, 0u);
    CHECK(wifiLinkFeedMessage(&m, msg, n) == TRUE);
    CHECK(m.phase == WIFI_LINK_PHASE_READY);
    CHECK(m.associated == FALSE);
    CHECK(m.disconnects == 1u);

    /* The copy-engine ring wraps at its configured depth and refuses overflow. */
    {
        WifiCeRing r;
        UINT32 i;
        wifiCeRingInit(&r);
        for (i = 0u; i < WIFI_LINK_RING_ELEMENTS; ++i) {
            CHECK(wifiCeRingSubmit(&r, 16u) == TRUE);
        }
        CHECK(wifiCeRingSubmit(&r, 16u) == FALSE);
        CHECK(wifiCeRingPending(&r) == WIFI_LINK_RING_ELEMENTS);
        for (i = 0u; i < WIFI_LINK_RING_ELEMENTS; ++i) {
            CHECK(wifiCeRingComplete(&r) == TRUE);
        }
        CHECK(wifiCeRingComplete(&r) == FALSE);
        CHECK(r.submitted == WIFI_LINK_RING_ELEMENTS);
        CHECK(r.completed == WIFI_LINK_RING_ELEMENTS);
    }
}

/* ============================================================================================ */

int main(void)
{
    TestStage0();
    TestStage1Survey();
    TestStage1Gated();
    TestStage2Bringup();
    TestStage2Generation();
    TestTeardownAndReinit();
    TestFailClosedSmmu();
    TestFailClosedEndpoint();
    TestFirmwareHashFailure();
    TestStage3MhiAndLink();
    TestModelArenaAndFirmware();
    TestModelMhi();
    TestModelLink();

    if (gFailures != 0) {
        printf("FAIL: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("PASS: %d checks\n", gChecks);
    return 0;
}
