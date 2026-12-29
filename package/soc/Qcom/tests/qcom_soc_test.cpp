/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* qcom_soc_test.cpp — host unit tests for the 16 SM8750 (Sun v2 / Pakala) SoC IP modules.
 * Compiled with clang++ -std=c++20 -Wall -Wextra -Werror together with every libQcom source. */
#include "types.h"

#include <cstdio>
#include <cstring>
#include <vector>

#include "rpmh/QcomRpmh.h"
#include "spmi/QcomSpmiV7.h"
#include "clk/QcomClk.h"
#include "pinctrl/QcomTlmm.h"
#include "pinctrl/QcomBitI2c.h"
#include "geni/QcomGeniSe.h"
#include "geni/QcomGeniI2c.h"
#include "geni/QcomGeniSpi.h"
#include "geni/QcomGeniUart.h"
#include "ipc/QcomSmem.h"
#include "ipc/QcomSmp2p.h"
#include "ipc/QcomGlink.h"
#include "ipc/QcomQmp.h"
#include "ipc/QcomIpcc.h"
#include "scm/QcomScm.h"
#include "scm/QcomPas.h"
#include "scm/QcomMdt.h"
#include "smmu/IoSmmuPgtable.h"
#include "smmu/QcomAppsSmmu.h"
#include "tsens/QcomTsens.h"
#include "adc/QcomAdc5Gen3.h"
#include "scmi/QcomScmiPerf.h"
#include "ufs/QcomUfsHc.h"
#include "usb/QcomUsbHw.h"
#include "pcie/QcomPcieRc.h"
#include "dpu/QcomDpuRegs.h"
#include "dpu/QcomDpuScanout.h"
#include "gpr/QcomGpr.h"
#include "gpr/QcomLpassRegs.h"
#include "arbiter/QcomBusArbiter.h"
#include "arbiter/IrqDemux.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
    if (cond) { ++g_pass; } \
    else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static void PutLe16(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)v;
    p[1] = (UINT8)(v >> 8);
}

static void PutLe32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)v;
    p[1] = (UINT8)(v >> 8);
    p[2] = (UINT8)(v >> 16);
    p[3] = (UINT8)(v >> 24);
}

static void PutLe64(UINT8 *p, UINT64 v)
{
    PutLe32(p, (UINT32)v);
    PutLe32(p + 4, (UINT32)(v >> 32));
}

/* ============================================================================================
 * QcomSocConfig.h: firmware-verified constants
 * ============================================================================================ */
static void test_soc_config(void)
{
    CHECK(QCOM_SOC_GIC_DIST_BASE == 0x16000000ULL && QCOM_SOC_GIC_DIST_SIZE == 0x10000u);
    CHECK(QCOM_SOC_GIC_REDIST_BASE == 0x16080000ULL && QCOM_SOC_GIC_REDIST_STRIDE == 0x40000u);
    CHECK(QCOM_SOC_GCC_BASE == 0x00100000ULL && QCOM_SOC_GCC_SIZE == 0x1F4200u);
    CHECK(QCOM_SOC_DISPCC_BASE == 0x0AF00000ULL && QCOM_SOC_DISPCC_MX_BASE == 0x0AF02000ULL);
    CHECK(QCOM_SOC_GPUCC_BASE == 0x03D90000ULL && QCOM_SOC_GPUCC_SIZE == 0x9800u);
    CHECK(QCOM_SOC_VIDEOCC_BASE == 0x0AAF0000ULL);
    CHECK(QCOM_SOC_TLMM_BASE == 0x0F000000ULL && QCOM_SOC_TLMM_SIZE == 0x202000u);
    CHECK(QCOM_SOC_TLMM_GIC_SPI == 0xD0u && QCOM_SOC_TLMM_GIC_INTID == 240u);
    CHECK(QCOM_SOC_LPI_TLMM_BASE == 0x07760000ULL);
    CHECK(QCOM_SOC_QUP_HUB_WRAP_BASE == 0x009C0000ULL && QCOM_SOC_QUP_HUB_SE_BASE(9) == 0x009A4000ULL);
    CHECK(QCOM_SOC_QUP1_SE_BASE(7) == 0x00A9C000ULL && QCOM_SOC_QUP2_SE_BASE(15) == 0x0089C000ULL);
    CHECK(QCOM_SOC_QUP_HUB_SE_SPI(0) == 0x1D0u && QCOM_SOC_QUP_HUB_SE_SPI(9) == 0x1D9u);
    CHECK(QCOM_SOC_APPS_RSC_DRV2_BASE == 0x16520000ULL && QCOM_SOC_APPS_RSC_DRV2_SPI == 5u);
    CHECK(QCOM_SOC_APPS_RSC_TCS_OFFSET == 0xD00u && QCOM_SOC_APPS_RSC_TCS_DISTANCE == 0x2A0u);
    CHECK(QCOM_SOC_CMD_DB_BASE == 0x81C60000ULL && QCOM_SOC_APPS_RSC_DRV0_SPI == 3u);
    CHECK(QCOM_SOC_IMEM_BASE == 0x14680000ULL && QCOM_SOC_IMEM_PIL_RELOC_INFO_OFF == 0x94Cu);
    CHECK(QCOM_SOC_SPMI0_CNFG_BASE == 0x0C42D000ULL && QCOM_SOC_SPMI1_CNFG_BASE == 0x0C432000ULL);
    CHECK(QCOM_SOC_SPMI_CORE_BASE == 0x0C400000ULL && QCOM_SOC_SPMI_CHNLS_BASE == 0x0C500000ULL);
    CHECK(QCOM_SOC_SPMI_OBSRVR_BASE == 0x0C440000ULL && QCOM_SOC_SPMI0_INTR_BASE == 0x0C4C0000ULL);
    CHECK(QCOM_SOC_SPMI1_INTR_BASE == 0x0C4D0000ULL);
    CHECK(QCOM_SOC_IPCC_BASE == 0x00406000ULL && QCOM_SOC_IPCC_GIC_SPI == 229u);
    CHECK(QCOM_SOC_IPCC_GIC_INTID == 261u);
    CHECK(QCOM_SOC_SMEM_BASE == 0x81D00000ULL && QCOM_SOC_SMEM_SIZE == 0x200000u);
    CHECK(QCOM_SOC_APPS_SMMU_BASE == 0x15000000ULL && QCOM_SOC_KGSL_SMMU_BASE == 0x03DA0000ULL);
    CHECK(QCOM_SOC_TSENS0_TM_BASE == 0x0C228000ULL && QCOM_SOC_TSENS3_TM_BASE == 0x0C22B000ULL);
    CHECK(QCOM_SOC_TSENS0_SROT_BASE == 0x0C222000ULL && QCOM_SOC_TSENS3_SROT_BASE == 0x0C225000ULL);
    CHECK(QCOM_SOC_TSENS_TM_SPI(0) == 0x303u && QCOM_SOC_TSENS_SROT_SPI(3) == 0x1E7u);
    CHECK(QCOM_SOC_SCMI_SHMEM_TX_BASE == 0x17B4E000ULL && QCOM_SOC_SCMI_SHMEM_RX_BASE == 0x17B4E200ULL);
    CHECK(QCOM_SOC_UFS_HC_BASE == 0x01D84000ULL && QCOM_SOC_UFS_PHY_BASE == 0x01D80000ULL);
    CHECK(QCOM_SOC_USB0_DWC3_BASE == 0x0A600000ULL && QCOM_SOC_USB0_DWC3_GIC_SPI == 0x85u);
    CHECK(QCOM_SOC_USB0_EUSB2_PHY_BASE == 0x088E3000ULL && QCOM_SOC_USB0_QMP_DP_PHY_BASE == 0x088E8000ULL);
    CHECK(QCOM_SOC_PCIE0_PARF_BASE == 0x01C00000ULL && QCOM_SOC_PCIE0_PHY_BASE == 0x01C06000ULL);
    CHECK(QCOM_SOC_PCIE0_DWC_BASE == 0x40000000ULL && QCOM_SOC_PCIE0_ELBI_BASE == 0x40000F20ULL);
    CHECK(QCOM_SOC_PCIE0_ATU_BASE == 0x40001000ULL && QCOM_SOC_PCIE0_CONF_BASE == 0x40100000ULL);
    CHECK(QCOM_SOC_MDSS_MDP_BASE == 0x0AE00000ULL && QCOM_SOC_MDSS_MDP_SIZE == 0x93800u);
    CHECK(QCOM_SOC_MDSS_MDP_GIC_SPI == 0x53u && QCOM_SOC_MDSS_MDP_GIC_INTID == 115u);
    CHECK(QCOM_SOC_DSI0_BASE == 0x0AE94000ULL && QCOM_SOC_DSI0_PHY_BASE == 0x0AE95000ULL);
    CHECK(QCOM_SOC_DSI1_PLL_BASE == 0x0AE97500ULL);
    CHECK(QCOM_SOC_GPU_GX_BASE == 0x03D00000ULL && QCOM_SOC_GPU_GMU_BASE == 0x03D37000ULL);
    CHECK(QCOM_SOC_GPU_GMU_HFI_GIC_SPI == 304u && QCOM_SOC_GPU_GMU_GIC_SPI == 305u);
    CHECK(QCOM_SOC_LPASS_SWR_RX_BASE == 0x06AD0000ULL && QCOM_SOC_LPASS_SWR_RX_GIC_SPI == 0x9Bu);
    CHECK(QCOM_SOC_LPASS_SWR_BT_BASE == 0x06CA0000ULL && QCOM_SOC_LPASS_SWR_BT_GIC_SPI == 0x8Au);
    CHECK(QCOM_SOC_ADSP_QDSP6SS_BASE == 0x03000000ULL && QCOM_SOC_CDSP_QDSP6SS_BASE == 0x32300000ULL);
    CHECK(QCOM_SOC_SPSS_BASE == 0x01880000ULL && QCOM_SOC_SOCCP_BASE == 0xA3380000ULL);
    CHECK(QCOM_SOC_PCIE_PDC_BASE == 0x0B360000ULL);

    /* R3 calibrated constants (sun.dtsi / sm8750.dtsi). */
    CHECK(QCOM_SOC_KGSL_SMMU_SIZE == 0x00040000u);
    CHECK(QCOM_SOC_CPUCP_RX_BASE == 0x16430000ULL && QCOM_SOC_CPUCP_RX_SIZE == 0x4C08u);
    CHECK(QCOM_SOC_CPUCP_TX_BASE == 0x17830000ULL && QCOM_SOC_CPUCP_TX_SIZE == 0x300u);
    CHECK(QCOM_SOC_CPUCP_GIC_SPI == 26u && QCOM_SOC_CPUCP_GIC_INTID == 58u);
    CHECK(QCOM_SOC_SCMI_MBOX_TX_CH == 0u && QCOM_SOC_SCMI_MBOX_RX_CH == 2u);
    CHECK(QCOM_SOC_TCSRCC_BASE == 0x0F204008ULL && QCOM_SOC_TCSRCC_SIZE == 0x3004u);
    CHECK(QCOM_SOC_TCSR_BASE == 0x01FC0000ULL);
    CHECK(QCOM_SOC_QFPROM_BASE == 0x221C8000ULL && QCOM_SOC_QFPROM_SIZE == 0x1000u);
    CHECK(QCOM_SOC_QFPROM_GPU_SPEED_BIN_OFF == 0x138u && QCOM_SOC_QFPROM_GPU_SPEED_BIN_BITS == 9u);
    CHECK(QCOM_SOC_LLCC0_BASE == 0x24800000ULL && QCOM_SOC_LLCC1_BASE == 0x25800000ULL);
    CHECK(QCOM_SOC_LLCC2_BASE == 0x24C00000ULL && QCOM_SOC_LLCC3_BASE == 0x25C00000ULL);
    CHECK(QCOM_SOC_LLCC_BCAST_OR_BASE == 0x26800000ULL && QCOM_SOC_LLCC_BCAST_AND_BASE == 0x26C00000ULL);
    CHECK(QCOM_SOC_LLCC_BANK_SIZE == 0x200000u && QCOM_SOC_LLCC_GIC_SPI == 266u);
    CHECK(QCOM_SOC_RNG_BASE == 0x010C3000ULL && QCOM_SOC_RNG_SIZE == 0x1000u);
}

/* ============================================================================================
 * RPMh: cmd-db decoding, TCS lease, send, refusal
 * ============================================================================================ */
static std::vector<UINT32> gRpmhRegs;
static UINT32 gRpmhWrites = 0;
static BOOL gRpmhStall = FALSE;

static UINT32 RpmhRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    if (off + 4u > gRpmhRegs.size() * 4u) {
        return 0;
    }
    return gRpmhRegs[off / 4u];
}

static VOID RpmhWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    gRpmhWrites++;
    if (off + 4u > gRpmhRegs.size() * 4u) {
        return;
    }
    const UINT32 tcs0 = QCOM_SOC_APPS_RSC_TCS_OFFSET;
    if (off >= tcs0 && ((off - tcs0) % QCOM_SOC_APPS_RSC_TCS_DISTANCE) == 0x24u) {
        const UINT32 slot = (off - tcs0) / QCOM_SOC_APPS_RSC_TCS_DISTANCE;
        if ((value & QCOM_RPMH_TCS_AMC_TRIGGER) != 0u && !gRpmhStall && slot < 3u) {
            const UINT32 base = tcs0 + slot * QCOM_SOC_APPS_RSC_TCS_DISTANCE;
            const UINT32 en = gRpmhRegs[(base + 0x2Cu) / 4u];
            gRpmhRegs[(base + 0x28u) / 4u] = 1u;
            for (UINT32 i = 0; i < 16u; ++i) {
                if ((en & ((UINT32)1u << i)) != 0u) {
                    gRpmhRegs[(base + 0x40u + i * 24u) / 4u] = 0x00010100u;
                }
            }
        }
    }
    gRpmhRegs[off / 4u] = value;
}

static void BuildCmdDb(UINT8 *db, UINT32 size)
{
    std::memset(db, 0, size);
    PutLe32(db + 4, QCOM_RPMH_CMD_DB_MAGIC);
    /* slave 0: id 1, header offset 0, data offset 0x200, one entry */
    PutLe16(db + 8, 1);
    PutLe16(db + 10, 0);
    PutLe16(db + 12, 0x200);
    PutLe16(db + 14, 1);
    /* entry 0 at 144: name "mmcx", address 0x10000, aux_len 8, aux_off 0 */
    std::memcpy(db + 144, "mmcx", 4);
    PutLe32(db + 144 + 16, 0x10000u);
    PutLe16(db + 144 + 20, 8);
    PutLe16(db + 144 + 22, 0);
    /* data area at 144 + 0x200: ARC levels 16, 64, 128, 256 */
    const UINT32 at = 144 + 0x200;
    PutLe16(db + at + 0, 16);
    PutLe16(db + at + 2, 64);
    PutLe16(db + at + 4, 128);
    PutLe16(db + at + 6, 256);
}

static void test_rpmh(void)
{
    UINT8 db[0x1000];
    BuildCmdDb(db, sizeof(db));
    QcomRpmhResource res;
    CHECK(qcomRpmhCmdDbParse(db, sizeof(db), "mmcx", &res) == QCOM_OK);
    CHECK(res.valid && res.address == 0x10000u);
    CHECK(res.levelCount == 4u && res.levels[0] == 16 && res.levels[3] == 256);
    CHECK(qcomRpmhCmdDbParse(db, sizeof(db), "nope", &res) == QCOM_ERR_NODEV);
    CHECK(qcomRpmhCmdDbParse(db, sizeof(db), "toolongname", &res) == QCOM_ERR_ARG);
    CHECK(qcomRpmhCmdDbParse(db, sizeof(db), "mmcx", &res) == QCOM_OK);
    UINT32 idx = 0; BOOL exact = FALSE;
    CHECK(qcomRpmhLevelIndex(&res, 0, &idx, &exact) == QCOM_OK && idx == 0 && exact);
    CHECK(qcomRpmhLevelIndex(&res, 100, &idx, &exact) == QCOM_OK && idx == 2 && !exact);
    CHECK(qcomRpmhLevelIndex(&res, 128, &idx, &exact) == QCOM_OK && idx == 2 && exact);
    CHECK(qcomRpmhLevelIndex(&res, 300, &idx, &exact) == QCOM_ERR_RANGE);
    db[4] = 0;
    CHECK(qcomRpmhCmdDbParse(db, sizeof(db), "mmcx", &res) == QCOM_ERR_NODEV);
    BuildCmdDb(db, sizeof(db));
    CHECK(qcomRpmhCmdDbParse(db, sizeof(db), "mmcx", &res) == QCOM_OK);

    gRpmhRegs.assign(0x2000u / 4u, 0u);
    gRpmhWrites = 0;
    gRpmhStall = FALSE;
    gRpmhRegs[0x0] = 0x00030000u;                 /* DRV HW v3 */
    gRpmhRegs[0xC / 4u] = (3u << 12) | (4u << 27); /* ntcs=3, ncmd=4 */
    QcomRegIo io;
    io.ctx = 0;
    io.rd32 = RpmhRd;
    io.wr32 = RpmhWr;
    io.udelay = 0;
    QcomRpmhRscInfo info;
    CHECK(qcomRpmhRscProbe(&io, 0, &info) == QCOM_OK);
    CHECK(info.hwMajor == 3u && info.ntcs == 3u && info.ncmd == 4u);
    QcomRpmhTcsLayout layout;
    CHECK(qcomRpmhLayout(3, 4, &layout) == QCOM_OK && layout.msgStride == 24u && layout.maxCmds == 4u);
    QcomRpmhTcsLayout badLayout;
    CHECK(qcomRpmhLayout(4, 4, &badLayout) == QCOM_ERR_UNSUPPORTED);

    QcomRpmhPool pool;
    qcomRpmhPoolInit(&pool, 3);
    QcomRpmhCmd cmds[2];
    cmds[0].addr = 0x10000u; cmds[0].data = 1u; cmds[0].waitForCompletion = (BOOL)1;
    cmds[1].addr = 0x20000u; cmds[1].data = 5u; cmds[1].waitForCompletion = (BOOL)1;
    QcomRpmhResult out;
    CHECK(qcomRpmhSendActive(&io, 0, &layout, &pool, cmds, 2, 100, 1, &out) == QCOM_OK);
    CHECK(out.tcs == 0u && out.commands == 2u && out.triggered && out.statusWord == 1u);
    CHECK(pool.usedMask == 0u);
    CHECK(gRpmhRegs[(0xD00 + 0x34) / 4u] == QCOM_RPMH_CMD_MSGID_DEFAULT);
    CHECK(gRpmhRegs[(0xD00 + 0x38) / 4u] == 0x10000u && gRpmhRegs[(0xD00 + 0x3C) / 4u] == 1u);
    CHECK(gRpmhRegs[(0xD00 + 0x34 + 24) / 4u + 1u] == 0x20000u); /* addr of cmd 1 */
    CHECK(gRpmhRegs[(0xD00 + 0x24) / 4u] == 0u);                 /* control cleaned */
    CHECK(gRpmhRegs[0xD00 / 4u] == 0u);                          /* irq enable restored */
    CHECK(gRpmhWrites > 0u);

    /* hardware-busy slots: refused, zero writes */
    for (UINT32 slot = 0; slot < 3u; ++slot) {
        gRpmhRegs[(0xD00 + slot * 0x2A0 + 0x24) / 4u] = 0x10000u;
    }
    const UINT32 writesBefore = gRpmhWrites;
    CHECK(qcomRpmhSendActive(&io, 0, &layout, &pool, cmds, 1, 100, 1, &out) == QCOM_ERR_BUSY);
    CHECK(gRpmhWrites == writesBefore);
    for (UINT32 slot = 0; slot < 3u; ++slot) {
        gRpmhRegs[(0xD00 + slot * 0x2A0 + 0x24) / 4u] = 0u;
    }

    /* all slots leased in software: refused, zero writes */
    UINT32 slotOut = 0;
    CHECK(qcomRpmhPoolAcquire(&pool, &slotOut) == QCOM_OK);
    CHECK(qcomRpmhPoolAcquire(&pool, &slotOut) == QCOM_OK);
    CHECK(qcomRpmhPoolAcquire(&pool, &slotOut) == QCOM_OK);
    CHECK(qcomRpmhPoolAcquire(&pool, &slotOut) == QCOM_ERR_BUSY);
    const UINT32 writesBefore2 = gRpmhWrites;
    CHECK(qcomRpmhSendActive(&io, 0, &layout, &pool, cmds, 1, 100, 1, &out) == QCOM_ERR_BUSY);
    CHECK(gRpmhWrites == writesBefore2);
    for (UINT32 slot = 0; slot < 3u; ++slot) {
        qcomRpmhPoolRelease(&pool, slot);
    }

    /* completion never arrives: timeout poisons slot 0 permanently (never cleared/reused) */
    qcomRpmhPoolInit(&pool, 3);
    gRpmhStall = TRUE;
    CHECK(qcomRpmhSendActive(&io, 0, &layout, &pool, cmds, 1, 4, 1, &out) == QCOM_ERR_TIMEOUT);
    CHECK(pool.usedMask == 0u);
    CHECK((qcomRpmhPoolPoisonedMask(&pool) & (1u << out.tcs)) != 0u);
    CHECK(gRpmhRegs[(0xD00 + out.tcs * 0x2A0 + 0x24) / 4u] != 0u);
    const UINT32 poisonedSlot = out.tcs;
    gRpmhStall = FALSE;
    /* Subsequent send skips poisoned slot and succeeds on another slot. */
    CHECK(qcomRpmhSendActive(&io, 0, &layout, &pool, cmds, 1, 100, 1, &out) == QCOM_OK);
    CHECK(out.tcs != poisonedSlot);
    /* Reset stalled hardware TCS bank and pool for the trailing ARC vote check below. */
    gRpmhRegs.assign(0x2000u / 4u, 0u);
    gRpmhRegs[0x0] = 0x00030000u;
    gRpmhRegs[0xC / 4u] = (3u << 12) | (4u << 27);
    qcomRpmhPoolInit(&pool, 3);

    /* ARC vote: data written is the level index, not the value */
    const UINT32 writesBefore3 = gRpmhWrites;
    CHECK(qcomRpmhVoteArc(&io, 0, &layout, &pool, &res, 128, 100, 1, &out) == QCOM_OK);
    CHECK(gRpmhWrites > writesBefore3);
    CHECK(gRpmhRegs[(0xD00 + out.tcs * 0x2A0 + 0x3C) / 4u] == 2u);
}

/* ============================================================================================
 * SPMI v7: probe, PPID->APID, read/write, ownership guard, ReadStable
 * ============================================================================================ */
static std::vector<UINT32> gSpmiCore, gSpmiCnfg[2], gSpmiChnls, gSpmiObs;
static UINT8 gSpmiData[64][256];
static UINT32 gSpmiReadSeq = 0;
static BOOL gSpmiDenyReads = FALSE;

static std::vector<UINT32> *SpmiWin(UINT32 bus, UINT32 window)
{
    switch (window) {
    case QCOM_SPMI_WIN_CORE: return &gSpmiCore;
    case QCOM_SPMI_WIN_CNFG: return &gSpmiCnfg[bus == 0 ? 0 : 1];
    case QCOM_SPMI_WIN_CHNLS: return &gSpmiChnls;
    case QCOM_SPMI_WIN_OBSRVR: return &gSpmiObs;
    default: return &gSpmiCore;
    }
}

static UINT32 SpmiRd(VOID *ctx, UINT32 bus, UINT32 window, UINT32 off)
{
    (VOID)ctx;
    std::vector<UINT32> *w = SpmiWin(bus, window);
    if (off + 4u > w->size() * 4u) {
        return 0;
    }
    return (*w)[off / 4u];
}

