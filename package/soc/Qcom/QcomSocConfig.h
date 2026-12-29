/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomSocConfig.h — Qualcomm SM8750 ("Sun v2" / "Pakala", Xiaomi Pad 8 Pro / "piano")
 * Layer-1 single source of truth for on-SoC physical memory geometry and GICv3 SPIs.
 *
 * Every physical base and window length below was verified against the piano
 * OS4.0.5.0.XPYCNXM_17.0 firmware DTB + DTBO (upstream projects, regulator names and
 * downstream SM8750 knowledge only informed register offsets *inside* these windows,
 * which are documented next to the owning IP header).
 *
 * Rules:
 *   - Depends ONLY on core/Common/types.h. C11 and C++11..20 freestanding safe.
 *   - No board wiring (which PMIC sits on which SPMI bus, GPIO assignments, PAS
 *     firmware paths) lives here. Those belong to Board / driver layers.
 *   - Zero runtime state, zero static constructors, zero IOKit/XNU headers.
 *   - Never add a base address without a firmware citation; unverified values are
 *     marked "TBD-LIGHTUP" and kept out of the verified constants.
 */
#pragma once
#ifndef QCOM_SOC_CONFIG_H
#define QCOM_SOC_CONFIG_H

#include "types.h"

/* ============================================================================================
 * 0. Identity and shared conventions
 * ============================================================================================ */
#define QCOM_SOC_NAME                       "SM8750"
#define QCOM_SOC_MARKETING_NAME             "Sun v2"
#define QCOM_SOC_PLATFORM_NAME              "Pakala"
#define QCOM_SOC_FIRMWARE_TAG               "OS4.0.5.0.XPYCNXM_17.0"

/* GICv3: ARM SPI n arrives as INTID (32 + n). */
#define QCOM_SOC_GIC_SPI_BASE               ((UINT32)32u)
#define QCOM_SOC_SPI_TO_INTID(spi)          ((UINT32)(spi) + QCOM_SOC_GIC_SPI_BASE)

/* Shared negative errno-style results (all Layer-1 modules use these spellings). */
#define QCOM_OK                             0
#define QCOM_ERR_IO                         (-5)
#define QCOM_ERR_NODEV                      (-19)
#define QCOM_ERR_ARG                        (-22)
#define QCOM_ERR_RANGE                      (-34)
#define QCOM_ERR_TIMEOUT                    (-110)
#define QCOM_ERR_BUSY                       (-16)
#define QCOM_ERR_PERM                       (-13)
#define QCOM_ERR_UNSUPPORTED                (-95)
#define QCOM_ERR_PROTOCOL                   (-71)
#define QCOM_ERR_STATE                      (-22)

/* --------------------------------------------------------------------------------------------
 * Shared register-access backend.
 *
 * Every IP module reaches hardware only through callbacks: the host tests bind a fake
 * register file and the kernel/loader binds an uncached MMIO window. No module owns a
 * mapping primitive or a global lock; serialisation of shared controllers belongs to the
 * caller (the one authority that owns the mapping). "offset" is a byte offset inside the
 * window the callbacks were bound to.
 * ------------------------------------------------------------------------------------------ */
typedef struct QcomRegIo {
    VOID    *ctx;
    UINT32  (*rd32)(VOID *ctx, UINT32 offset);
    VOID    (*wr32)(VOID *ctx, UINT32 offset, UINT32 value);
    VOID    (*udelay)(VOID *ctx, UINT32 microseconds); /* optional; NULL spins without delay */
} QcomRegIo;

static inline BOOL qcomRegIoValid(const QcomRegIo *io)
{
    return (io != 0 && io->rd32 != 0 && io->wr32 != 0) ? (BOOL)1 : (BOOL)0;
}

/* ============================================================================================
 * 1. GICv3 distributor and redistributor
 *    FDT: interrupt-controller@16000000 (gic-v3), redistributor stride 0x40000 per CPU.
 * ============================================================================================ */
