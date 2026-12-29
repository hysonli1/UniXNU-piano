/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomDpuRegs.h — SM8750 ("Sun") MDSS / DPU / Dual-DSI / DSI-PHY register map.
 *
 * Firmware-verified windows (OS4.0.5.0.XPYCNXM DTB/DTBO):
 *   MDP (MDSS top + DPU) 0x0AE00000 (0x93800, SPI 0x53=83); VBIF 0x0AEB0000; REGDMA 0x0AF80000;
 *   SWFUSE 0x0AF50000; DSI0 0x0AE94000 / PHY 0x0AE95000 / PLL 0x0AE95500;
 *   DSI1 0x0AE96000 / PHY 0x0AE97000 / PLL 0x0AE97500.
 * The SM8750 DPU catalog reports core 12.0. Offsets below are the piano SM8750 display-capture
 * values (they differ from older DPU 9.2 maps: CTL base 0x15000, INTF base 0x34000,
 * TOP at +0x004, no CTL_LAYER blend words on core >= 12).
 *   TOP:   INTR_EN 0x010, INTR_STATUS 0x014, INTR_CLEAR 0x018, SPLIT_EN 0x2f4
 *   pipes: VIG0 0x04000, VIG1 0x06000, VIG2 0x08000, VIG3 0x0A000, DMA0..5 0x24000..0x2E000
 *          SRC_SIZE 0x00, SRC_XY 0x08, SRC0_ADDR 0x14, SRC_YSTRIDE0 0x24
 *   CTL0..5 at 0x15000 + 0x1000*n: TOP 0x014, FLUSH 0x018, START 0x01C, SW_RESET 0x030,
 *          INTF_ACTIVE 0x0F4, INTF_FLUSH 0x110, PIPE_ACTIVE 0x12C, INTF_MASTER 0x134, DSPP0_FLUSH 0x13C
 *   INTF0..3 at 0x34000 + 0x1000*n: EN 0x000, HSYNC_CTL 0x008, VSYNC_PERIOD 0x00C,
 *          CONFIG 0x004, PANEL_FORMAT 0x090, COUNT_EN 0x0A8, FRAME_COUNT 0x0AC, LINE_COUNT 0x0B0,
 *          MUX 0x25C, STATUS 0x26C, INTR_EN/STATUS 0x1C0/0x1C4
 *   DSI:   HW_VERSION 0x000, CTRL 0x004, VID_CFG0 0x010, ACTIVE_H 0x024, ACTIVE_V 0x028,
 *          TOTAL 0x02C, LANE_CTRL 0x0AC, CLK_CTRL 0x114?, SW_RESET 0x118, CMD_DMA_CTRL 0x03C
 *   DSI PHY (7 nm v7.2): CLK_CFG0 0x010, PHY_STATUS 0x140 (bit0 REFGEN ready), DIG_TOP_RESET 0x128
 */
#pragma once
#ifndef QCOM_DPU_REGS_H
#define QCOM_DPU_REGS_H

#include "types.h"
#include "../QcomSocConfig.h"

#define QCOM_DPU_MDSS_MDP_BASE        QCOM_SOC_MDSS_MDP_BASE
#define QCOM_DPU_MDSS_MDP_SIZE        QCOM_SOC_MDSS_MDP_SIZE

/* ---- DPU TOP (offsets from MDP base) ---------------------------------------------------- */
#define QCOM_DPU_TOP_INTF_SEL         0x0004u
#define QCOM_DPU_TOP_INTR_EN          0x0010u
#define QCOM_DPU_TOP_INTR_STATUS      0x0014u
#define QCOM_DPU_TOP_INTR_CLEAR       0x0018u
#define QCOM_DPU_TOP_SPLIT_EN         0x02F4u
#define QCOM_DPU_TOP_DANGER           0x0360u
#define QCOM_DPU_TOP_SAFE             0x0364u

/* TOP0 interrupt bits: INTF0 underrun/vsync 24/25, INTF1 26/27, INTF2 28/29, INTF3 30/31 */
#define QCOM_DPU_INTR_INTF1_UNDERRUN  ((UINT32)1u << 26)
#define QCOM_DPU_INTR_INTF1_VSYNC     ((UINT32)1u << 27)
#define QCOM_DPU_INTR_INTF2_UNDERRUN  ((UINT32)1u << 28)
#define QCOM_DPU_INTR_INTF2_VSYNC     ((UINT32)1u << 29)