static VOID SpmiWr(VOID *ctx, UINT32 bus, UINT32 window, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    std::vector<UINT32> *w = SpmiWin(bus, window);
    if (off + 4u > w->size() * 4u) {
        return;
    }
    if (window == QCOM_SPMI_WIN_OBSRVR && (off % QCOM_SPMI_OBS_STRIDE) == 0u) {
        const UINT32 apid = off / QCOM_SPMI_OBS_STRIDE;
        if (apid < 64u) {
            const UINT32 opcode = (value >> QCOM_SPMI_CMD_OPCODE_SHIFT) & 0x1Fu;
            const UINT32 reg = (value >> QCOM_SPMI_CMD_ADDR_SHIFT) & 0xFFu;
            const UINT32 len = (value & QCOM_SPMI_CMD_BC_MASK) + 1u;
            if (opcode == QCOM_SPMI_OP_EXT_READL) {
                gSpmiReadSeq++;
                UINT8 tmp[8];
                for (UINT32 i = 0; i < 8u; ++i) {
                    tmp[i] = (i < len) ? gSpmiData[apid][reg + i] : 0u;
                }
                if (apid == 5u && reg == 0x30u && gSpmiReadSeq == 2u) {
                    tmp[0] = (UINT8)(tmp[0] + 1u);
                }
                (*w)[(off + QCOM_SPMI_OBS_RDATA0) / 4u] = (UINT32)tmp[0] | ((UINT32)tmp[1] << 8) |
                                                          ((UINT32)tmp[2] << 16) | ((UINT32)tmp[3] << 24);
                (*w)[(off + QCOM_SPMI_OBS_RDATA1) / 4u] = (UINT32)tmp[4] | ((UINT32)tmp[5] << 8) |
                                                          ((UINT32)tmp[6] << 16) | ((UINT32)tmp[7] << 24);
                (*w)[(off + QCOM_SPMI_OBS_STATUS) / 4u] = gSpmiDenyReads ? QCOM_SPMI_STATUS_DENIED
                                                                         : QCOM_SPMI_STATUS_DONE;
            }
        }
    }
    (*w)[off / 4u] = value;
    if (window == QCOM_SPMI_WIN_CHNLS && (off % QCOM_SPMI_CHNL_STRIDE) == 0u) {
        const UINT32 apid = off / QCOM_SPMI_CHNL_STRIDE;
        const UINT32 opcode = (value >> QCOM_SPMI_CMD_OPCODE_SHIFT) & 0x1Fu;
        const UINT32 reg = (value >> QCOM_SPMI_CMD_ADDR_SHIFT) & 0xFFu;
        const UINT32 len = (value & QCOM_SPMI_CMD_BC_MASK) + 1u;
        if (apid < 64u && opcode == QCOM_SPMI_OP_EXT_WRITEL) {
            const UINT32 c = apid * QCOM_SPMI_CHNL_STRIDE;
            const UINT32 w0 = (*w)[(c + QCOM_SPMI_CH_WDATA0) / 4u];
            const UINT32 w1 = (*w)[(c + QCOM_SPMI_CH_WDATA1) / 4u];
            for (UINT32 i = 0; i < len; ++i) {
                const UINT32 byteIndex = (i < 4u) ? i : (i - 4u);
                const UINT32 word = (i < 4u) ? w0 : w1;
                gSpmiData[apid][reg + i] = (UINT8)((word >> (8u * byteIndex)) & 0xFFu);
            }
            (*w)[(c + QCOM_SPMI_CH_STATUS) / 4u] = QCOM_SPMI_STATUS_DONE;
        }
    }
}

static void test_spmi(void)
{
    gSpmiCore.assign(0x3000u / 4u, 0u);
    gSpmiCnfg[0].assign(0x1000u / 4u, 0u);
    gSpmiCnfg[1].assign(0x1000u / 4u, 0u);
    gSpmiChnls.assign(0x8000u / 4u, 0u);
    gSpmiObs.assign(0x4000u / 4u, 0u);
    std::memset(gSpmiData, 0, sizeof(gSpmiData));
    gSpmiReadSeq = 0;
    gSpmiDenyReads = FALSE;
    gSpmiCore[QCOM_SPMI_CORE_VERSION_OFF / 4u] = 0x70000000u;
    gSpmiCore[QCOM_SPMI_CORE_COUNT_OFF / 4u] = 12u;
    gSpmiCore[(QCOM_SPMI_APID_MAP_OFF / 4u) + 5u] = (0x090u << QCOM_SPMI_PPID_SHIFT);
    gSpmiCore[(QCOM_SPMI_APID_MAP_OFF / 4u) + 6u] = (0x090u << QCOM_SPMI_PPID_SHIFT);
    gSpmiCore[(QCOM_SPMI_APID_MAP_OFF / 4u) + 7u] = (0x091u << QCOM_SPMI_PPID_SHIFT);
    gSpmiCnfg[0][5] = 0u;              /* EE0 owns APID 5 on bus 0 */
    gSpmiCnfg[0][6] = 2u;              /* EE2 owns APID 6 */
    gSpmiCnfg[1][5] = 2u;              /* on bus 1 the AP does not own APID 5 */
    gSpmiData[5][0x44] = 0x5Au;
    gSpmiData[5][0x30] = 0x10u; gSpmiData[5][0x31] = 0x20u;
    gSpmiData[5][0x32] = 0x30u; gSpmiData[5][0x33] = 0x40u;

    QcomSpmiIo io;
    io.ctx = 0;
    io.rd32 = SpmiRd;
    io.wr32 = SpmiWr;
    io.udelay = 0;
    QcomSpmiArbiter arb;
    CHECK(qcomSpmiProbe(&io, 0, &arb) == QCOM_OK && arb.v7 && arb.count == 12u);
    CHECK(qcomSpmiProbe(&io, 2, &arb) == QCOM_ERR_ARG);
    QcomSpmiApid found;
    CHECK(qcomSpmiFindPpid(&io, 0, 0x090, &found) == QCOM_OK);
    CHECK(found.found && found.apid == 5u && found.owner == 0u && found.matches == 2u);
    CHECK(qcomSpmiFindPpid(&io, 0, 0x0FF, &found) == QCOM_ERR_NODEV);
    UINT8 v = 0; UINT32 st = 0;
    CHECK(qcomSpmiRead8(&io, 0, 5, 0x44, &v, &st) == QCOM_OK && v == 0x5Au && st == QCOM_SPMI_STATUS_DONE);
    CHECK(qcomSpmiWrite8(&io, 0, 5, 0x10, 0xAB, &st) == QCOM_OK && gSpmiData[5][0x10] == 0xABu);
    CHECK(qcomSpmiWrite8(&io, 1, 5, 0x10, 0xCD, &st) == QCOM_ERR_PERM);
    CHECK(gSpmiData[5][0x10] == 0xABu);
    CHECK(qcomSpmiWrite8(&io, 0, 6, 0x10, 0xCD, &st) == QCOM_ERR_PERM); /* owner EE2 */
    UINT8 four[4] = {0, 0, 0, 0};
    gSpmiReadSeq = 0;
    CHECK(qcomSpmiRead(&io, 0, 5, 0x30, four, 4u, &st) == QCOM_OK);
    CHECK(four[0] == 0x10u && four[1] == 0x20u && four[2] == 0x30u && four[3] == 0x40u);
    CHECK(qcomSpmiRead(&io, 0, 5, 0xFC, four, 8u, &st) == QCOM_ERR_ARG);
    CHECK(qcomSpmiRead(&io, 0, 1024, 0x00, four, 1u, &st) == QCOM_ERR_ARG);

    /* ReadStable: read #2 disagrees, reads #3 and #4 agree -> OK; tries=3 -> IO */
    gSpmiReadSeq = 0;
    UINT8 stable[4] = {0, 0, 0, 0};
    UINT32 stableTries = 0;
    CHECK(qcomSpmiReadStable(&io, 0, 5, 0x30, stable, 4u, 4u, &st) == QCOM_OK);
    CHECK(stable[0] == 0x10u && stable[3] == 0x40u);
    gSpmiReadSeq = 0;
    CHECK(qcomSpmiReadStable(&io, 0, 5, 0x30, stable, 4u, 3u, &st) == QCOM_ERR_IO);
    (VOID)stableTries;

    /* denied read: immediate error, status reports DENIED */
    gSpmiDenyReads = TRUE;
    st = 0;
    CHECK(qcomSpmiRead8(&io, 0, 5, 0x44, &v, &st) == QCOM_ERR_PERM);
    CHECK((st & QCOM_SPMI_STATUS_DENIED) != 0u);
    gSpmiDenyReads = FALSE;

    /* bad version */
    gSpmiCore[0] = 0x50000000u;
    CHECK(qcomSpmiProbe(&io, 0, &arb) == QCOM_ERR_UNSUPPORTED);
}

/* ============================================================================================
 * clk / SunClkTable
 * ============================================================================================ */
static std::vector<UINT32> gClkRegs;

static UINT32 ClkRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    return (off + 4u <= gClkRegs.size() * 4u) ? gClkRegs[off / 4u] : 0u;
}

static VOID ClkWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u > gClkRegs.size() * 4u) {
        return;
    }
    if (off == 0x1000u) {           /* test branch: always reports CLK_OFF + HWCG ack when enabled */
        value = (value & 1u) ? (value | QCOM_CLK_CBCR_CLK_OFF | QCOM_CLK_CBCR_HWCG_ACK) : value | QCOM_CLK_CBCR_CLK_OFF;
    } else if (off == 0x2000u) {    /* test GDSC: PWR_ON follows SW_COLLAPSE */
        value = (value & QCOM_CLK_GDSCR_SW_COLLAPSE) ? (value & ~QCOM_CLK_GDSCR_PWR_ON)
                                                       : (value | QCOM_CLK_GDSCR_PWR_ON);
    }
    gClkRegs[off / 4u] = value;
}

static void test_clk(void)
{
    gClkRegs.assign(0x60000u / 4u, 0u);
    gClkRegs[0x52008u / 4u] = 0x1u; /* an existing neighbour vote */
    QcomRegIo io;
    io.ctx = 0; io.rd32 = ClkRd; io.wr32 = ClkWr; io.udelay = 0;
    UINT32 rb = 0;
    CHECK(qcomClkGccVoteSet(&io, QCOM_SUN_GCC_VOTE_BRANCH8, 0x84u, &rb) == (BOOL)1);
    CHECK(rb == 0x85u);
    CHECK(gClkRegs[0x52008u / 4u] == 0x85u);
    CHECK(qcomClkGccVoteSet(&io, QCOM_SUN_GCC_VOTE_BRANCH8, 0u, &rb) == (BOOL)0);
    CHECK(qcomClkBranchRunning(0x00000001u, (BOOL)0) == (BOOL)1);
    CHECK(qcomClkBranchRunning(0x20000001u, (BOOL)0) == (BOOL)1); /* NOC FSM ON */
    CHECK(qcomClkBranchRunning(0x80000003u, (BOOL)0) == (BOOL)0);
    CHECK(qcomClkBranchRunning(0x80000003u, (BOOL)1) == (BOOL)1); /* HWCG ack */
    UINT32 last = 0;
    gClkRegs[0x1000u / 4u] = 0u;
    CHECK(qcomClkEnableBranch(&io, 0x1000u, (BOOL)1, 10u, 1u, &last) == (BOOL)1);
    CHECK((last & QCOM_CLK_CBCR_CLK_OFF) != 0u && (last & QCOM_CLK_CBCR_HWCG_ACK) != 0u);
    gClkRegs[0x1000u / 4u] = 0u;
    CHECK(qcomClkEnableBranch(&io, 0x1000u, (BOOL)0, 2u, 1u, &last) == (BOOL)0);
    CHECK(last == (QCOM_CLK_CBCR_CLK_OFF | QCOM_CLK_CBCR_HWCG_ACK | QCOM_CLK_CBCR_ENABLE));
    CHECK(qcomClkEnableBranch(&io, 0x1000u, (BOOL)0, 50u, 0u, &last) == (BOOL)0); /* pollUs 0 safe */

    last = 0;
    gClkRegs[0x2000u / 4u] = QCOM_CLK_GDSCR_SW_COLLAPSE;
    CHECK(qcomClkGdscSet(&io, 0x2000u, (BOOL)1, 10u, 1u, &last) == (BOOL)1);
    CHECK((last & QCOM_CLK_GDSCR_PWR_ON) != 0u);
    CHECK(qcomClkGdscSet(&io, 0x2000u, (BOOL)0, 10u, 1u, &last) == (BOOL)1);
    CHECK((last & QCOM_CLK_GDSCR_PWR_ON) == 0u);
    CHECK((last & QCOM_CLK_GDSCR_SW_COLLAPSE) != 0u);

    const QcomSunClock *c = qcomSunClockFind("gcc_pcie0_slv_axi");
    CHECK(c != 0 && c->verified && c->kind == QCOM_SUN_CLK_KIND_VOTE);
    CHECK(qcomSunClockFind("no_such_clock") == 0);
    /* R3 calibrated table: DISPCC MDSS core GDSC + 4 TCSRCC clock-reference branches. */
    const QcomSunClock *dispGdsc = qcomSunClockFind("dispcc_mdss_core_gdsc");
    CHECK(dispGdsc != 0 && dispGdsc->verified && dispGdsc->kind == QCOM_SUN_CLK_KIND_GDSC &&
          dispGdsc->offset == 0x9000u && dispGdsc->controller == QCOM_CLK_CTRL_DISPCC);
    const CHAR8 *tcsrNames[4] = { "tcsr_pcie_0_clkref_en", "tcsr_ufs_clkref_en",
                                  "tcsr_usb2_clkref_en", "tcsr_usb3_clkref_en" };
    const UINT32 tcsrOffsets[4] = { 0x0000u, 0x1000u, 0x2000u, 0x3000u };
    for (UINT32 i = 0u; i < 4u; ++i) {
        const QcomSunClock *t = qcomSunClockFind(tcsrNames[i]);
        CHECK(t != 0 && t->verified && t->kind == QCOM_SUN_CLK_KIND_BRANCH && t->hwcgOk &&
              t->controller == QCOM_CLK_CTRL_TCSRCC && t->offset == tcsrOffsets[i]);
    }
    for (UINT32 i = 0u; i < QCOM_SUN_CLOCK_COUNT; ++i) {
        CHECK(kQcomSunClockTable[i].verified); /* zero remaining placeholders */
    }
    CHECK(qcomSunClockEnable(&io, c, 10u, 1u) == QCOM_OK);
    CHECK((gClkRegs[0x52008u / 4u] & 1u) != 0u);
    const QcomSunClock *ufs = qcomSunClockFind("gcc_ufs_phy_axi");
    CHECK(ufs != 0 && ufs->verified && ufs->kind == QCOM_SUN_CLK_KIND_BRANCH);
    gClkRegs[ufs->offset / 4u] = 0u;
    CHECK(qcomSunClockEnable(&io, ufs, 10u, 1u) == QCOM_OK);
    const QcomSunClock *gdsc = qcomSunClockFind("gcc_ufs_phy_gdsc");
    CHECK(gdsc != 0 && gdsc->verified && gdsc->offset == 0x77004u);
    CHECK(QCOM_SUN_CLOCK_COUNT > 40u);
}

/* ============================================================================================
 * TLMM: geometry, RMW high-bit preservation, reserved guard, IRQ W1C, EGPIO claim, LPI bounds
 * ============================================================================================ */
static std::vector<UINT32> gTlmmRegs;
static std::vector<UINT32> gLpiRegs;

static UINT32 TlmmRdGen(std::vector<UINT32> &regs, UINT32 off)
{
    return (off + 4u <= regs.size() * 4u) ? regs[off / 4u] : 0u;
}

static VOID TlmmWrGen(std::vector<UINT32> &regs, UINT32 off, UINT32 value)
{
    if (off + 4u > regs.size() * 4u) {
        return;
    }
    if ((off % QCOM_TLMM_STRIDE) == QCOM_TLMM_REG_INTR_STATUS) {
        regs[off / 4u] &= ~value; /* write-1-clear */
    } else {
        regs[off / 4u] = value;
    }
}

static UINT32 TlmmRd(VOID *ctx, UINT32 off) { (VOID)ctx; return TlmmRdGen(gTlmmRegs, off); }
static VOID TlmmWr(VOID *ctx, UINT32 off, UINT32 v) { (VOID)ctx; TlmmWrGen(gTlmmRegs, off, v); }
static UINT32 LpiRd(VOID *ctx, UINT32 off) { (VOID)ctx; return TlmmRdGen(gLpiRegs, off); }
static VOID LpiWr(VOID *ctx, UINT32 off, UINT32 v) { (VOID)ctx; TlmmWrGen(gLpiRegs, off, v); }

static void test_tlmm(void)
{
    gTlmmRegs.assign(0x10000u / 4u, 0u);
    QcomRegIo io;
    io.ctx = 0; io.rd32 = TlmmRd; io.wr32 = TlmmWr; io.udelay = 0;
    QcomTlmm tlmm;
    CHECK(qcomTlmmInit(&tlmm, &io, QCOM_SOC_TLMM_BASE, 0x10000u, 16u) == QCOM_OK);
    CHECK(qcomTlmmInit(&tlmm, &io, QCOM_SOC_TLMM_BASE, 0x1000u, 16u) == QCOM_ERR_RANGE);
    CHECK(qcomTlmmInit(&tlmm, &io, QCOM_SOC_TLMM_BASE, 0x10000u, 16u) == QCOM_OK);

    const UINT32 gpio = 3u;
    const UINT32 cfgOff = gpio * QCOM_TLMM_STRIDE + QCOM_TLMM_REG_CFG;
    const UINT32 residue = 0xFFFFFC00u; /* bits 31:10, incl. reserved/EGPIO-present, not ours */
    gTlmmRegs[cfgOff / 4u] = residue | (UINT32)QCOM_TLMM_EGPIO_PRESENT; /* present lives in residue */
    /* residue had bit 11 set already: 0xFFFFFC00 includes 0x800 */
    CHECK((gTlmmRegs[cfgOff / 4u] & QCOM_TLMM_EGPIO_PRESENT) != 0u);
    CHECK(qcomTlmmSetCfg(&tlmm, gpio, QCOM_TLMM_PULL_UP, 1u, 2u, (BOOL)1) == QCOM_OK);
    const UINT32 wantFields = QCOM_TLMM_PULL_UP | (1u << QCOM_TLMM_FUNC_SHIFT) |
                              (2u << QCOM_TLMM_DRV_SHIFT) | QCOM_TLMM_OE_BIT;
    CHECK((gTlmmRegs[cfgOff / 4u] & QCOM_TLMM_CFG_WRITE_MASK) == wantFields);
    CHECK((gTlmmRegs[cfgOff / 4u] & ~QCOM_TLMM_CFG_WRITE_MASK) == (residue & ~QCOM_TLMM_CFG_WRITE_MASK));
    CHECK(qcomTlmmSetCfg(&tlmm, gpio, 4u, 0u, 0u, (BOOL)0) == QCOM_ERR_ARG);
    UINT32 cfgRead = 0;
    CHECK(qcomTlmmGetCfg(&tlmm, gpio, &cfgRead) == QCOM_OK && cfgRead == gTlmmRegs[cfgOff / 4u]);
    CHECK(qcomTlmmGetCfg(&tlmm, 16u, &cfgRead) == QCOM_ERR_ARG);

    /* IO register: preserving bit0 (input) across output writes */
    const UINT32 ioOff = gpio * QCOM_TLMM_STRIDE + QCOM_TLMM_REG_IO;
    gTlmmRegs[ioOff / 4u] = 0xDEAD0001u; /* input bit set, residue high bits */
    CHECK(qcomTlmmSetOutput(&tlmm, gpio, (BOOL)1) == QCOM_OK);
    CHECK((gTlmmRegs[ioOff / 4u] & QCOM_TLMM_IO_OUT) != 0u);
    CHECK((gTlmmRegs[ioOff / 4u] & QCOM_TLMM_IO_IN) != 0u);
    CHECK((gTlmmRegs[ioOff / 4u] & 0xFFFF0000u) == 0xDEAD0000u);
    BOOL level = (BOOL)0;
    CHECK(qcomTlmmGetInput(&tlmm, gpio, &level) == QCOM_OK && level);
    CHECK(qcomTlmmSetOutput(&tlmm, gpio, (BOOL)0) == QCOM_OK);
    CHECK((gTlmmRegs[ioOff / 4u] & QCOM_TLMM_IO_OUT) == 0u);

    /* IRQ: config write/read, status read, W1C clear */
    const UINT32 irqCfgOff = gpio * QCOM_TLMM_STRIDE + QCOM_TLMM_REG_INTR_CFG;
    const UINT32 irqStOff = gpio * QCOM_TLMM_STRIDE + QCOM_TLMM_REG_INTR_STATUS;
    CHECK(qcomTlmmIrqConfig(&tlmm, gpio, 0x00000003u) == QCOM_OK);
    CHECK(gTlmmRegs[irqCfgOff / 4u] == 0x3u);
    gTlmmRegs[irqStOff / 4u] = 0x3u;
    UINT32 ist = 0;
    CHECK(qcomTlmmIrqStatus(&tlmm, gpio, &ist) == QCOM_OK && ist == 0x3u);
    CHECK(qcomTlmmIrqClear(&tlmm, gpio, 0x1u) == QCOM_OK);
    CHECK(gTlmmRegs[irqStOff / 4u] == 0x2u);
    CHECK(qcomTlmmIrqClear(&tlmm, gpio, 0x2u) == QCOM_OK && gTlmmRegs[irqStOff / 4u] == 0u);

    /* reserved guard */
    CHECK(qcomTlmmReserve(&tlmm, 5u) == QCOM_OK && qcomTlmmIsReserved(&tlmm, 5u));
    CHECK(qcomTlmmReserve(&tlmm, 5u) == QCOM_OK);
    CHECK(qcomTlmmSetCfg(&tlmm, 5u, QCOM_TLMM_PULL_NONE, 0u, 0u, (BOOL)0) == QCOM_ERR_BUSY);
    CHECK(qcomTlmmSetOutput(&tlmm, 5u, (BOOL)1) == QCOM_ERR_BUSY);
    CHECK(qcomTlmmIrqConfig(&tlmm, 5u, 0u) == QCOM_ERR_BUSY);
    CHECK(qcomTlmmIrqStatus(&tlmm, 5u, &ist) == QCOM_ERR_BUSY);
    CHECK(qcomTlmmReserve(&tlmm, 16u) == QCOM_ERR_RANGE);
    CHECK(!qcomTlmmIsReserved(&tlmm, 16u));

    /* EGPIO claim: only when present; preserves everything else */
    const UINT32 g4 = 4u;
    const UINT32 off4 = g4 * QCOM_TLMM_STRIDE + QCOM_TLMM_REG_CFG;
    gTlmmRegs[off4 / 4u] = 0x80000000u; /* no EGPIO_PRESENT */
    CHECK(qcomTlmmClaimGpio(&tlmm, g4) == QCOM_ERR_UNSUPPORTED);
    gTlmmRegs[off4 / 4u] = 0x80000000u | QCOM_TLMM_EGPIO_PRESENT | 0x3u;
    CHECK(qcomTlmmClaimGpio(&tlmm, g4) == QCOM_OK);
    CHECK((gTlmmRegs[off4 / 4u] & QCOM_TLMM_EGPIO_ENABLE) != 0u);
    CHECK((gTlmmRegs[off4 / 4u] & ~QCOM_TLMM_EGPIO_ENABLE) == (0x80000000u | QCOM_TLMM_EGPIO_PRESENT | 0x3u));
    CHECK((gTlmmRegs[off4 / 4u] & QCOM_TLMM_PULL_MASK) == 0x3u);

    /* LPI TLMM: its own window and (small) pad count */
    gLpiRegs.assign(0x4000u / 4u, 0u);
    QcomRegIo lpiIo;
    lpiIo.ctx = 0; lpiIo.rd32 = LpiRd; lpiIo.wr32 = LpiWr; lpiIo.udelay = 0;
    QcomTlmm lpi;
    CHECK(qcomTlmmInit(&lpi, &lpiIo, QCOM_SOC_LPI_TLMM_BASE, 0x4000u, 4u) == QCOM_OK);
    CHECK(qcomTlmmSetCfg(&lpi, 3u, QCOM_TLMM_PULL_UP, 2u, 1u, (BOOL)1) == QCOM_OK);
    CHECK((gLpiRegs[(3u * QCOM_TLMM_STRIDE + QCOM_TLMM_REG_CFG) / 4u] & QCOM_TLMM_CFG_WRITE_MASK) != 0u);
    CHECK(qcomTlmmSetCfg(&lpi, 4u, 0u, 0u, 0u, (BOOL)0) == QCOM_ERR_RANGE);
}