#define QCOM_SOC_GIC_DIST_BASE              0x16000000ULL
#define QCOM_SOC_GIC_DIST_SIZE              ((UINT32)0x00010000u)
#define QCOM_SOC_GIC_REDIST_BASE            0x16080000ULL
#define QCOM_SOC_GIC_REDIST_SIZE            ((UINT32)0x00200000u)
#define QCOM_SOC_GIC_REDIST_STRIDE          ((UINT32)0x00040000u)
#define QCOM_SOC_GIC_REDIST_CPUS            ((UINT32)8u)

/* ============================================================================================
 * 2. Clock controllers
 *    FDT: clock-controller@100000 / @af00000 / @3d90000 / @aaf0000 / @f204008 (tcsrcc).
 * ============================================================================================ */
#define QCOM_SOC_GCC_BASE                   0x00100000ULL
#define QCOM_SOC_GCC_SIZE                   ((UINT32)0x001F4200u)
#define QCOM_SOC_DISPCC_BASE                0x0AF00000ULL
#define QCOM_SOC_DISPCC_SIZE                ((UINT32)0x00020000u)
#define QCOM_SOC_DISPCC_MX_BASE             0x0AF02000ULL   /* inside DISPCC; MX macro/gdsc slice */
#define QCOM_SOC_GPUCC_BASE                 0x03D90000ULL
#define QCOM_SOC_GPUCC_SIZE                 ((UINT32)0x00009800u)
#define QCOM_SOC_VIDEOCC_BASE               0x0AAF0000ULL
#define QCOM_SOC_VIDEOCC_SIZE               ((UINT32)0x00010000u)
#define QCOM_SOC_TCSRCC_BASE                0x0F204008ULL
#define QCOM_SOC_TCSRCC_SIZE                ((UINT32)0x00003004u)

/* ============================================================================================
 * 3. TLMM pin controllers
 *    FDT: pinctrl@f000000 (0x202000 bytes, GIC SPI 0xD0 = 208) and lpi-tlmm@7760000.
 *    LPI_TLMM window length is not part of this firmware dump: 0x10000 is a TBD-LIGHTUP
 *    reservation for 32 pads at 0x1000 stride.
 * ============================================================================================ */
#define QCOM_SOC_TLMM_BASE                  0x0F000000ULL
#define QCOM_SOC_TLMM_SIZE                  ((UINT32)0x00202000u)
#define QCOM_SOC_TLMM_GPIO_STRIDE           ((UINT32)0x00001000u)
#define QCOM_SOC_TLMM_GPIO_COUNT            ((UINT32)0x00000202u) /* window-derived upper bound */
#define QCOM_SOC_TLMM_GIC_SPI               ((UINT32)0x000000D0u) /* 208 */
#define QCOM_SOC_TLMM_GIC_INTID             QCOM_SOC_SPI_TO_INTID(QCOM_SOC_TLMM_GIC_SPI)

#define QCOM_SOC_LPI_TLMM_BASE              0x07760000ULL
#define QCOM_SOC_LPI_TLMM_SIZE              ((UINT32)0x00010000u) /* TBD-LIGHTUP */
#define QCOM_SOC_LPI_TLMM_GPIO_STRIDE       ((UINT32)0x00001000u)
#define QCOM_SOC_LPI_TLMM_GPIO_COUNT        ((UINT32)32u)         /* TBD-LIGHTUP */

/* ============================================================================================
 * 4. QUPv3 wrappers and GENI serial engines
 *    qupv3_0_i2c_hub: wrap@9c0000 + SE0..9 @980000 + i*0x4000, SPIs 0x1D0+i.
 *    QUP1: wrap@ac0000 + SE0..7 @a80000 + i*0x4000.
 *    QUP2: wrap@8c0000 + SE8..15 @880000 + (i-8)*0x4000.
 * ============================================================================================ */
#define QCOM_SOC_QUP_SE_STRIDE              0x00004000ULL
#define QCOM_SOC_QUP_SE_SIZE                ((UINT32)0x00004000u)
#define QCOM_SOC_QUP_WRAP_SIZE              ((UINT32)0x00002000u)

