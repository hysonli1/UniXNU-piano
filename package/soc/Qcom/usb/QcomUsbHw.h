/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcomUsbHw.h — SM8750 USB0: DWC3 controller, M31 eUSB2 PHY, QMP DP combo PHY, GCC/TSSR glue.
 *
 * Firmware-verified windows: DWC3 @ 0x0A600000 (0x100000, SPI 0x85=133, core id 0xD93C),
 * EUSB2 PHY @ 0x088E3000 (0x1000), QMP DP combo PHY @ 0x088E8000 (0x3000),
 * TCSR_USB_DYN @ 0x01FC6000 (clock-ref slices +0x2000/+0x3000).
 *
 * DWC3 (global/device registers at the Synopsys offsets inside the 1 MiB window):
 *   GSBUSCFG0 0xC100, GCTL 0xC110 (CORESOFTRESET bit11), GSTS 0xC118, GSNPSID 0xC120,
 *   GUSB2PHYCFG(0) 0xC200, GUSB3PIPECTL(0) 0xC2C0, DCTL 0xC700, DSTS 0xC70C.
 *   QSCRATCH at +0xF8800: GENERAL_CFG +0x08 (UTMI_MUX_CLEAR bit9, PIPE_UTMI_CLK_SEL bit0,
 *   PIPE3_PHYSTATUS_SW bit3, PIPE_UTMI_CLK_DIS bit8), HS_PHY_CTRL +0x10, SS_PHY_CTRL +0x30.
 *
 * M31 eUSB2 PHY: byte registers. Init table (byte writes, delays in microseconds):
 *   0x94=2, 0x50=2, delay 10, 0x154=1, 0xB8=1, 0x54=0x69, 0x16C=0, 0x17C=7, 0x168=0,
 *   0x15C=0, 0x64=0xF (twice), 0x3C=1, 0x54=0x6B (twice), 0x50=0, 0x64=7, 0x94=0, delay 20.
 * eUSB2 repeater (PMIH0108, SPMI SID 7 @0xFD00) is a PMIC device: status 0x08 bit7 ready,
 * enable 0x46 bit7, FORCE_EN_5 0xE8 / FORCE_VAL_5 0xED bit6 (host forces 19.2 MHz).
 *
 * QMP combo PHY (v8 offsets, 0x3000 window): COM_MODE 0x00, COM_SW_RESET 0x04,
 * COM_POWER_DOWN 0x08, COM_SWI 0x0C, COM_TYPEC 0x10, COM_RESET_OVERRIDE 0x1C,
 * USB3 serdes 0x1000, TX 0x1400/0x1800, RX 0x1600/0x1A00, PCS 0x1E00
 * (SW_RESET +0, STATUS +0x14 bit6 PHYSTATUS busy, POWER_DOWN +0x40, START +0x44),
 * DP_POWER_DOWN 0x3C18. SERDES/TX/RX tables are TBD-LIGHTUP (not invented here).
 * GCC offsets used: PHY GDSC 0x50018, PHY BCR 0x50000/0x50008, pipe source 0x39070,
 * USB30 branches 0x39018/0x39028/0x3902C, PHY aux branches 0x39064/0x39068/0x3906C,
 * AXI branches 0x3908C/0x39090, GDSC 0x39004, TCSR #refs 0x2000/0x3000.
 */
#pragma once
#ifndef QCOM_USB_HW_H
#define QCOM_USB_HW_H

#include "types.h"
#include "../QcomSocConfig.h"
#include "../clk/QcomClk.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_USB_DWC3_GSBUSCFG0       0x0C100u
#define QCOM_USB_DWC3_GCTL            0x0C110u
#define QCOM_USB_DWC3_GSTS            0x0C118u
#define QCOM_USB_DWC3_GSNPSID         0x0C120u
#define QCOM_USB_DWC3_GUSB2PHYCFG0    0x0C200u
#define QCOM_USB_DWC3_GUSB3PIPECTL0   0x0C2C0u
#define QCOM_USB_DWC3_DCTL            0x0C700u
#define QCOM_USB_DWC3_DSTS            0x0C70Cu
#define QCOM_USB_DWC3_GCTL_CORESOFTRESET ((UINT32)1u << 11)

#define QCOM_USB_QSCRATCH_OFF         0x0F8800u
#define QCOM_USB_QSCRATCH_GENERAL_CFG 0x0F8808u
#define QCOM_USB_QSCRATCH_HS_PHY_CTRL 0x0F8810u
#define QCOM_USB_QSCRATCH_SS_PHY_CTRL 0x0F8830u
#define QCOM_USB_QS_GCFG_UTMI_MUX_CLEAR ((UINT32)1u << 9)
#define QCOM_USB_QS_GCFG_PIPE_UTMI_CLK_SEL ((UINT32)1u << 0)
#define QCOM_USB_QS_GCFG_PIPE3_PHYSTATUS_SW ((UINT32)1u << 3)
#define QCOM_USB_QS_GCFG_PIPE_UTMI_CLK_DIS ((UINT32)1u << 8)
#define QCOM_USB_QS_HS_OTG_VBUS_VALID  ((UINT32)1u << 20)
#define QCOM_USB_QS_SS_LANE0_PWR_PRESENT ((UINT32)1u << 24)