/* ============================================================================================
 * GENI SE/I2C/SPI/UART against one fake serial engine
 * ============================================================================================ */
static std::vector<UINT32> gGeniRegs;
static std::vector<UINT32> gGeniRxWords;
static std::vector<UINT32> gGeniTxLog;
static UINT32 gGeniIrq = 0;
static UINT32 gGeniRxStatus = 0;

static UINT32 GeniRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    if (off == SE_GENI_M_IRQ_STATUS) {
        return gGeniIrq;
    }
    if (off == SE_GENI_RX_FIFO) {
        if (gGeniRxWords.empty()) {
            return 0u;
        }
        const UINT32 w = gGeniRxWords.front();
        gGeniRxWords.erase(gGeniRxWords.begin());
        return w;
    }
    if (off == SE_GENI_RX_FIFO_STATUS) {
        return gGeniRxStatus;
    }
    return (off + 4u <= gGeniRegs.size() * 4u) ? gGeniRegs[off / 4u] : 0u;
}

static VOID GeniWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u > gGeniRegs.size() * 4u) {
        return;
    }
    if (off == SE_GENI_M_IRQ_CLEAR) {
        gGeniIrq &= ~value;
        return;
    }
    if (off == SE_GENI_TX_FIFO) {
        gGeniTxLog.push_back(value);
        return;
    }
    if (off == SE_GENI_M_CMD0) {
        const UINT32 op = (value >> QCOM_GENI_M_OPCODE_SHIFT) & 0x1Fu;
        gGeniIrq |= QCOM_GENI_M_CMD_DONE_EN;
        gGeniRxWords.clear();
        gGeniRxStatus = 0;
        if (op == QCOM_GENI_M_CMD_RX_ONLY || op == QCOM_GENI_M_CMD_TX_RX) {
            const UINT32 rxLen = gGeniRegs[SE_GENI_RX_TRANS_LEN / 4u] & QCOM_GENI_TRANS_LEN_MASK;
            const UINT32 words = (rxLen + 3u) / 4u;
            gGeniRxStatus = words;
            for (UINT32 i = 0; i < words; ++i) {
                if (rxLen == 1u) {
                    gGeniRxWords.push_back(0x5Au);
                } else {
                    const UINT32 base = i * 4u;
                    const UINT32 rem = (rxLen > base) ? (rxLen - base) : 0u;
                    const UINT32 n = (rem > 4u) ? 4u : rem;
                    UINT32 w = 0;
                    for (UINT32 j = 0; j < n; ++j) {
                        w |= (UINT32)(base + j) << (8u * j);
                    }
                    gGeniRxWords.push_back(w);
                }
            }
        }
        gGeniRegs[off / 4u] = value;
        return;
    }
    gGeniRegs[off / 4u] = value;
}

static void GeniReset(UINT32 proto)
{
    gGeniRegs.assign(0x1000u / 4u, 0u);
    gGeniRxWords.clear();
    gGeniTxLog.clear();
    gGeniIrq = 0;
    gGeniRxStatus = 0;
    gGeniRegs[SE_GENI_FW_REVISION / 4u] = (proto << QCOM_GENI_FW_PROTO_SHIFT) | 0x10u;
    gGeniRegs[SE_GENI_HW_PARAM_0 / 4u] = (16u << QCOM_GENI_FIFO_DEPTH_SHIFT) | (32u << QCOM_GENI_FIFO_WIDTH_SHIFT);
    gGeniRegs[SE_GENI_HW_PARAM_1 / 4u] = (16u << QCOM_GENI_FIFO_DEPTH_SHIFT);
}

static void test_geni(void)
{
    QcomGeniIo io;
    io.ctx = 0; io.rd = GeniRd; io.wr = GeniWr;

    /* ---- I2C ---- */
    GeniReset(QCOM_GENI_PROTO_I2C);
    QcomGeniI2c i2c;
    CHECK(qcom_geni_i2c_init(&i2c, &io, 0x50u, 0, 0) == QCOM_OK);
    CHECK(qcom_geni_se_get_proto(&i2c.se) == QCOM_GENI_PROTO_I2C);
    CHECK(qcom_geni_se_get_tx_fifo_depth(&i2c.se) == 16u);
    CHECK(qcom_geni_se_get_tx_fifo_width(&i2c.se) == 32u);
    CHECK(qcom_geni_se_get_rx_fifo_depth(&i2c.se) == 16u);
    CHECK(qcom_geni_i2c_write_reg(&i2c, 0x20u, 0xABu, 50u) == QCOM_OK);
    CHECK(gGeniTxLog.size() == 2u && gGeniTxLog[0] == 0x20u && gGeniTxLog[1] == 0xABu);
    UINT8 rv = 0;
    gGeniTxLog.clear();
    CHECK(qcom_geni_i2c_read_reg(&i2c, 0x21u, &rv, 50u) == QCOM_OK && rv == 0x5Au);
    CHECK(gGeniTxLog.size() == 1u && gGeniTxLog[0] == 0x21u);
    CHECK(i2c.done == 3u);
    UINT8 multi[3] = {1, 2, 3};
    CHECK(qcom_geni_i2c_write_bytes(&i2c, 0x30u, multi, 3u, 50u) == QCOM_OK);
    CHECK(qcom_geni_i2c_write_bytes(&i2c, 0x30u, multi, 9u, 50u) == QCOM_ERR_ARG);

    /* protocol mismatch */
    GeniReset(QCOM_GENI_PROTO_SPI);
    CHECK(qcom_geni_i2c_init(&i2c, &io, 0x50u, 0, 0) == QCOM_ERR_PROTOCOL);

    /* ---- SPI ---- */
    GeniReset(QCOM_GENI_PROTO_SPI);
    QcomGeniSpi spi;
    CHECK(qcom_geni_spi_init(&spi, &io, 0, 0) == QCOM_OK);
    CHECK(spi.info.txFifoDepth == 16u && spi.info.fifoWidthBits == 32u);
    CHECK(qcom_geni_spi_setup(&spi, QCOM_GENI_SPI_CPHA | QCOM_GENI_SPI_CPOL | QCOM_GENI_SPI_LOOP, 2u) == QCOM_OK);
    CHECK(gGeniRegs[SE_SPI_CPHA / 4u] != 0u && gGeniRegs[SE_SPI_CPOL / 4u] != 0u);
    CHECK(gGeniRegs[SE_SPI_DEMUX_SEL / 4u] == 2u);
    CHECK(gGeniRegs[SE_SPI_LOOPBACK / 4u] == QCOM_GENI_SPI_LOOPBACK_ENABLE);
    CHECK(qcom_geni_spi_setup(&spi, 0u, 16u) == QCOM_ERR_ARG);
    CHECK(qcom_geni_spi_set_clock(&spi, 1000000u, 19200000u, 0u) == QCOM_OK);
    CHECK(gGeniRegs[SE_GENI_SER_M_CLK_CFG / 4u] == ((20u << QCOM_GENI_CLK_DIV_SHIFT) | QCOM_GENI_SER_CLK_EN));
    const UINT8 tx[6] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15};
    UINT8 rx[6] = {0, 0, 0, 0, 0, 0};
    gGeniTxLog.clear();
    CHECK(qcom_geni_spi_transfer(&spi, tx, rx, 6u, (BOOL)0) == QCOM_OK);
    CHECK(gGeniTxLog.size() == 2u);
    CHECK(gGeniTxLog[0] == 0x13121110u && gGeniTxLog[1] == 0x00001514u);
    CHECK(rx[0] == 0 && rx[1] == 1 && rx[2] == 2 && rx[3] == 3 && rx[4] == 4 && rx[5] == 5);
    UINT8 big[65];
    std::memset(big, 0, sizeof(big));
    CHECK(qcom_geni_spi_transfer(&spi, big, big, 65u, (BOOL)0) == QCOM_ERR_RANGE);
    UINT8 txOnly[2] = {1, 2};
    gGeniRxWords.clear();
    gGeniRxStatus = 0;
    CHECK(qcom_geni_spi_transfer(&spi, txOnly, 0, 2u, (BOOL)1) == QCOM_OK);
    CHECK(gGeniTxLog.size() == 3u);

    /* ---- UART ---- */
    GeniReset(QCOM_GENI_PROTO_UART);
    QcomGeniUart uart;
    CHECK(qcom_geni_uart_configure(&uart, &io, 19200000u, 115200u, 0, 0) == QCOM_OK);
    CHECK(uart.serClkCfg == ((10u << QCOM_GENI_UART_SER_CLK_DIV_SHIFT) | QCOM_GENI_UART_SER_CLK_EN));
    CHECK(gGeniRegs[SE_GENI_SER_M_CLK_CFG / 4u] == uart.serClkCfg);
    CHECK(gGeniRegs[SE_GENI_SER_S_CLK_CFG / 4u] == uart.serClkCfg);
    CHECK(gGeniRegs[SE_UART_TX_WORD_LEN / 4u] == 8u && gGeniRegs[SE_UART_RX_WORD_LEN / 4u] == 8u);
    CHECK(qcom_geni_uart_configure(&uart, &io, 0u, 115200u, 0, 0) == QCOM_ERR_ARG);
    gGeniTxLog.clear();
    CHECK(qcom_geni_uart_putc(&uart, 0x41u, 50u) == QCOM_OK);
    CHECK(gGeniTxLog.size() == 1u && gGeniTxLog[0] == 0x41u);
    gGeniRegs[SE_GENI_TX_FIFO_STATUS / 4u] = 0u;
    gGeniRegs[SE_GENI_TX_FIFO_STATUS / 4u] = 16u; /* FIFO full */
    CHECK(qcom_geni_uart_putc(&uart, 0x42u, 50u) == QCOM_ERR_BUSY);
    gGeniRegs[SE_GENI_TX_FIFO_STATUS / 4u] = 0u;
    gGeniRxStatus = 0u;
    UINT8 ch = 0;
    CHECK(qcom_geni_uart_getc(&uart, &ch) == 0);
    gGeniRxStatus = 1u;
    gGeniRxWords.clear();
    gGeniRxWords.push_back(0x5Au);
    CHECK(qcom_geni_uart_getc(&uart, &ch) == 1 && ch == 0x5Au);
    CHECK(qcom_geni_uart_flush(&uart, 5u) == QCOM_OK);
}

/* ============================================================================================
 * IPC: SMEM, SMP2P, GLINK loopback, QMP, IPCC
 * ============================================================================================ */
static void test_smem(void)
{
    std::vector<UINT8> buf(0x4000);
    const UINT32 size = 0x4000;
    const UINT32 toc = 0x3000;
    PutLe32(&buf[toc], 0x434F5424u);       /* "$TOC" */
    PutLe32(&buf[toc + 4], 1u);
    PutLe32(&buf[toc + 8], 1u);
    const UINT32 ent = toc + 32;
    PutLe32(&buf[ent], 0x1000u);           /* partition offset */
    PutLe32(&buf[ent + 4], 0x1000u);       /* partition size */
    PutLe32(&buf[ent + 12], (0u) | (3u << 16)); /* hosts: APPS and 3 */
    PutLe32(&buf[ent + 16], 64u);          /* cache line */
    PutLe32(&buf[0x1000], 0x54525024u);    /* "$PRT" */
    PutLe32(&buf[0x1004], (0u) | (3u << 16));
    PutLe32(&buf[0x1008], 0x1000u);
    PutLe32(&buf[0x100C], 32u);            /* free_uncached */
    PutLe32(&buf[0x1010], 0x1000u);        /* free_cached */

    QcomSmem smem;
    smem.base = &buf[0];
    smem.size = size;
    QcomSmemPartition part;
    CHECK(qcom_smem_partition(&smem, QCOM_SMEM_HOST_APPS, 3u, &part) == QcomSmemOk);
    CHECK(part.offset == 0x1000u && part.size == 0x1000u && part.cacheline == 64u);
    CHECK(qcom_smem_partition(&smem, QCOM_SMEM_HOST_APPS, 4u, &part) == QcomSmemNoPartition);
    UINT32 off = 0, bytes = 0;
    CHECK(qcom_smem_find(&smem, &part, 42u, &off, &bytes) == QcomSmemMissing);
    CHECK(qcom_smem_alloc(&smem, &part, 42u, 32u) == QcomSmemOk);
    CHECK(qcom_smem_find(&smem, &part, 42u, &off, &bytes) == QcomSmemOk);
    CHECK(off == 0x1000u + 32u + 16u && bytes == 32u);
    qcom_smem_write32(&smem, off, 0xCAFEBABEu);
    CHECK(qcom_smem_read32(&smem, off) == 0xCAFEBABEu);
    CHECK(qcom_smem_alloc(&smem, &part, 42u, 32u) == QcomSmemExists);
    CHECK(qcom_smem_alloc(&smem, &part, 43u, 0x1000u) == QcomSmemNoSpace);
    CHECK(qcom_smem_find(&smem, &part, 42u, &off, &bytes) == QcomSmemOk);

    std::vector<UINT32> tcsr(0x1000u * 4u / 4u, 0u);
    CHECK(qcom_smem_hw_lock((volatile UINT8 *)&tcsr[0], 3u, 10u) == (BOOL)1);
    CHECK((tcsr[3u * 0x400u] & 1u) != 0u);
    CHECK(qcom_smem_hw_lock((volatile UINT8 *)&tcsr[0], 3u, 2u) == (BOOL)0);
    qcom_smem_hw_unlock((volatile UINT8 *)&tcsr[0], 3u);
    CHECK(tcsr[3u * 0x400u] == 0u);
}

static void test_smp2p(void)
{
    std::vector<UINT32> out(QCOM_SMP2P_ITEM_BYTES / 4u);
    std::vector<UINT32> in(QCOM_SMP2P_ITEM_BYTES / 4u);
    QcomSmp2p smp;
    qcom_smp2p_init_out(&smp, &out[0], 1u, 2u);
    CHECK(out[0] == QCOM_SMP2P_MAGIC);
    CHECK(out[2] == (1u | (2u << 16)));
    const INT32 idx0 = qcom_smp2p_add_entry(&smp, "master-kernel");
    CHECK(idx0 == 0);
    CHECK(qcom_smp2p_update(&smp, 0, 0xFFu, 0x5u) == 1);
    CHECK(qcom_smp2p_out_value(&smp, 0) == 0x5u);
    CHECK(qcom_smp2p_update(&smp, 0, 0xFFu, 0x5u) == 0);
    CHECK(qcom_smp2p_update(&smp, 0, 0xF0u, 0xA0u) == 1 && qcom_smp2p_out_value(&smp, 0) == 0xA5u);
    CHECK(qcom_smp2p_update(&smp, 1, 0xFFu, 1u) == 1 && qcom_smp2p_out_value(&smp, 1) == 1u);
    CHECK(qcom_smp2p_add_entry(&smp, "this-name-is-way-too-long") == QcomSmp2pBadArg);

    /* inbound item as the remote would publish it */
    in[0] = QCOM_SMP2P_MAGIC;
    in[1] = QCOM_SMP2P_VERSION | (QCOM_SMP2P_FEATURE_SSR_ACK << 8);
    in[2] = 2u | (1u << 16);
    in[3] = QCOM_SMP2P_MAX_ENTRIES | (1u << 16);
    const char *name = "slave-kernel";
    for (UINT32 i = 0; i < 16u; ++i) {
        const UINT32 c = (name[i] != '\0') ? (UINT8)name[i] : 0u;
        in[5u + i / 4u] |= c << (8u * (i % 4u));
        if (name[i] == '\0') {
            break;
        }
    }
    in[5u + 4u] = 0x9u;
    smp.in = &in[0];
    CHECK(qcom_smp2p_check_in(&in[0], 1u, 2u) == QcomSmp2pOk);
    CHECK(qcom_smp2p_check_in(&in[0], 3u, 2u) == QcomSmp2pBadPid);
    UINT32 bits = 0;
    CHECK(qcom_smp2p_in_bits(&smp, "slave-kernel", 0xFu, &bits) == QcomSmp2pOk && bits == 0x9u);
    CHECK(qcom_smp2p_in_bits(&smp, "missing", 0xFFu, &bits) == QcomSmp2pMissing);
    UINT32 value = 0, changed = 0;
    (VOID)qcom_smp2p_service(&smp, "slave-kernel", &value, &changed);
    CHECK(value == 0x9u && changed == 0x9u);
    CHECK(smp.negotiated != 0);
}

static QcomGlink gLink[2];
static UINT8 gGlinkIntent[2][64u * 4u];
static UINT32 gGlinkRxCount = 0;
static UINT8 gGlinkRxLast[64];

static VOID GlinkKick(VOID *ctx) { (VOID)ctx; }
static VOID GlinkState(VOID *ctx, QcomGlinkChannel *c, UINT8 up) { (VOID)ctx; (VOID)c; (VOID)up; }
static VOID GlinkReceive(VOID *ctx, QcomGlinkChannel *c, const UINT8 *data, UINT32 len)
{
    (VOID)ctx; (VOID)c;
    gGlinkRxCount++;
    if (len > sizeof(gGlinkRxLast)) {
        len = sizeof(gGlinkRxLast);
    }
    for (UINT32 i = 0; i < len; ++i) {
        gGlinkRxLast[i] = data[i];
    }
}

static void test_glink(void)
{
    volatile UINT32 desc[4] = {0, 0, 0, 0};
    volatile UINT8 bufA[2048];
    volatile UINT8 bufB[2048];
    for (UINT32 i = 0; i < 2048u; ++i) { bufA[i] = 0; bufB[i] = 0; }
    QcomGlinkFifo tx0, rx0, tx1, rx1;
    qcom_glink_desc_fifos(desc, 0, bufA, sizeof(bufA), bufB, sizeof(bufB), &tx0, &rx0);
    qcom_glink_desc_fifos(desc, 1, bufB, sizeof(bufB), bufA, sizeof(bufA), &tx1, &rx1);
    CHECK(qcom_glink_tx_avail(&tx0) == sizeof(bufA) - 24u);
    qcom_glink_init(&gLink[0], tx0, rx0, GlinkKick, 0);
    qcom_glink_init(&gLink[1], tx1, rx1, GlinkKick, 0);
    QcomGlinkClient client0, client1;
    client0.state = GlinkState; client0.receive = GlinkReceive;
    client1.state = GlinkState; client1.receive = GlinkReceive;
    QcomGlinkChannel *c0 = qcom_glink_channel(&gLink[0], "test", 64u, 4u, gGlinkIntent[0], &client0, 0, (UINT8)1);
    QcomGlinkChannel *c1 = qcom_glink_channel(&gLink[1], "test", 64u, 4u, gGlinkIntent[1], &client1, 0, (UINT8)1);
    CHECK(c0 != 0 && c1 != 0);

    gGlinkRxCount = 0;
    for (UINT32 i = 0; i < 40u; ++i) {
        (VOID)qcom_glink_poll(&gLink[0]);
        (VOID)qcom_glink_poll(&gLink[1]);
    }
    QcomGlinkStats s0, s1;
    qcom_glink_stats(&gLink[0], c0, &s0);
    qcom_glink_stats(&gLink[1], c1, &s1);
    CHECK(s0.up != 0u && s1.up != 0u);
    CHECK(s0.local_open != 0u && s1.local_open != 0u);

    const char *msg = "hello-glink";
    BOOL sent = (BOOL)0;
    for (UINT32 i = 0; i < 20u && !sent; ++i) {
        const INT32 rc = qcom_glink_send(&gLink[0], c0, msg, 12u);
        if (rc == QcomGlinkOk) {
            sent = (BOOL)1;
        }
        (VOID)qcom_glink_poll(&gLink[0]);
        (VOID)qcom_glink_poll(&gLink[1]);
    }
    CHECK(sent);
    for (UINT32 i = 0; i < 20u && gGlinkRxCount == 0; ++i) {
        (VOID)qcom_glink_poll(&gLink[1]);
        (VOID)qcom_glink_poll(&gLink[0]);
    }
    CHECK(gGlinkRxCount == 1u);
    CHECK(std::memcmp(gGlinkRxLast, msg, 12u) == 0);
}

static void test_qmp(void)
{
    std::vector<UINT32> ram(0x2000 / 4u, 0u);
    QcomQmpProbe probe;
    CHECK(qcom_qmp_probe(&ram[0], 0x2000u, &probe) == QcomQmpBadDescriptor);
    ram[0] = QCOM_QMP_MAGIC;
    ram[1] = QCOM_QMP_VERSION;
    ram[2] = 0u;
    ram[5] = QCOM_QMP_UP;  /* UCORE_CH */
    ram[9] = QCOM_QMP_UP;  /* MCORE_LINK */
    ram[10] = QCOM_QMP_UP; /* MCORE_ACK */
    ram[11] = QCOM_QMP_UP; /* MCORE_CH */
    ram[12] = QCOM_QMP_UP; /* MCORE_CH_ACK */
    ram[13] = 0x100u;      /* MCORE_SIZE */
    ram[14] = 0x40u;       /* MCORE_OFFSET */
    CHECK(qcom_qmp_probe(&ram[0], 0x2000u, &probe) == 0);
    CHECK(probe.magic == QCOM_QMP_MAGIC && probe.version == 1u && probe.open == 1u);
    CHECK(probe.box_offset == 0x40u && probe.box_size == 0x100u);
    ram[14] = 0x3u; /* misaligned box */
    CHECK(qcom_qmp_probe(&ram[0], 0x2000u, &probe) == QcomQmpBadDescriptor);
}

static std::vector<UINT32> gIpccRegs;
static std::vector<UINT32> gIpccQueue;
static UINT32 gIpccLastSend = 0, gIpccLastEnable = 0, gIpccLastDisable = 0;

static UINT32 IpccRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    if (off == QCOM_IPCC_REG_RECV_ID) {
        return gIpccQueue.empty() ? QCOM_IPCC_RECV_NONE : gIpccQueue.front();
    }
    return (off + 4u <= gIpccRegs.size() * 4u) ? gIpccRegs[off / 4u] : 0u;
}

static VOID IpccWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off == QCOM_IPCC_REG_SEND) { gIpccLastSend = value; }
    if (off == QCOM_IPCC_REG_RECV_ENABLE) { gIpccLastEnable = value; }
    if (off == QCOM_IPCC_REG_RECV_DISABLE) { gIpccLastDisable = value; }
    if (off == QCOM_IPCC_REG_RECV_CLEAR) {
        if (!gIpccQueue.empty() && gIpccQueue.front() == value) {
            gIpccQueue.erase(gIpccQueue.begin());
        }
    }
    if (off + 4u <= gIpccRegs.size() * 4u) {
        gIpccRegs[off / 4u] = value;
    }
}

static void test_ipcc(void)
{
    gIpccRegs.assign(0x100u / 4u, 0u);
    gIpccQueue.clear();
    gIpccRegs[QCOM_IPCC_REG_CFG / 4u] = QCOM_IPCC_CFG_CLEAR_ON_READ;
    QcomRegIo io;
    io.ctx = 0; io.rd32 = IpccRd; io.wr32 = IpccWr; io.udelay = 0;
    CHECK(qcomIpccInit(&io) == QCOM_OK);
    CHECK((gIpccRegs[QCOM_IPCC_REG_CFG / 4u] & QCOM_IPCC_CFG_CLEAR_ON_READ) == 0u);
    CHECK(qcomIpccEnable(&io, QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P) == QCOM_OK);
    CHECK(gIpccLastEnable == qcomIpccDoorbellId(3u, 2u));
    CHECK(qcomIpccSend(&io, QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP) == QCOM_OK);
    CHECK(gIpccLastSend == qcomIpccDoorbellId(3u, 0u));
    CHECK(qcomIpccDisable(&io, QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP) == QCOM_OK);
    CHECK(gIpccLastDisable == qcomIpccDoorbellId(0u, 0u));
    UINT32 id = 0;
    CHECK(qcomIpccReceive(&io, &id) == 0 && id == QCOM_IPCC_RECV_NONE);
    gIpccQueue.push_back(qcomIpccDoorbellId(3u, 2u));
    gIpccQueue.push_back(qcomIpccDoorbellId(0u, 0u));
    UINT32 ids[4] = {0, 0, 0, 0};
    UINT32 count = 0;
    CHECK(qcomIpccDrain(&io, ids, 4u, &count) == 2 && count == 2u);
    CHECK(ids[0] == qcomIpccDoorbellId(3u, 2u) && ids[1] == qcomIpccDoorbellId(0u, 0u));
    CHECK(gIpccQueue.empty());
    CHECK(qcomIpccDrain(&io, ids, 4u, &count) == 0 && count == 0u);
}