#define QCOM_SOC_QUP_HUB_WRAP_BASE          0x009C0000ULL
#define QCOM_SOC_QUP_HUB_SE0_BASE           0x00980000ULL
#define QCOM_SOC_QUP_HUB_SE_COUNT           ((UINT32)10u)
#define QCOM_SOC_QUP_HUB_SE_BASE(i)         (QCOM_SOC_QUP_HUB_SE0_BASE + (UINT64)(i) * QCOM_SOC_QUP_SE_STRIDE)
#define QCOM_SOC_QUP_HUB_SE_SPI_BASE        ((UINT32)0x000001D0u)
#define QCOM_SOC_QUP_HUB_SE_SPI(i)          (QCOM_SOC_QUP_HUB_SE_SPI_BASE + (UINT32)(i))

#define QCOM_SOC_QUP1_WRAP_BASE             0x00AC0000ULL
#define QCOM_SOC_QUP1_SE0_BASE              0x00A80000ULL
#define QCOM_SOC_QUP1_SE_COUNT              ((UINT32)8u)
#define QCOM_SOC_QUP1_SE_BASE(i)            (QCOM_SOC_QUP1_SE0_BASE + (UINT64)(i) * QCOM_SOC_QUP_SE_STRIDE)

#define QCOM_SOC_QUP2_WRAP_BASE             0x008C0000ULL
#define QCOM_SOC_QUP2_SE0_BASE              0x00880000ULL
#define QCOM_SOC_QUP2_SE_FIRST              8u
#define QCOM_SOC_QUP2_SE_LAST               15u
/* i is the global SE number 8..15; address advances from SE8 @ 0x00880000. */
#define QCOM_SOC_QUP2_SE_BASE(i)            (QCOM_SOC_QUP2_SE0_BASE + (UINT64)((i) - QCOM_SOC_QUP2_SE_FIRST) * QCOM_SOC_QUP_SE_STRIDE)

/* ============================================================================================
 * 5. RPMh / AOSS / IMEM / PDC
 *    apps_rsc@16500000 DRV-0/1/2 (SPI 3/4/5); DRV-2 TCS block +0xD00, stride 0x2A0.
 *    cmd-db@81c60000 (0x20000), aoss_qmp@c300000 (0x400), imem@14680000 (0x1000).
 * ============================================================================================ */
#define QCOM_SOC_APPS_RSC_DRV0_BASE         0x16500000ULL
#define QCOM_SOC_APPS_RSC_DRV1_BASE         0x16510000ULL
#define QCOM_SOC_APPS_RSC_DRV2_BASE         0x16520000ULL
#define QCOM_SOC_APPS_RSC_DRV_SIZE          ((UINT32)0x00010000u)
#define QCOM_SOC_APPS_RSC_DRV0_SPI          ((UINT32)3u)
#define QCOM_SOC_APPS_RSC_DRV1_SPI          ((UINT32)4u)
#define QCOM_SOC_APPS_RSC_DRV2_SPI          ((UINT32)5u)
#define QCOM_SOC_APPS_RSC_TCS_OFFSET        ((UINT32)0x00000D00u)
#define QCOM_SOC_APPS_RSC_TCS_DISTANCE      ((UINT32)0x000002A0u)
/* DRV-2 declares Active TCS 0..2 in the SM8750 DT (TCS block 0xD00..0x10E0). */
#define QCOM_SOC_APPS_RSC_ACTIVE_TCS        ((UINT32)3u)

#define QCOM_SOC_CMD_DB_BASE                0x81C60000ULL
#define QCOM_SOC_CMD_DB_SIZE                ((UINT32)0x00020000u)
#define QCOM_SOC_AOSS_QMP_BASE              0x0C300000ULL
#define QCOM_SOC_AOSS_QMP_SIZE              ((UINT32)0x00000400u)
#define QCOM_SOC_PCIE_PDC_BASE              0x0B360000ULL
#define QCOM_SOC_PCIE_PDC_SIZE              ((UINT32)0x00010000u)