/* ---- SSPP pipes ------------------------------------------------------------------------- */
#define QCOM_DPU_VIG0_OFF             0x04000u
#define QCOM_DPU_VIG1_OFF             0x06000u
#define QCOM_DPU_VIG2_OFF             0x08000u
#define QCOM_DPU_VIG3_OFF             0x0A000u
#define QCOM_DPU_DMA0_OFF             0x24000u
#define QCOM_DPU_DMA1_OFF             0x26000u
#define QCOM_DPU_DMA2_OFF             0x28000u
#define QCOM_DPU_DMA3_OFF             0x2A000u
#define QCOM_DPU_DMA4_OFF             0x2C000u
#define QCOM_DPU_DMA5_OFF             0x2E000u

#define QCOM_DPU_SSPP_SRC_SIZE        0x0000u
#define QCOM_DPU_SSPP_SRC_XY          0x0008u
#define QCOM_DPU_SSPP_OUT_SIZE        0x000Cu
#define QCOM_DPU_SSPP_OUT_XY          0x0010u
#define QCOM_DPU_SSPP_SRC0_ADDR       0x0014u
#define QCOM_DPU_SSPP_SRC1_ADDR       0x0018u
#define QCOM_DPU_SSPP_SRC_YSTRIDE0    0x0024u
#define QCOM_DPU_SSPP_SRC_YSTRIDE1    0x0028u
#define QCOM_DPU_SSPP_SRC_FORMAT      0x0030u
#define QCOM_DPU_SSPP_UNPACK_PATTERN  0x0034u
#define QCOM_DPU_SSPP_SRC_OP_MODE     0x0038u
#define QCOM_DPU_SSPP_UBWC_STATIC     0x0044u
#define QCOM_DPU_SSPP_FETCH_CONFIG    0x0048u
#define QCOM_DPU_SSPP_ADDR_SW_STATUS  0x0070u
#define QCOM_DPU_SSPP_MULTIRECT       0x0170u

#define QCOM_DPU_SSPP_XY_X_SHIFT      16u
#define QCOM_DPU_SSPP_SIZE_WIDTH_MASK 0x0000FFFFu
#define QCOM_DPU_SSPP_SIZE_HEIGHT_SHIFT 16u
#define QCOM_DPU_SSPP_YSTRIDE_MASK    0x0000FFFFu
#define QCOM_DPU_PIXEL_BYTES          4u

/* ---- CTL (core >= 12: no layer blend words; blends live in the LMs) -------------------- */
#define QCOM_DPU_CTL_BASE             0x15000u
#define QCOM_DPU_CTL_STRIDE           0x1000u
#define QCOM_DPU_CTL_COUNT            6u
#define QCOM_DPU_CTL_TOP              0x0014u
#define QCOM_DPU_CTL_FLUSH            0x0018u
#define QCOM_DPU_CTL_START            0x001Cu
#define QCOM_DPU_CTL_SW_RESET         0x0030u
#define QCOM_DPU_CTL_INTF_ACTIVE      0x00F4u
#define QCOM_DPU_CTL_INTF_FLUSH       0x0110u
#define QCOM_DPU_CTL_PIPE_ACTIVE      0x012Cu
#define QCOM_DPU_CTL_INTF_MASTER      0x0134u
#define QCOM_DPU_CTL_DSPP0_FLUSH      0x013Cu

#define QCOM_DPU_CTL_FLUSH_VIG0       ((UINT32)1u << 0)
#define QCOM_DPU_CTL_FLUSH_VIG1       ((UINT32)1u << 1)
#define QCOM_DPU_CTL_FLUSH_INTF       ((UINT32)1u << 31)
#define QCOM_DPU_CTL_FLUSH_DSPP       ((UINT32)1u << 29)
#define QCOM_DPU_INTF_FLUSH_BIT(i)    ((UINT32)1u << (i))
#define QCOM_DPU_CTL_FLUSH_VIG0_VIG1  (QCOM_DPU_CTL_FLUSH_VIG0 | QCOM_DPU_CTL_FLUSH_VIG1)

/* ---- LM / DSPP / DSC -------------------------------------------------------------------- */
#define QCOM_DPU_LM_BASE              0x44000u
#define QCOM_DPU_LM_STRIDE            0x1000u
#define QCOM_DPU_LM_OP_MODE           0x0000u
#define QCOM_DPU_LM_OUT_SIZE          0x0004u
#define QCOM_DPU_LM_BG_SRC_SEL        0x0014u
#define QCOM_DPU_LM_STAGE(s)          (0x0040u + 0x0030u * (s))
#define QCOM_DPU_DSPP_BASE            0x54000u
#define QCOM_DPU_DSPP_STRIDE          0x2000u
#define QCOM_DPU_DSPP_PCC             0x1700u
#define QCOM_DPU_DSPP_GC              0x17C0u
#define QCOM_DPU_DSC_BASE             0x80000u
#define QCOM_DPU_DSC_STRIDE           0x1000u

