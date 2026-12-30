/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* WifiHardware.h — SM8750 piano WCN7860 Wi-Fi (PCI 17cb:110e on PCIe0) hardware truth table.
 *
 * Clean-room register / offset / rail facts and the window geometry of the Bootstrap
 * "xiaomi,piano-wifi" BoardNub (16 windows, indices 0..15 in BootstrapDevices.def):
 *   [0]  PCIe0 PARF   0x01C00000 + 0x3000
 *   [1]  PCIe0 PHY    0x01C06000 + 0x2000   (QMP Gen3x2 v7 layout)
 *   [2]  PCIe0 DM core 0x40000000 + 0x0F1D  (DBI register block, 0x00..0xF1C)
 *   [3]  PCIe0 ELBI   0x40000F20 + 0x00A8
 *   [4]  PCIe0 iATU   0x40001000 + 0x1000
 *   [5]  PCIe0 CONF   0x40100000 + 0x100000 (endpoint config after iATU region 0)
 *   [6]  PCIe0 MEM    0x40300000 + 0x03D00000 (32-bit CPU->PCI memory window)
 *   [7]  GCC          0x00100000 + 0x1F4200
 *   [8]  TCSR         0x0F204000 + 0x4000   (tcsr_pcie_0_clkref_en at 0x0F204008)
 *   [9]  TLMM         0x0F000000 + 0x202000 (GPIO cfg base + 0x100000, stride 0x1000)
 *   [10] Apps SMMU    0x15000000 + 0x100000
 *   [11] AOP cmd-db   0x81C60000 + 0x20000
 *   [12] Apps RSC DRV2 0x16520000 + 0x10000 (TCS block at +0xD00)
 *   [13] SPMI0 CORE   0x0C400000 + 0x3000
 *   [14] SPMI0 CNFG0  0x0C42D000 + 0x4000
 *   [15] SPMI0 OBSRVR 0x0C440000 + 0x80000
 *
 * Values are hardware facts (SM8750 GCC / TCSR / QMP v7 / PMIC / MHI register sets), no
 * behaviour copied from any external implementation.  Pure data: zero MMIO, zero libc,
 * zero static constructors; C11 and C++20 compatible.
 */
#pragma once
#ifndef WIFI_HARDWARE_H
#define WIFI_HARDWARE_H

#include "types.h"
#include "QcomSocConfig.h"
#include "BusMap.h"
#include "PinMap.h"
#include "SmmuMap.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#if defined(__cplusplus) && (__cplusplus >= 201703L)
#define WIFI_HW_CONSTEXPR inline constexpr
#elif defined(__cplusplus)
#define WIFI_HW_CONSTEXPR static constexpr
#elif defined(__GNUC__) || defined(__clang__)
#define WIFI_HW_CONSTEXPR static const __attribute__((unused))
#else
#define WIFI_HW_CONSTEXPR static const
#endif

/* ============================================================================================
 * 1. BoardNub windows (indices identical to BootstrapDevices.def "xiaomi,piano-wifi")
 * ============================================================================================ */

#define WIFI_WIN_PARF         ((UINT32)0u)
#define WIFI_WIN_PHY          ((UINT32)1u)
#define WIFI_WIN_DM_CORE      ((UINT32)2u)
#define WIFI_WIN_ELBI         ((UINT32)3u)
#define WIFI_WIN_IATU         ((UINT32)4u)
#define WIFI_WIN_CONF         ((UINT32)5u)
#define WIFI_WIN_MEM          ((UINT32)6u)
#define WIFI_WIN_GCC          ((UINT32)7u)
#define WIFI_WIN_TCSR         ((UINT32)8u)
#define WIFI_WIN_TLMM         ((UINT32)9u)
#define WIFI_WIN_SMMU         ((UINT32)10u)
#define WIFI_WIN_CMD_DB       ((UINT32)11u)
#define WIFI_WIN_RSC_DRV2     ((UINT32)12u)
#define WIFI_WIN_SPMI_CORE    ((UINT32)13u)
#define WIFI_WIN_SPMI_CNFG    ((UINT32)14u)
#define WIFI_WIN_SPMI_OBS     ((UINT32)15u)
#define WIFI_WIN_COUNT        ((UINT32)16u)

/* Minimum window lengths the driver requires before touching a window.  These are lower
 * bounds: the nub maps the full board sizes listed above (e.g. MEM is 0x3D00000). */
#define WIFI_WIN_MIN_PARF     ((UINT32)0x00003000u)
#define WIFI_WIN_MIN_PHY      ((UINT32)0x00002000u)
#define WIFI_WIN_MIN_DM_CORE  ((UINT32)0x00000F1Du)
#define WIFI_WIN_MIN_ELBI     ((UINT32)0x000000A8u)
#define WIFI_WIN_MIN_IATU     ((UINT32)0x00001000u)
#define WIFI_WIN_MIN_CONF     ((UINT32)0x00001000u)
#define WIFI_WIN_MIN_MEM      ((UINT32)0x00100000u)
#define WIFI_WIN_MIN_GCC      ((UINT32)0x001F4200u)
#define WIFI_WIN_MIN_TCSR     ((UINT32)0x00004000u)
#define WIFI_WIN_MIN_TLMM     ((UINT32)0x00169000u) /* through GPIO 104 IO register */
#define WIFI_WIN_MIN_SMMU     ((UINT32)0x00100000u)
#define WIFI_WIN_MIN_CMD_DB   ((UINT32)0x00020000u)
#define WIFI_WIN_MIN_RSC_DRV2 ((UINT32)0x00010000u)
#define WIFI_WIN_MIN_SPMI_CORE ((UINT32)0x00003000u)
#define WIFI_WIN_MIN_SPMI_CNFG ((UINT32)0x00004000u)
#define WIFI_WIN_MIN_SPMI_OBS ((UINT32)0x00080000u)

