/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomIris35Regs.h — SM8750 Iris VPU 3.5 (video-codec@aa00000, qcom,sm8750-iris).
 *
 * Firmware-verified windows: IRIS @ 0x0AA00000 (0xF0000, GIC SPI 0xAE = 174 / INTID 206),
 * VIDEOCC @ 0x0AAF0000 (0x10000), GCC @ 0x00100000. The SM8750 catalog reports VPU 3.5.
 * Register regions (offsets from IRIS base; from the SM8750 video bring-up survey):
 *   VCODEC 0x00000, wrapper 0xB0000, top/TZ 0xC0000, AON 0xE0000, CPU CS 0xA0000.
 * VIDEOCC: PLL0 0x0000 (OPMODE +4, L +0x10, ALPHA +0x14), MVS0 RCG 0x8000, AHB RCG 0x8018,
 *   MVS0C GDSC 0x8034, MVS0C clk 0x804C, MVS0C freerun 0x805C, MVS0 GDSC 0x8068,
 *   MVS0 clk 0x807C, MVS0 freerun 0x808C, AHB/XO/SLEEP branches 0x80A4/0x80D4/0x80F8.
 * GDSC CFG (GDSCR + 4): bit16 POWER_UP_COMPLETE, bit15 POWER_DOWN_COMPLETE.
 * GCC video branches: 0x32004 AHB, 0x32018 AXI0, 0x32028 AXI1, 0x32038 XO.
 * OPP points (MHz): 240, 338, 420, 444, 533, 570, 630; PLL0 config L=0x25, alpha=0x8000 (720 MHz).
 */
#pragma once
#ifndef QCOM_IRIS35_REGS_H
#define QCOM_IRIS35_REGS_H

#include "types.h"
#include "../QcomSocConfig.h"

#define QCOM_IRIS35_BASE              QCOM_SOC_IRIS35_VIDC_BASE
#define QCOM_IRIS35_SIZE              QCOM_SOC_IRIS35_VIDC_SIZE
#define QCOM_IRIS35_GIC_SPI           QCOM_SOC_IRIS35_VIDC_GIC_SPI
#define QCOM_IRIS35_GIC_INTID         QCOM_SOC_IRIS35_VIDC_GIC_INTID
#define QCOM_IRIS35_VIDEOCC_BASE      QCOM_SOC_VIDEOCC_BASE
#define QCOM_IRIS35_VIDEOCC_SIZE      QCOM_SOC_VIDEOCC_SIZE
#define QCOM_IRIS35_GCC_BASE          QCOM_SOC_GCC_BASE

/* ---- IRIS registers (offsets from IRIS base) ------------------------------------------- */
#define QCOM_IRIS_VCODEC_IDLE_STATUS  0x00070u  /* +4*pipe; bit22 idle (4 VPP pipes on SM8750) */
#define QCOM_IRIS_VCODEC_IDLE_BIT22   ((UINT32)1u << 22)
#define QCOM_IRIS_AON_NOC_RESET_REQ   0x1F000u
#define QCOM_IRIS_AON_NOC_RESET_ACK   0x1F004u
#define QCOM_IRIS_CTRL_INIT           0xA0048u
#define QCOM_IRIS_CTRL_STATUS         0xA004Cu  /* bit0 init done, [7:1] error, bit8 PC_READY */
#define QCOM_IRIS_CTRL_STATUS_DONE    ((UINT32)1u << 0)
#define QCOM_IRIS_CTRL_STATUS_PC_READY ((UINT32)1u << 8)
#define QCOM_IRIS_QTBL_INFO           0xA0050u
#define QCOM_IRIS_QTBL_ADDR           0xA0054u
#define QCOM_IRIS_SCIA_CMD_ARG3       0xA0058u
#define QCOM_IRIS_SFR_ADDR            0xA005Cu
#define QCOM_IRIS_UC_REGION_ADDR      0xA0064u
#define QCOM_IRIS_UC_REGION_SIZE      0xA0068u
#define QCOM_IRIS_H2X_SOFTINT_EN      0xA0148u
#define QCOM_IRIS_CPU_IC_SOFTINT      0xA0150u
#define QCOM_IRIS_AHB_BRIDGE_SYNC_RST 0xA0160u
#define QCOM_IRIS_X2RPMH              0xA0168u  /* bit0 mask fw signal, bit1 mask core power-on */
#define QCOM_IRIS_X2RPMH_MASK_ALL     0x00000003u