/* ============================================================================================
 * SCM: retries, PAS wrappers; MDT: ELF64 parse; PAS: load order incl. unmap-before-auth
 * ============================================================================================ */
typedef struct ScmSim {
    int mode;            /* 0 plain, 1 interrupted once, 2 busy, 3 busy for ever, 4 x1 failure */
    UINT32 rawCalls, sleeps, disables, restores, busyCount;
    UINT64 lastFn, lastA0, lastA1, lastA2;
    std::vector<int> events; /* 1 disable, 2 raw, 3 restore, 4 sleep */
    INT64 result0;
    UINT64 resultX1;
    UINT64 resumeCookie;
} ScmSim;

static ScmSim gScm;
static UINT32 gPasLog[64];
static UINT32 gPasLogN = 0;
static VOID PasLog(UINT32 code) { if (gPasLogN < 64u) { gPasLog[gPasLogN++] = code; } }
static INT32 PasLogFind(UINT32 code)
{
    for (UINT32 i = 0; i < gPasLogN; ++i) { if (gPasLog[i] == code) { return (INT32)i; } }
    return -1;
}

static INT64 ScmFakeRaw(VOID *ctx, UINT64 fn, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2,
                        UINT64 x6, UINT64 *outX1, UINT64 *outX6)
{
    (VOID)ctx; (VOID)arginfo;
    gScm.rawCalls++;
    gScm.events.push_back(2);
    gScm.lastFn = fn; gScm.lastA0 = a0; gScm.lastA1 = a1; gScm.lastA2 = a2;
    if (fn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE)) { PasLog(6); }
    else if (fn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP)) { PasLog(7); }
    else if (fn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_RESET)) { PasLog(8); }
    *outX1 = gScm.resultX1;
    *outX6 = 0;
    if (gScm.mode == 1 && fn != 1u) {
        *outX6 = gScm.resumeCookie;
        return QCOM_SCM_INTERRUPTED;
    }
    if (gScm.mode == 2 && gScm.busyCount < 2u) {
        gScm.busyCount++;
        return QCOM_SCM_V2_EBUSY;
    }
    if (gScm.mode == 3) {
        return QCOM_SCM_V2_EBUSY;
    }
    (VOID)x6;
    return gScm.result0;
}
static VOID ScmFakeSleep(VOID *ctx, UINT32 ms)
{
    (VOID)ctx; (VOID)ms;
    gScm.sleeps++;
    gScm.events.push_back(4);
}
static BOOL ScmFakeIrqDisable(VOID *ctx)
{
    (VOID)ctx;
    gScm.disables++;
    gScm.events.push_back(1);
    return (BOOL)1;
}
static VOID ScmFakeIrqRestore(VOID *ctx, BOOL wasEnabled)
{
    (VOID)ctx; (VOID)wasEnabled;
    gScm.restores++;
    gScm.events.push_back(3);
}

static void ScmReset(int mode)
{
    gScm.mode = mode;
    gScm.rawCalls = 0; gScm.sleeps = 0; gScm.disables = 0; gScm.restores = 0; gScm.busyCount = 0;
    gScm.lastFn = 0; gScm.lastA0 = 0; gScm.lastA1 = 0; gScm.lastA2 = 0;
    gScm.events.clear();
    gScm.result0 = 0; gScm.resultX1 = 0; gScm.resumeCookie = 0xABC;
}

static INT32 PasFakeMap(VOID *ctx, UINT64 pa, UINT64 size) { (VOID)ctx; (VOID)pa; (VOID)size; PasLog(1); return QCOM_OK; }
static VOID PasFakeUnmap(VOID *ctx, UINT64 pa, UINT64 size) { (VOID)ctx; (VOID)pa; (VOID)size; PasLog(2); }
static INT32 PasFakeZero(VOID *ctx, UINT64 pa, UINT64 size) { (VOID)ctx; (VOID)pa; (VOID)size; PasLog(3); return QCOM_OK; }
static VOID PasFakeClean(VOID *ctx, UINT64 pa, UINT64 size) { (VOID)ctx; (VOID)pa; (VOID)size; PasLog(4); }
static INT32 PasFakeLoad(VOID *ctx, UINT32 index, UINT64 dstPa, UINT64 fileSize, UINT64 fileOffset,
                         QcomMdtReadFn readFn, VOID *readCtx)
{
    (VOID)ctx; (VOID)dstPa;
    PasLog(5);
    for (UINT64 i = 0; i < fileSize; i += 16u) {
        UINT8 tmp[16];
        const UINT64 n = (fileSize - i > 16u) ? 16u : (fileSize - i);
        if (index == 0u && readFn(readCtx, fileOffset + i, tmp, (BYTES)n) != 0) {
            return QCOM_ERR_IO;
        }
    }
    return QCOM_OK;
}
static INT32 PasFakeLoadFail(VOID *ctx, UINT32 index, UINT64 dstPa, UINT64 fileSize, UINT64 fileOffset,
                             QcomMdtReadFn readFn, VOID *readCtx)
{
    (VOID)ctx; (VOID)index; (VOID)dstPa; (VOID)fileSize; (VOID)fileOffset; (VOID)readFn; (VOID)readCtx;
    PasLog(5);
    return QCOM_ERR_IO;
}

static UINT32 BuildMdt(std::vector<UINT8> &buf)
{
    buf.assign(0x4000u, 0u);
    buf[0] = 0x7Fu; buf[1] = 'E'; buf[2] = 'L'; buf[3] = 'F';
    buf[4] = 2u; /* ELFCLASS64 */
    buf[5] = 1u; /* little endian */
    PutLe16(&buf[16], 2u);              /* e_type ET_EXEC */
    PutLe16(&buf[18], 183u);            /* e_machine AArch64 */
    PutLe32(&buf[20], 1u);
    PutLe64(&buf[24], 0x80000000ULL);   /* e_entry */
    PutLe64(&buf[32], 64u);             /* e_phoff */
    PutLe16(&buf[52], 64u);             /* e_ehsize */
    PutLe16(&buf[54], 56u);             /* e_phentsize */
    PutLe16(&buf[56], 2u);              /* e_phnum */
    /* program header 0: PT_LOAD, file size 0x100, memory size 0x180 at 0x80000000 */
    UINT8 *p0 = &buf[64];
    PutLe32(p0 + 0, 1u);                /* p_type PT_LOAD */
    PutLe32(p0 + 4, 0u);                /* p_flags */
    PutLe64(p0 + 8, 0x1000u);           /* p_offset */
    PutLe64(p0 + 16, 0x80000000ULL);    /* p_vaddr */
    PutLe64(p0 + 24, 0x80000000ULL);    /* p_paddr */
    PutLe64(p0 + 32, 0x100u);           /* p_filesz */
    PutLe64(p0 + 40, 0x180u);           /* p_memsz */
    PutLe64(p0 + 48, 0x1000u);          /* p_align */
    /* program header 1: hash segment (flags type 2 = HASH), 0x40 bytes at 0x2000 */
    UINT8 *p1 = &buf[120];
    PutLe32(p1 + 0, 0u);
    PutLe32(p1 + 4, (2u << 24));        /* QCOM_MDT_TYPE_HASH */
    PutLe64(p1 + 8, 0x2000u);
    PutLe64(p1 + 24, 0u);
    PutLe64(p1 + 32, 0x40u);
    PutLe64(p1 + 40, 0u);
    for (UINT32 i = 0; i < 0x100u; ++i) {
        buf[0x1000u + i] = (UINT8)i;
    }
    for (UINT32 i = 0; i < 0x40u; ++i) {
        buf[0x2000u + i] = (UINT8)(0xA0u + i);
    }
    return 0x4000u;
}

static void test_scm_pas(void)
{
    QcomScmOps ops;
    ops.rawSmc = ScmFakeRaw;
    ops.sleepMs = ScmFakeSleep;
    ops.irqDisable = ScmFakeIrqDisable;
    ops.irqRestore = ScmFakeIrqRestore;
    ops.ctx = 0;
    CHECK(qcomScmSetOps(&ops) == QCOM_OK);
    CHECK(qcomScmSetOps(0) == QCOM_OK);
    QcomScmResult res;
    ScmReset(0);
    /* no backend on the host until ops are installed */
    CHECK(qcomScmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED, 0u, 0, 0u, &res) == QCOM_ERR_NODEV);
    CHECK(qcomScmSetOps(&ops) == QCOM_OK);

    ScmReset(1);
    const UINT64 pasArgs[1] = {9u};
    CHECK(qcomScmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_AND_RESET,
                      qcomScmArgs3(1u, QCOM_SCM_VAL, QCOM_SCM_VAL, QCOM_SCM_VAL), pasArgs, 1u, &res) == QCOM_OK);
    CHECK(res.status == 0 && res.resumes == 1u && gScm.rawCalls == 2u);
    CHECK(gScm.disables == 2u && gScm.restores == 2u);
    CHECK(gScm.events.size() == 6u && gScm.events[0] == 1 && gScm.events[1] == 2 && gScm.events[2] == 3);
    CHECK(gScm.lastFn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN) || gScm.lastFn == 1u);
    CHECK(gScm.lastA0 == 9u);

    ScmReset(2);
    CHECK(qcomScmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN,
                      qcomScmArgs3(1u, QCOM_SCM_VAL, QCOM_SCM_VAL, QCOM_SCM_VAL), pasArgs, 1u, &res) == QCOM_OK);
    CHECK(res.busyRetries == 2u && gScm.sleeps == 2u && res.status == 0);
    /* every sleep happened with interrupts already restored */
    for (UINT32 i = 0; i < gScm.events.size(); ++i) {
        if (gScm.events[i] == 4) {
            CHECK(i > 0u && gScm.events[i - 1u] == 3);
        }
    }

    ScmReset(3);
    CHECK(qcomScmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 0u, 0, 0u, &res) == QCOM_OK);
    CHECK(res.status == QCOM_SCM_V2_EBUSY && res.busyRetries == 20u && gScm.rawCalls == 21u);
    CHECK(gScm.sleeps == 20u);

    /* PAS wrappers: argument packing and x1 != 0 failure */
    ScmReset(0);
    gScm.resultX1 = 0;
    CHECK(qcomScmPasInitImage(9u, 0x90000000ULL, &res) == QCOM_OK);
    CHECK(gScm.lastFn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE));
    CHECK(gScm.lastA0 == 0x90000000ULL && gScm.lastA1 == 9u);
    CHECK(qcomScmPasMemSetup(9u, 0x80000000ULL, 0x1000ULL, &res) == QCOM_OK);
    CHECK(gScm.lastFn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP));
    CHECK(gScm.lastA0 == 9u && gScm.lastA1 == 0x80000000ULL && gScm.lastA2 == 0x1000ULL);
    CHECK(qcomScmPasAuthAndReset(9u, &res) == QCOM_OK);
    CHECK(gScm.lastFn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_RESET) && gScm.lastA0 == 9u);
    CHECK(qcomScmPasShutdown(9u, &res) == QCOM_OK);
    CHECK(gScm.lastFn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN));
    CHECK(qcomScmPasIsSupported(9u, &res) == QCOM_OK);
    CHECK(gScm.lastFn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED));
    gScm.resultX1 = 1u;
    CHECK(qcomScmPasAuthAndReset(9u, &res) == QCOM_SCM_EFAIL);
    gScm.resultX1 = 0u;

    /* MDT parse */
    std::vector<UINT8> fw;
    BuildMdt(fw);
    QcomMdtImage img;
    CHECK(qcom_mdt_parse_buffer(&img, &fw[0], fw.size()) == QcomMdtOk);
    CHECK(img.count == 2u && img.hash_index == 1u && img.header_size == 0x100u);
    CHECK(img.min_paddr == 0x80000000ULL && img.reloc_span == 0x180u && img.aligned_span == 0x1000u);
    CHECK(qcom_mdt_piece_count(&img) == 2u);
    QcomMdtPiece piece;
    CHECK(qcom_mdt_piece_layout(&img, 0, &piece) == QcomMdtOk);
    CHECK(piece.loadable && !piece.hash && piece.offset == 0u && piece.file_size == 0x100u && piece.memory_size == 0x180u);
    CHECK(qcom_mdt_piece_layout(&img, 1, &piece) == QcomMdtOk && piece.hash && !piece.loadable);
    CHECK(qcom_mdt_piece_layout(&img, 2, &piece) == QcomMdtOutside);
    CHECK(qcom_mdt_check_carveout(&img, 0x80000000ULL, 0x1000ULL) == QcomMdtOk);
    CHECK(qcom_mdt_check_carveout(&img, 0x80001000ULL, 0x1000ULL) == QcomMdtOutside);
    CHECK(qcom_mdt_check_carveout(&img, 0x80000000ULL, 0x180ULL) == QcomMdtOk);
    CHECK(qcom_mdt_metadata_size(&img) == 0x140u);
    UINT8 meta[0x200];
    std::memset(meta, 0, sizeof(meta));
    CHECK(qcom_mdt_metadata_buffer(&img, &fw[0], fw.size(), meta, sizeof(meta)) == QcomMdtOk);
    CHECK(meta[0] == 0x7Fu && meta[0x100] == 0xA0u && meta[0x13F] == 0xDFu);
    CHECK(qcom_mdt_metadata_buffer(&img, &fw[0], fw.size(), meta, 0x100u) == QcomMdtNoSpace);

    /* PAS load */
    QcomPasOps pops;
    pops.ctx = 0;
    pops.map = PasFakeMap; pops.unmap = PasFakeUnmap; pops.load = PasFakeLoad;
    pops.zero = PasFakeZero; pops.clean = PasFakeClean;
    gPasLogN = 0;
    ScmReset(0);
    QcomPasRequest req;
    std::memset(&req, 0, sizeof(req));
    req.pasId = 9u;
    req.carveoutPa = 0x80000000ULL;
    req.carveoutSize = 0x1000ULL;
    req.image = &img;
    req.mdtBuffer = &fw[0];
    req.mdtBufferSize = fw.size();
    req.metadataVa = meta;
    req.metadataPa = 0x90000000ULL;
    req.metadataCapacity = sizeof(meta);
    QcomPasResult pres;
    CHECK(qcomPasLoad(&req, &pops, &pres) == QCOM_OK);
    CHECK(pres.segmentsLoaded == 1u && pres.bytesLoaded == 0x100u && pres.metadataBytes == 0x140u);
    CHECK(pres.authIssued && pres.unmappedBeforeAuth && pres.steps == 3u);
    /* map load zero clean memsetup unmap auth and the unmap must precede AUTH_RESET */
    const INT32 iMap = PasLogFind(1), iLoad = PasLogFind(5), iZero = PasLogFind(3), iClean = PasLogFind(4);
    const INT32 iUnmap = PasLogFind(2), iAuth = PasLogFind(8);
    CHECK(iMap >= 0 && iLoad > iMap && iZero > iLoad && iClean > iZero);
    CHECK(iUnmap > iClean && iAuth > iUnmap);
    CHECK(gScm.lastFn == qcomScmFn(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_RESET));
    /* failing segment load never reaches AUTH and unmaps the carveout */
    pops.load = PasFakeLoadFail;
    gPasLogN = 0;
    ScmReset(0);
    CHECK(qcomPasLoad(&req, &pops, &pres) == QCOM_ERR_IO);
    CHECK(!pres.authIssued && PasLogFind(2) >= 0 && PasLogFind(8) < 0);
    pops.load = PasFakeLoad;
    /* carveout too small is refused before any mapping */
    req.carveoutSize = 0x1000ULL;
    req.carveoutPa = 0x90000000ULL;
    gPasLogN = 0;
    CHECK(qcomPasLoad(&req, &pops, &pres) == QcomMdtOutside);
    CHECK(gPasLogN == 0u);
    req.carveoutPa = 0x80000000ULL;
    req.metadataCapacity = 0x100u;
    CHECK(qcomPasLoad(&req, &pops, &pres) == QCOM_ERR_RANGE);
    /* shutdown wrapper */
    CHECK(qcomPasShutdown(9u, &pres) == QCOM_OK && pres.steps == 1u);
}

/* ============================================================================================
 * SMMU: 4K/16K page tables + Apps SMMU context/stream guard
 * ============================================================================================ */
typedef struct Arena {
    std::vector<UINT8> bytes;
    UINT32 used;
} Arena;

static INT32 ArenaAlloc(VOID *ctx, UINT32 granule, UINT32 granuleBytes, UINT64 *outPa, VOID **outVa)
{
    Arena *a = (Arena *)ctx;
    (VOID)granule;
    const UINT32 aligned = (a->used + granuleBytes - 1u) & ~(granuleBytes - 1u);
    if ((UINT64)aligned + granuleBytes > a->bytes.size()) {
        return QCOM_ERR_RANGE;
    }
    for (UINT32 i = 0; i < granuleBytes; ++i) {
        a->bytes[aligned + i] = 0u;
    }
    *outPa = 0x10000000ULL + aligned;
    *outVa = &a->bytes[aligned];
    a->used = aligned + granuleBytes;
    return QCOM_OK;
}

static VOID ArenaFree(VOID *ctx, UINT32 granule, UINT32 granuleBytes, UINT64 pa, VOID *va)
{
    Arena *a = (Arena *)ctx;
    (VOID)granule; (VOID)granuleBytes; (VOID)pa; (VOID)va;
    a->used = 0u; /* tests only check that free ran (tableCount becomes zero below) */
}

static std::vector<UINT32> gSmmuRegs;

static UINT32 SmmuRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    return (off + 4u <= gSmmuRegs.size() * 4u) ? gSmmuRegs[off / 4u] : 0u;
}
static VOID SmmuWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u <= gSmmuRegs.size() * 4u) {
        gSmmuRegs[off / 4u] = value;
    }
}

