/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomPcieRc.h — SM8750 PCIe0 root complex: PARF, QMP Gen3x2 PHY (v7 layout), DBI,
 * iATU outbound windows, ELBI and the BDF-to-SID hash.
 *
 * Firmware-verified windows: PARF 0x01C00000 (0x3000), PHY 0x01C06000 (0x2000),
 * DWC core 0x40000000 (DBI for 0x1000, ELBI at 0x40000F20 size 0xA8, iATU at 0x40001000),
 * config 0x40100000 (0x100000), PCIE_SM 0x01D07000 (0x7000). The DWC core id field is 0xF1D.
 * PARF: SYS_CTRL 0x00, PM_CTRL 0x20, PHY_CTRL 0x40 (bit0 test power-down), LTSSM 0x1B0
 *   (bit8 enable, state [5:0]; L0 = 0x11), INT_ALL_STATUS 0x224, INT_ALL_MASK 0x22C,
 *   STATUS 0x230, DBI_BASE 0x350, SLV_SPACE 0x358, ATU_BASE 0x634, DEVICE_TYPE 0x1000
 *   (4 = root complex), BDF_TO_SID_CFG 0x2C00 (bit0 bypass), BDF_TO_SID_TABLE 0x2000.
 * PHY v7 layout: serdes 0x0, PCS 0x400 (SW_RESET +0, STATUS1 +0x14 bit6 PHYSTATUS busy,
 *   POWER_DOWN +0x40 = 3 powered, START +0x44 = 3 started), PCS misc 0x800, TX 0x1000,
 *   RX 0x1200, TX2 0x1800, RX2 0x1A00. The vendor SERDES/PLL tables are TBD-LIGHTUP.
 * DBI: ID 0x00, COMMAND 0x04, MEM_BASE_LIMIT 0x20, PORT_DEBUG0 0x728, PORT_DEBUG1 0x72C
 *   (LINK_UP bit4). iATU outbound: region stride 0x200, CTRL1(type) +0, CTRL2(enable b31) +4,
 *   BASE_LO +8, BASE_HI +0xC, LIMIT +0x10, TARGET_LO +0x14, TARGET_HI +0x18, UPPER_LIMIT +0x20.
 *   Type MEM = 0, CFG0 = 4.
 */
#pragma once
#ifndef QCOM_PCIE_RC_H
#define QCOM_PCIE_RC_H

#include "types.h"
#include "../QcomSocConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum QcomPcieWindow {
    QCOM_PCIE_WIN_PARF = 0,
    QCOM_PCIE_WIN_PHY = 1,
    QCOM_PCIE_WIN_DBI = 2,
    QCOM_PCIE_WIN_ATU = 3,
    QCOM_PCIE_WIN_ELBI = 4,
    QCOM_PCIE_WIN_COUNT = 5
} QcomPcieWindow;

typedef struct QcomPcieIo {
    VOID *ctx;
    UINT32 (*rd32)(VOID *ctx, UINT32 window, UINT32 offset);
    VOID   (*wr32)(VOID *ctx, UINT32 window, UINT32 offset, UINT32 value);
    VOID   (*udelay)(VOID *ctx, UINT32 microseconds);
} QcomPcieIo;

#define QCOM_PCIE_PARF_SYS_CTRL       0x0000u
#define QCOM_PCIE_PARF_PM_CTRL        0x0020u
#define QCOM_PCIE_PARF_PHY_CTRL       0x0040u
#define QCOM_PCIE_PARF_LTSSM          0x01B0u
#define QCOM_PCIE_PARF_INT_ALL_STATUS 0x0224u
#define QCOM_PCIE_PARF_INT_ALL_MASK   0x022Cu
#define QCOM_PCIE_PARF_STATUS         0x0230u
#define QCOM_PCIE_PARF_DBI_BASE       0x0350u
#define QCOM_PCIE_PARF_SLV_SPACE      0x0358u
#define QCOM_PCIE_PARF_ATU_BASE       0x0634u
#define QCOM_PCIE_PARF_DEVICE_TYPE    0x1000u
#define QCOM_PCIE_PARF_DEVICE_TYPE_RC 4u
#define QCOM_PCIE_PARF_LTSSM_ENABLE   ((UINT32)1u << 8)
#define QCOM_PCIE_PARF_LTSSM_MASK     0x3Fu
#define QCOM_PCIE_PARF_LTSSM_L0       0x11u
#define QCOM_PCIE_PARF_BDF_TO_SID_CFG 0x2C00u
#define QCOM_PCIE_PARF_BDF_TO_SID_TABLE 0x2000u
#define QCOM_PCIE_PARF_BDF_TO_SID_BYPASS ((UINT32)1u << 0)
#define QCOM_PCIE_PARF_INT_LINK_DOWN  ((UINT32)1u << 1)