/* Windows every stage may need; the xnu wrapper maps exactly these at stage 1. */
#define WIFI_SURVEY_WINDOW_MASK \
    (((UINT32)1u) << WIFI_WIN_PARF) | (((UINT32)1u) << WIFI_WIN_PHY) | \
    (((UINT32)1u) << WIFI_WIN_DM_CORE) | (((UINT32)1u) << WIFI_WIN_GCC) | \
    (((UINT32)1u) << WIFI_WIN_TCSR) | (((UINT32)1u) << WIFI_WIN_TLMM) | \
    (((UINT32)1u) << WIFI_WIN_SMMU) | (((UINT32)1u) << WIFI_WIN_CMD_DB) | \
    (((UINT32)1u) << WIFI_WIN_RSC_DRV2) | (((UINT32)1u) << WIFI_WIN_SPMI_CORE) | \
    (((UINT32)1u) << WIFI_WIN_SPMI_CNFG) | (((UINT32)1u) << WIFI_WIN_SPMI_OBS)
/* Stage 2/3 adds ELBI, iATU, CONF and MEM. */
#define WIFI_LINK_WINDOW_MASK \
    (((UINT32)1u) << WIFI_WIN_ELBI) | (((UINT32)1u) << WIFI_WIN_IATU) | \
    (((UINT32)1u) << WIFI_WIN_CONF) | (((UINT32)1u) << WIFI_WIN_MEM)

typedef struct WifiWindow {
    const CHAR8 *name;
    UINT64       base;
    UINT32       size;      /* board nub window length */
    UINT32       minBytes;  /* minimum length the driver accepts */
} WifiWindow;

#define WIFI_WINDOW_COUNT 16u

WIFI_HW_CONSTEXPR WifiWindow kWifiWindows[WIFI_WINDOW_COUNT] = {
    { "parf",     BOARD_PCIE0_PARF_BASE,      BOARD_PCIE0_PARF_SIZE,      WIFI_WIN_MIN_PARF },
    { "phy",      BOARD_PCIE0_PHY_BASE,       BOARD_PCIE0_PHY_SIZE,       WIFI_WIN_MIN_PHY },
    { "dm_core",  BOARD_PCIE0_DM_CORE_BASE,   BOARD_PCIE0_DM_CORE_SIZE,   WIFI_WIN_MIN_DM_CORE },
    { "elbi",     BOARD_PCIE0_ELBI_BASE,      BOARD_PCIE0_ELBI_SIZE,      WIFI_WIN_MIN_ELBI },
    { "iatu",     BOARD_PCIE0_IATU_BASE,      BOARD_PCIE0_IATU_SIZE,      WIFI_WIN_MIN_IATU },
    { "conf",     BOARD_PCIE0_CONF_BASE,      BOARD_PCIE0_CONF_SIZE,      WIFI_WIN_MIN_CONF },
    { "mem",      BOARD_PCIE0_MEM_BASE,       BOARD_PCIE0_MEM_SIZE,       WIFI_WIN_MIN_MEM },
    { "gcc",      QCOM_SOC_GCC_BASE,          QCOM_SOC_GCC_SIZE,          WIFI_WIN_MIN_GCC },
    { "tcsr",     0x0F204000ULL,              0x00004000u,                WIFI_WIN_MIN_TCSR },
    { "tlmm",     QCOM_SOC_TLMM_BASE,         QCOM_SOC_TLMM_SIZE,         WIFI_WIN_MIN_TLMM },
    { "smmu",     QCOM_SOC_APPS_SMMU_BASE,    QCOM_SOC_APPS_SMMU_SIZE,    WIFI_WIN_MIN_SMMU },
    { "cmd_db",   QCOM_SOC_CMD_DB_BASE,       QCOM_SOC_CMD_DB_SIZE,       WIFI_WIN_MIN_CMD_DB },
    { "rsc_drv2", QCOM_SOC_APPS_RSC_DRV2_BASE, QCOM_SOC_APPS_RSC_DRV_SIZE, WIFI_WIN_MIN_RSC_DRV2 },
    { "spmi_core", QCOM_SOC_SPMI_CORE_BASE,   QCOM_SOC_SPMI_CORE_SIZE,    WIFI_WIN_MIN_SPMI_CORE },
    { "spmi_cnfg", QCOM_SOC_SPMI0_CNFG_BASE,  QCOM_SOC_SPMI_CNFG_SIZE,    WIFI_WIN_MIN_SPMI_CNFG },
    { "spmi_obs", QCOM_SOC_SPMI_OBSRVR_BASE,  QCOM_SOC_SPMI_OBSRVR_SIZE,  WIFI_WIN_MIN_SPMI_OBS },
};