static void test_smmu(void)
{
    Arena arena;
    arena.bytes.assign(0x20000u, 0u);
    arena.used = 0u;
    IoSmmuAlloc alloc;
    alloc.ctx = &arena;
    alloc.allocPage = ArenaAlloc;
    alloc.freePage = ArenaFree;

    /* ---- 4K granule: pages and a 2 MiB block ---- */
    IoSmmuPgtable pt;
    CHECK(IoSmmuPgtableInit(&pt, IO_SMMU_GRANULE_4K, 32u, &alloc) == QCOM_OK);
    CHECK(pt.startLevel == 1u && pt.indexBits == 9u && pt.tableBytes == 0x1000u);
    IoSmmuPgtable ptBad;
    CHECK(IoSmmuPgtableInit(&ptBad, IO_SMMU_GRANULE_16K, 40u, &alloc) == QCOM_ERR_UNSUPPORTED);
    CHECK(IoSmmuMap(&pt, 0x00100000ULL, 0x80000000ULL, 0x3000ULL, IO_SMMU_ATTR_NORMAL) == QCOM_OK);
    CHECK(pt.mappedPages == 3u);
    UINT32 attr = 0; UINT64 pa = 0;
    CHECK(IoSmmuTranslate(&pt, 0x00100000ULL, &pa, &attr) == QCOM_OK && pa == 0x80000000ULL);
    CHECK((attr & 0xFFFu) == 0x743u);
    CHECK(IoSmmuTranslate(&pt, 0x00101234ULL, &pa, &attr) == QCOM_OK && pa == 0x80001234ULL);
    CHECK(IoSmmuTranslate(&pt, 0x00103000ULL, &pa, &attr) == QCOM_ERR_NODEV);
    CHECK(IoSmmuMap(&pt, 0x00101000ULL, 0x90000000ULL, 0x1000ULL, IO_SMMU_ATTR_NORMAL) == QCOM_ERR_BUSY);
    CHECK(IoSmmuMap(&pt, 0x00100000ULL, 0x90000000ULL, 0x1000ULL, IO_SMMU_ATTR_NORMAL) == QCOM_ERR_BUSY);
    CHECK(IoSmmuMap(&pt, 0x00100000ULL, 0x90000000ULL, 0x800ULL, IO_SMMU_ATTR_NORMAL) == QCOM_ERR_ARG);
    CHECK(IoSmmuMap(&pt, 0x00100000ULL, 0x90000001ULL, 0x1000ULL, IO_SMMU_ATTR_NORMAL) == QCOM_ERR_ARG);
    CHECK(IoSmmuMap(&pt, 0x00100000ULL, 0x90000000ULL, 0x1000ULL, 0x1u) == QCOM_ERR_ARG);
    CHECK(IoSmmuUnmap(&pt, 0x00100000ULL, 0x3000ULL) == QCOM_OK && pt.mappedPages == 0u);
    CHECK(IoSmmuTranslate(&pt, 0x00100000ULL, &pa, &attr) == QCOM_ERR_NODEV);
    CHECK(IoSmmuUnmap(&pt, 0x00100000ULL, 0x1000ULL) == QCOM_ERR_NODEV);
    /* 2 MiB block at L2 */
    CHECK(IoSmmuMap(&pt, 0x00200000ULL, 0x40000000ULL, 0x200000ULL, IO_SMMU_ATTR_NORMAL) == QCOM_OK);
    CHECK(pt.mappedBlocks == 1u && pt.mappedPages == 0u);
    CHECK(IoSmmuTranslate(&pt, 0x00212345ULL, &pa, &attr) == QCOM_OK && pa == 0x40012345ULL);
    CHECK((attr & 0xFFFu) == 0x741u);
    CHECK(IoSmmuUnmap(&pt, 0x00200000ULL, 0x1000ULL) == QCOM_ERR_STATE); /* a block is atomic */
    CHECK(IoSmmuUnmap(&pt, 0x00200000ULL, 0x200000ULL) == QCOM_OK && pt.mappedBlocks == 0u);
    CHECK(IoSmmuTranslate(&pt, 0x00200000ULL, &pa, &attr) == QCOM_ERR_NODEV);
    const UINT32 tables4k = pt.tableCount;
    IoSmmuPgtableDestroy(&pt);
    CHECK(pt.tableCount == 0u && tables4k > 1u);

    /* ---- 16K granule: pages and a 32 MiB block ---- */
    arena.used = 0u;
    IoSmmuPgtable pt16;
    CHECK(IoSmmuPgtableInit(&pt16, IO_SMMU_GRANULE_16K, 32u, &alloc) == QCOM_OK);
    CHECK(pt16.startLevel == 2u && pt16.indexBits == 11u && pt16.tableBytes == 0x4000u);
    CHECK(IoSmmuMap(&pt16, 0x00010000ULL, 0x90000000ULL, 0x8000ULL, IO_SMMU_ATTR_NORMAL) == QCOM_OK);
    CHECK(pt16.mappedPages == 2u);
    CHECK(IoSmmuTranslate(&pt16, 0x00014000ULL, &pa, &attr) == QCOM_OK && pa == 0x90004000ULL);
    CHECK(IoSmmuTranslate(&pt16, 0x00018000ULL, &pa, &attr) == QCOM_ERR_NODEV);
    CHECK(IoSmmuMap(&pt16, 0x02000000ULL, 0x80000000ULL, 0x02000000ULL, IO_SMMU_ATTR_NORMAL) == QCOM_OK);
    CHECK(pt16.mappedBlocks == 1u);
    CHECK(IoSmmuTranslate(&pt16, 0x02000000ULL, &pa, &attr) == QCOM_OK && pa == 0x80000000ULL);
    CHECK(IoSmmuTranslate(&pt16, 0x03FFFFFFULL, &pa, &attr) == QCOM_OK && pa == 0x81FFFFFFULL);
    CHECK(IoSmmuUnmap(&pt16, 0x02000000ULL, 0x02000000ULL) == QCOM_OK);
    CHECK(IoSmmuUnmap(&pt16, 0x00010000ULL, 0x8000ULL) == QCOM_OK && pt16.mappedPages == 0u);
    IoSmmuPgtableDestroy(&pt16);
    CHECK(pt16.tableCount == 0u);

    /* ---- Apps SMMU context + stream takeover ---- */
    gSmmuRegs.assign(0x40000u / 4u, 0u);
    gSmmuRegs[QCOM_SMMU_REG_IDR0 / 4u] = 0x40000108u; /* S1TS | EXIDS | 8 SMRs */
    gSmmuRegs[QCOM_SMMU_REG_IDR1 / 4u] = 0x10000004u; /* 4 CBs, tablePages 4 */
    gSmmuRegs[QCOM_SMMU_REG_IDR2 / 4u] = 0x00001001u; /* PTFS4K, IAS 36 bits */
    QcomRegIo smmuIo;
    smmuIo.ctx = 0; smmuIo.rd32 = SmmuRd; smmuIo.wr32 = SmmuWr; smmuIo.udelay = 0;
    QcomAppsSmmu smmu;
    CHECK(qcomAppsSmmuInit(&smmu, &smmuIo) == QCOM_OK);
    CHECK(smmu.info.numSmr == 8u && smmu.info.numCb == 4u && smmu.info.tablePages == 4u);
    CHECK(smmu.info.iasBits == 36u && smmu.info.iasBits >= 32u && smmu.info.sidMask == 0xFFFFu);
    CHECK(qcomAppsSmmuCbOffset(&smmu, 2u) == (4u + 2u) * 0x1000u);

    arena.used = 0u;
    IoSmmuPgtable dom;
    CHECK(IoSmmuPgtableInit(&dom, IO_SMMU_GRANULE_4K, 32u, &alloc) == QCOM_OK);
    CHECK(qcomAppsSmmuAttachDomain(&smmu, 2u, &dom) == QCOM_OK);
    CHECK(SmmuRd(0, 0x6000u + QCOM_SMMU_CB_SCTLR) == 0x67u);
    CHECK(SmmuRd(0, QCOM_SMMU_REG_CBAR_BASE + 8u) == QCOM_SMMU_CBAR_S1_COHERENT);
    CHECK(SmmuRd(0, QCOM_SMMU_REG_CBA2R_BASE + 8u) == 1u);
    CHECK(SmmuRd(0, 0x6000u + QCOM_SMMU_CB_TTBR0) == (UINT32)(dom.rootPa & 0xFFFFFFFFu));
    CHECK(SmmuRd(0, 0x6000u + QCOM_SMMU_CB_TTBR0HI) == (UINT32)((dom.rootPa >> 32) & 0xFFFFu | (2u << 16)));
    CHECK(SmmuRd(0, 0x6000u + QCOM_SMMU_CB_TTBCR) == 0x00800520u);
    CHECK(SmmuRd(0, 0x6000u + QCOM_SMMU_CB_MAIR0) == QCOM_SMMU_CB_MAIR0_DEFAULT);
    CHECK(qcomAppsSmmuAttachDomain(&smmu, 2u, &dom) == QCOM_ERR_BUSY); /* live translation is frozen */
    CHECK(gSmmuRegs[QCOM_SMMU_REG_GFSR / 4u] == 0u);

    UINT32 slot = 0xFFFFFFFFu;
    CHECK(qcomAppsSmmuTakeStream(&smmu, 0x60u, 0u, 2u, &slot) == QCOM_OK && slot == 0u);
    CHECK(SmmuRd(0, QCOM_SMMU_REG_SMR_BASE) == 0x80000060u);
    CHECK(SmmuRd(0, QCOM_SMMU_REG_S2CR_BASE) == 2u);
    CHECK(qcomAppsSmmuTakeStream(&smmu, 0x60u, 1u, 2u, &slot) == QCOM_ERR_BUSY); /* overlapping SID range protected */
    CHECK(SmmuRd(0, QCOM_SMMU_REG_SMR_BASE + 4u) == 0u);
    CHECK(qcomAppsSmmuTakeStream(&smmu, 0x70u, 0u, 2u, &slot) == QCOM_OK && slot == 1u);
    CHECK(qcomAppsSmmuTakeStream(&smmu, 0x60u, 0u, 2u, &slot) == QCOM_OK && slot == 0u); /* exact reuse */
    CHECK(qcomAppsSmmuReleaseStream(&smmu, 0u) == QCOM_OK);
    CHECK(SmmuRd(0, QCOM_SMMU_REG_SMR_BASE) == 0u);
    CHECK(SmmuRd(0, QCOM_SMMU_REG_S2CR_BASE) == QCOM_SMMU_S2CR_FAULT);
    CHECK(qcomAppsSmmuReleaseStream(&smmu, 0u) == QCOM_ERR_PERM);
    CHECK(qcomAppsSmmuReleaseStream(&smmu, 8u) == QCOM_ERR_ARG);
    UINT32 tlbStatus = 0xFFFFFFFFu;
    CHECK(qcomAppsSmmuTlbInvalidate(&smmu, 2u, 10u, &tlbStatus) == QCOM_OK && tlbStatus == 0u);
    CHECK(SmmuRd(0, 0x6000u + QCOM_SMMU_CB_TLBIALL) == 0xFFFFFFFFu);
    CHECK(SmmuRd(0, 0x6000u + QCOM_SMMU_CB_TLBSYNC) == 0xFFFFFFFFu);
    CHECK(SmmuRd(0, 0x68u) == 0u && SmmuRd(0, 0x70u) == 0u); /* never the global TLBIALLNSNH */
    CHECK(qcomAppsSmmuTakeStream(&smmu, 0x60u, 0u, 3u, &slot) == QCOM_ERR_BUSY); /* bank 3 not attached */
    CHECK(qcomAppsSmmuTakeStream(&smmu, 0x60u, 0u, 4u, &slot) == QCOM_ERR_ARG);

    /* SID width guard without EXIDS */
    QcomAppsSmmu smmu2;
    gSmmuRegs[QCOM_SMMU_REG_IDR0 / 4u] = 0x40000008u;
    CHECK(qcomAppsSmmuInit(&smmu2, &smmuIo) == QCOM_OK && smmu2.info.sidMask == 0x7FFFu);
    CHECK(qcomAppsSmmuTakeStream(&smmu2, 0x8000u, 0u, 0u, &slot) == QCOM_ERR_RANGE);
    /* unsupported IDR (no S1TS) */
    gSmmuRegs[QCOM_SMMU_REG_IDR0 / 4u] = 0x00000108u;
    CHECK(qcomAppsSmmuInit(&smmu2, &smmuIo) == QCOM_ERR_UNSUPPORTED);
    IoSmmuPgtableDestroy(&dom);
}

/* ============================================================================================
 * TSENS + ADC5
 * ============================================================================================ */
static std::vector<UINT32> gTsensRegs;
static BOOL gTsensHealOnDelay = FALSE;

static UINT32 TsensRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    return (off + 4u <= gTsensRegs.size() * 4u) ? gTsensRegs[off / 4u] : 0u;
}
static VOID TsensWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u <= gTsensRegs.size() * 4u) {
        gTsensRegs[off / 4u] = value;
    }
}
static VOID TsensDelay(VOID *ctx, UINT32 us)
{
    (VOID)ctx; (VOID)us;
    if (gTsensHealOnDelay) {
        gTsensRegs[QCOM_TSENS_STATUS_BASE / 4u] = QCOM_TSENS_VALID_BIT | 400u;
    }
}

static void test_tsens(void)
{
    INT32 deci = 0;
    CHECK(qcomTsensDecode(QCOM_TSENS_VALID_BIT | 400u, &deci) == 1 && deci == 400);
    CHECK(qcomTsensDecode(QCOM_TSENS_VALID_BIT | 0xFF6u, &deci) == 1 && deci == -10);
    CHECK(qcomTsensDecode(400u, &deci) == 0);
    CHECK(qcomTsensPlausible(-400) && qcomTsensPlausible(1250));
    CHECK(!qcomTsensPlausible(-401) && !qcomTsensPlausible(1251));

    gTsensRegs.assign(0x200u / 4u, 0u);
    QcomRegIo io;
    io.ctx = 0; io.rd32 = TsensRd; io.wr32 = TsensWr; io.udelay = TsensDelay;
    gTsensRegs[QCOM_TSENS_STATUS_BASE / 4u] = QCOM_TSENS_VALID_BIT | 1000u;
    QcomTsensReading r;
    CHECK(qcomTsensReadSensor(&io, 0u, 0u, 3u, &r) == QCOM_OK);
    CHECK(r.valid && r.plausible && r.deciC == 1000 && r.raw == (QCOM_TSENS_VALID_BIT | 1000u) && r.tries == 1u);
    CHECK(qcomTsensReadSensor(&io, 0u, 3u, 3u, &r) == QCOM_ERR_NODEV); /* VALID low */
    CHECK(qcomTsensReadSensor(&io, 0u, 16u, 3u, &r) == QCOM_ERR_ARG);
    /* VALID low on the first read, high after the retry delay */
    gTsensRegs[QCOM_TSENS_STATUS_BASE / 4u] = 0u;
    gTsensHealOnDelay = TRUE;
    CHECK(qcomTsensReadSensor(&io, 0u, 0u, 3u, &r) == QCOM_OK && r.tries == 2u && r.deciC == 400);
    gTsensHealOnDelay = FALSE;
    /* implausible but VALID reading is reported as such */
    gTsensRegs[QCOM_TSENS_STATUS_BASE / 4u] = QCOM_TSENS_VALID_BIT | 2000u;
    CHECK(qcomTsensReadSensor(&io, 0u, 0u, 3u, &r) == QCOM_OK && r.valid && !r.plausible);
    /* stale tracker keeps the last value but flags it */
    gTsensRegs[QCOM_TSENS_STATUS_BASE / 4u] = QCOM_TSENS_VALID_BIT | 450u;
    QcomTsensTracker tr;
    qcomTsensTrackerInit(&tr, 0u);
    CHECK(qcomTsensTrackerUpdate(&tr, &io, 0u, 1000u, 1000u, &r) == QCOM_OK && r.valid && r.deciC == 450);
    gTsensRegs[QCOM_TSENS_STATUS_BASE / 4u] = 0u;
    CHECK(qcomTsensTrackerUpdate(&tr, &io, 0u, 1500u, 1000u, &r) == QCOM_ERR_NODEV);
    CHECK(r.valid && r.timestampNs == 1000u && !r.stale);
    CHECK(qcomTsensTrackerUpdate(&tr, &io, 0u, 2500u, 1000u, &r) == QCOM_ERR_NODEV);
    CHECK(!r.valid && r.stale && r.deciC == 450 && r.timestampNs == 1000u);
    UINT32 tm = 0, srot = 0, tspi = 0, sspi = 0;
    CHECK(qcomTsensControllerInfo(3u, &tm, &srot, &tspi, &sspi) == QCOM_OK);
    CHECK(tm == 0x0C22B000u && srot == 0x0C225000u && tspi == 0x306u && sspi == 0x1E7u);
    CHECK(qcomTsensControllerInfo(4u, &tm, &srot, &tspi, &sspi) == QCOM_ERR_ARG);
}

static void test_adc(void)
{
    CHECK(qcomAdc5ValidateSdam(4u, 5u));
    CHECK(!qcomAdc5ValidateSdam(5u, 5u));
    CHECK(QCOM_ADC5_PPID(0u, QCOM_ADC5_SDAM_BASE) == 0x0090u);

    QcomAdc5Channel ch;
    ch.reg = 0x0044u; ch.decimation = 1360u; ch.settleUs = 200u; ch.gen4 = (BOOL)0;
    const UINT8 found[7] = {0, 0, 0, 0x32u, 0, 0, 0};
    UINT8 out[7] = {0, 0, 0, 0, 0, 0, 0};
    CHECK(qcomAdc5EncodeCommand(&ch, found, out) == QCOM_OK);
    CHECK(out[0] == 0x00u && out[1] == 0x80u && out[2] == 0x01u);
    CHECK(out[3] == 0x1Au); /* DIG_PARAM kept, cal=ratiometric, decimation index 2 */
    CHECK(out[4] == 0x80u && out[5] == 0x44u && out[6] == 2u);
    QcomAdc5Channel bad = ch;
    bad.decimation = 123u;
    CHECK(qcomAdc5EncodeCommand(&bad, found, out) == QCOM_ERR_ARG);
    bad = ch;
    bad.settleUs = 1234u;
    CHECK(qcomAdc5EncodeCommand(&bad, found, out) == QCOM_ERR_ARG);
    bad = ch;
    bad.settleUs = 15u; bad.decimation = 85u; bad.reg = (1u << 13) | (7u << 8) | 0xFFu;
    CHECK(qcomAdc5EncodeCommand(&bad, found, out) == QCOM_OK);
    CHECK(out[0] == ((1u << 5) | 7u) && out[5] == 0xFFu && out[6] == 0u);

    CHECK(qcomAdc5ResistanceToMilliC(100000u) >= 24000 && qcomAdc5ResistanceToMilliC(100000u) <= 26000);
    CHECK(qcomAdc5ResistanceToMilliC(4000000u) == -40000);
    CHECK(qcomAdc5ResistanceToMilliC(1000u) == 125000);
    QcomAdc5Sample s;
    /* mid-scale -> 100 kOhm -> about 25 C */
    CHECK(qcomAdc5DecodeThermistor(0x2000u, QCOM_ADC5_FULL_SCALE_GEN3, QCOM_ADC5_PULL_UP_OHMS, (BOOL)0, &s) == QCOM_OK);
    CHECK(s.status == (UINT32)QcomAdc5Ok && s.ohms == 100000u && s.milliC >= 24000 && s.milliC <= 26000);
    CHECK(qcomAdc5DecodeThermistor(0x8000u, QCOM_ADC5_FULL_SCALE_GEN3, QCOM_ADC5_PULL_UP_OHMS, (BOOL)0, &s) == QCOM_ERR_NODEV);
    CHECK(s.status == (UINT32)QcomAdc5InvalidData);
    CHECK(qcomAdc5DecodeThermistor(0u, QCOM_ADC5_FULL_SCALE_GEN3, QCOM_ADC5_PULL_UP_OHMS, (BOOL)0, &s) == QCOM_ERR_NODEV);
    CHECK(s.status == (UINT32)QcomAdc5Shorted);
    CHECK(qcomAdc5DecodeThermistor(0x4000u, QCOM_ADC5_FULL_SCALE_GEN3, QCOM_ADC5_PULL_UP_OHMS, (BOOL)0, &s) == QCOM_ERR_NODEV);
    CHECK(s.status == (UINT32)QcomAdc5Open);
    CHECK(qcomAdc5DecodeThermistor(0x2000u, QCOM_ADC5_FULL_SCALE_GEN3, 1u, (BOOL)0, &s) == QCOM_OK);
    CHECK(s.status == (UINT32)QcomAdc5Ok && s.milliC == 125000);
    /* Gen4 has no 0x8000 marker: it is a plausible mid-scale code for a 0xFFFF full scale */
    CHECK(qcomAdc5DecodeThermistor(0x8000u, QCOM_ADC5_FULL_SCALE_GEN4, QCOM_ADC5_PULL_UP_OHMS, (BOOL)1, &s) == QCOM_OK);
    CHECK(qcomAdc5DecodeThermistor(0x2000u, 0x4000u, 100000u, (BOOL)0, 0) == QCOM_ERR_ARG);
    CHECK(qcomAdc5DecodeVoltage(0x2000u, 0x4000u, 1800u, (BOOL)0, &s) == QCOM_OK && s.milliVolt == 900u);
    CHECK(qcomAdc5DecodeVoltage(0x8000u, 0x4000u, 1800u, (BOOL)0, &s) == QCOM_ERR_NODEV);
    CHECK(qcomAdc5DecodeVoltage(0x8000u, 0xFFFFu, 1800u, (BOOL)1, &s) == QCOM_OK && s.milliVolt == 900u);
}

/* ============================================================================================
 * SCMI: shmem channel + PERF/CLK/QCOM
 * ============================================================================================ */
static std::vector<UINT32> gScmiRegs;
static UINT64 gScmiNow = 1000u;
static BOOL gScmiDrop = FALSE;

static UINT32 ScmiRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    return (off + 4u <= gScmiRegs.size() * 4u) ? gScmiRegs[off / 4u] : 0u;
}
static VOID ScmiWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u <= gScmiRegs.size() * 4u) {
        gScmiRegs[off / 4u] = value;
    }
}
static VOID ScmiRing(VOID *ctx)
{
    (VOID)ctx;
    if (gScmiDrop) {
        return; /* leave the channel busy: the caller must time out */
    }
    const UINT32 header = gScmiRegs[QCOM_SCMI_OFF_HEADER / 4u];
    const UINT8 msg = (UINT8)(header & 0xFFu);
    const UINT8 proto = (UINT8)((header >> QCOM_SCMI_PROTO_SHIFT) & 0xFFu);
    const UINT32 in0 = gScmiRegs[QCOM_SCMI_OFF_PAYLOAD / 4u];
    UINT32 payload[8];
    for (UINT32 i = 0; i < 8u; ++i) { payload[i] = 0u; }
    UINT32 extra = 0u;
    if (proto == QCOM_SOC_SCMI_PROTO_PERF) {
        if (msg == QCOM_SCMI_PERF_MSG_DESCRIBE_LEVELS) {
            payload[1] = 2u;
            payload[2] = 100u; payload[3] = 1000u; payload[4] = 10u;
            payload[5] = 200u; payload[6] = 2000u; payload[7] = 20u;
            extra = 7u;
        } else if (msg == QCOM_SCMI_PERF_MSG_LEVEL_GET) {
            payload[1] = 3u;
            extra = 1u;
        }
    } else if (proto == QCOM_SOC_SCMI_PROTO_CLK) {
        if (msg == QCOM_SCMI_CLK_MSG_RATE_GET) {
            payload[1] = 1000000000u;
            extra = 1u;
        } else if (msg == QCOM_SCMI_CLK_MSG_RATE_SET) {
            payload[1] = gScmiRegs[(QCOM_SCMI_OFF_PAYLOAD + 4u) / 4u];
            extra = 1u;
        }
    } else if (proto == QCOM_SOC_SCMI_PROTO_QCOM) {
        payload[1] = in0 + 1u;
        extra = 1u;
    }
    for (UINT32 i = 0; i <= extra; ++i) {
        gScmiRegs[(QCOM_SCMI_OFF_PAYLOAD + 4u * i) / 4u] = payload[i];
    }
    gScmiRegs[QCOM_SCMI_OFF_LENGTH / 4u] = 8u + 4u * extra;
    gScmiRegs[QCOM_SCMI_OFF_HEADER / 4u] = header;
    gScmiRegs[QCOM_SCMI_OFF_STATUS / 4u] = QCOM_SCMI_STATUS_FREE;
}
static UINT64 ScmiNow(VOID *ctx) { (VOID)ctx; return gScmiNow; }
static VOID ScmiPause(VOID *ctx, UINT32 us) { (VOID)ctx; gScmiNow += us; }

static void test_scmi(void)
{
    gScmiRegs.assign(QCOM_SCMI_SHARED_BYTES / 4u, 0u);
    gScmiNow = 1000u;
    gScmiDrop = FALSE;
    gScmiRegs[QCOM_SCMI_OFF_STATUS / 4u] = QCOM_SCMI_STATUS_FREE;
    QcomScmiIo io;
    io.ctx = 0;
    io.rd32 = ScmiRd; io.wr32 = ScmiWr; io.ring = ScmiRing; io.nowUs = ScmiNow; io.pause = ScmiPause;
    QcomScmiChannel ch;
    CHECK(qcomScmiChannelInit(&ch, &io, 100u, 50u) == QCOM_OK);
    CHECK(ch.freeWaitUs == 100u && ch.replyWaitUs == 50u);

    CHECK(qcomScmiPerfLevelSet(&ch, 0u, 2u) == 0);
    CHECK(ch.messages == 1u && ch.failures == 0u);
    UINT32 level = 0;
    CHECK(qcomScmiPerfLevelGet(&ch, 0u, &level) == 0 && level == 3u);
    QcomScmiPerfLevel levels[4];
    UINT32 num = 0, flags = 0;
    CHECK(qcomScmiPerfDescribeLevels(&ch, 0u, levels, 4u, &num, &flags) == 0);
    CHECK(num == 2u && flags == 0u);
    CHECK(levels[0].level == 100u && levels[0].power == 1000u && levels[0].transitionLatency == 10u);
    CHECK(levels[1].level == 200u && levels[1].power == 2000u && levels[1].transitionLatency == 20u);
    UINT32 n2 = 0;
    CHECK(qcomScmiPerfDescribeLevels(&ch, 0u, levels, 1u, &n2, 0) == QCOM_SCMI_OUT_OF_RANGE);
    CHECK(qcomScmiPerfDescribeLevels(&ch, 0u, 0, 0u, &n2, 0) == QCOM_SCMI_OUT_OF_RANGE);

    UINT32 rate = 0;
    CHECK(qcomScmiClkSetRate(&ch, 5u, 1500000000u, &rate) == 0 && rate == 1500000000u);
    rate = 0;
    CHECK(qcomScmiClkGetRate(&ch, 5u, &rate) == 0 && rate == 1000000000u);
    const UINT32 qin[1] = {41u};
    UINT32 qout[1] = {0};
    UINT32 qwords = 1u;
    CHECK(qcomScmiQcomCall(&ch, 0x42u, qin, 1u, qout, &qwords) == 0);
    CHECK(qwords == 1u && qout[0] == 42u);
    /* wrong header: answer with a different token -> wrong answer */
    CHECK(qcomScmiChannelInit(&ch, &io, 100u, 50u) == QCOM_OK);
    gScmiRegs[QCOM_SCMI_OFF_HEADER / 4u] = 0u;
    gScmiDrop = FALSE;
    /* the ring callback copies the header we wrote, so force a mismatch inside a one-shot send by
     * pre-setting the reply header in a wrapper is not possible; instead exercise timeout: */
    gScmiDrop = TRUE;
    UINT32 wlevel = 7u;
    CHECK(qcomScmiPerfLevelGet(&ch, 0u, &wlevel) == QCOM_SCMI_ERR_TIMEOUT);
    CHECK(ch.lastError == QCOM_SCMI_ERR_TIMEOUT);
    gScmiDrop = FALSE;
    /* header/protocol helpers */
    const UINT32 h = qcomScmiEncodeHeader(0x8u, QCOM_SOC_SCMI_PROTO_PERF, 0x155u);
    const QcomScmiHeader dh = qcomScmiDecodeHeader(h);
    CHECK(dh.message == 0x8u && dh.protocol == 0x13u && dh.token == 0x155u && dh.type == 0u);
    CHECK(qcomScmiChannelInit(0, &io, 0, 0) == QCOM_SCMI_ERR_NO_CHANNEL);
}

/* ============================================================================================
 * UFS: UFSHCI probe, enable/disable, list base, doorbell, UIC handshake
 * ============================================================================================ */
static std::vector<UINT32> gUfsRegs;
static BOOL gUfsForceError = FALSE;

static UINT32 UfsRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    return (off + 4u <= gUfsRegs.size() * 4u) ? gUfsRegs[off / 4u] : 0u;
}
static VOID UfsWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u > gUfsRegs.size() * 4u) {
        return;
    }
    if (off == QCOM_UFS_REG_IS) {
        gUfsRegs[off / 4u] &= ~value; /* W1C */
        return;
    }
    gUfsRegs[off / 4u] = value;
    if (off == QCOM_UFS_REG_HCE) {
        if ((value & QCOM_UFS_HCE_ENABLE) != 0u) {
            gUfsRegs[QCOM_UFS_REG_HCS / 4u] |= QCOM_UFS_HCS_READY_MASK;
        }
    }
    if (off == QCOM_UFS_REG_UICCMD) {
        gUfsRegs[QCOM_UFS_REG_IS / 4u] |= QCOM_UFS_IS_UCCS;
        if (gUfsForceError) {
            gUfsRegs[QCOM_UFS_REG_UCMDARG2 / 4u] = 5u;
            return;
        }
        if (value == QCOM_UFS_UIC_DME_GET) {
            gUfsRegs[QCOM_UFS_REG_UCMDARG3 / 4u] = 0x1234u;
        } else if (value == QCOM_UFS_UIC_DME_SET) {
            gUfsRegs[QCOM_UFS_REG_UCMDARG2 / 4u] = 0u;
        }
    }
}