#define QCOM_SOC_IMEM_BASE                  0x14680000ULL
#define QCOM_SOC_IMEM_SIZE                  ((UINT32)0x00001000u)
#define QCOM_SOC_IMEM_MEM_DUMP_TABLE_OFF    0x00000010u
#define QCOM_SOC_IMEM_DLOAD_TYPE_OFF        0x0000001Cu
#define QCOM_SOC_IMEM_DIAG_DLOAD_OFF        0x000000C8u
#define QCOM_SOC_IMEM_RESTART_REASON_OFF    0x0000065Cu
#define QCOM_SOC_IMEM_BOOT_STATS_OFF        0x000006B0u
#define QCOM_SOC_IMEM_KASLR_OFFSET_OFF      0x000006D0u
#define QCOM_SOC_IMEM_PIL_DISABLE_TO_OFF    0x000006DCu
#define QCOM_SOC_IMEM_PIL_RELOC_INFO_OFF    0x0000094Cu

/* ============================================================================================
 * 6. SPMI PMIC Arbiter v7 (two buses, EE 0 = AP)
 *    SPMI0: CNFG 0xc42d000, INTR 0xc4c0000.  SPMI1: CNFG 0xc432000, INTR 0xc4d0000.
 *    CORE (0xc400000, 0x3000), CHNLS (0xc500000, 0x400000) and OBSRVR (0xc440000,
 *    0x80000) are shared by both buses.
 * ============================================================================================ */
#define QCOM_SOC_SPMI_CORE_BASE             0x0C400000ULL
#define QCOM_SOC_SPMI_CORE_SIZE             ((UINT32)0x00003000u)
#define QCOM_SOC_SPMI_CHNLS_BASE            0x0C500000ULL
#define QCOM_SOC_SPMI_CHNLS_SIZE            ((UINT32)0x00400000u)
#define QCOM_SOC_SPMI_OBSRVR_BASE           0x0C440000ULL
#define QCOM_SOC_SPMI_OBSRVR_SIZE           ((UINT32)0x00080000u)
#define QCOM_SOC_SPMI0_CNFG_BASE            0x0C42D000ULL
#define QCOM_SOC_SPMI1_CNFG_BASE            0x0C432000ULL
#define QCOM_SOC_SPMI_CNFG_SIZE             ((UINT32)0x00004000u)
#define QCOM_SOC_SPMI0_INTR_BASE            0x0C4C0000ULL
#define QCOM_SOC_SPMI1_INTR_BASE            0x0C4D0000ULL
#define QCOM_SOC_SPMI_INTR_SIZE             ((UINT32)0x00010000u)
#define QCOM_SOC_SPMI_BUS_COUNT             ((UINT32)2u)

static inline UINT64 QcomSocSpmiCnfgBase(UINT32 bus)
{
    return (bus == 0u) ? QCOM_SOC_SPMI0_CNFG_BASE : QCOM_SOC_SPMI1_CNFG_BASE;
}
static inline UINT64 QcomSocSpmiIntrBase(UINT32 bus)
{
    return (bus == 0u) ? QCOM_SOC_SPMI0_INTR_BASE : QCOM_SOC_SPMI1_INTR_BASE;
}

/* ============================================================================================
 * 7. IPC: IPCC, TCSR hardware mutex, SMEM
 * ============================================================================================ */
#define QCOM_SOC_IPCC_BASE                  0x00406000ULL
#define QCOM_SOC_IPCC_SIZE                  ((UINT32)0x00001000u)
#define QCOM_SOC_IPCC_GIC_SPI               ((UINT32)0x000000E5u) /* 229 */
#define QCOM_SOC_IPCC_GIC_INTID             QCOM_SOC_SPI_TO_INTID(QCOM_SOC_IPCC_GIC_SPI)
#define QCOM_SOC_TCSR_BASE                  0x01FC0000ULL   /* syscon@1fc0000, 0x30000 */

#define QCOM_SOC_TCSR_MUTEX_BASE            0x01F40000ULL
#define QCOM_SOC_TCSR_MUTEX_SIZE            ((UINT32)0x00020000u)
#define QCOM_SOC_TCSR_MUTEX_STRIDE          ((UINT32)0x00001000u)
#define QCOM_SOC_TCSR_SMEM_MUTEX            3u