/* ============================================================================================
 * 2. PCIe0 root complex / endpoint identity (SM8750 "sun", PCI 17cb:110e)
 * ============================================================================================ */

#define WIFI_ENDPOINT_VENDOR_ID     ((UINT32)0x17CBu)
#define WIFI_ENDPOINT_DEVICE_ID     ((UINT32)0x110Eu)
#define WIFI_ENDPOINT_ID            ((UINT32)((WIFI_ENDPOINT_DEVICE_ID << 16) | WIFI_ENDPOINT_VENDOR_ID))
#define WIFI_ROOT_PORT_BDF          ((UINT16)0x0000u)
#define WIFI_ENDPOINT_BDF           ((UINT16)0x0100u) /* bus 1, device 0, function 0 */
#define WIFI_ENDPOINT_BUS           ((UINT32)1u)
#define WIFI_BDF_SID_HASH_POLY      ((UINT32)0x07u)
#define WIFI_BDF_SID_TABLE_ENTRIES  ((UINT32)256u)

/* Endpoint / root port config space (type 0 / type 1 headers). */
#define WIFI_PCI_CFG_ID             ((UINT32)0x00u)
#define WIFI_PCI_CFG_COMMAND        ((UINT32)0x04u)
#define WIFI_PCI_CFG_CLASS          ((UINT32)0x08u)
#define WIFI_PCI_CFG_BAR0           ((UINT32)0x10u)
#define WIFI_PCI_CFG_BAR1           ((UINT32)0x14u)
#define WIFI_PCI_CFG_SUBSYS         ((UINT32)0x2Cu)
#define WIFI_PCI_CFG_CAP_PTR        ((UINT32)0x34u)
#define WIFI_PCI_CMD_MEMORY         ((UINT32)1u << 1)
#define WIFI_PCI_CMD_MASTER         ((UINT32)1u << 2)
#define WIFI_PCI_CAP_ID_PCIE        ((UINT32)0x10u)
#define WIFI_PCI_CAP_LINK_CTL_STA   ((UINT32)0x10u)
#define WIFI_PCI_CAP_LINK_CAP       ((UINT32)0x0Cu)
#define WIFI_PCI_CAP_LINK_CTL2      ((UINT32)0x30u)
#define WIFI_PCI_LINK_SPEED_MASK    ((UINT32)0x0Fu)
#define WIFI_PCI_LINK_SPEED_GEN1    ((UINT32)1u)
#define WIFI_PCI_LINK_SPEED_GEN2    ((UINT32)2u)
#define WIFI_PCI_LINK_SPEED_GEN3    ((UINT32)3u)

/* Root port type-1 windows (DBI). */
#define WIFI_DBI_BUS_NUMBERS        ((UINT32)0x18u)
#define WIFI_DBI_IO_BASE_LIMIT      ((UINT32)0x1Cu)
#define WIFI_DBI_MEM_BASE_LIMIT     ((UINT32)0x20u)
#define WIFI_DBI_PREF_BASE_LIMIT    ((UINT32)0x24u)
#define WIFI_DBI_PREF_BASE_HI       ((UINT32)0x28u)
#define WIFI_DBI_PREF_LIMIT_HI      ((UINT32)0x2Cu)
#define WIFI_DBI_IO_UPPER           ((UINT32)0x30u)
#define WIFI_DBI_CAP_PTR            ((UINT32)0x34u)
#define WIFI_PCI_BUS_RANGE          ((UINT32)0x00010100u) /* primary 0, secondary 1, subordinate 1 */
#define WIFI_PCI_IO_WINDOW_CLOSED   ((UINT32)0x000000F0u)
#define WIFI_PCI_PREF_WINDOW_CLOSED ((UINT32)0x0000FFF0u)
#define WIFI_PCI_IO_UPPER_DISABLED  ((UINT32)0x0000FFFFu)

/* PARF additions not covered by the L1 QcomPcieRc.h constants. */
#define WIFI_PARF_SYS_CTRL                  ((UINT32)0x0000u)
#define WIFI_PARF_PM_CTRL                   ((UINT32)0x0020u)
#define WIFI_PARF_PHY_CTRL                  ((UINT32)0x0040u)
#define WIFI_PARF_MHI_CLOCK_RESET_CTRL      ((UINT32)0x0174u)
#define WIFI_PARF_AXI_MSTR_WR_ADDR_HALT     ((UINT32)0x01A8u)
#define WIFI_PARF_LTSSM                     ((UINT32)0x01B0u)
#define WIFI_PARF_DBI_BASE                  ((UINT32)0x0350u)
#define WIFI_PARF_DBI_BASE_HI               ((UINT32)0x0354u)
#define WIFI_PARF_SLV_SPACE                 ((UINT32)0x0358u)
#define WIFI_PARF_SLV_SPACE_HI              ((UINT32)0x035Cu)
#define WIFI_PARF_ATU_BASE                  ((UINT32)0x0634u)
#define WIFI_PARF_ATU_BASE_HI               ((UINT32)0x0638u)
#define WIFI_PARF_DEVICE_TYPE               ((UINT32)0x1000u)
#define WIFI_PARF_DEVICE_TYPE_RC            ((UINT32)4u)
#define WIFI_PARF_BDF_TO_SID_TABLE          ((UINT32)0x2000u)
#define WIFI_PARF_BDF_TO_SID_CFG            ((UINT32)0x2C00u)
#define WIFI_PARF_PHY_TEST_PWR_DOWN         ((UINT32)1u << 0)
#define WIFI_PARF_SYS_CTRL_MSTR_AXI_CLK_EN  ((UINT32)1u << 29)
#define WIFI_PARF_MHI_CLK_RESET_BYPASS      ((UINT32)1u << 4)
#define WIFI_PARF_PM_CTRL_REQ_NOT_ENTR      ((UINT32)1u << 5)
#define WIFI_PARF_AXI_MSTR_WR_HALT_EN       ((UINT32)1u << 31)
#define WIFI_PARF_LTSSM_ENABLE              ((UINT32)1u << 8)
#define WIFI_PARF_LTSSM_STATE_MASK          ((UINT32)0x3Fu)
#define WIFI_PARF_LTSSM_STATE_L0            ((UINT32)0x11u)
#define WIFI_PARF_BDF_TO_SID_BYPASS         ((UINT32)1u << 0)