/* ---- INTF timing engines ---------------------------------------------------------------- */
#define QCOM_DPU_INTF_BASE            0x34000u
#define QCOM_DPU_INTF_STRIDE          0x1000u
#define QCOM_DPU_INTF_COUNT           4u
#define QCOM_DPU_INTF0_OFF            0x34000u   /* DP */
#define QCOM_DPU_INTF1_OFF            0x35000u   /* DSI0 (master of the bonded pair) */
#define QCOM_DPU_INTF2_OFF            0x36000u   /* DSI1 (slave) */
#define QCOM_DPU_INTF3_OFF            0x37000u   /* DP MST */
#define QCOM_DPU_INTF_EN              0x0000u
#define QCOM_DPU_INTF_CONFIG          0x0004u
#define QCOM_DPU_INTF_HSYNC_CTL       0x0008u
#define QCOM_DPU_INTF_VSYNC_PERIOD    0x000Cu
#define QCOM_DPU_INTF_VSYNC_WIDTH     0x0014u
#define QCOM_DPU_INTF_DISP_HCTL       0x003Cu
#define QCOM_DPU_INTF_PANEL_FORMAT    0x0090u
#define QCOM_DPU_INTF_COUNT_EN        0x00A8u
#define QCOM_DPU_INTF_FRAME_COUNT     0x00ACu
#define QCOM_DPU_INTF_LINE_COUNT      0x00B0u
#define QCOM_DPU_INTF_PROG_FETCH      0x0170u
#define QCOM_DPU_INTF_INTR_EN         0x01C0u
#define QCOM_DPU_INTF_INTR_STATUS     0x01C4u
#define QCOM_DPU_INTF_MUX             0x025Cu
#define QCOM_DPU_INTF_STATUS          0x026Cu
#define QCOM_DPU_INTF_STATUS_ON       0x0001u
#define QCOM_DPU_INTF_CONFIG_PROG_FETCH ((UINT32)1u << 31)

/* ---- DSI host controllers (Dual-DSI, SM8750 6G register shift applied) ------------------- */
#define QCOM_DSI_HW_VERSION           0x0000u
#define QCOM_DSI_CTRL                 0x0004u
#define QCOM_DSI_STATUS0              0x0008u
#define QCOM_DSI_VID_CFG0             0x0010u
#define QCOM_DSI_VID_CFG1             0x0020u
#define QCOM_DSI_ACTIVE_H             0x0024u
#define QCOM_DSI_ACTIVE_V             0x0028u
#define QCOM_DSI_TOTAL                0x002Cu
#define QCOM_DSI_LANE_STATUS          0x00A8u
#define QCOM_DSI_LANE_CTRL            0x00ACu
#define QCOM_DSI_CLK_CTRL             0x0114u
#define QCOM_DSI_SW_RESET             0x0118u
#define QCOM_DSI_INTR_CTRL            0x010Cu
#define QCOM_DSI_CMD_DMA_CTRL         0x003Cu
#define QCOM_DSI_TRIG_CTRL            0x0084u
#define QCOM_DSI_TRIG_DMA             0x0090u
#define QCOM_DSI_TOTAL_VTOTAL_SHIFT   16u

/* ---- DSI PHY 7 nm v7.2 ------------------------------------------------------------------ */
#define QCOM_DSI_PHY_CLK_CFG0         0x0010u
#define QCOM_DSI_PHY_CLK_CFG1         0x0014u
#define QCOM_DSI_PHY_RBUF_CTRL        0x001Cu
#define QCOM_DSI_PHY_LANE_CTRL0       0x00A0u
#define QCOM_DSI_PHY_DIG_TOP_RESET    0x0128u
#define QCOM_DSI_PHY_STATUS           0x0140u
#define QCOM_DSI_PHY_REFGEN           0x01ACu
#define QCOM_DSI_PHY_STATUS_REFGEN    0x0001u
#define QCOM_DSI_PHY_PLL_STATUS       0x01B0u
#define QCOM_DSI_PHY_PLL_LOCK         0x0001u

/* ---- VBIF / REGDMA / SWFUSE ------------------------------------------------------------- */
#define QCOM_DPU_VBIF_CLKON           0x0004u
#define QCOM_DPU_VBIF_AXI_HALT0       0x0208u
#define QCOM_DPU_VBIF_AXI_HALT1       0x020Cu
#define QCOM_DPU_VBIF_HALT_REQUEST    ((UINT32)1u << 0)
#define QCOM_DPU_VBIF_HALT_ACK        ((UINT32)1u << 0)

#endif /* QCOM_DPU_REGS_H */