#define QCOM_SOC_SMEM_BASE                  0x81D00000ULL
#define QCOM_SOC_SMEM_SIZE                  ((UINT32)0x00200000u)

/* ============================================================================================
 * 8. SMMU: Apps SMMU (SMMU-500 compatible, "qcom,sm8750-smmu-500") and KGSL SMMU
 * ============================================================================================ */
#define QCOM_SOC_APPS_SMMU_BASE             0x15000000ULL
#define QCOM_SOC_APPS_SMMU_SIZE             ((UINT32)0x00100000u)
#define QCOM_SOC_KGSL_SMMU_BASE             0x03DA0000ULL
#define QCOM_SOC_KGSL_SMMU_SIZE             ((UINT32)0x00040000u) /* sm8750.dtsi gpu_smmu reg */

/* ============================================================================================
 * 9. TSENS v2: four controllers, TM (0x1FF) and SROT (0x1FF) each.
 *    TM   bases 0xc228000/0xc229000/0xc22a000/0xc22b000, SPIs 0x303..0x306.
 *    SROT bases 0xc222000/0xc223000/0xc224000/0xc225000, SPIs 0x1e4..0x1e7.
 * ============================================================================================ */
#define QCOM_SOC_TSENS_COUNT                ((UINT32)4u)
#define QCOM_SOC_TSENS_WINDOW_SIZE          ((UINT32)0x000001FFu)
#define QCOM_SOC_TSENS0_TM_BASE             0x0C228000ULL
#define QCOM_SOC_TSENS1_TM_BASE             0x0C229000ULL
#define QCOM_SOC_TSENS2_TM_BASE             0x0C22A000ULL
#define QCOM_SOC_TSENS3_TM_BASE             0x0C22B000ULL
#define QCOM_SOC_TSENS0_SROT_BASE           0x0C222000ULL
#define QCOM_SOC_TSENS1_SROT_BASE           0x0C223000ULL
#define QCOM_SOC_TSENS2_SROT_BASE           0x0C224000ULL
#define QCOM_SOC_TSENS3_SROT_BASE           0x0C225000ULL
#define QCOM_SOC_TSENS_TM_BASE(i)           (QCOM_SOC_TSENS0_TM_BASE + (UINT64)(i) * 0x1000ULL)
#define QCOM_SOC_TSENS_SROT_BASE(i)         (QCOM_SOC_TSENS0_SROT_BASE + (UINT64)(i) * 0x1000ULL)
#define QCOM_SOC_TSENS_TM_SPI_BASE          ((UINT32)0x00000303u)
#define QCOM_SOC_TSENS_SROT_SPI_BASE        ((UINT32)0x000001E4u)
#define QCOM_SOC_TSENS_TM_SPI(i)            (QCOM_SOC_TSENS_TM_SPI_BASE + (UINT32)(i))
#define QCOM_SOC_TSENS_SROT_SPI(i)          (QCOM_SOC_TSENS_SROT_SPI_BASE + (UINT32)(i))

/* ============================================================================================
 * 10. CPUCP SCMI shared memory
 * ============================================================================================ */
#define QCOM_SOC_SCMI_SHMEM_TX_BASE         0x17B4E000ULL
#define QCOM_SOC_SCMI_SHMEM_TX_SIZE         ((UINT32)0x00000200u)
#define QCOM_SOC_SCMI_SHMEM_RX_BASE         0x17B4E200ULL
#define QCOM_SOC_SCMI_SHMEM_RX_SIZE         ((UINT32)0x00000200u)
#define QCOM_SOC_SCMI_PROTO_PERF            0x13u
#define QCOM_SOC_SCMI_PROTO_CLK             0x14u
#define QCOM_SOC_SCMI_PROTO_QCOM            0x80u

