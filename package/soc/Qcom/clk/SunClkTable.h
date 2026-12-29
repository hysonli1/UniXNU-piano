/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SunClkTable.h — SM8750 ("Sun") clock table: names -> controller + register geometry.
 *
 * Every entry carries `verified`:
 *   TRUE   offset/bits were read from the SM8750 register facts (GCC branch vote words,
 *          UFS/USB/PCIe branch offsets from the SM8750 GCC fact tables; DISPCC branch and
 *          AUX/PIPE sources from the piano display capture notes; DISPCC MDSS core GDSC
 *          from dispcc-sun.c; TCSRCC clock-reference branches from tcsrcc-sun.c).
 *   FALSE  reserved for future bring-up calibration; the numeric fields are zero and
 *          qcomSunClockEnable() refuses the entry. Never guess a clock bit: fill it from a
 *          real register capture and flip `verified` only then.
 *
 * Controllers live at the bases in QcomSocConfig.h; `offset` is relative to the controller
 * base (voteOffset for VOTE entries, CBCR offset for BRANCH, GDSCR offset for GDSC).
 */
#pragma once
#ifndef QCOM_SUN_CLK_TABLE_H
#define QCOM_SUN_CLK_TABLE_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum QcomSunClockController {
    QCOM_CLK_CTRL_GCC = 0,
    QCOM_CLK_CTRL_DISPCC = 1,
    QCOM_CLK_CTRL_GPUCC = 2,
    QCOM_CLK_CTRL_VIDEOCC = 3,
    QCOM_CLK_CTRL_TCSRCC = 4,
    QCOM_CLK_CTRL_COUNT = 5
} QcomSunClockController;

typedef enum QcomSunClockKind {
    QCOM_SUN_CLK_KIND_VOTE = 0,     /* shared branch vote word (OR-only) */
    QCOM_SUN_CLK_KIND_BRANCH = 1,   /* CBCR branch enable + halt poll */
    QCOM_SUN_CLK_KIND_GDSC = 2      /* SW_COLLAPSE/PWR_ON GDSC */
} QcomSunClockKind;

typedef struct QcomSunClock {
    const CHAR8 *name;
    UINT32 controller;
    UINT32 kind;
    UINT32 offset;       /* vote reg / CBCR / GDSCR, relative to the controller base */
    UINT32 voteBitMask;  /* VOTE only */
    BOOL   hwcgOk;       /* BRANCH only: hardware-gated branches may report CLK_OFF */
    BOOL   verified;
} QcomSunClock;

/* Shared GCC vote words on SM8750 (PeripheralIO / WifiHw / Sm8750GpuPower facts). */
#define QCOM_SUN_GCC_VOTE_BRANCH8   0x52008u
#define QCOM_SUN_GCC_VOTE_BRANCH0   0x52000u
#define QCOM_SUN_GCC_VOTE_APCS      0x52020u