/* L1 QcomPcieRc window order (PARF, PHY, DBI, ATU, ELBI). */
#define WIFI_PCIE_IO_WIN_PARF  WIFI_WIN_PARF
#define WIFI_PCIE_IO_WIN_PHY   WIFI_WIN_PHY
#define WIFI_PCIE_IO_WIN_DBI   WIFI_WIN_DM_CORE
#define WIFI_PCIE_IO_WIN_ATU   WIFI_WIN_IATU
#define WIFI_PCIE_IO_WIN_ELBI  WIFI_WIN_ELBI

/* PCIe0 link timing. */
#define WIFI_PERST_LOW_MS           ((UINT32)100u)
#define WIFI_WLAN_EN_LOW_MS         ((UINT32)150u)
#define WIFI_PMU_POWER_UP_MS        ((UINT32)50u)
#define WIFI_LINK_TIMEOUT_MS        ((UINT32)1000u)
#define WIFI_ENDPOINT_ANSWER_MS     ((UINT32)1000u)
#define WIFI_PHY_TIMEOUT_US         ((UINT32)100000u)
#define WIFI_PHY_POLL_US            ((UINT32)100u)
#define WIFI_LINK_POLL_MS           ((UINT32)10u)
#define WIFI_GDSC_TIMEOUT_US        ((UINT32)100000u)
#define WIFI_GDSC_POLL_US           ((UINT32)10u)
#define WIFI_RESET_PULSE_US         ((UINT32)1000u)
#define WIFI_IATU_POLL_TRIES        ((UINT32)5u)
#define WIFI_IATU_POLL_US           ((UINT32)10u)

/* ============================================================================================
 * 3. GCC: PCIe0 GDSCs, block resets, branch clocks/votes, RCGs, pipe mux
 * ============================================================================================ */

#define WIFI_GCC_PCIE0_GDSC                 ((UINT32)0x0006B004u)
#define WIFI_GCC_PCIE0_PHY_GDSC             ((UINT32)0x0006C000u)
#define WIFI_GCC_COLLAPSE                   ((UINT32)0x0005214Cu)
#define WIFI_GCC_COLLAPSE_PCIE0             ((UINT32)1u << 0)
#define WIFI_GCC_COLLAPSE_PCIE0_PHY         ((UINT32)1u << 2)
#define WIFI_GCC_GDSC_CFG_OFFSET            ((UINT32)4u)
#define WIFI_GCC_GDSC_PWR_ON                ((UINT32)1u << 31)
#define WIFI_GCC_GDSC_SW_COLLAPSE           ((UINT32)1u << 0)
#define WIFI_GCC_GDSC_CFG_POWER_UP_COMPLETE ((UINT32)1u << 16)
#define WIFI_GCC_GDSC_CFG_POWER_DOWN_COMPLETE ((UINT32)1u << 15)

#define WIFI_GCC_PCIE0_BCR                  ((UINT32)0x0006B000u)
#define WIFI_GCC_PCIE0_PHY_BCR              ((UINT32)0x0006C01Cu)
#define WIFI_GCC_BCR_ASSERT                 ((UINT32)1u << 0)

#define WIFI_GCC_VOTE8                      ((UINT32)0x00052008u)
#define WIFI_GCC_VOTE0                      ((UINT32)0x00052000u)
#define WIFI_GCC_VOTE8_BITS                 ((UINT32)0x0000007Fu) /* branches 0..6 */
#define WIFI_GCC_VOTE0_BITS                 ((UINT32)0x00581800u) /* bits 11,12,19,20,22 */

#define WIFI_GCC_CBCR_CLK_OFF               ((UINT32)1u << 31)
#define WIFI_GCC_CBCR_HW_CTL                ((UINT32)1u << 1)
#define WIFI_GCC_CBCR_CLK_ENABLE            ((UINT32)1u << 0)

typedef struct WifiBranch {
    const CHAR8 *name;
    UINT32       cbcr;
    UINT32       voteReg;
    UINT8        voteBit;
    BOOL         hwcg;   /* hardware-gated: may read CLK_OFF while idle */
} WifiBranch;

#define WIFI_BRANCH_COUNT 12u