/* CPUCP transport: cpucp@17830000 (qcom,cpucp-v2), rx @ 0x16430000 (0x4C08) and
 * tx @ 0x17830000 (0x300), GIC SPI 26; SCMI mbox channels tx 0 / rx 2 (sun.dtsi).
 * The doorbell write itself is supplied by the caller as QcomScmiIo.ring(). */
#define QCOM_SOC_CPUCP_RX_BASE              0x16430000ULL
#define QCOM_SOC_CPUCP_RX_SIZE              ((UINT32)0x00004C08u)
#define QCOM_SOC_CPUCP_TX_BASE              0x17830000ULL
#define QCOM_SOC_CPUCP_TX_SIZE              ((UINT32)0x00000300u)
#define QCOM_SOC_CPUCP_GIC_SPI              ((UINT32)26u)
#define QCOM_SOC_CPUCP_GIC_INTID            QCOM_SOC_SPI_TO_INTID(QCOM_SOC_CPUCP_GIC_SPI)
#define QCOM_SOC_SCMI_MBOX_TX_CH            0u
#define QCOM_SOC_SCMI_MBOX_RX_CH            2u

/* ============================================================================================
 * 11. UFS (UFSHCI 4.0 + QMP UFS PHY)
 * ============================================================================================ */
#define QCOM_SOC_UFS_HC_BASE                0x01D84000ULL
#define QCOM_SOC_UFS_HC_SIZE                ((UINT32)0x00003000u)
#define QCOM_SOC_UFS_PHY_BASE               0x01D80000ULL
#define QCOM_SOC_UFS_PHY_SIZE               ((UINT32)0x00004000u)

/* ============================================================================================
 * 12. USB0: DWC3 + M31 eUSB2 PHY + QMP DP combo PHY
 * ============================================================================================ */
#define QCOM_SOC_USB0_DWC3_BASE             0x0A600000ULL
#define QCOM_SOC_USB0_DWC3_SIZE             ((UINT32)0x00100000u)
#define QCOM_SOC_USB0_DWC3_CORE_ID          0x0000D93Cu  /* GSNPSID low field reported for SM8750 */
#define QCOM_SOC_USB0_DWC3_GIC_SPI          ((UINT32)0x00000085u) /* 133 */
#define QCOM_SOC_USB0_DWC3_GIC_INTID        QCOM_SOC_SPI_TO_INTID(QCOM_SOC_USB0_DWC3_GIC_SPI)
#define QCOM_SOC_USB0_EUSB2_PHY_BASE        0x088E3000ULL
#define QCOM_SOC_USB0_EUSB2_PHY_SIZE        ((UINT32)0x00001000u)
#define QCOM_SOC_USB0_QMP_DP_PHY_BASE       0x088E8000ULL
#define QCOM_SOC_USB0_QMP_DP_PHY_SIZE       ((UINT32)0x00003000u)
#define QCOM_SOC_TCSR_USB_DYN_BASE          0x01FC6000ULL
/* TCSR clock-reference slices (fixed 0x2000 / 0x3000 offsets from TCSR_USB_DYN). */
#define QCOM_SOC_TCSR_USB2_CLKREF_OFF       0x00002000u
#define QCOM_SOC_TCSR_USB3_CLKREF_OFF       0x00003000u

/* ============================================================================================
 * 13. PCIe0 root complex
 * ============================================================================================ */