static const QcomSunClock kQcomSunClockTable[] = {
    /* ---- GCC branch vote words: PCie0, QUP hub, touch QUP1 (all OR-only) ---------------- */
    {"gcc_pcie0_slv_axi",        QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 0,  (BOOL)1, (BOOL)1},
    {"gcc_pcie0_mstr_axi",       QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 1,  (BOOL)1, (BOOL)1},
    {"gcc_pcie0_cfg_ahb",        QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 2,  (BOOL)1, (BOOL)1},
    {"gcc_pcie0_aux",            QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 3,  (BOOL)0, (BOOL)1},
    {"gcc_pcie0_pipe",           QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 4,  (BOOL)0, (BOOL)1},
    {"gcc_pcie0_slv_q2a",        QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 5,  (BOOL)0, (BOOL)1},
    {"gcc_pcie0_cnoc_sf_axi",    QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 6,  (BOOL)1, (BOOL)1},
    {"gcc_qupv3_i2c_hub_ahb",    QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 7,  (BOOL)1, (BOOL)1},
    {"gcc_qupv3_i2c_hub_core",   QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 8,  (BOOL)1, (BOOL)1},
    {"gcc_qupv3_se1",            QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 11, (BOOL)1, (BOOL)1},
    {"gcc_qupv3_se4",            QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 1u << 14, (BOOL)1, (BOOL)1},
    {"gcc_qupv3_wrap1_se4",      QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH8, 0x043C0000u, (BOOL)1, (BOOL)1},
    {"gcc_pcie0_qmip_ahb",       QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH0, 1u << 11, (BOOL)1, (BOOL)1},
    {"gcc_pcie0_aggre_noc_axi",  QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH0, 1u << 12, (BOOL)1, (BOOL)1},
    {"gcc_pcie0_ddrss_sf_qtb",   QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH0, 1u << 19, (BOOL)1, (BOOL)1},
    {"gcc_pcie0_cfg_noc_anoc",   QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH0, 1u << 20, (BOOL)1, (BOOL)1},
    {"gcc_pcie0_phy_rchng",      QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_BRANCH0, 1u << 22, (BOOL)0, (BOOL)1},
    {"gcc_gpll0_apcs_vote",      QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_VOTE, QCOM_SUN_GCC_VOTE_APCS,    1u << 0,  (BOOL)1, (BOOL)1},

    /* ---- GCC UFS branches (GccUfs.h, SM8750 offsets 0x770xx / 0x770f0) ------------------ */
    {"gcc_ufs_phy_axi",          QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x77018u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_ufs_phy_ahb",          QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x77028u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_ufs_phy_tx_symbol0",   QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x7702Cu, 0u, (BOOL)0, (BOOL)1},
    {"gcc_ufs_phy_rx_symbol0",   QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x77030u, 0u, (BOOL)0, (BOOL)1},
    {"gcc_ufs_phy_unipro_core",  QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x7706Cu, 0u, (BOOL)1, (BOOL)1},
    {"gcc_ufs_phy_ice_core",     QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x7707Cu, 0u, (BOOL)1, (BOOL)1},
    {"gcc_ufs_phy_phy_aux",      QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x770BCu, 0u, (BOOL)1, (BOOL)1},
    {"gcc_ufs_phy_rx_symbol1",   QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x770D8u, 0u, (BOOL)0, (BOOL)1},
    {"gcc_aggre_ufs_phy_axi",    QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x770F0u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_ufs_phy_gdsc",         QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_GDSC,   0x77004u, 0u, (BOOL)0, (BOOL)1},

    /* ---- GCC USB0 branches and GDSC (Sm8750 USB fact table, GCC offsets 0x390xx) -------- */
    {"gcc_usb30_prim_master",    QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x39018u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_usb30_prim_sleep",     QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x39028u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_usb30_prim_mock_utmi", QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x3902Cu, 0u, (BOOL)1, (BOOL)1},
    {"gcc_usb3_prim_phy_aux",    QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x39064u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_usb3_prim_phy_com_aux",QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x39068u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_usb3_prim_phy_pipe",   QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x3906Cu, 0u, (BOOL)1, (BOOL)1},
    {"gcc_cfg_noc_usb3_prim",    QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x3908Cu, 0u, (BOOL)1, (BOOL)1},
    {"gcc_aggre_usb3_prim",      QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x39090u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_usb30_prim_gdsc",      QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_GDSC,   0x39004u, 0u, (BOOL)0, (BOOL)1},
    {"gcc_usb3_phy_gdsc",        QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_GDSC,   0x50018u, 0u, (BOOL)0, (BOOL)1},

    /* ---- GCC PCIe0 branches and GDSCs (WifiHw SM8750 fact table) ------------------------ */
    {"gcc_pcie0_slv_axi_br",     QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x6B020u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_pcie0_mstr_axi_br",    QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x6B030u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_pcie0_cfg_ahb_br",     QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x6B040u, 0u, (BOOL)1, (BOOL)1},
    {"gcc_pcie0_aux_br",         QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x6B044u, 0u, (BOOL)0, (BOOL)1},
    {"gcc_pcie0_pipe_br",        QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x6B054u, 0u, (BOOL)0, (BOOL)1},
    {"gcc_pcie0_slv_q2a_br",     QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_BRANCH, 0x6B01Cu, 0u, (BOOL)0, (BOOL)1},
    {"gcc_pcie0_gdsc",           QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_GDSC,   0x6B004u, 0u, (BOOL)0, (BOOL)1},
    {"gcc_pcie0_phy_gdsc",       QCOM_CLK_CTRL_GCC, QCOM_SUN_CLK_KIND_GDSC,   0x6C000u, 0u, (BOOL)0, (BOOL)1},

    /* ---- DISPCC branches captured from the piano panel bring-up ------------------------- */
    {"dispcc_mdss_mdp_lut",      QCOM_CLK_CTRL_DISPCC, QCOM_SUN_CLK_KIND_BRANCH, 0x8020u, 0u, (BOOL)1, (BOOL)1},
    {"dispcc_dsi0_esc",          QCOM_CLK_CTRL_DISPCC, QCOM_SUN_CLK_KIND_BRANCH, 0x8048u, 0u, (BOOL)1, (BOOL)1},
    {"dispcc_dsi0_byte",         QCOM_CLK_CTRL_DISPCC, QCOM_SUN_CLK_KIND_BRANCH, 0x8030u, 0u, (BOOL)1, (BOOL)1},

    /* ---- GPUCC branches read by the SM8750 GPU power sequence (GPUCC+0x90xx/0x7000) ---- */
    {"gpucc_branch_9010",        QCOM_CLK_CTRL_GPUCC, QCOM_SUN_CLK_KIND_BRANCH, 0x9010u, 0u, (BOOL)1, (BOOL)1},
    {"gpucc_branch_90bc",        QCOM_CLK_CTRL_GPUCC, QCOM_SUN_CLK_KIND_BRANCH, 0x90BCu, 0u, (BOOL)0, (BOOL)1},
    {"gpucc_branch_90cc",        QCOM_CLK_CTRL_GPUCC, QCOM_SUN_CLK_KIND_BRANCH, 0x90CCu, 0u, (BOOL)0, (BOOL)1},
    {"gpucc_branch_90d4",        QCOM_CLK_CTRL_GPUCC, QCOM_SUN_CLK_KIND_BRANCH, 0x90D4u, 0u, (BOOL)1, (BOOL)1},
    {"gpucc_branch_90e4",        QCOM_CLK_CTRL_GPUCC, QCOM_SUN_CLK_KIND_BRANCH, 0x90E4u, 0u, (BOOL)1, (BOOL)1},
    {"gpucc_branch_90e8",        QCOM_CLK_CTRL_GPUCC, QCOM_SUN_CLK_KIND_BRANCH, 0x90E8u, 0u, (BOOL)1, (BOOL)1},
    {"gpucc_branch_93a4",        QCOM_CLK_CTRL_GPUCC, QCOM_SUN_CLK_KIND_BRANCH, 0x93A4u, 0u, (BOOL)0, (BOOL)1},
    {"gpucc_branch_93a8",        QCOM_CLK_CTRL_GPUCC, QCOM_SUN_CLK_KIND_BRANCH, 0x93A8u, 0u, (BOOL)0, (BOOL)1},
    {"gpucc_branch_93e8",        QCOM_CLK_CTRL_GPUCC, QCOM_SUN_CLK_KIND_BRANCH, 0x93E8u, 0u, (BOOL)1, (BOOL)1},

    /* ---- DISPCC MDSS core GDSC: dispcc-sun.c disp_cc_mdss_core_gdsc (.gdscr = 0x9000) ----- */
    {"dispcc_mdss_core_gdsc",    QCOM_CLK_CTRL_DISPCC, QCOM_SUN_CLK_KIND_GDSC,   0x9000u, 0u, (BOOL)0, (BOOL)1},

    /* ---- TCSRCC clock-reference branches: tcsrcc-sun.c enable_reg/halt_reg ---------------- */
    {"tcsr_pcie_0_clkref_en",    QCOM_CLK_CTRL_TCSRCC, QCOM_SUN_CLK_KIND_BRANCH, 0x0000u, 0u, (BOOL)1, (BOOL)1},
    {"tcsr_ufs_clkref_en",       QCOM_CLK_CTRL_TCSRCC, QCOM_SUN_CLK_KIND_BRANCH, 0x1000u, 0u, (BOOL)1, (BOOL)1},
    {"tcsr_usb2_clkref_en",      QCOM_CLK_CTRL_TCSRCC, QCOM_SUN_CLK_KIND_BRANCH, 0x2000u, 0u, (BOOL)1, (BOOL)1},
    {"tcsr_usb3_clkref_en",      QCOM_CLK_CTRL_TCSRCC, QCOM_SUN_CLK_KIND_BRANCH, 0x3000u, 0u, (BOOL)1, (BOOL)1},
};

#define QCOM_SUN_CLOCK_COUNT ((UINT32)(sizeof(kQcomSunClockTable) / sizeof(kQcomSunClockTable[0])))

/* Returns the table entry for `name`, or NULL. */
const QcomSunClock *qcomSunClockFind(const CHAR8 *name);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_SUN_CLK_TABLE_H */