#define QCOM_USB_M31_REG_UTMI_CTRL0   0x03Cu
#define QCOM_USB_M31_REG_POR          0x050u
#define QCOM_USB_M31_REG_COMMON0      0x054u
#define QCOM_USB_M31_REG_HS_CTRL2     0x064u
#define QCOM_USB_M31_REG_OVERRIDE     0x094u

#define QCOM_USB_QMP_COM_MODE         0x0000u
#define QCOM_USB_QMP_COM_SW_RESET     0x0004u
#define QCOM_USB_QMP_COM_POWER_DOWN   0x0008u
#define QCOM_USB_QMP_COM_SWI          0x000Cu
#define QCOM_USB_QMP_COM_TYPEC        0x0010u
#define QCOM_USB_QMP_COM_RESET_OVERRIDE 0x001Cu
#define QCOM_USB_QMP_USB3_PCS         0x1E00u
#define QCOM_USB_QMP_PCS_SW_RESET     0x0000u
#define QCOM_USB_QMP_PCS_STATUS1      0x0014u
#define QCOM_USB_QMP_PCS_POWER_DOWN   0x0040u
#define QCOM_USB_QMP_PCS_START        0x0044u
#define QCOM_USB_QMP_PCS_PHYSTATUS    ((UINT32)1u << 6)
#define QCOM_USB_QMP_DP_POWER_DOWN    0x3C18u
#define QCOM_USB_QMP_DP_POWER_DOWN_PSR ((UINT32)1u << 1)
#define QCOM_USB_QMP_MODE_USB3        1u
#define QCOM_USB_QMP_MODE_DP          2u

#define QCOM_USB_GCC_PHY_GDSC         0x50018u
#define QCOM_USB_GCC_PHY_BCR          0x50000u
#define QCOM_USB_GCC_PHY_COMMON_BCR   0x50008u
#define QCOM_USB_GCC_PIPE_SOURCE      0x39070u
#define QCOM_USB_GCC_GDSC             0x39004u
#define QCOM_USB_GCC_MASTER_CLK       0x39018u
#define QCOM_USB_GCC_SLEEP_CLK        0x39028u
#define QCOM_USB_GCC_MOCK_UTMI_CLK    0x3902Cu
#define QCOM_USB_GCC_PHY_AUX_CLK      0x39064u
#define QCOM_USB_GCC_PHY_COM_AUX_CLK  0x39068u
#define QCOM_USB_GCC_PHY_PIPE_CLK     0x3906Cu
#define QCOM_USB_GCC_CFG_NOC_AXI      0x3908Cu
#define QCOM_USB_GCC_AGGRE_AXI        0x39090u
#define QCOM_USB_TCSR_USB2_CLKREF     QCOM_SOC_TCSR_USB2_CLKREF_OFF
#define QCOM_USB_TCSR_USB3_CLKREF     QCOM_SOC_TCSR_USB3_CLKREF_OFF

/* Reads GSNPSID and reports whether the core id field matches QCOM_SOC_USB0_DWC3_CORE_ID. */
INT32 qcomUsbDwc3Probe(const QcomRegIo *io, UINT32 *outId, BOOL *outKnown);

/* Core soft reset (GCTL.CORESOFTRESET) and QSCRATCH UTMI/PIPE mux defaults. */
INT32 qcomUsbDwc3Init(const QcomRegIo *io, UINT32 timeoutUs, UINT32 pollUs);

/* Runs the M31 eUSB2 PHY byte-register init table (delays through io->udelay; io->udelay==NULL
 * polls without waiting). `io` must be bound to the 0x088E3000 window. */
INT32 qcomUsbM31Init(const QcomRegIo *io);

/* QMP combo PHY common bring-up skeleton: mode select (DP only vs DP|USB3), typec lane
 * select, out of reset, PCS power/start, wait PHYSTATUS clear. SERDES/TX/RX tables are
 * intentionally not programmed here (TBD-LIGHTUP). */
INT32 qcomUsbQmpComboInit(const QcomRegIo *io, BOOL fourLane, BOOL reverse,
                          UINT32 timeoutUs, UINT32 pollUs);

/* GCC/USB PHY rails: TCSR clock references, USB3 PHY GDSC, branch clocks. */
INT32 qcomUsbPhyClockInit(const QcomRegIo *gcc, const QcomRegIo *tcsr,
                          UINT32 timeoutUs, UINT32 pollUs);

#ifdef __cplusplus
}
#endif
#endif /* QCOM_USB_HW_H */