#define QCOM_IRIS_WRAPPER_HW_VERSION  0xB0000u
#define QCOM_IRIS_WRAPPER_INTR_STATUS 0xB000Cu  /* bit2 A2H msg, bit3 A2H watchdog */
#define QCOM_IRIS_WRAPPER_INTR_MASK   0xB0010u
#define QCOM_IRIS_WRAPPER_A2H_CPU     ((UINT32)1u << 2)
#define QCOM_IRIS_WRAPPER_A2H_WD      ((UINT32)1u << 3)
#define QCOM_IRIS_DEBUG_BRIDGE_LPI_CTL    0xB0054u
#define QCOM_IRIS_DEBUG_BRIDGE_LPI_STATUS 0xB0058u
#define QCOM_IRIS_CPU_NOC_LPI_CTL     0xB005Cu
#define QCOM_IRIS_CPU_NOC_LPI_STATUS  0xB0060u
#define QCOM_IRIS_WRAPPER_SPARE0      0xB0078u  /* VPU 3.5 boot register: host writes 1 */
#define QCOM_IRIS_CORE_POWER_STATUS   0xB0080u  /* bit1 codec (MVS0) powered, bit0 controller */
#define QCOM_IRIS_CORE_POWER_CODEC    ((UINT32)1u << 1)
#define QCOM_IRIS_CORE_CLOCK_CONFIG   0xB0088u
#define QCOM_IRIS_TZ_CPU_STATUS       0xC0010u  /* bit0 firmware CPU in WFI */
#define QCOM_IRIS_TZ_AXI_CLOCK_CONFIG 0xC0014u
#define QCOM_IRIS_TZ_QNS4PDX_FIFO_RST 0xC0018u
#define QCOM_IRIS_AON_NOC_LPI_CTL     0xE0000u
#define QCOM_IRIS_AON_NOC_LPI_STATUS  0xE0004u
#define QCOM_IRIS_AON_NOC_CORE_SW_RST 0xE0018u
#define QCOM_IRIS_AON_NOC_CORE_CLK_CTL 0xE0020u
#define QCOM_IRIS_AON_SPARE           0xE0028u
#define QCOM_IRIS_AON_VIDEOCTL_LPI_CTL 0xE002Cu
#define QCOM_IRIS_AON_VIDEOCTL_LPI_STATUS 0xE0030u

/* ---- VIDEOCC registers (offsets from VIDEOCC base) ------------------------------------- */
#define QCOM_VIDEOCC_PLL0             0x0000u
#define QCOM_VIDEOCC_PLL0_OPMODE      0x0004u
#define QCOM_VIDEOCC_PLL0_STATE       0x0008u
#define QCOM_VIDEOCC_PLL0_L           0x0010u
#define QCOM_VIDEOCC_PLL0_ALPHA       0x0014u
#define QCOM_VIDEOCC_PLL0_L_CONFIG    0x00000025u   /* 19.2 MHz x (37 + 0.5) = 720 MHz */
#define QCOM_VIDEOCC_PLL0_ALPHA_CONFIG 0x00008000u
#define QCOM_VIDEOCC_PLL_MODE_LOCK    ((UINT32)1u << 31)
#define QCOM_VIDEOCC_PLL_MODE_RESETN  ((UINT32)1u << 2)
#define QCOM_VIDEOCC_PLL_MODE_OUTCTRL ((UINT32)1u << 0)
#define QCOM_VIDEOCC_PLL_MODE_PCAL_NOT_DONE ((UINT32)1u << 8)

#define QCOM_VIDEOCC_MVS0_RCG         0x8000u
#define QCOM_VIDEOCC_AHB_RCG          0x8018u
#define QCOM_VIDEOCC_MVS0C_GDSC       0x8034u
#define QCOM_VIDEOCC_MVS0C_CLK        0x804Cu
#define QCOM_VIDEOCC_MVS0C_FREERUN    0x805Cu
#define QCOM_VIDEOCC_MVS0C_DIV2       0x8060u
#define QCOM_VIDEOCC_MVS0_GDSC        0x8068u
#define QCOM_VIDEOCC_MVS0_CLK         0x807Cu
#define QCOM_VIDEOCC_MVS0_FREERUN     0x808Cu
#define QCOM_VIDEOCC_MVS0_FREERUN_MEM 0x8090u
#define QCOM_VIDEOCC_MVS0_DIV         0x809Cu
#define QCOM_VIDEOCC_AHB_CLK          0x80A4u
#define QCOM_VIDEOCC_XO_CLK           0x80D4u
#define QCOM_VIDEOCC_SLEEP_CLK        0x80F8u
#define QCOM_VIDEOCC_MVS0_SHIFT       0x80D8u
#define QCOM_VIDEOCC_MVS0C_SHIFT      0x80DCu

#define QCOM_GDSC_SW_COLLAPSE         ((UINT32)1u << 0)
#define QCOM_GDSC_HW_CONTROL          ((UINT32)1u << 1)
#define QCOM_GDSC_RETAIN_FF           ((UINT32)1u << 11)
#define QCOM_GDSC_CFG_OFF             0x0004u
#define QCOM_GDSC_CFG_UP              ((UINT32)1u << 16)
#define QCOM_GDSC_CFG_DOWN            ((UINT32)1u << 15)

#endif /* QCOM_IRIS35_REGS_H */