WIFI_HW_CONSTEXPR WifiBranch kWifiBranches[WIFI_BRANCH_COUNT] = {
    { "slv_axi",        0x0006B020u, WIFI_GCC_VOTE8, 0u,  TRUE  },
    { "mstr_axi",       0x0006B030u, WIFI_GCC_VOTE8, 1u,  TRUE  },
    { "cfg_ahb",        0x0006B040u, WIFI_GCC_VOTE8, 2u,  TRUE  },
    { "aux",            0x0006B044u, WIFI_GCC_VOTE8, 3u,  FALSE },
    { "pipe",           0x0006B054u, WIFI_GCC_VOTE8, 4u,  FALSE },
    { "slv_q2a",        0x0006B01Cu, WIFI_GCC_VOTE8, 5u,  FALSE },
    { "cnoc_sf_axi",    0x00010058u, WIFI_GCC_VOTE8, 6u,  TRUE  },
    { "qmip_ahb",       0x0006B018u, WIFI_GCC_VOTE0, 11u, TRUE  },
    { "aggre_noc_axi",  0x00010068u, WIFI_GCC_VOTE0, 12u, TRUE  },
    { "ddrss_sf_qtb",   0x0001007Cu, WIFI_GCC_VOTE0, 19u, TRUE  },
    { "cfg_noc_anoc_ahb", 0x00010050u, WIFI_GCC_VOTE0, 20u, TRUE },
    { "phy_rchng",      0x0006B064u, WIFI_GCC_VOTE0, 22u, FALSE },
};

#define WIFI_GCC_PCIE0_AUX_RCG              ((UINT32)0x0006B084u)
#define WIFI_GCC_PCIE0_RCHNG_RCG            ((UINT32)0x0006B068u)
#define WIFI_GCC_PCIE0_PIPE_MUX             ((UINT32)0x0006B080u)
#define WIFI_GCC_RCG_CMD_UPDATE             ((UINT32)1u << 0)
#define WIFI_GCC_RCG_CMD_ROOT_OFF           ((UINT32)1u << 31)
#define WIFI_GCC_RCG_CFG_OFFSET             ((UINT32)4u)
#define WIFI_GCC_AUX_CFG_TCXO               ((UINT32)0u)
#define WIFI_GCC_RCHNG_CFG_100MHZ           ((UINT32)((6u << 8) | 5u))
#define WIFI_GCC_PIPE_MUX_PHY               ((UINT32)0u)
#define WIFI_GCC_PIPE_MUX_TCXO              ((UINT32)2u)
#define WIFI_GCC_PIPE_MUX_MASK              ((UINT32)3u)

/* TCSR clock reference for the PHY (bit 0 of 0x0F204008). */
#define WIFI_TCSR_WIN_BASE                  ((UINT64)0x0F204000u)
#define WIFI_TCSR_PCIE0_CLKREF_ADDR         ((UINT64)0x0F204008u)
#define WIFI_TCSR_PCIE0_CLKREF_OFF          ((UINT32)(WIFI_TCSR_PCIE0_CLKREF_ADDR - WIFI_TCSR_WIN_BASE))
#define WIFI_TCSR_PCIE0_CLKREF_ENABLE       ((UINT32)1u << 0)

/* ============================================================================================
 * 4. TLMM pins (WLAN_EN, SW_CTRL, PERST#, CLKREQ#, WAKE#)
 *
 * Pin n: CTRL at window offset 0x100000 + n * 0x1000, IO at +4.  CTRL: pull 1:0
 * (0 none, 1 down, 2 keeper, 3 up), function 5:2, drive 8:6 ((n+1) * 2 mA),
 * output enable 9.  IO: input bit 0, output bit 1.
 * ============================================================================================ */

#define WIFI_TLMM_GPIO_CFG_BASE             ((UINT32)0x00100000u)
#define WIFI_TLMM_GPIO_STRIDE               ((UINT32)0x00001000u)
#define WIFI_TLMM_GPIO_IO_OFFSET            ((UINT32)0x00000004u)
#define WIFI_TLMM_IO_IN                     ((UINT32)1u << 0)
#define WIFI_TLMM_IO_OUT                    ((UINT32)1u << 1)

#define WIFI_PIN_WLAN_EN                    ((UINT32)16u)  /* BOARD_PIN_WLAN_EN_GPIO */
#define WIFI_PIN_SW_CTRL                    ((UINT32)18u)  /* BOARD_PIN_BT_SW_GPIO */
#define WIFI_PIN_PERST                      ((UINT32)102u) /* BOARD_PIN_PCIE0_PERST */
#define WIFI_PIN_CLKREQ                     ((UINT32)103u) /* BOARD_PIN_PCIE0_CLKREQ */
#define WIFI_PIN_WAKE                       ((UINT32)104u) /* BOARD_PIN_PCIE0_WAKE */
#define WIFI_PIN_COUNT                      5u

typedef struct WifiPin {
    const CHAR8 *name;
    UINT32       gpio;
} WifiPin;

WIFI_HW_CONSTEXPR WifiPin kWifiPins[WIFI_PIN_COUNT] = {
    { "WLAN_EN", WIFI_PIN_WLAN_EN },
    { "SW_CTRL", WIFI_PIN_SW_CTRL },
    { "PERST#",  WIFI_PIN_PERST },
    { "CLKREQ#", WIFI_PIN_CLKREQ },
    { "WAKE#",   WIFI_PIN_WAKE },
};