#define QCOM_SOC_PCIE0_PARF_BASE            0x01C00000ULL
#define QCOM_SOC_PCIE0_PARF_SIZE            ((UINT32)0x00003000u)
#define QCOM_SOC_PCIE0_PHY_BASE             0x01C06000ULL
#define QCOM_SOC_PCIE0_PHY_SIZE             ((UINT32)0x00002000u)
#define QCOM_SOC_PCIE0_DWC_BASE             0x40000000ULL
#define QCOM_SOC_PCIE0_DWC_ID               0x0000F1D0u     /* DWC PCIe core ID field 0xF1D */
#define QCOM_SOC_PCIE0_DBI_SIZE             ((UINT32)0x00001000u)
#define QCOM_SOC_PCIE0_ELBI_BASE            0x40000F20ULL
#define QCOM_SOC_PCIE0_ELBI_SIZE            ((UINT32)0x000000A8u)
#define QCOM_SOC_PCIE0_ATU_BASE             0x40001000ULL
#define QCOM_SOC_PCIE0_ATU_SIZE             ((UINT32)0x00001000u)
#define QCOM_SOC_PCIE0_CONF_BASE            0x40100000ULL
#define QCOM_SOC_PCIE0_CONF_SIZE            ((UINT32)0x00100000u)
#define QCOM_SOC_PCIE0_SM_BASE              0x01D07000ULL
#define QCOM_SOC_PCIE0_SM_SIZE              ((UINT32)0x00007000u)
/* iATU outbound view is inside the DWC window: ELBI = DWC + 0xF20, ATU = DWC + 0x1000. */
#define QCOM_SOC_PCIE0_ELBI_OFF             0x00000F20u
#define QCOM_SOC_PCIE0_ATU_OFF              0x00001000u

/* ============================================================================================
 * 14. Multimedia, GPU, Audio, DSP subsystems
 * ============================================================================================ */
#define QCOM_SOC_MDSS_MDP_BASE              0x0AE00000ULL
#define QCOM_SOC_MDSS_MDP_SIZE              ((UINT32)0x00093800u)
#define QCOM_SOC_MDSS_MDP_GIC_SPI           ((UINT32)0x00000053u) /* 83 */
#define QCOM_SOC_MDSS_MDP_GIC_INTID         QCOM_SOC_SPI_TO_INTID(QCOM_SOC_MDSS_MDP_GIC_SPI)
#define QCOM_SOC_MDSS_VBIF_BASE             0x0AEB0000ULL
#define QCOM_SOC_MDSS_VBIF_SIZE             ((UINT32)0x00002008u)
#define QCOM_SOC_MDSS_REGDMA_BASE           0x0AF80000ULL
#define QCOM_SOC_MDSS_REGDMA_SIZE           ((UINT32)0x00007000u)
#define QCOM_SOC_MDSS_SWFUSE_BASE           0x0AF50000ULL
#define QCOM_SOC_MDSS_SWFUSE_SIZE           ((UINT32)0x00000128u)

#define QCOM_SOC_DSI0_BASE                  0x0AE94000ULL
#define QCOM_SOC_DSI0_SIZE                  ((UINT32)0x00001000u)
#define QCOM_SOC_DSI0_PHY_BASE              0x0AE95000ULL
#define QCOM_SOC_DSI0_PHY_SIZE              ((UINT32)0x00000A00u)
#define QCOM_SOC_DSI0_PLL_BASE              0x0AE95500ULL
#define QCOM_SOC_DSI0_PLL_SIZE              ((UINT32)0x00000400u)
#define QCOM_SOC_DSI1_BASE                  0x0AE96000ULL
#define QCOM_SOC_DSI1_SIZE                  ((UINT32)0x00001000u)
#define QCOM_SOC_DSI1_PHY_BASE              0x0AE97000ULL
#define QCOM_SOC_DSI1_PHY_SIZE              ((UINT32)0x00000A00u)
#define QCOM_SOC_DSI1_PLL_BASE              0x0AE97500ULL
#define QCOM_SOC_DSI1_PLL_SIZE              ((UINT32)0x00000400u)