static void test_ufs(void)
{
    gUfsRegs.assign(0x3000u / 4u, 0u);
    QcomRegIo io;
    io.ctx = 0; io.rd32 = UfsRd; io.wr32 = UfsWr; io.udelay = 0;
    gUfsRegs[QCOM_UFS_REG_CAP / 4u] = 7u | QCOM_UFS_CAP_64AS;
    gUfsRegs[QCOM_UFS_REG_VER / 4u] = (4u << QCOM_UFS_VER_MAJOR_SHIFT) | 0u;
    gUfsRegs[QCOM_UFS_REG_HCS / 4u] = QCOM_UFS_HCS_UCRDY;
    QcomUfsInfo info;
    CHECK(qcomUfsProbe(&io, &info) == QCOM_OK);
    CHECK(info.nutrs == 8u && info.major == 4u && info.minor == 0u);
    CHECK(info.cap & QCOM_UFS_CAP_64AS);
    CHECK(qcomUfsProbe(0, &info) == QCOM_ERR_ARG);

    CHECK(qcomUfsEnable(&io, 10u, 1u) == QCOM_OK);
    CHECK((gUfsRegs[QCOM_UFS_REG_HCE / 4u] & QCOM_UFS_HCE_ENABLE) != 0u);
    CHECK((gUfsRegs[QCOM_UFS_REG_HCS / 4u] & QCOM_UFS_HCS_READY_MASK) == QCOM_UFS_HCS_READY_MASK);
    CHECK(qcomUfsDisable(&io, 10u, 1u) == QCOM_OK);
    CHECK((gUfsRegs[QCOM_UFS_REG_HCE / 4u] & QCOM_UFS_HCE_ENABLE) == 0u);

    CHECK(qcomUfsSetListBase(&io, 0x8C000000ULL | 0x1000u, 0x8C800000ULL | 0x2000u) == QCOM_OK);
    /* low words are the 32-bit halves; the addresses above are below 4 GiB */
    CHECK(gUfsRegs[QCOM_UFS_REG_UTRLBA / 4u] == 0x8C001000u);
    CHECK(gUfsRegs[QCOM_UFS_REG_UTRLBAU / 4u] == 0x00000000u);
    CHECK(gUfsRegs[QCOM_UFS_REG_UTMRLBA / 4u] == 0x8C802000u && gUfsRegs[QCOM_UFS_REG_UTMRLBAU / 4u] == 0x00000000u);
    CHECK(qcomUfsRingDoorbell(&io, 0x3u) == QCOM_OK && gUfsRegs[QCOM_UFS_REG_UTRLDBR / 4u] == 0x3u);
    gUfsRegs[QCOM_UFS_REG_IS / 4u] = 0xFFFFFFFFu;
    CHECK(qcomUfsAckInterrupts(&io, QCOM_UFS_IS_UTRCS) == QCOM_OK);
    CHECK((gUfsRegs[QCOM_UFS_REG_IS / 4u] & QCOM_UFS_IS_UTRCS) == 0u);

    /* UIC: UCRDY already set, the fake raises UCCS on UICCMD */
    gUfsRegs[QCOM_UFS_REG_HCS / 4u] = QCOM_UFS_HCS_UCRDY;
    gUfsRegs[QCOM_UFS_REG_IS / 4u] = 0u;
    UINT32 val = 0;
    CHECK(qcomUfsDmeGet(&io, 0x155u, 0u, 20u, 1u, &val) == QCOM_OK && val == 0x1234u);
    CHECK(gUfsRegs[QCOM_UFS_REG_UCMDARG1 / 4u] == 0x155u);
    CHECK((gUfsRegs[QCOM_UFS_REG_IS / 4u] & QCOM_UFS_IS_UCCS) == 0u); /* acked */
    CHECK(qcomUfsDmeSet(&io, 0x156u, 2u, 0x55u, 20u, 1u) == QCOM_OK);
    CHECK(gUfsRegs[QCOM_UFS_REG_UCMDARG1 / 4u] == ((2u << 16) | 0x156u));
    CHECK(gUfsRegs[QCOM_UFS_REG_UCMDARG3 / 4u] == 0x55u);
    CHECK(qcomUfsLinkStartup(&io, 20u, 1u) == QCOM_OK);
    CHECK(gUfsRegs[QCOM_UFS_REG_UICCMD / 4u] == QCOM_UFS_UIC_DME_LINK_STARTUP);
    CHECK(qcomUfsHibern8Exit(&io, 20u, 1u) == QCOM_OK);
    CHECK(gUfsRegs[QCOM_UFS_REG_UICCMD / 4u] == QCOM_UFS_UIC_DME_HIBERN8_EXIT);
    /* UIC error result: UCMDARG2[7:0] != 0 */
    gUfsRegs[QCOM_UFS_REG_HCS / 4u] = QCOM_UFS_HCS_UCRDY;
    gUfsForceError = TRUE;
    CHECK(qcomUfsDmeGet(&io, 0x155u, 0u, 20u, 1u, &val) == QCOM_ERR_IO);
    gUfsForceError = FALSE;
    /* missing UCRDY: timeout without a UIC command */
    gUfsRegs[QCOM_UFS_REG_UCMDARG2 / 4u] = 0u;
    gUfsRegs[QCOM_UFS_REG_HCS / 4u] = 0u;
    gUfsRegs[QCOM_UFS_REG_UICCMD / 4u] = 0xDEADu;
    CHECK(qcomUfsDmeGet(&io, 0x155u, 0u, 3u, 1u, &val) == QCOM_ERR_TIMEOUT);
    CHECK(gUfsRegs[QCOM_UFS_REG_UICCMD / 4u] == 0xDEADu);
}

/* ============================================================================================
 * USB: DWC3 probe/reset, M31 init table, QMP combo, GCC/TSSR rails
 * ============================================================================================ */
static std::vector<UINT32> gUsbRegs, gUsbGccRegs, gUsbTcsrRegs, gUsbQmpRegs, gUsbM31Regs;
static UINT32 gUsbM31Delays = 0;

static UINT32 RegsRd(std::vector<UINT32> &regs, UINT32 off)
{
    return (off + 4u <= regs.size() * 4u) ? regs[off / 4u] : 0u;
}
static VOID RegsWr(std::vector<UINT32> &regs, UINT32 off, UINT32 value)
{
    if (off + 4u <= regs.size() * 4u) {
        regs[off / 4u] = value;
    }
}
static UINT32 UsbRd(VOID *ctx, UINT32 off) { (VOID)ctx; return RegsRd(gUsbRegs, off); }
static VOID UsbWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off == QCOM_USB_DWC3_GCTL) {
        value &= ~QCOM_USB_DWC3_GCTL_CORESOFTRESET; /* self-clearing reset bit */
    }
    RegsWr(gUsbRegs, off, value);
}
static UINT32 UsbGccRd(VOID *ctx, UINT32 off) { (VOID)ctx; return RegsRd(gUsbGccRegs, off); }
static VOID UsbGccWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off == QCOM_USB_GCC_PHY_GDSC) {
        value = (value & QCOM_CLK_GDSCR_SW_COLLAPSE) ? (value & ~QCOM_CLK_GDSCR_PWR_ON)
                                                       : (value | QCOM_CLK_GDSCR_PWR_ON);
    } else if (off != QCOM_USB_GCC_PIPE_SOURCE) {
        /* every branch CBCR reports "running" once enabled */
        value = (value & 1u) ? ((value & ~QCOM_CLK_CBCR_CLK_OFF) | QCOM_CLK_CBCR_HWCG_ACK)
                             : (value | QCOM_CLK_CBCR_CLK_OFF);
    }
    RegsWr(gUsbGccRegs, off, value);
}
static UINT32 UsbTcsrRd(VOID *ctx, UINT32 off) { (VOID)ctx; return RegsRd(gUsbTcsrRegs, off); }
static VOID UsbTcsrWr(VOID *ctx, UINT32 off, UINT32 value) { (VOID)ctx; RegsWr(gUsbTcsrRegs, off, value); }
static UINT32 UsbQmpRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    if (off == QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_STATUS1) {
        return (RegsRd(gUsbQmpRegs, QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_START) == 3u) ? 0u
                                                                                            : QCOM_USB_QMP_PCS_PHYSTATUS;
    }
    return RegsRd(gUsbQmpRegs, off);
}
static VOID UsbQmpWr(VOID *ctx, UINT32 off, UINT32 value) { (VOID)ctx; RegsWr(gUsbQmpRegs, off, value); }
static UINT32 UsbM31Rd(VOID *ctx, UINT32 off) { (VOID)ctx; return RegsRd(gUsbM31Regs, off); }
static VOID UsbM31Wr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u <= gUsbM31Regs.size() * 4u) {
        gUsbM31Regs[off / 4u] = (value & 0xFFu) * 0x01010101u;
    }
}
static VOID UsbM31Delay(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    gUsbM31Delays += us;
}

static void test_usb(void)
{
    CHECK(QCOM_USB_DWC3_GSBUSCFG0 == 0x0C100u);
    CHECK(QCOM_USB_DWC3_GCTL == 0x0C110u);
    CHECK(QCOM_USB_DWC3_GSTS == 0x0C118u);
    CHECK(QCOM_USB_DWC3_GSNPSID == 0x0C120u);
    gUsbRegs.assign(0x100000u / 4u, 0u);
    gUsbRegs[QCOM_USB_DWC3_GSNPSID / 4u] = QCOM_SOC_USB0_DWC3_CORE_ID;
    gUsbRegs[QCOM_USB_QSCRATCH_GENERAL_CFG / 4u] = 0xFFFFFFFFu;
    QcomRegIo dwc3;
    dwc3.ctx = 0; dwc3.rd32 = UsbRd; dwc3.wr32 = UsbWr; dwc3.udelay = 0;
    UINT32 id = 0;
    BOOL known = (BOOL)0;
    CHECK(qcomUsbDwc3Probe(&dwc3, &id, &known) == QCOM_OK && id == 0xD93Cu && known);
    CHECK(qcomUsbDwc3Init(&dwc3, 10u, 1u) == QCOM_OK);
    CHECK((gUsbRegs[QCOM_USB_DWC3_GCTL / 4u] & QCOM_USB_DWC3_GCTL_CORESOFTRESET) == 0u);
    CHECK((gUsbRegs[QCOM_USB_QSCRATCH_GENERAL_CFG / 4u] & QCOM_USB_QS_GCFG_UTMI_MUX_CLEAR) == 0u);
    CHECK((gUsbRegs[QCOM_USB_QSCRATCH_GENERAL_CFG / 4u] & QCOM_USB_QS_GCFG_PIPE_UTMI_CLK_SEL) != 0u);
    CHECK((gUsbRegs[QCOM_USB_QSCRATCH_GENERAL_CFG / 4u] & QCOM_USB_QS_GCFG_PIPE_UTMI_CLK_DIS) == 0u);
    gUsbRegs[QCOM_USB_DWC3_GSNPSID / 4u] = 0x12345678u;
    CHECK(qcomUsbDwc3Probe(&dwc3, &id, &known) == QCOM_OK && !known);

    /* M31 tablet: final register values and both delays */
    gUsbM31Regs.assign(0x1000u / 4u, 0u);
    gUsbM31Delays = 0;
    QcomRegIo m31;
    m31.ctx = 0; m31.rd32 = UsbM31Rd; m31.wr32 = UsbM31Wr; m31.udelay = UsbM31Delay;
    CHECK(qcomUsbM31Init(&m31) == QCOM_OK);
    CHECK((gUsbM31Regs[0x54u / 4u] & 0xFFu) == 0x6Bu);
    CHECK((gUsbM31Regs[0x50u / 4u] & 0xFFu) == 0u);
    CHECK((gUsbM31Regs[0x64u / 4u] & 0xFFu) == 7u);
    CHECK((gUsbM31Regs[0x94u / 4u] & 0xFFu) == 0u);
    CHECK((gUsbM31Regs[0x3Cu / 4u] & 0xFFu) == 1u);
    CHECK(gUsbM31Delays == 30u);

    /* QMP combo PHY: common init, PCS power/start, PHYSTATUS clear */
    gUsbQmpRegs.assign(0x3000u / 4u, 0xFFFFFFFFu);
    gUsbQmpRegs[(QCOM_USB_QMP_COM_POWER_DOWN) / 4u] = 0u;
    gUsbQmpRegs[(QCOM_USB_QMP_COM_RESET_OVERRIDE) / 4u] = 0u;
    gUsbQmpRegs[(QCOM_USB_QMP_COM_SWI) / 4u] = 0xFFFFFFFFu;
    gUsbQmpRegs[(QCOM_USB_QMP_COM_SW_RESET) / 4u] = 0xFFFFFFFFu;
    gUsbQmpRegs[(QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_POWER_DOWN) / 4u] = 0u;
    gUsbQmpRegs[(QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_START) / 4u] = 0u;
    QcomRegIo qmp;
    qmp.ctx = 0; qmp.rd32 = UsbQmpRd; qmp.wr32 = UsbQmpWr; qmp.udelay = 0;
    CHECK(qcomUsbQmpComboInit(&qmp, (BOOL)0, (BOOL)0, 10u, 1u) == QCOM_OK);
    CHECK(gUsbQmpRegs[QCOM_USB_QMP_COM_MODE / 4u] == (QCOM_USB_QMP_MODE_DP | QCOM_USB_QMP_MODE_USB3));
    CHECK(gUsbQmpRegs[QCOM_USB_QMP_COM_TYPEC / 4u] == 2u);
    CHECK((gUsbQmpRegs[QCOM_USB_QMP_COM_POWER_DOWN / 4u] & 1u) != 0u);
    CHECK((gUsbQmpRegs[QCOM_USB_QMP_COM_RESET_OVERRIDE / 4u] & 0x0Fu) == 0u);
    CHECK((gUsbQmpRegs[QCOM_USB_QMP_COM_RESET_OVERRIDE / 4u] & 0x30u) != 0u); /* USB4 resets stay set */
    CHECK((gUsbQmpRegs[QCOM_USB_QMP_COM_SWI / 4u] & 0x03u) == 0u);
    CHECK((gUsbQmpRegs[QCOM_USB_QMP_COM_SW_RESET / 4u] & 0x01u) == 0u);
    CHECK((gUsbQmpRegs[(QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_POWER_DOWN) / 4u] & 1u) != 0u);
    CHECK(gUsbQmpRegs[(QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_START) / 4u] == 3u);
    gUsbQmpRegs[QCOM_USB_QMP_USB3_PCS / 4u] = 0u;
    gUsbQmpRegs[(QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_POWER_DOWN) / 4u] = 0u;
    gUsbQmpRegs[(QCOM_USB_QMP_USB3_PCS + QCOM_USB_QMP_PCS_START) / 4u] = 0u;
    gUsbQmpRegs[QCOM_USB_QMP_COM_RESET_OVERRIDE / 4u] = 0u;
    gUsbQmpRegs[QCOM_USB_QMP_COM_SWI / 4u] = 0u;
    gUsbQmpRegs[QCOM_USB_QMP_COM_SW_RESET / 4u] = 0u;
    /* four-lane (DP only) mode clears only the DP resets */
    CHECK(qcomUsbQmpComboInit(&qmp, (BOOL)1, (BOOL)1, 10u, 1u) == QCOM_OK);
    CHECK(gUsbQmpRegs[QCOM_USB_QMP_COM_MODE / 4u] == QCOM_USB_QMP_MODE_DP);
    CHECK(gUsbQmpRegs[QCOM_USB_QMP_COM_TYPEC / 4u] == 3u);

    /* GCC + TCSR rails */
    gUsbGccRegs.assign(0x60000u / 4u, 0u);
    gUsbGccRegs[QCOM_USB_GCC_PHY_GDSC / 4u] = QCOM_CLK_GDSCR_SW_COLLAPSE;
    gUsbTcsrRegs.assign(0x4000u / 4u, 0u);
    QcomRegIo gcc, tcsr;
    gcc.ctx = 0; gcc.rd32 = UsbGccRd; gcc.wr32 = UsbGccWr; gcc.udelay = 0;
    tcsr.ctx = 0; tcsr.rd32 = UsbTcsrRd; tcsr.wr32 = UsbTcsrWr; tcsr.udelay = 0;
    CHECK(qcomUsbPhyClockInit(&gcc, &tcsr, 10u, 1u) == QCOM_OK);
    CHECK((gUsbGccRegs[QCOM_USB_GCC_PHY_GDSC / 4u] & QCOM_CLK_GDSCR_PWR_ON) != 0u);
    CHECK((gUsbGccRegs[QCOM_USB_GCC_MASTER_CLK / 4u] & 1u) != 0u);
    CHECK((gUsbGccRegs[QCOM_USB_GCC_AGGRE_AXI / 4u] & 1u) != 0u);
    CHECK((gUsbTcsrRegs[QCOM_USB_TCSR_USB2_CLKREF / 4u] & 1u) != 0u);
    CHECK((gUsbTcsrRegs[QCOM_USB_TCSR_USB3_CLKREF / 4u] & 1u) != 0u);
}

/* ============================================================================================
 * PCIe0: probe, PHY init, link wait, iATU, BDF/SID, PME turn-off
 * ============================================================================================ */
static std::vector<UINT32> gPcieParf, gPciePhy, gPcieDbi, gPcieAtu, gPcieElbi;

static UINT32 *PcieWin(UINT32 window, UINT32 off, UINT32 size)
{
    std::vector<UINT32> *w = 0;
    switch (window) {
    case QCOM_PCIE_WIN_PARF: w = &gPcieParf; break;
    case QCOM_PCIE_WIN_PHY: w = &gPciePhy; break;
    case QCOM_PCIE_WIN_DBI: w = &gPcieDbi; break;
    case QCOM_PCIE_WIN_ATU: w = &gPcieAtu; break;
    case QCOM_PCIE_WIN_ELBI: w = &gPcieElbi; break;
    default: return 0;
    }
    if (off + 4u > size * 4u) {
        return 0;
    }
    return &(*w)[off / 4u];
}
static UINT32 PcieRd(VOID *ctx, UINT32 window, UINT32 off)
{
    (VOID)ctx;
    if (window == QCOM_PCIE_WIN_PHY && off == QCOM_PCIE_PHY_PCS_STATUS1) {
        return (gPciePhy[QCOM_PCIE_PHY_PCS_START / 4u] == 3u) ? 0u : QCOM_PCIE_PHY_PCS_PHYSTATUS;
    }
    const UINT32 size = (window == QCOM_PCIE_WIN_PARF) ? 0x3000u / 4u :
                        (window == QCOM_PCIE_WIN_PHY) ? 0x2000u / 4u :
                        (window == QCOM_PCIE_WIN_DBI) ? 0x1000u / 4u :
                        (window == QCOM_PCIE_WIN_ATU) ? 0x1000u / 4u : 0xA8u / 4u;
    UINT32 *p = PcieWin(window, off, size);
    return p != 0 ? *p : 0u;
}
static VOID PcieWr(VOID *ctx, UINT32 window, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    const UINT32 size = (window == QCOM_PCIE_WIN_PARF) ? 0x3000u / 4u :
                        (window == QCOM_PCIE_WIN_PHY) ? 0x2000u / 4u :
                        (window == QCOM_PCIE_WIN_DBI) ? 0x1000u / 4u :
                        (window == QCOM_PCIE_WIN_ATU) ? 0x1000u / 4u : 0xA8u / 4u;
    UINT32 *p = PcieWin(window, off, size);
    if (p == 0) {
        return;
    }
    *p = value;
    if (window == QCOM_PCIE_WIN_PARF && off == QCOM_PCIE_PARF_LTSSM && (value & QCOM_PCIE_PARF_LTSSM_ENABLE) != 0u) {
        *p = (value & ~QCOM_PCIE_PARF_LTSSM_MASK) | QCOM_PCIE_PARF_LTSSM_L0;
    }
}

static void test_pcie(void)
{
    gPcieParf.assign(0x3000u / 4u, 0u);
    gPciePhy.assign(0x2000u / 4u, 0u);
    gPcieDbi.assign(0x1000u / 4u, 0u);
    gPcieAtu.assign(0x1000u / 4u, 0u);
    gPcieElbi.assign(0xA8u / 4u, 0u);
    gPcieParf[QCOM_PCIE_PARF_DEVICE_TYPE / 4u] = QCOM_PCIE_PARF_DEVICE_TYPE_RC;
    gPcieDbi[QCOM_PCIE_DBI_ID / 4u] = 0x0000F1D0u;
    gPcieDbi[QCOM_PCIE_DBI_PORT_DEBUG1 / 4u] = 0u;
    /* PHYSTATUS is clear only when PCS START == 3 */
    gPciePhy[QCOM_PCIE_PHY_PCS_SW_RESET / 4u] = 1u;
    QcomPcieIo io;
    io.ctx = 0; io.rd32 = PcieRd; io.wr32 = PcieWr; io.udelay = 0;
    QcomPcieInfo info;
    CHECK(qcomPcieProbe(&io, &info) == QCOM_OK);
    CHECK(info.deviceType == QCOM_PCIE_PARF_DEVICE_TYPE_RC && info.dbiId == 0xF1D0u && !info.linkUp);
    gPcieParf[QCOM_PCIE_PARF_DEVICE_TYPE / 4u] = 1u;
    CHECK(qcomPcieProbe(&io, &info) == QCOM_ERR_UNSUPPORTED);
    gPcieParf[QCOM_PCIE_PARF_DEVICE_TYPE / 4u] = QCOM_PCIE_PARF_DEVICE_TYPE_RC;

    /* PCS STATUS1 bit6 before start, then PHYSTATUS clears after START becomes 3 */
    gPciePhy[QCOM_PCIE_PHY_PCS_STATUS1 / 4u] = QCOM_PCIE_PHY_PCS_PHYSTATUS;
    CHECK(qcomPciePhyInit(&io, 10u, 1u) == QCOM_OK);
    CHECK(gPciePhy[QCOM_PCIE_PHY_PCS_POWER_DOWN / 4u] == 3u);
    CHECK(gPciePhy[QCOM_PCIE_PHY_PCS_START / 4u] == 3u);
    CHECK((gPciePhy[QCOM_PCIE_PHY_PCS_SW_RESET / 4u] & 1u) == 0u);

    CHECK(qcomPcieWaitLink(&io, 10u, 1u, &info) == QCOM_OK && info.linkUp);
    CHECK((gPcieParf[QCOM_PCIE_PARF_LTSSM / 4u] & QCOM_PCIE_PARF_LTSSM_ENABLE) != 0u);
    CHECK((gPcieParf[QCOM_PCIE_PARF_LTSSM / 4u] & QCOM_PCIE_PARF_LTSSM_MASK) == QCOM_PCIE_PARF_LTSSM_L0);

    CHECK(qcomPcieIatuProgram(&io, 1u, QCOM_PCIE_ATU_TYPE_MEM, 0x40300000ULL, 0x03D00000u, 0x40300000ULL) == QCOM_OK);
    const UINT32 atuBase = 1u * QCOM_PCIE_ATU_REGION_STRIDE / 4u;
    CHECK((gPcieAtu[atuBase + QCOM_PCIE_ATU_CTRL2 / 4u] & QCOM_PCIE_ATU_CTRL2_ENABLE) != 0u);
    CHECK(gPcieAtu[atuBase + QCOM_PCIE_ATU_CTRL1 / 4u] == QCOM_PCIE_ATU_TYPE_MEM);
    CHECK(gPcieAtu[atuBase + QCOM_PCIE_ATU_BASE_LO / 4u] == 0x40300000u);
    CHECK(gPcieAtu[atuBase + QCOM_PCIE_ATU_LIMIT / 4u] == 0x40300000u + 0x03D00000u - 1u);
    CHECK(gPcieAtu[atuBase + QCOM_PCIE_ATU_TARGET_LO / 4u] == 0x40300000u);
    CHECK(qcomPcieIatuProgram(&io, 16u, QCOM_PCIE_ATU_TYPE_MEM, 0u, 0x1000u, 0u) == QCOM_ERR_ARG);
    CHECK(qcomPcieIatuProgram(&io, 2u, QCOM_PCIE_ATU_TYPE_MEM, 0xFFFFFFFFFFFFF000ULL, 0x2000u, 0u) == QCOM_ERR_RANGE);
    CHECK(qcomPcieIatuProgram(&io, 2u, QCOM_PCIE_ATU_TYPE_CFG0, 0x40100000ULL, 0x100000u, 0u) == QCOM_OK);
    CHECK(gPcieAtu[(2u * 0x200u + QCOM_PCIE_ATU_CTRL1) / 4u] == QCOM_PCIE_ATU_TYPE_CFG0);

    CHECK(qcomPcieBdfSidBypass(&io, (BOOL)1) == QCOM_OK);
    CHECK((gPcieParf[QCOM_PCIE_PARF_BDF_TO_SID_CFG / 4u] & QCOM_PCIE_PARF_BDF_TO_SID_BYPASS) != 0u);
    CHECK(qcomPcieBdfSidBypass(&io, (BOOL)0) == QCOM_OK);
    CHECK((gPcieParf[QCOM_PCIE_PARF_BDF_TO_SID_CFG / 4u] & QCOM_PCIE_PARF_BDF_TO_SID_BYPASS) == 0u);
    CHECK(qcomPcieBdfSidHash(0x0000u) == 0u);
    CHECK(qcomPcieBdfSidHash(0x0100u) == 0x15u);

    /* PME_Turn_Off: ELBI SYS_CTRL bit4 is set; the fake never leaves L0, so the wait times out */
    gPcieParf[QCOM_PCIE_PARF_LTSSM / 4u] = QCOM_PCIE_PARF_LTSSM_L0;
    gPcieElbi[QCOM_PCIE_ELBI_SYS_CTRL_OFF / 4u] = 0u;
    CHECK(qcomPciePmeTurnOff(&io, 1u, 1u) == QCOM_ERR_TIMEOUT);
    CHECK((gPcieElbi[QCOM_PCIE_ELBI_SYS_CTRL_OFF / 4u] & QCOM_PCIE_ELBI_PME_TURN_OFF) != 0u);
}