#define WIFI_PIN_FUNC_GPIO                  ((UINT32)0u)
#define WIFI_PIN_FUNC_CLKREQ                ((UINT32)1u) /* pcie0_clk_req_n */
#define WIFI_PIN_FUNC_PCIE0_WAKE            ((UINT32)0u)

static inline UINT32 wifiPinCfgOffset(UINT32 gpio)
{
    return WIFI_TLMM_GPIO_CFG_BASE + gpio * WIFI_TLMM_GPIO_STRIDE;
}

static inline UINT32 wifiPinIoOffset(UINT32 gpio)
{
    return wifiPinCfgOffset(gpio) + WIFI_TLMM_GPIO_IO_OFFSET;
}

/* pull: -1 pull-down, 0 no pull, 1 pull-up.  driveMa: 2..16. */
static inline UINT32 wifiPinConfig(INT32 pull, UINT32 function, UINT32 driveMa, BOOL output)
{
    const UINT32 pullBits = (pull < 0) ? 1u : ((pull > 0) ? 3u : 0u);
    const UINT32 drive = (driveMa >= 2u && driveMa <= 16u) ? ((driveMa / 2u) - 1u) : 0u;
    return pullBits | ((function & 0xFu) << 2) | ((drive & 0x7u) << 6) |
           ((output != (BOOL)0) ? (1u << 9) : 0u);
}

/* ============================================================================================
 * 5. Apps SMMU stream IDs for PCIe0 (root port + endpoint)
 * ============================================================================================ */

#define WIFI_SMMU_STREAM_ROOT       ((UINT16)0x1400u) /* BOARD_SMMU_SID_PCIE0_BASE */
#define WIFI_SMMU_STREAM_ENDPOINT   ((UINT16)0x1401u) /* BOARD_SMMU_SID_PCIE0_EP */
#define WIFI_SMMU_SID_MASK15        ((UINT32)0x00007FFFu)
#define WIFI_SMMU_MAX_BANKS         ((UINT32)128u)

/* ============================================================================================
 * 6. WCN7860 PMU RPMh rails + two read-only PHY LDOs
 *
 * The six voted rails are the WCN7860 PMU supplies in DT order; the two PHY LDOs
 * (ldof1 = UFS refgen, ldog3 = UFS/DSI PLL) are shared and are NEVER voted.
 * `voteMv` is the request (the low end of the board's DT range).
 * ============================================================================================ */

typedef struct WifiRail {
    const CHAR8 *supply;
    const CHAR8 *regulator;
    const CHAR8 *cmdDb;
    UINT8        sid;
    UINT8        smps;     /* SMPS number, 0 if this rail is an LDO */
    UINT8        ldo;      /* LDO number, 0 if this rail is an SMPS */
    UINT16       voteMv;
    UINT16       minMv;
    UINT16       maxMv;
    UINT8        order;    /* power-up order, 0 for read-only rails */
    BOOL         voted;    /* FALSE: read-only PHY LDO, never written */
    const CHAR8 *shared;
} WifiRail;

#define WIFI_RAIL_COUNT        8u
#define WIFI_VOTED_RAIL_COUNT  6u

WIFI_HW_CONSTEXPR WifiRail kWifiRails[WIFI_RAIL_COUNT] = {
    { "pmu vddio",      "vreg_l3f_1p8",  "ldof3", 5u, 0u, 3u, 1800u, 1800u, 1800u, 1u, TRUE,  "BT vdd18-aon" },
    { "pmu vddio1p2",   "vreg_l2f_1p2",  "ldof2", 5u, 0u, 2u, 1200u, 1200u, 1200u, 2u, TRUE,  "BT vdd12-io" },
    { "pmu vddaon",     "vreg_s5f_0p88", "smpf5", 5u, 5u, 0u, 876u,  876u,  1000u, 3u, TRUE,  "BT rfa0p75/aon" },
    { "pmu vdddig",     "vreg_s4d_0p88", "smpd4", 3u, 4u, 0u, 876u,  876u,  1036u, 4u, TRUE,  "BT vdd-dig" },
    { "pmu vddrfa1p2",  "vreg_s7i_1p31", "smpi7", 8u, 7u, 0u, 1312u, 1312u, 1340u, 5u, TRUE,  "BT rfa1p3" },
    { "pmu vddrfa1p8",  "vreg_s3g_1p86", "smpg3", 6u, 3u, 0u, 1864u, 1864u, 2000u, 6u, TRUE,  "BT rfa1p8" },
    { "phy vdda-phy",   "vreg_l1f_0p88", "ldof1", 5u, 0u, 1u, 880u,  880u,  920u,  0u, FALSE, "UFS refgen/USB/CSI: never voted" },
    { "phy vdda-pll",   "vreg_l3g_1p2",  "ldog3", 6u, 0u, 3u, 1200u, 1200u, 1256u, 0u, FALSE, "UFS/DSI PHY PLL: never voted" },
};

#define WIFI_SPMI_REG_TYPE          ((UINT8)0x04u)
#define WIFI_SPMI_REG_STATUS        ((UINT8)0x08u)
#define WIFI_SPMI_REG_VOLTAGE_LO    ((UINT8)0x40u)
#define WIFI_SPMI_REG_MODE          ((UINT8)0x45u)
#define WIFI_SPMI_REG_ENABLE        ((UINT8)0x46u)
#define WIFI_SPMI_STATUS_READY      ((UINT8)1u << 7)
#define WIFI_SPMI_ENABLE_BIT        ((UINT8)1u << 7)
#define WIFI_SPMI_TYPE_LDO          ((UINT8)0x04u)
#define WIFI_SPMI_TYPE_SMPS_MASK    ((UINT8)0x7Fu)
#define WIFI_SPMI_VRM_MODE_NPM      ((UINT32)7u)