#define QCOM_SOC_GPU_GX_BASE                0x03D00000ULL
#define QCOM_SOC_GPU_GX_SIZE                ((UINT32)0x00040000u)
#define QCOM_SOC_GPU_GX_GIC_SPI             ((UINT32)300u)
#define QCOM_SOC_GPU_GX_GIC_INTID           QCOM_SOC_SPI_TO_INTID(QCOM_SOC_GPU_GX_GIC_SPI)
#define QCOM_SOC_GPU_GMU_BASE               0x03D37000ULL
#define QCOM_SOC_GPU_GMU_SIZE               ((UINT32)0x00068000u)
#define QCOM_SOC_GPU_GMU_HFI_GIC_SPI        ((UINT32)304u)
#define QCOM_SOC_GPU_GMU_HFI_GIC_INTID      QCOM_SOC_SPI_TO_INTID(QCOM_SOC_GPU_GMU_HFI_GIC_SPI)
#define QCOM_SOC_GPU_GMU_GIC_SPI            ((UINT32)305u)
#define QCOM_SOC_GPU_GMU_GIC_INTID          QCOM_SOC_SPI_TO_INTID(QCOM_SOC_GPU_GMU_GIC_SPI)
#define QCOM_SOC_GPU_RSCC_BASE              0x03D50000ULL
#define QCOM_SOC_GPU_RSCC_SIZE              ((UINT32)0x00010000u)
#define QCOM_SOC_GPU_CX_DBGC_BASE           0x03D61000ULL
#define QCOM_SOC_GPU_CX_DBGC_SIZE           ((UINT32)0x00003000u)
#define QCOM_SOC_GPU_CX_MISC_BASE           0x03D9E000ULL
#define QCOM_SOC_GPU_CX_MISC_SIZE           ((UINT32)0x00002000u)

#define QCOM_SOC_LPASS_SWR_RX_BASE          0x06AD0000ULL
#define QCOM_SOC_LPASS_SWR_RX_GIC_SPI       ((UINT32)0x0000009Bu) /* 155 */
#define QCOM_SOC_LPASS_SWR_BT_BASE          0x06CA0000ULL
#define QCOM_SOC_LPASS_SWR_BT_GIC_SPI       ((UINT32)0x0000008Au) /* 138 */
#define QCOM_SOC_LPASS_SWR_WINDOW_SIZE      ((UINT32)0x00004000u) /* TBD-LIGHTUP reservation */

#define QCOM_SOC_ADSP_QDSP6SS_BASE          0x03000000ULL
#define QCOM_SOC_ADSP_QDSP6SS_SIZE          ((UINT32)0x00010000u)
#define QCOM_SOC_CDSP_QDSP6SS_BASE          0x32300000ULL
#define QCOM_SOC_CDSP_QDSP6SS_SIZE          ((UINT32)0x00010000u)
#define QCOM_SOC_SOCCP_BASE                 0xA3380000ULL
#define QCOM_SOC_SOCCP_SIZE                 ((UINT32)0x00010000u)
#define QCOM_SOC_SPSS_BASE                  0x01880000ULL
#define QCOM_SOC_SPSS_SIZE                  ((UINT32)0x00001000u) /* TBD-LIGHTUP */

/* ============================================================================================
 * 15. QFPROM, LLCC and RNG (shared SoC peripherals)
 *    FDT: qfprom@221c8000 (0x1000, gpu_speed_bin @0x138 bits 0..8),
 *    cache-controller@24800000 (6 x 0x200000 banks, GIC SPI 266), rng@10c3000 (0x1000).
 * ============================================================================================ */
#define QCOM_SOC_QFPROM_BASE                0x221C8000ULL
#define QCOM_SOC_QFPROM_SIZE                ((UINT32)0x00001000u)
#define QCOM_SOC_QFPROM_GPU_SPEED_BIN_OFF   0x0138u
#define QCOM_SOC_QFPROM_GPU_SPEED_BIN_BITS  9u

#define QCOM_SOC_LLCC0_BASE                 0x24800000ULL
#define QCOM_SOC_LLCC1_BASE                 0x25800000ULL
#define QCOM_SOC_LLCC2_BASE                 0x24C00000ULL
#define QCOM_SOC_LLCC3_BASE                 0x25C00000ULL
#define QCOM_SOC_LLCC_BCAST_OR_BASE         0x26800000ULL
#define QCOM_SOC_LLCC_BCAST_AND_BASE        0x26C00000ULL
#define QCOM_SOC_LLCC_BANK_SIZE             ((UINT32)0x00200000u)
#define QCOM_SOC_LLCC_GIC_SPI               ((UINT32)266u)

#define QCOM_SOC_RNG_BASE                   0x010C3000ULL
#define QCOM_SOC_RNG_SIZE                   ((UINT32)0x00001000u)

#endif /* QCOM_SOC_CONFIG_H */