/* ============================================================================================
 * DPU: snapshot, split-pipe detection, dual-VIG flip
 * ============================================================================================ */
static std::vector<UINT32> gDpuRegs;

static UINT32 DpuRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    return (off + 4u <= gDpuRegs.size() * 4u) ? gDpuRegs[off / 4u] : 0u;
}
static VOID DpuWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u <= gDpuRegs.size() * 4u) {
        gDpuRegs[off / 4u] = value;
    }
}

static void test_dpu(void)
{
    gDpuRegs.assign(0x94000u / 4u, 0u);
    QcomRegIo io;
    io.ctx = 0; io.rd32 = DpuRd; io.wr32 = DpuWr; io.udelay = 0;
    const UINT32 width = 0xA00u, height = 0x500u, stride = width * 4u; /* 0x2800 half-line */
    gDpuRegs[(QCOM_DPU_VIG0_OFF + QCOM_DPU_SSPP_SRC_SIZE) / 4u] = (height << QCOM_DPU_SSPP_SIZE_HEIGHT_SHIFT) | width;
    gDpuRegs[(QCOM_DPU_VIG0_OFF + QCOM_DPU_SSPP_SRC_XY) / 4u] = 0u;
    gDpuRegs[(QCOM_DPU_VIG0_OFF + QCOM_DPU_SSPP_SRC0_ADDR) / 4u] = 0x10000000u;
    gDpuRegs[(QCOM_DPU_VIG0_OFF + QCOM_DPU_SSPP_SRC_YSTRIDE0) / 4u] = stride;
    gDpuRegs[(QCOM_DPU_VIG1_OFF + QCOM_DPU_SSPP_SRC_SIZE) / 4u] = (height << QCOM_DPU_SSPP_SIZE_HEIGHT_SHIFT) | width;
    gDpuRegs[(QCOM_DPU_VIG1_OFF + QCOM_DPU_SSPP_SRC_XY) / 4u] = 0u;
    gDpuRegs[(QCOM_DPU_VIG1_OFF + QCOM_DPU_SSPP_SRC0_ADDR) / 4u] = 0x10000000u + stride;
    gDpuRegs[(QCOM_DPU_VIG1_OFF + QCOM_DPU_SSPP_SRC_YSTRIDE0) / 4u] = stride;
    const UINT32 ctlBase = QCOM_DPU_CTL_BASE;
    gDpuRegs[(ctlBase + QCOM_DPU_CTL_FLUSH) / 4u] = 0x80000003u;
    gDpuRegs[(ctlBase + QCOM_DPU_CTL_INTF_MASTER) / 4u] = 0x2u;
    gDpuRegs[(QCOM_DPU_INTF1_OFF + QCOM_DPU_INTF_EN) / 4u] = 1u;
    gDpuRegs[(QCOM_DPU_INTF1_OFF + QCOM_DPU_INTF_STATUS) / 4u] = QCOM_DPU_INTF_STATUS_ON;
    gDpuRegs[(QCOM_DPU_INTF1_OFF + QCOM_DPU_INTF_FRAME_COUNT) / 4u] = 0x1234u;
    gDpuRegs[(QCOM_DPU_INTF2_OFF + QCOM_DPU_INTF_EN) / 4u] = 1u;
    gDpuRegs[(QCOM_DPU_INTF2_OFF + QCOM_DPU_INTF_STATUS) / 4u] = QCOM_DPU_INTF_STATUS_ON;
    gDpuRegs[(QCOM_DPU_INTF2_OFF + QCOM_DPU_INTF_FRAME_COUNT) / 4u] = 0x1234u;

    QcomDpuSnapshot snap;
    CHECK(qcomDpuProbeSnapshot(&io, 0u, &snap) == QCOM_OK);
    CHECK(snap.valid && snap.splitPipe && snap.halfLineBytes == stride);
    CHECK(snap.vigAddrOff[0] == 0u && snap.vigAddrOff[1] == stride);
    CHECK(snap.vigAddr[0] == 0x10000000u && snap.vigAddr[1] == 0x10000000u + stride);
    CHECK(snap.intfFrameCount[0] == 0x1234u && snap.intfFrameCount[1] == 0x1234u);
    CHECK(snap.ctlIntfMaster == 0x2u && snap.intfStatus[0] == QCOM_DPU_INTF_STATUS_ON);
    CHECK(qcomDpuProbeSnapshot(&io, 6u, &snap) == QCOM_ERR_ARG);

    /* alternative split representation: same base address, VIG1 SRC_XY.x = width/2 */
    gDpuRegs[(QCOM_DPU_VIG1_OFF + QCOM_DPU_SSPP_SRC0_ADDR) / 4u] = 0x10000000u;
    gDpuRegs[(QCOM_DPU_VIG1_OFF + QCOM_DPU_SSPP_SRC_XY) / 4u] = (width / 2u) << QCOM_DPU_SSPP_XY_X_SHIFT;
    CHECK(qcomDpuProbeSnapshot(&io, 0u, &snap) == QCOM_OK && snap.splitPipe);
    /* single-pipe surface */
    gDpuRegs[(QCOM_DPU_VIG1_OFF + QCOM_DPU_SSPP_SRC0_ADDR) / 4u] = 0x20000000u;
    gDpuRegs[(QCOM_DPU_VIG1_OFF + QCOM_DPU_SSPP_SRC_XY) / 4u] = 0u;
    CHECK(qcomDpuProbeSnapshot(&io, 0u, &snap) == QCOM_OK && !snap.splitPipe);
    CHECK(snap.vigAddrOff[1] == 0u);

    /* flip: two VIGs, INTF1/INTF2 flush */
    const UINT32 offs[2] = {0u, stride};
    CHECK(qcomDpuFlipDualVig(&io, 0u, 0x20000000u, stride, offs, 0x06u) == QCOM_OK);
    CHECK(gDpuRegs[(QCOM_DPU_VIG0_OFF + QCOM_DPU_SSPP_SRC0_ADDR) / 4u] == 0x20000000u);
    CHECK(gDpuRegs[(QCOM_DPU_VIG1_OFF + QCOM_DPU_SSPP_SRC0_ADDR) / 4u] == 0x20000000u + stride);
    CHECK(gDpuRegs[(QCOM_DPU_VIG0_OFF + QCOM_DPU_SSPP_SRC_YSTRIDE0) / 4u] == stride);
    CHECK(gDpuRegs[(ctlBase + QCOM_DPU_CTL_INTF_FLUSH) / 4u] == 0x06u);
    CHECK(gDpuRegs[(ctlBase + QCOM_DPU_CTL_FLUSH) / 4u] == (QCOM_DPU_CTL_FLUSH_INTF | QCOM_DPU_CTL_FLUSH_VIG0_VIG1));
    CHECK(qcomDpuFlipDualVig(&io, 0u, 0xFFFFFFF0u, stride, offs, 0x06u) == QCOM_ERR_RANGE);
    CHECK(qcomDpuFlipDualVig(&io, 0u, 0x20000000u, stride, offs, 0u) == QCOM_ERR_ARG);
    CHECK(qcomDpuFlipDualVig(&io, 0u, 0x20000000u, stride, 0, 0x06u) == QCOM_ERR_ARG);
    UINT32 fc = 0, flush = 0, addr = 0;
    CHECK(qcomDpuReadFrameCount(&io, 2u, &fc) == QCOM_OK && fc == 0x1234u);
    CHECK(qcomDpuReadFrameCount(&io, 4u, &fc) == QCOM_ERR_ARG);
    CHECK(qcomDpuReadCtlFlush(&io, 0u, &flush) == QCOM_OK && flush == (QCOM_DPU_CTL_FLUSH_INTF | 0x3u));
    CHECK(qcomDpuReadVig0Addr(&io, &addr) == QCOM_OK && addr == 0x20000000u);
}

/* ============================================================================================
 * GPR + LPASS SoundWire
 * ============================================================================================ */
static UINT32 GprBuildSpfState(UINT8 *buf, UINT32 token, UINT32 status, UINT32 port)
{
    UINT8 payload[4];
    PutLe32(payload, status);
    QcomGprPacket p;
    std::memset(&p, 0, sizeof(p));
    p.dstDomain = QCOM_GPR_DOMAIN_APPS;
    p.srcDomain = QCOM_GPR_DOMAIN_ADSP;
    p.dstPort = port;
    p.srcPort = QCOM_GPR_PORT_APM;
    p.token = token;
    p.opcode = QCOM_GPR_OP_APM_SPF_STATE;
    return qcomGprEncode(buf, 64u, &p, payload, 4u);
}

static std::vector<UINT32> gSwrRegs;
static UINT32 SwrRd(VOID *ctx, UINT32 off)
{
    (VOID)ctx;
    return (off + 4u <= gSwrRegs.size() * 4u) ? gSwrRegs[off / 4u] : 0u;
}
static VOID SwrWr(VOID *ctx, UINT32 off, UINT32 value)
{
    (VOID)ctx;
    if (off + 4u <= gSwrRegs.size() * 4u) {
        gSwrRegs[off / 4u] = value;
    }
}

static void test_gpr_lpass(void)
{
    QcomGprPacket p;
    UINT8 payload[4];
    PutLe32(payload, 0x11223344u);
    std::memset(&p, 0, sizeof(p));
    p.dstDomain = QCOM_GPR_DOMAIN_ADSP;
    p.srcDomain = QCOM_GPR_DOMAIN_APPS;
    p.srcPort = 0x101u;
    p.dstPort = QCOM_GPR_PORT_APM;
    p.token = 0x77u;
    p.opcode = QCOM_GPR_OP_APM_GET_SPF_STATE;
    UINT8 wire[64];
    const UINT32 n = qcomGprEncode(wire, sizeof(wire), &p, payload, 4u);
    CHECK(n == 28u);
    QcomGprPacket d;
    CHECK(qcomGprDecode(wire, n, &d) == QcomGprOk);
    CHECK(d.version == 0u && d.headerBytes == 24u && d.size == 28u && d.payloadBytes == 4u);
    CHECK(d.dstDomain == QCOM_GPR_DOMAIN_ADSP && d.srcDomain == QCOM_GPR_DOMAIN_APPS);
    CHECK(d.srcPort == 0x101u && d.dstPort == QCOM_GPR_PORT_APM && d.token == 0x77u);
    CHECK(d.opcode == QCOM_GPR_OP_APM_GET_SPF_STATE && d.payload == wire + 24);
    CHECK(std::memcmp(d.payload, payload, 4u) == 0);
    CHECK(qcomGprDecode(wire, 10u, &d) == QcomGprShort);
    wire[0] = (UINT8)((wire[0] & 0xF0u) | 1u);
    CHECK(qcomGprDecode(wire, n, &d) == QcomGprBadVersion);
    wire[0] = (UINT8)((wire[0] & 0xF0u) | 0u);
    PutLe32(wire, 0x00000000u | (6u << 4) | (200u << 8));
    CHECK(qcomGprDecode(wire, n, &d) == QcomGprBadSize);
    CHECK(qcomGprEncode(wire, 24u, &p, payload, 4u) == 0u);
    CHECK(qcomGprEncode(wire, sizeof(wire), &p, 0, 4u) == 0u);
    CHECK(qcomGprEncode(wire, sizeof(wire), &p, 0, QCOM_GPR_MAX_PACKET) == 0u);

    /* BASIC_RESULT decode */
    UINT8 basic[8];
    PutLe32(basic, QCOM_GPR_OP_APM_GET_SPF_STATE);
    PutLe32(basic + 4, 0x5u);
    std::memset(&p, 0, sizeof(p));
    p.dstDomain = QCOM_GPR_DOMAIN_APPS; p.srcDomain = QCOM_GPR_DOMAIN_ADSP;
    p.dstPort = 0x100u; p.srcPort = QCOM_GPR_PORT_APM; p.token = 1u; p.opcode = QCOM_GPR_OP_BASIC_RESULT;
    const UINT32 bn = qcomGprEncode(wire, sizeof(wire), &p, basic, 8u);
    CHECK(qcomGprDecode(wire, bn, &d) == QcomGprOk);
    UINT32 bop = 0, bst = 0;
    CHECK(qcomGprBasicResult(&d, &bop, &bst) == 0 && bop == QCOM_GPR_OP_APM_GET_SPF_STATE && bst == 5u);
    d.payloadBytes = 4u;
    CHECK(qcomGprBasicResult(&d, &bop, &bst) != 0);

    /* SPF probe: not-ready answer, then ready */
    QcomGprSpfProbe probe;
    qcomGprSpfInit(&probe, 0x100u, 3u);
    CHECK(probe.state == QcomGprSpfIdle && probe.port == 0x100u);
    UINT8 q[QCOM_GPR_HEADER_BYTES];
    CHECK(qcomGprSpfNext(&probe, q) == 24u);
    CHECK(probe.state == QcomGprSpfWaiting && probe.queries == 1u);
    CHECK(qcomGprSpfNext(&probe, q) == 0u); /* one in flight */
    QcomGprPacket qp;
    CHECK(qcomGprDecode(q, 24u, &qp) == QcomGprOk);
    CHECK(qp.token == 1u && qp.opcode == QCOM_GPR_OP_APM_GET_SPF_STATE);
    UINT8 ans[64];
    UINT32 an = GprBuildSpfState(ans, probe.token, 0u, probe.port);
    CHECK(qcomGprSpfReceive(&probe, ans, an) == QcomGprSpfNotReady);
    CHECK(probe.state == QcomGprSpfIdle && probe.answers == 1u);
    CHECK(qcomGprSpfReceive(&probe, ans, an) == QcomGprSpfIgnored); /* unsigned response */
    CHECK(qcomGprSpfNext(&probe, q) == 24u && probe.queries == 2u);
    an = GprBuildSpfState(ans, probe.token, 1u, probe.port);
    CHECK(qcomGprSpfReceive(&probe, ans, an) == QcomGprSpfIsReady);
    CHECK(probe.state == QcomGprSpfReady && probe.lastStatus == 1u);
    CHECK(qcomGprSpfNext(&probe, q) == 0u);
    CHECK(qcomGprSpfTimeout(&probe) == QcomGprSpfIgnored);

    /* timeout path: maxQueries=2 -> gave up */
    qcomGprSpfInit(&probe, 0x100u, 2u);
    CHECK(qcomGprSpfNext(&probe, q) == 24u);
    CHECK(qcomGprSpfTimeout(&probe) == QcomGprSpfIgnored && probe.state == QcomGprSpfIdle);
    CHECK(qcomGprSpfNext(&probe, q) == 24u);
    CHECK(qcomGprSpfTimeout(&probe) == QcomGprSpfDone && probe.state == QcomGprSpfGaveUp);
    CHECK(qcomGprSpfNext(&probe, q) == 0u);
    /* error answer */
    qcomGprSpfInit(&probe, 0x100u, 3u);
    CHECK(qcomGprSpfNext(&probe, q) == 24u);
    std::memset(&p, 0, sizeof(p));
    p.dstDomain = QCOM_GPR_DOMAIN_APPS; p.srcDomain = QCOM_GPR_DOMAIN_ADSP;
    p.dstPort = probe.port; p.srcPort = QCOM_GPR_PORT_APM; p.token = probe.token;
    p.opcode = QCOM_GPR_OP_BASIC_RESULT;
    PutLe32(basic, QCOM_GPR_OP_APM_GET_SPF_STATE); PutLe32(basic + 4, 7u);
    an = qcomGprEncode(ans, sizeof(ans), &p, basic, 8u);
    CHECK(qcomGprSpfReceive(&probe, ans, an) == QcomGprSpfError && probe.errors == 1u);

    /* LPASS SoundWire reset/enable */
    gSwrRegs.assign(0x400u / 4u, 0u);
    QcomRegIo swrIo;
    swrIo.ctx = 0; swrIo.rd32 = SwrRd; swrIo.wr32 = SwrWr; swrIo.udelay = 0;
    CHECK(qcomSwrmReset(&swrIo) == QCOM_OK);
    CHECK(gSwrRegs[QCOM_SWRM_COMP_SW_RESET / 4u] == 0u);
    CHECK(qcomSwrmEnable(&swrIo, (BOOL)1) == QCOM_OK);
    CHECK((gSwrRegs[QCOM_SWRM_COMP_CFG / 4u] & (QCOM_SWRM_COMP_CFG_ENABLE | QCOM_SWRM_COMP_CFG_IRQ_LEVEL)) ==
          (QCOM_SWRM_COMP_CFG_ENABLE | QCOM_SWRM_COMP_CFG_IRQ_LEVEL));
    CHECK(qcomSwrmEnable(&swrIo, (BOOL)0) == QCOM_OK);
    CHECK((gSwrRegs[QCOM_SWRM_COMP_CFG / 4u] & QCOM_SWRM_COMP_CFG_ENABLE) == 0u);
    CHECK((gSwrRegs[QCOM_SWRM_COMP_CFG / 4u] & QCOM_SWRM_COMP_CFG_IRQ_LEVEL) != 0u);
    CHECK(qcomSwrmReset(0) == QCOM_ERR_ARG);
}


static UINT64 gArbNowTick = 0u;
static UINT64 ArbNowTicks(VOID *) { return gArbNowTick; }
static VOID   ArbDelay(VOID *, UINT32) { gArbNowTick += 100u; }

static UINT32 gArbGccVal = 0u;
static UINT32 ArbGccRd(VOID *, UINT32) { return gArbGccVal; }
static VOID   ArbGccWr(VOID *, UINT32, UINT32 v) { gArbGccVal = v; }

static VOID test_bus_arbiter(void)
{
    QcomBusArbiter *arb = qcomBusArbiterGlobal();
    CHECK(arb != 0);
    qcomBusArbiterReset(arb);

    /* Lock acquire/contention/release/stale-owner takeover. */
    const UINT32 t1 = QCOM_ARBITER_TAG('T', 'S', 'T', '1');
    const UINT32 t2 = QCOM_ARBITER_TAG('T', 'S', 'T', '2');
    gArbNowTick = 1000u;
    CHECK(qcomArbiterTryLock(&arb->spmiLock, 0u, gArbNowTick) == (BOOL)0);
    CHECK(qcomArbiterTryLock(&arb->spmiLock, t1, gArbNowTick) != (BOOL)0);
    CHECK(qcomArbiterTryLock(&arb->spmiLock, t2, gArbNowTick) == (BOOL)0);
    CHECK(qcomArbiterLockRelease(&arb->spmiLock, t2) == (BOOL)0);
    gArbNowTick = 1000u + 50u;
    CHECK(qcomArbiterLockAcquire(&arb->spmiLock, t2, ArbNowTicks, ArbDelay, 0, 100u, 5000u) == QCOM_ERR_TIMEOUT);
    gArbNowTick = 1000u + 6000u;
    CHECK(qcomArbiterLockAcquire(&arb->spmiLock, t2, ArbNowTicks, ArbDelay, 0, 100u, 5000u) == QCOM_OK);
    CHECK(arb->spmiLock.takeovers == 1u);
    CHECK(qcomArbiterLockRelease(&arb->spmiLock, t2) != (BOOL)0);

    /* GCC shared vote serialized RMW. */
    gArbGccVal = 0x01u;
    QcomRegIo gccIo = { 0, ArbGccRd, ArbGccWr, 0 };
    UINT32 rb = 0u;
    CHECK(qcomArbiterGccVoteSet(arb, &gccIo, 0x52008u, 0x10u, &rb, t1, ArbNowTicks, ArbDelay, 100u, 500u) == QCOM_OK);
    CHECK(rb == 0x11u);
    CHECK(arb->gccVoteLock.ownerTag == 0u);

    /* SPMI serialized ReadStable (via mock bus). */
    gSpmiCore.assign(0x3000u / 4u, 0u);
    gSpmiCnfg[0].assign(0x4000u / 4u, 0u);
    gSpmiCnfg[1].assign(0x4000u / 4u, 0u);
    gSpmiChnls.assign(0x40000u / 4u, 0u);
    gSpmiObs.assign(0x1000u / 4u, 0u);
    gSpmiCore[0] = 0x70010000u;
    gSpmiCore[1] = 2u;
    gSpmiCore[QCOM_SPMI_APID_MAP_OFF / 4u] = ((UINT32)0x012u << QCOM_SPMI_PPID_SHIFT);
    gSpmiData[0][0x10] = 0x5Au;
    gSpmiDenyReads = FALSE;
    gSpmiReadSeq = 0u;
    QcomSpmiIo spmiIo = { 0, SpmiRd, SpmiWr, 0 };
    UINT8 val = 0u;
    UINT32 st = 0u;
    CHECK(qcomArbiterSpmiReadStable(arb, &spmiIo, 0u, 0x012u, 0x10u, &val, 1u, 4u, &st,
                                    t1, ArbNowTicks, ArbDelay, 100u, 500u) == QCOM_OK);
    CHECK(val == 0x5Au);

    /* Piano UFS SID 0x60 allows bank 0 or bank 1 only. */
    CHECK(qcomArbiterUfsBankAllowed(0x60u, 0u) != (BOOL)0);
    CHECK(qcomArbiterUfsBankAllowed(0x60u, 1u) != (BOOL)0);
    CHECK(qcomArbiterUfsBankAllowed(0x60u, 2u) == (BOOL)0);
    CHECK(qcomArbiterUfsBankAllowed(0x61u, 1u) == (BOOL)0);

    /* Multimedia votes resolve to max active across clients. */
    UINT32 mxc = 99u, mmcx = 99u, mm1 = 99u;
    CHECK(qcomArbiterMmVoteResolved(arb, &mxc, &mmcx, &mm1) == QCOM_OK);
    CHECK(mxc == 0u && mmcx == 0u && mm1 == 0u);
    CHECK(qcomArbiterMmVoteSet(arb, 0u, 2u, 1u, 400u) == QCOM_OK);
    CHECK(qcomArbiterMmVoteSet(arb, 1u, 1u, 3u, 200u) == QCOM_OK);
    CHECK(qcomArbiterMmVoteResolved(arb, &mxc, &mmcx, &mm1) == QCOM_OK);
    CHECK(mxc == 2u && mmcx == 3u && mm1 == 400u);
    CHECK(qcomArbiterMmVoteClear(arb, 0u) == QCOM_OK);
    CHECK(qcomArbiterMmVoteResolved(arb, &mxc, &mmcx, &mm1) == QCOM_OK);
    CHECK(mxc == 1u && mmcx == 3u && mm1 == 200u);
    CHECK(qcomArbiterMmVoteSet(arb, QCOM_MM_VOTE_MAX_CLIENTS, 1u, 1u, 1u) == QCOM_ERR_RANGE);

    /* WCN ref-counted rails: 0->1 powers on, 1->2 no-op, 2->1 no-op, 1->0 powers off. */
    BOOL pwrOn = FALSE, pwrOff = FALSE;
    CHECK(qcomArbiterWcnAcquire(arb, QCOM_WCN_CLIENT_WIFI, &pwrOn) == QCOM_OK && pwrOn);
    CHECK(qcomArbiterWcnAcquire(arb, QCOM_WCN_CLIENT_BT, &pwrOn) == QCOM_OK && !pwrOn);
    CHECK(qcomArbiterWcnRelease(arb, QCOM_WCN_CLIENT_WIFI, &pwrOff) == QCOM_OK && !pwrOff);
    CHECK(qcomArbiterWcnRelease(arb, QCOM_WCN_CLIENT_BT, &pwrOff) == QCOM_OK && pwrOff);
    CHECK(qcomArbiterWcnRelease(arb, QCOM_WCN_CLIENT_BT, &pwrOff) == QCOM_OK && !pwrOff);

    /* RPMh serialized send through arbiter honors TCS poison. */
    gRpmhRegs.assign(0x2000u / 4u, 0u);
    gRpmhRegs[0] = 0x00030000u;
    gRpmhRegs[3] = (3u << 12) | (4u << 27);
    QcomRpmhTcsLayout lay;
    CHECK(qcomRpmhLayout(3u, 4u, &lay) == QCOM_OK);
    QcomRpmhCmd cmd = { 0x10000u, 1u, (BOOL)1 };
    QcomRpmhResult rout;
    gRpmhStall = TRUE;
    QcomRegIo rpmhIo = { 0, RpmhRd, RpmhWr, 0 };
    CHECK(qcomArbiterRpmhSend(arb, &rpmhIo, 0u, &lay, &cmd, 1u, 2u, 1u, &rout,
                              t1, ArbNowTicks, ArbDelay, 100u, 500u) == QCOM_ERR_TIMEOUT);
    gRpmhStall = FALSE;
    CHECK((qcomRpmhPoolPoisonedMask(&arb->rpmhPool) & 1u) != 0u);
}

