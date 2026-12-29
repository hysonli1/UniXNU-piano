/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomLpassRegs.h — SM8750 LPASS / SoundWire / QDSP6SS register map (verified bases).
 *
 * Firmware-verified:
 *   LPASS_SWR_RX  @ 0x06AD0000 (GIC SPI 0x9B = 155), window size TBD-LIGHTUP (0x4000 booked)
 *   LPASS_SWR_BT  @ 0x06CA0000 (GIC SPI 0x8A = 138), same reservation
 *   ADSP_QDSP6SS  @ 0x03000000 (0x10000), CDSP @ 0x32300000 (0x10000)
 *   SOCCP @ 0xA3380000 (0x10000), SPSS @ 0x01880000 (0x1000 reservation)
 * SoundWire master register subset (vendor swrm_registers.h, offsets inside the SWR window):
 *   COMP_HW_VERSION 0x000, COMP_CFG 0x004 (enable bit0, irq level bit1), COMP_SW_RESET 0x008,
 *   COMP_STATUS 0x014, COMP_PARAMS 0x100, COMP_MASTER_ID 0x104, INTERRUPT_STATUS 0x200,
 *   INTERRUPT_MASK 0x204.
 * The GPR header that rides the "adsp_apps" GLINK channel is in QcomGpr.h.
 */
#pragma once
#ifndef QCOM_LPASS_REGS_H
#define QCOM_LPASS_REGS_H

#include "types.h"
#include "../QcomSocConfig.h"

#define QCOM_LPASS_SWR_RX_BASE        QCOM_SOC_LPASS_SWR_RX_BASE
#define QCOM_LPASS_SWR_RX_GIC_SPI     QCOM_SOC_LPASS_SWR_RX_GIC_SPI
#define QCOM_LPASS_SWR_BT_BASE        QCOM_SOC_LPASS_SWR_BT_BASE
#define QCOM_LPASS_SWR_BT_GIC_SPI     QCOM_SOC_LPASS_SWR_BT_GIC_SPI
#define QCOM_LPASS_SWR_WINDOW_SIZE    QCOM_SOC_LPASS_SWR_WINDOW_SIZE
#define QCOM_LPASS_ADSP_QDSP6SS_BASE  QCOM_SOC_ADSP_QDSP6SS_BASE
#define QCOM_LPASS_CDSP_QDSP6SS_BASE  QCOM_SOC_CDSP_QDSP6SS_BASE
#define QCOM_LPASS_SOCCP_BASE         QCOM_SOC_SOCCP_BASE
#define QCOM_LPASS_SPSS_BASE          QCOM_SOC_SPSS_BASE

#define QCOM_SWRM_COMP_HW_VERSION     0x0000u
#define QCOM_SWRM_COMP_CFG            0x0004u
#define QCOM_SWRM_COMP_SW_RESET       0x0008u
#define QCOM_SWRM_COMP_STATUS         0x0014u
#define QCOM_SWRM_COMP_PARAMS         0x0100u
#define QCOM_SWRM_COMP_MASTER_ID      0x0104u
#define QCOM_SWRM_INTERRUPT_STATUS    0x0200u
#define QCOM_SWRM_INTERRUPT_MASK      0x0204u

#define QCOM_SWRM_COMP_CFG_ENABLE     ((UINT32)1u << 0)
#define QCOM_SWRM_COMP_CFG_IRQ_LEVEL  ((UINT32)1u << 1)
#define QCOM_SWRM_PARAMS_DOUT_PORTS   0x0000001Fu
#define QCOM_SWRM_PARAMS_DIN_PORTS    0x000003E0u
#define QCOM_SWRM_PARAMS_WR_FIFO_DEPTH 0x00007C00u
#define QCOM_SWRM_PARAMS_RD_FIFO_DEPTH 0x000F8000u
#define QCOM_SWRM_PARAMS_DATA_LANES   0x07000000u
#define QCOM_SWRM_INTR_CMD_ERROR      ((UINT32)1u << 7)
#define QCOM_SWRM_INTR_BUS_RESET_DONE ((UINT32)1u << 14)

/* SoundWire controller bring-up skeleton: reset pulse, then enable the component. */
#ifdef __cplusplus
extern "C" {
#endif
INT32 qcomSwrmReset(const QcomRegIo *io);
INT32 qcomSwrmEnable(const QcomRegIo *io, BOOL enable);
#ifdef __cplusplus
}
#endif

#endif /* QCOM_LPASS_REGS_H */