/* PMIC peripheral page numbers (SM8750 PMIC families). */
static inline UINT8 wifiSmpsPage(UINT32 number)
{
    return (UINT8)(0x9Bu + 3u * (number - 1u));
}

static inline UINT8 wifiLdoPage(UINT32 number)
{
    return (UINT8)(0xC0u + number);
}

static inline UINT16 wifiRailPpid(const WifiRail *rail)
{
    if (rail == 0) {
        return 0u;
    }
    if (rail->smps != 0u) {
        return (UINT16)(((UINT32)rail->sid << 8) | wifiSmpsPage(rail->smps));
    }
    return (UINT16)(((UINT32)rail->sid << 8) | wifiLdoPage(rail->ldo));
}

/* VRM command register offsets from the cmd-db resource address. */
#define WIFI_VRM_REG_VOLTAGE    ((UINT32)0u)
#define WIFI_VRM_REG_ENABLE     ((UINT32)4u)
#define WIFI_VRM_REG_MODE       ((UINT32)8u)

/* ============================================================================================
 * 7. MHI / BHI / BHIe register facts (BAR0 at offset 0)
 * ============================================================================================ */

#define WIFI_MHI_REG_LEN            ((UINT32)0x00u)
#define WIFI_MHI_CFG                ((UINT32)0x10u)
#define WIFI_MHI_ERDB_OFF           ((UINT32)0x20u)
#define WIFI_MHI_BHI_OFF            ((UINT32)0x28u)
#define WIFI_MHI_BHIE_OFF           ((UINT32)0x2Cu)
#define WIFI_MHI_CTRL               ((UINT32)0x38u)
#define WIFI_MHI_STATUS             ((UINT32)0x48u)
#define WIFI_MHI_CCABAP             ((UINT32)0x58u)
#define WIFI_MHI_ECABAP             ((UINT32)0x60u)
#define WIFI_MHI_CRCBAP             ((UINT32)0x68u)
#define WIFI_MHI_CTRL_BASE          ((UINT32)0x80u)
#define WIFI_MHI_CTRL_LIMIT         ((UINT32)0x88u)
#define WIFI_MHI_DATA_BASE          ((UINT32)0x98u)
#define WIFI_MHI_DATA_LIMIT         ((UINT32)0xA0u)
#define WIFI_MHI_CTRL_RESET         ((UINT32)1u << 1)
#define WIFI_MHI_STATUS_READY       ((UINT32)1u << 0)
#define WIFI_MHI_STATUS_SYS_ERR     ((UINT32)1u << 2)
#define WIFI_MHI_STATE_SHIFT        ((UINT32)8u)
#define WIFI_MHI_STATE_MASK         ((UINT32)0xFFu)
#define WIFI_MHI_SEQ_MASK           ((UINT32)0x3FFFFFFFu)
#define WIFI_MHI_XFER_SUCCESS       ((UINT32)2u)
#define WIFI_MHI_XFER_ERROR         ((UINT32)3u)
#define WIFI_MHI_HOST_LIMIT         ((UINT64)(((UINT64)1u << 36) - 1u))

#define WIFI_MHI_EE_PBL             ((UINT32)0u)
#define WIFI_MHI_EE_SBL             ((UINT32)1u)
#define WIFI_MHI_EE_AMSS            ((UINT32)2u)
#define WIFI_MHI_EE_RDDM            ((UINT32)3u)
#define WIFI_MHI_EE_WFW             ((UINT32)4u)
#define WIFI_MHI_EE_PTHRU           ((UINT32)5u)
#define WIFI_MHI_EE_EDL             ((UINT32)6u)
#define WIFI_MHI_EE_FP              ((UINT32)7u)

#define WIFI_MHI_STATE_RESET        ((UINT32)0u)
#define WIFI_MHI_STATE_READY        ((UINT32)1u)
#define WIFI_MHI_STATE_M0           ((UINT32)2u)
#define WIFI_MHI_STATE_M1           ((UINT32)3u)
#define WIFI_MHI_STATE_M2           ((UINT32)4u)
#define WIFI_MHI_STATE_M3           ((UINT32)5u)
#define WIFI_MHI_STATE_BHI          ((UINT32)7u)
#define WIFI_MHI_STATE_SYS_ERR      ((UINT32)0xFFu)

/* BHI (primary boot loader host interface). */
#define WIFI_BHI_IMG_ADDR_LO        ((UINT32)0x08u)
#define WIFI_BHI_IMG_ADDR_HI        ((UINT32)0x0Cu)
#define WIFI_BHI_IMG_SIZE           ((UINT32)0x10u)
#define WIFI_BHI_INT_VEC            ((UINT32)0x18u)
#define WIFI_BHI_IMG_TX_DB          ((UINT32)0x1Cu)
#define WIFI_BHI_EXEC_ENV           ((UINT32)0x28u)
#define WIFI_BHI_STATUS             ((UINT32)0x2Cu)
#define WIFI_BHI_ERR_CODE           ((UINT32)0x30u)
#define WIFI_BHI_ERR_DBG1           ((UINT32)0x34u)
#define WIFI_BHI_ERR_DBG2           ((UINT32)0x38u)
#define WIFI_BHI_ERR_DBG3           ((UINT32)0x3Cu)