#define QCOM_PCIE_PHY_PCS             0x0400u
#define QCOM_PCIE_PHY_PCS_SW_RESET    0x0400u
#define QCOM_PCIE_PHY_PCS_STATUS1     0x0414u
#define QCOM_PCIE_PHY_PCS_POWER_DOWN  0x0440u
#define QCOM_PCIE_PHY_PCS_START       0x0444u
#define QCOM_PCIE_PHY_PCS_PHYSTATUS   ((UINT32)1u << 6)

#define QCOM_PCIE_DBI_ID              0x0000u
#define QCOM_PCIE_DBI_COMMAND         0x0004u
#define QCOM_PCIE_DBI_MEM_BASE_LIMIT  0x0020u
#define QCOM_PCIE_DBI_PORT_DEBUG0     0x0728u
#define QCOM_PCIE_DBI_PORT_DEBUG1     0x072Cu
#define QCOM_PCIE_DBI_PORT_DEBUG1_LINK_UP ((UINT32)1u << 4)
#define QCOM_PCIE_DBI_COMMAND_MEMORY  ((UINT32)1u << 1)
#define QCOM_PCIE_DBI_COMMAND_MASTER  ((UINT32)1u << 2)

#define QCOM_PCIE_ATU_REGION_STRIDE   0x0200u
#define QCOM_PCIE_ATU_MAX_REGIONS     16u
#define QCOM_PCIE_ATU_CTRL1           0x0000u
#define QCOM_PCIE_ATU_CTRL2           0x0004u
#define QCOM_PCIE_ATU_BASE_LO         0x0008u
#define QCOM_PCIE_ATU_BASE_HI         0x000Cu
#define QCOM_PCIE_ATU_LIMIT           0x0010u
#define QCOM_PCIE_ATU_TARGET_LO       0x0014u
#define QCOM_PCIE_ATU_TARGET_HI       0x0018u
#define QCOM_PCIE_ATU_UPPER_LIMIT     0x0020u
#define QCOM_PCIE_ATU_CTRL2_ENABLE    ((UINT32)1u << 31)
#define QCOM_PCIE_ATU_TYPE_MEM        0u
#define QCOM_PCIE_ATU_TYPE_CFG0       4u

#define QCOM_PCIE_ELBI_SYS_CTRL_OFF   0x0004u
#define QCOM_PCIE_ELBI_PME_TURN_OFF   ((UINT32)1u << 4)

typedef struct QcomPcieInfo {
    UINT32 deviceType;
    UINT32 dbiId;
    UINT32 ltssm;
    UINT32 portDebug0;
    UINT32 portDebug1;
    UINT32 pcsStatus1;
    BOOL   linkUp;
} QcomPcieInfo;

INT32 qcomPcieProbe(const QcomPcieIo *io, QcomPcieInfo *out);

/* QMP PHY (v7 PCS) power/start sequence + PHYSTATUS clear wait. */
INT32 qcomPciePhyInit(const QcomPcieIo *io, UINT32 timeoutUs, UINT32 pollUs);

/* Enables PARF LTSSM (bit8) and waits until LTSSM state == L0 or PORT_DEBUG1.LINK_UP. */
INT32 qcomPcieWaitLink(const QcomPcieIo *io, UINT32 timeoutUs, UINT32 pollUs,
                       QcomPcieInfo *out);

/* Programs one unrolled outbound iATU region (disable, base/limit/target, enable). */
INT32 qcomPcieIatuProgram(const QcomPcieIo *io, UINT32 index, UINT32 type,
                          UINT64 cpuBase, UINT32 cpuSize, UINT64 pciTarget);

/* BDF-to-SID bypass control and CRC-8 hash (poly 0x07, MSB-first, high byte then low). */
INT32 qcomPcieBdfSidBypass(const QcomPcieIo *io, BOOL bypass);
UINT32 qcomPcieBdfSidHash(UINT16 requesterId);

/* ELBI PME_Turn_Off and wait for L2.Idle / link down (suspend handshake). */
INT32 qcomPciePmeTurnOff(const QcomPcieIo *io, UINT32 timeoutUs, UINT32 pollUs);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_PCIE_RC_H */