static UINT32 gIrqAttachedSpi = 0u;
static UINT32 gIrqDisabledSpi = 0u;
static UINT32 gIrqHits[4] = { 0u, 0u, 0u, 0u };
static INT32  MockAttachSpi(VOID *, UINT32 spi, QcomIrqHandlerFn, VOID *) { gIrqAttachedSpi = spi; return QCOM_OK; }
static VOID   MockDisableSpi(VOID *, UINT32 spi) { gIrqDisabledSpi = spi; }
static VOID   MockIrqHandler(VOID *ctx, UINT32) { *static_cast<UINT32 *>(ctx) += 1u; }

static std::vector<UINT32> gMuxTlmmRegs;
static UINT32 MuxTlmmRd(VOID *, UINT32 off) { return gMuxTlmmRegs[off / 4u]; }
static VOID   MuxTlmmWr(VOID *, UINT32 off, UINT32 v)
{
    if ((off & 0xFFFu) == QCOM_TLMM_REG_INTR_STATUS) {
        gMuxTlmmRegs[off / 4u] &= ~v;
    } else {
        gMuxTlmmRegs[off / 4u] = v;
    }
}

static VOID test_irq_demux(void)
{
    gIrqAttachedSpi = 0u;
    gIrqDisabledSpi = 0u;
    gIrqHits[0] = gIrqHits[1] = gIrqHits[2] = 0u;
    QcomIrqHostOps ops = { 0, MockAttachSpi, MockDisableSpi, 0 };
    QcomIrqLine line;
    qcomIrqLineInit(&line, 265u, 3u, 100u, &ops);
    CHECK(qcomIrqLineAttach(&line, MockIrqHandler, &gIrqHits[0]) == QCOM_OK);
    CHECK(gIrqAttachedSpi == 265u);
    CHECK(qcomIrqLineFire(&line, 10u) != (BOOL)0);
    CHECK(qcomIrqLineFire(&line, 20u) != (BOOL)0);
    CHECK(qcomIrqLineFire(&line, 30u) != (BOOL)0);
    CHECK(gIrqHits[0] == 3u && !line.stormTripped);
    CHECK(qcomIrqLineFire(&line, 40u) == (BOOL)0);
    CHECK(line.stormTripped && gIrqDisabledSpi == 265u);
    CHECK(qcomIrqLineFire(&line, 500u) == (BOOL)0);

    /* TLMM SPI 208 multi-pin demux dispatches only registered pins with status != 0. */
    gMuxTlmmRegs.assign((220u * 0x1000u) / 4u, 0u);
    QcomRegIo tio = { 0, MuxTlmmRd, MuxTlmmWr, 0 };
    QcomTlmm tlmm;
    CHECK(qcomTlmmInit(&tlmm, &tio, 0u, 220u * 0x1000u, 220u) == QCOM_OK);
    QcomTlmmIrqMux mux;
    qcomIrqTlmmInit(&mux, 4u, 100u, &ops);
    CHECK(qcomIrqTlmmRegister(&mux, 40u, MockIrqHandler, &gIrqHits[1]) == QCOM_OK);
    CHECK(qcomIrqTlmmRegister(&mux, 162u, MockIrqHandler, &gIrqHits[2]) == QCOM_OK);
    CHECK(qcomIrqTlmmRegister(&mux, 40u, MockIrqHandler, &gIrqHits[1]) == QCOM_ERR_BUSY);
    gMuxTlmmRegs[(40u * 0x1000u + QCOM_TLMM_REG_INTR_STATUS) / 4u] = 1u;
    gMuxTlmmRegs[(99u * 0x1000u + QCOM_TLMM_REG_INTR_STATUS) / 4u] = 1u; /* unregistered */
    CHECK(qcomIrqTlmmDispatch(&mux, &tlmm, 10u) == 1u);
    CHECK(gIrqHits[1] == 1u && gIrqHits[2] == 0u);
    CHECK(gMuxTlmmRegs[(40u * 0x1000u + QCOM_TLMM_REG_INTR_STATUS) / 4u] == 0u);
    gMuxTlmmRegs[(162u * 0x1000u + QCOM_TLMM_REG_INTR_STATUS) / 4u] = 1u;
    CHECK(qcomIrqTlmmDispatch(&mux, &tlmm, 20u) == 1u);
    CHECK(gIrqHits[2] == 1u);
    CHECK(qcomIrqTlmmUnregister(&mux, 40u) == QCOM_OK);
    CHECK(qcomIrqTlmmUnregister(&mux, 40u) == QCOM_ERR_NODEV);
}

/* ============================================================================================
 * Open-drain bit-bang I2C (QcomBitI2c)
 * ============================================================================================ */
typedef struct FakeI2cBus {
    BOOL sdaRelease, sclRelease;
    BOOL slaveSdaLow, slaveSclLow;
    UINT32 usElapsed;
    UINT32 stretchRemaining;
    UINT32 recoverSdaLowPulses;
    UINT32 stopCount;
    UINT32 startCount;
    BOOL prevScl, prevSda;
    BOOL inFrame;
    BOOL isRead;
    BOOL expectAckBit;
    UINT8 targetAddr;
    UINT8 shiftByte;
    UINT32 bitCount;
    INT32 nackOnByte; /* -1 = none, 0 = addr, 1+ = data byte index (1-based) */
    UINT32 rxDataIdx;
    std::vector<UINT8> rxReply;
    std::vector<UINT8> txSeen;
    BOOL gotAddr;
} FakeI2cBus;

static VOID FakeI2cUpdateLines(FakeI2cBus *f)
{
    const BOOL sdaNow = (f->sdaRelease && !f->slaveSdaLow) ? (BOOL)1 : (BOOL)0;
    const BOOL sclNow = (f->sclRelease && !f->slaveSclLow) ? (BOOL)1 : (BOOL)0;

    if (f->recoverSdaLowPulses > 0u) {
        f->inFrame = (BOOL)0;
        f->prevSda = sdaNow;
        f->prevScl = sclNow;
        return;
    }

    if (f->prevScl && sclNow) {
        if (f->prevSda && !sdaNow) {
            /* START or repeated START. */
            f->startCount++;
            f->inFrame = (BOOL)1;
            f->gotAddr = (BOOL)0;
            f->expectAckBit = (BOOL)0;
            f->bitCount = 0u;
            f->shiftByte = 0u;
            if (f->recoverSdaLowPulses == 0u) {
                f->slaveSdaLow = (BOOL)0;
            }
        } else if (!f->prevSda && sdaNow) {
            /* STOP. */
            f->stopCount++;
            f->inFrame = (BOOL)0;
            if (f->recoverSdaLowPulses == 0u) {
                f->slaveSdaLow = (BOOL)0;
            }
        }
    } else if (f->inFrame && !f->prevScl && sclNow) {
        /* Rising SCL: sample bit (for writes) or let master sample slave bit. */
        if (!f->expectAckBit) {
            if (!f->gotAddr || !f->isRead) {
                f->shiftByte = (UINT8)((f->shiftByte << 1) | (sdaNow ? 1u : 0u));
                f->bitCount++;
            } else {
                f->bitCount++;
            }
        } else {
            f->bitCount = 0u;
        }
    } else if (f->inFrame && f->prevScl && !sclNow) {
        /* Falling SCL: prepare ACK/data bit for next cycle. */
        if (f->expectAckBit) {
            f->expectAckBit = (BOOL)0;
            f->slaveSdaLow = (BOOL)0;
            if (f->gotAddr && f->isRead && f->rxDataIdx < f->rxReply.size()) {
                f->shiftByte = f->rxReply[f->rxDataIdx++];
                f->bitCount = 0u;
                f->slaveSdaLow = ((f->shiftByte & 0x80u) == 0u) ? (BOOL)1 : (BOOL)0;
            }
        } else if (f->bitCount == 8u) {
            if (!f->gotAddr) {
                const UINT8 addr = (UINT8)(f->shiftByte >> 1);
                const BOOL rd = ((f->shiftByte & 1u) != 0u) ? (BOOL)1 : (BOOL)0;
                f->expectAckBit = (BOOL)1;
                if (addr == f->targetAddr && f->nackOnByte != 0) {
                    f->slaveSdaLow = (BOOL)1; /* ACK */
                    f->gotAddr = (BOOL)1;
                    f->isRead = rd;
                } else {
                    f->slaveSdaLow = (BOOL)0; /* NACK */
                }
            } else if (!f->isRead) {
                f->txSeen.push_back(f->shiftByte);
                const INT32 idx = (INT32)f->txSeen.size();
                f->expectAckBit = (BOOL)1;
                f->slaveSdaLow = (f->nackOnByte == idx) ? (BOOL)0 : (BOOL)1;
            } else {
                /* Master ACK/NACK bit slot follows read byte. */
                f->expectAckBit = (BOOL)1;
                f->slaveSdaLow = (BOOL)0;
            }
        } else if (f->gotAddr && f->isRead) {
            const UINT32 nextBit = 7u - f->bitCount;
            f->slaveSdaLow = (((f->shiftByte >> nextBit) & 1u) == 0u) ? (BOOL)1 : (BOOL)0;
        }
    }
    f->prevSda = sdaNow;
    f->prevScl = sclNow;
}

static VOID FakeI2cSdaSet(VOID *ctx, BOOL rel)
{
    FakeI2cBus *f = static_cast<FakeI2cBus *>(ctx);
    f->sdaRelease = rel;
    FakeI2cUpdateLines(f);
}
static VOID FakeI2cSclSet(VOID *ctx, BOOL rel)
{
    FakeI2cBus *f = static_cast<FakeI2cBus *>(ctx);
    if (rel && !f->sclRelease && f->recoverSdaLowPulses > 0u) {
        f->recoverSdaLowPulses--;
        if (f->recoverSdaLowPulses == 0u) {
            f->slaveSdaLow = (BOOL)0;
        }
    }
    f->sclRelease = rel;
    if (rel && f->stretchRemaining > 0u) {
        f->slaveSclLow = (BOOL)1;
    }
    FakeI2cUpdateLines(f);
}
static BOOL FakeI2cSdaRead(VOID *ctx)
{
    FakeI2cBus *f = static_cast<FakeI2cBus *>(ctx);
    return (f->sdaRelease && !f->slaveSdaLow) ? (BOOL)1 : (BOOL)0;
}
static BOOL FakeI2cSclRead(VOID *ctx)
{
    FakeI2cBus *f = static_cast<FakeI2cBus *>(ctx);
    return (f->sclRelease && !f->slaveSclLow) ? (BOOL)1 : (BOOL)0;
}
static VOID FakeI2cDelay(VOID *ctx, UINT32 us)
{
    FakeI2cBus *f = static_cast<FakeI2cBus *>(ctx);
    f->usElapsed += us;
    if (f->slaveSclLow && f->stretchRemaining > 0u) {
        if (us >= f->stretchRemaining) {
            f->stretchRemaining = 0u;
            f->slaveSclLow = (BOOL)0;
            FakeI2cUpdateLines(f);
        } else {
            f->stretchRemaining -= us;
        }
    }
}

static UINT32 gBitI2cHookCalls = 0u;
static VOID BitI2cReenterHook(VOID *ctx, QcomBitI2c *bus)
{
    UINT8 dummy = 0xAAu;
    (VOID)ctx;
    gBitI2cHookCalls++;
    /* Re-entering write from inside preHook must NOT recurse into preHook. */
    (VOID)qcomBitI2cWrite(bus, 0x6Au, &dummy, 1u);
}

static std::vector<UINT32> gBiTlmmRegs;
static BOOL gBiTlmmDriveHighSeen = (BOOL)0;
static UINT32 BiTlmmRd(VOID *, UINT32 off) { return gBiTlmmRegs[off / 4u]; }
static VOID BiTlmmWr(VOID *, UINT32 off, UINT32 v)
{
    const UINT32 reg = off & 0xFFFu;
    if (reg == QCOM_TLMM_REG_IO && (v & QCOM_TLMM_IO_OUT) != 0u) {
        gBiTlmmDriveHighSeen = (BOOL)1;
    }
    if (reg == QCOM_TLMM_REG_CFG && (v & QCOM_TLMM_OE_BIT) != 0u) {
        const UINT32 io = gBiTlmmRegs[(off - reg + QCOM_TLMM_REG_IO) / 4u];
        if ((io & QCOM_TLMM_IO_OUT) != 0u) {
            gBiTlmmDriveHighSeen = (BOOL)1;
        }
    }
    if (reg == QCOM_TLMM_REG_IO) {
        gBiTlmmRegs[off / 4u] = (v & ~QCOM_TLMM_IO_IN) | QCOM_TLMM_IO_IN;
    } else {
        gBiTlmmRegs[off / 4u] = v;
    }
}

static VOID test_bit_i2c(void)
{
    FakeI2cBus fake;
    fake.sdaRelease = (BOOL)1; fake.sclRelease = (BOOL)1;
    fake.slaveSdaLow = (BOOL)0; fake.slaveSclLow = (BOOL)0;
    fake.usElapsed = 0u; fake.stretchRemaining = 0u; fake.recoverSdaLowPulses = 0u;
    fake.stopCount = 0u; fake.startCount = 0u;
    fake.prevScl = (BOOL)1; fake.prevSda = (BOOL)1;
    fake.inFrame = (BOOL)0; fake.isRead = (BOOL)0; fake.expectAckBit = (BOOL)0;
    fake.targetAddr = 0x55u; fake.shiftByte = 0u; fake.bitCount = 0u;
    fake.nackOnByte = -1; fake.rxDataIdx = 0u; fake.gotAddr = (BOOL)0;

    QcomBitI2cIo io = { &fake, FakeI2cSdaSet, FakeI2cSclSet, FakeI2cSdaRead, FakeI2cSclRead, FakeI2cDelay };
    QcomBitI2c bus;
    CHECK(qcomBitI2cInit(0, &io, 5u, 100u, 20u) == QCOM_ERR_ARG);
    CHECK(qcomBitI2cInit(&bus, 0, 5u, 100u, 20u) == QCOM_ERR_ARG);
    CHECK(qcomBitI2cInit(&bus, &io, 0u, 0u, 20u) == QCOM_OK);
    CHECK(bus.halfUs == QCOM_BIT_I2C_DEFAULT_HALF_US);
    CHECK(bus.stretchUs == QCOM_BIT_I2C_DEFAULT_STRETCH_US);
    CHECK(qcomBitI2cInit(&bus, &io, 5u, 100u, 20u) == QCOM_OK);

    /* Invalid args: >0x7F addr, 0 length, >1024 length. */
    UINT8 one = 0x08u;
    UINT8 big[QCOM_BIT_I2C_MAX_TRANSFER + 1u];
    std::memset(big, 0x5Au, sizeof(big));
    CHECK(qcomBitI2cWrite(&bus, 0x80u, &one, 1u) == QCOM_ERR_ARG);
    CHECK(qcomBitI2cWrite(&bus, 0x55u, &one, 0u) == QCOM_ERR_ARG);
    CHECK(qcomBitI2cWrite(&bus, 0x55u, big, (UINT32)sizeof(big)) == QCOM_ERR_ARG);
    CHECK(qcomBitI2cRead(&bus, 0x55u, &one, 0u) == QCOM_ERR_ARG);
    CHECK(qcomBitI2cWriteRead(&bus, 0x55u, &one, 1u, &one, 0u) == QCOM_ERR_ARG);

    /* WriteRead with repeated START (2 STARTs, 1 STOP). */
    UINT8 cmd = 0x08u;
    UINT8 rx[2] = { 0u, 0u };
    fake.rxReply = { 0x34u, 0x12u };
    fake.rxDataIdx = 0u;
    CHECK(qcomBitI2cWriteRead(&bus, 0x55u, &cmd, 1u, rx, 2u) == QCOM_OK);
    CHECK(fake.startCount == 2u && fake.stopCount == 1u);
    CHECK(fake.txSeen.size() == 1u && fake.txSeen[0] == 0x08u);
    CHECK(rx[0] == 0x34u && rx[1] == 0x12u);
    CHECK(bus.transactions == 1u && bus.errors == 0u);

    /* Address NACK. */
    fake.nackOnByte = -1;
    CHECK(qcomBitI2cWrite(&bus, 0x4Cu, &cmd, 1u) == QCOM_ERR_NODEV);

    /* Data NACK records failedByte. */
    UINT8 tx3[3] = { 0x11u, 0x22u, 0x33u };
    fake.txSeen.clear();
    fake.nackOnByte = 2; /* NACK 2nd data byte (index 1) */
    CHECK(qcomBitI2cWrite(&bus, 0x55u, tx3, 3u) == QCOM_ERR_IO);
    CHECK(bus.failedByte == 1u);
    fake.nackOnByte = -1;

    /* Clock stretch within budget succeeds; stretch exceeding budget times out. */
    fake.stretchRemaining = 30u;
    fake.txSeen.clear();
    CHECK(qcomBitI2cWrite(&bus, 0x55u, &cmd, 1u) == QCOM_OK);
    fake.stretchRemaining = 500u;
    CHECK(qcomBitI2cWrite(&bus, 0x55u, &cmd, 1u) == QCOM_ERR_TIMEOUT);
    fake.stretchRemaining = 0u;
    fake.slaveSclLow = (BOOL)0;

    /* 9-clock bus recovery frees stuck SDA. */
    fake.slaveSdaLow = (BOOL)1;
    fake.recoverSdaLowPulses = 4u;
    CHECK(qcomBitI2cRecover(&bus) == QCOM_OK);
    CHECK(!fake.slaveSdaLow && bus.recoveries == 1u);

    /* Stuck SDA that never releases returns QCOM_ERR_BUSY. */
    fake.slaveSdaLow = (BOOL)1;
    fake.recoverSdaLowPulses = 20u;
    CHECK(qcomBitI2cRecover(&bus) == QCOM_ERR_BUSY);
    fake.slaveSdaLow = (BOOL)0;
    fake.recoverSdaLowPulses = 0u;

    /* 66-byte and 513-byte writes (WN8030 frame sizes). */
    fake.txSeen.clear();
    std::vector<UINT8> pkt66(66u);
    for (UINT32 i = 0u; i < 66u; ++i) { pkt66[i] = (UINT8)(i ^ 0xA5u); }
    CHECK(qcomBitI2cWrite(&bus, 0x55u, pkt66.data(), 66u) == QCOM_OK);
    CHECK(fake.txSeen == pkt66);

    fake.txSeen.clear();
    std::vector<UINT8> pkt513(513u);
    for (UINT32 i = 0u; i < 513u; ++i) { pkt513[i] = (UINT8)(i & 0xFFu); }
    CHECK(qcomBitI2cWrite(&bus, 0x55u, pkt513.data(), 513u) == QCOM_OK);
    CHECK(fake.txSeen == pkt513);

    /* preHook is non-reentrant. */
    gBitI2cHookCalls = 0u;
    qcomBitI2cSetPreHook(&bus, BitI2cReenterHook, 0);
    CHECK(qcomBitI2cWrite(&bus, 0x55u, &cmd, 1u) == QCOM_OK);
    CHECK(gBitI2cHookCalls == 1u);
    qcomBitI2cSetPreHook(&bus, 0, 0);

    /* QcomTlmm binding: reserved pin guard, same-pin reject, never drives high. */
    gBiTlmmRegs.assign((64u * 0x1000u) / 4u, 0u);
    for (UINT32 p = 0u; p < 64u; ++p) {
        gBiTlmmRegs[(p * 0x1000u + QCOM_TLMM_REG_IO) / 4u] = QCOM_TLMM_IO_IN;
    }
    /* Pre-seed IO_OUT=1 on GPIO 52 to confirm BitI2c clears IO_OUT before enabling OE. */
    gBiTlmmRegs[(52u * 0x1000u + QCOM_TLMM_REG_IO) / 4u] = QCOM_TLMM_IO_IN | QCOM_TLMM_IO_OUT;
    gBiTlmmDriveHighSeen = (BOOL)0;
    QcomRegIo tio = { 0, BiTlmmRd, BiTlmmWr, 0 };
    QcomTlmm tlmm;
    CHECK(qcomTlmmInit(&tlmm, &tio, 0u, 64u * 0x1000u, 64u) == QCOM_OK);
    CHECK(qcomTlmmReserve(&tlmm, 36u) == QCOM_OK);
    QcomBitI2cTlmmCtx tc;
    QcomBitI2c tbus;
    CHECK(qcomBitI2cBindTlmm(&tbus, &tc, &tlmm, 36u, 37u, 0, 0, 5u, 100u, 20u) == QCOM_ERR_BUSY);
    CHECK(qcomBitI2cBindTlmm(&tbus, &tc, &tlmm, 52u, 52u, 0, 0, 5u, 100u, 20u) == QCOM_ERR_ARG);
    CHECK(qcomBitI2cBindTlmm(&tbus, &tc, &tlmm, 52u, 53u, 0, 0, 5u, 100u, 20u) == QCOM_OK);
    /* Exercise a write over TLMM (will NACK since SDA reads high) and check never-drive-high. */
    CHECK(qcomBitI2cWrite(&tbus, 0x55u, &cmd, 1u) == QCOM_ERR_NODEV);
    CHECK(gBiTlmmDriveHighSeen == (BOOL)0);
}

int main(void)
{
    test_soc_config();
    test_rpmh();
    test_spmi();
    test_clk();
    test_tlmm();
    test_geni();
    test_smem();
    test_smp2p();
    test_glink();
    test_qmp();
    test_ipcc();
    test_scm_pas();
    test_smmu();
    test_tsens();
    test_adc();
    test_scmi();
    test_ufs();
    test_usb();
    test_pcie();
    test_dpu();
    test_gpr_lpass();
    test_bus_arbiter();
    test_irq_demux();
    test_bit_i2c();
    std::printf("Qcom host tests: %d PASS, %d FAIL\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