/* BHIe (secondary boot loader vector interface). */
#define WIFI_BHIE_TX_VEC_ADDR_LO    ((UINT32)0x2Cu)
#define WIFI_BHIE_TX_VEC_ADDR_HI    ((UINT32)0x30u)
#define WIFI_BHIE_TX_VEC_SIZE       ((UINT32)0x34u)
#define WIFI_BHIE_TX_VEC_DB         ((UINT32)0x3Cu)
#define WIFI_BHIE_TX_VEC_STATUS     ((UINT32)0x44u)
#define WIFI_BHIE_RX_VEC_ADDR_LO    ((UINT32)0x60u)
#define WIFI_BHIE_RX_VEC_ADDR_HI    ((UINT32)0x64u)
#define WIFI_BHIE_RX_VEC_SIZE       ((UINT32)0x68u)
#define WIFI_BHIE_RX_VEC_DB         ((UINT32)0x70u)
#define WIFI_BHIE_RX_VEC_STATUS     ((UINT32)0x78u)

/* MHI context arrays (32 KiB: channel ctx @0, event ctx @0x2000, command ctx @0x3000). */
#define WIFI_MHI_CONTEXT_BYTES         ((UINT32)(32u * 1024u))
#define WIFI_MHI_CONTEXT_STRIDE        ((UINT32)44u)
#define WIFI_MHI_CHANNELS              ((UINT32)128u)
#define WIFI_MHI_EVENT_RINGS           ((UINT32)2u)
#define WIFI_MHI_COMMAND_ELEMENTS      ((UINT32)8u)
#define WIFI_MHI_ELEMENT_BYTES         ((UINT32)16u)
#define WIFI_MHI_EVENT_CTX_OFFSET      ((UINT32)0x2000u)
#define WIFI_MHI_COMMAND_CTX_OFFSET    ((UINT32)0x3000u)
#define WIFI_MHI_RINGS_OFFSET          ((UINT32)0x4000u)
#define WIFI_MHI_CHANNEL_CFG           ((UINT32)0x00u)
#define WIFI_MHI_CHANNEL_TYPE          ((UINT32)0x08u)
#define WIFI_MHI_CHANNEL_ER_INDEX      ((UINT32)0x0Cu)
#define WIFI_MHI_CHAN_STATE_DISABLED   ((UINT32)0u)
#define WIFI_MHI_CHAN_BURST_DISABLE    ((UINT32)1u)
#define WIFI_MHI_CHAN_TYPE_OUTBOUND    ((UINT32)2u)
#define WIFI_MHI_CHAN_TYPE_INBOUND     ((UINT32)3u)
#define WIFI_MHI_IPC_OUT_CHANNEL       ((UINT32)20u)
#define WIFI_MHI_IPC_IN_CHANNEL        ((UINT32)21u)
#define WIFI_MHI_IPC_EVENT_RING        ((UINT32)1u)

/* ============================================================================================
 * 8. Firmware image geometry (runtime image/peach/amss20.bin; never stored in the repo)
 * ============================================================================================ */

#define WIFI_FW_NAME                "image/peach/amss20.bin"
#define WIFI_FW_SBL_BYTES           ((UINT32)(512u * 1024u))
#define WIFI_FW_SEGMENT_BYTES       ((UINT32)(512u * 1024u))
#define WIFI_FW_MAX_BYTES           ((UINT32)(32u * 1024u * 1024u))
#define WIFI_FW_MIN_BYTES           ((UINT32)64u)
#define WIFI_FW_ELF_MAGIC_BYTES     ((UINT32)4u)
#define WIFI_FW_BHI_MSI_VECTOR      ((UINT32)0u)
#define WIFI_FW_BHI_SEQ_DEFAULT     ((UINT32)1u)
#define WIFI_FW_VERIFY_CHUNK        ((UINT32)256u)
#define WIFI_MHI_BOOT_TIMEOUT_MS    ((UINT32)3000u)

/* ============================================================================================
 * 9. QMI / CE / WMI link-model limits (model-level message envelope, not a firmware protocol)
 * ============================================================================================ */

#define WIFI_LINK_SSID_MAX          ((UINT32)32u)
#define WIFI_LINK_SCAN_MAX          ((UINT32)16u)
#define WIFI_LINK_MSG_MAX           ((UINT32)1024u)
#define WIFI_LINK_RING_ELEMENTS     ((UINT32)16u)
#define WIFI_LINK_SCAN_TIMEOUT_MS   ((UINT32)4000u)
#define WIFI_LINK_ASSOC_TIMEOUT_MS  ((UINT32)8000u)
#define WIFI_LINK_BAND_2G           ((UINT32)1u << 0)
#define WIFI_LINK_BAND_5G           ((UINT32)1u << 1)
#define WIFI_LINK_BAND_ALL          ((UINT32)(WIFI_LINK_BAND_2G | WIFI_LINK_BAND_5G))

#endif /* WIFI_HARDWARE_H */
