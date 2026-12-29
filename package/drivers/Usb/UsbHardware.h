/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbHardware.h — piano (Xiaomi Pad 8 Pro, SM8750) USB0 hardware truth table.
 *
 * Clean-room register/offset facts and the read-only Stage 1 survey layout. Pure data:
 * types.h widths only, zero MMIO, zero libc, zero static constructors.
 *
 * Window geometry as exposed by the Bootstrap "xiaomi,piano-usb" PianoBoardNub:
 *   [0]  DWC3          0x0A600000 + 0x100000  (xHCI regs below 0x8000, global regs 0xC100..)
 *   [1]  M31 eUSB2 PHY 0x088E3000 + 0x1000
 *   [2]  QMP combo PHY 0x088E8000 + 0x4000    (not 0x3000: DP PHY sits at +0x3C00!)
 *   [3]  GCC           0x00100000 + 0x1F4200
 *   [4]  TCSR          0x0F204000 + 0x4000    (page-aligned window; TCSRCC base is +8)
 *   [5]  Apps SMMU     0x15000000 + 0x100000
 *   [6]  TLMM          0x0F000000 + 0x1000000
 *   [7]  QUP1 SE3 I2C  0x00A8C000 + 0x4000   (reserved for the Type-C mux; never mapped in Stage 0/1)
 *   [8]  SPMI0 CORE    0x0C400000 + 0x3000
 *   [9]  SPMI0 CNFG0   0x0C42D000 + 0x4000
 *   [10] SPMI0 OBSRVR  0x0C440000 + 0x80000
 *   [11] SPMI0 CHNLS   0x0C500000 + 0x400000
 *
 * Register facts (verified against the SM8750 firmware tables / the L1 QcomUsbHw header):
 *   - DWC3 GSBUSCFG0 is 0xC100, GCTL 0xC110, GSTS 0xC118, GSNPSID 0xC120 — the Synopsys
 *     offsets shared with the L1 QcomUsbHw.h header.  qcomUsbDwc3Init() owns the core
 *     soft reset and QSCRATCH defaults at those offsets; the driver only selects the
 *     role through GCTL.PRTCAPDIR and confirms it through GSTS.CURMOD.
 *   - TCSRCC base is 0x0F204008; the nub maps from 0x0F204000, so USB2/USB3 clock-ref
 *     slices are at window offsets 0x2008/0x3008.  Passing the page-aligned window to the
 *     L1 qcomUsbPhyClockInit (which uses 0x2000/0x3000) is therefore done through a
 *     +8-biased QcomRegIo, never by pretending the window base is 0x0F204008.
 *   - QMP combo PHY: DP_COM at +0x0000, USB3 PCS at +0x1E00, DP PHY at +0x3C00 and
 *     DP_POWER_DOWN at +0x3C18 only fit in the nub's 0x4000 mapping.  The 0x3000
 *     QCOM_SOC_USB0_QMP_DP_PHY_SIZE is NOT used as a window length.
 *   - TLMM GPIO n: cfg at 0x100000 + n*0x1000, io at +4.  Reserved GPIOs
 *     {36..39, 48..51, 74} must never be read (boardGpioIsReserved() guard first).
 *   - PMIH0108 eUSB2 repeater is SPMI SID 7, PPID 0x7FD: status 0x08 bit7 ready, enable
 *     0x46 bit7, FORCE_EN_5 0xE8 / FORCE_VAL_5 0xED bit6 force the 19.2 MHz clock for host.
 *   - PMIH010x Type-C block lives at charger_base + 0x600 (+0x300 for SUBTYPE 0xBA..0xC4):
 *     SNK_STATUS 0x06, SRC_STATUS 0x08, SM_STATE 0x09, SM_STATUS 0x0A, MISC 0x0B
 *     (bit0 attached, bit1 CC2, bit6 source mode).
 */
#pragma once
#ifndef USB_HARDWARE_H
#define USB_HARDWARE_H

#include "types.h"
#include "QcomSocConfig.h"
#include "Board/BusMap.h"
#include "Board/PinMap.h"
#include "Board/SmmuMap.h"
#include "AdspContract.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* ============================================================================================
 * 1. Window indices (identical to the Bootstrap piano-usb nub order)
 * ============================================================================================ */

#define USB_WIN_DWC3          ((UINT32)0u)
#define USB_WIN_EUSB2         ((UINT32)1u)
#define USB_WIN_QMP           ((UINT32)2u)
#define USB_WIN_GCC           ((UINT32)3u)
#define USB_WIN_TCSR          ((UINT32)4u)
#define USB_WIN_SMMU          ((UINT32)5u)
#define USB_WIN_TLMM          ((UINT32)6u)
#define USB_WIN_SE3           ((UINT32)7u)
#define USB_WIN_SPMI_CORE     ((UINT32)8u)
#define USB_WIN_SPMI_CNFG     ((UINT32)9u)
#define USB_WIN_SPMI_OBS      ((UINT32)10u)
#define USB_WIN_SPMI_CHNLS    ((UINT32)11u)
#define USB_WIN_COUNT         ((UINT32)12u)

/* Minimum window lengths the driver requires before it will touch a window. */
#define USB_DWC3_MIN_BYTES          ((UINT32)0x00100000u)
#define USB_EUSB2_MIN_BYTES         ((UINT32)0x00001000u)
#define USB_QMP_MIN_BYTES           ((UINT32)0x00004000u) /* DP PHY at +0x3C00 */
#define USB_GCC_MIN_BYTES           ((UINT32)0x001F4200u)
#define USB_TCSR_MIN_BYTES          ((UINT32)0x00004000u)
#define USB_SMMU_MIN_BYTES          ((UINT32)0x00100000u)
#define USB_TLMM_MIN_BYTES          ((UINT32)0x01000000u)
#define USB_SE3_MIN_BYTES           ((UINT32)0x00004000u)
#define USB_SPMI_CORE_MIN_BYTES     ((UINT32)0x00003000u)
#define USB_SPMI_CNFG_MIN_BYTES     ((UINT32)0x00004000u)
#define USB_SPMI_OBS_MIN_BYTES      ((UINT32)0x00080000u)
#define USB_SPMI_CHNLS_MIN_BYTES    ((UINT32)0x00400000u)

/* ============================================================================================
 * 2. DWC3 register facts (offsets inside [0] 1 MiB DWC3 window)
 * ============================================================================================ */

#define USB_DWC3_GSBUSCFG0          ((UINT32)0x0C100u)
#define USB_DWC3_GCTL               ((UINT32)0x0C110u)
#define USB_DWC3_GSTS               ((UINT32)0x0C118u)
#define USB_DWC3_GUCTL1             ((UINT32)0x0C11Cu)
#define USB_DWC3_GSNPSID            ((UINT32)0x0C120u)
#define USB_DWC3_GUCTL              ((UINT32)0x0C12Cu)
#define USB_DWC3_GHWPARAMS0         ((UINT32)0x0C140u)
#define USB_DWC3_GHWPARAMS1         ((UINT32)0x0C144u)
#define USB_DWC3_GHWPARAMS3         ((UINT32)0x0C14Cu)
#define USB_DWC3_GHWPARAMS6         ((UINT32)0x0C158u)
#define USB_DWC3_GHWPARAMS7         ((UINT32)0x0C15Cu)
#define USB_DWC3_GVERSION           ((UINT32)0x0C1A0u)
#define USB_DWC3_GUSB2PHYCFG0       ((UINT32)0x0C200u)
#define USB_DWC3_GUSB3PIPECTL0      ((UINT32)0x0C2C0u)
#define USB_DWC3_GTXFIFOSIZ0        ((UINT32)0x0C300u)
#define USB_DWC3_GRXFIFOSIZ0        ((UINT32)0x0C380u)
#define USB_DWC3_GEVNTADRLO         ((UINT32)0x0C400u)
#define USB_DWC3_GEVNTADRHI         ((UINT32)0x0C404u)
#define USB_DWC3_GEVNTSIZ           ((UINT32)0x0C408u)
#define USB_DWC3_GEVNTCOUNT         ((UINT32)0x0C40Cu)
#define USB_DWC3_DCFG               ((UINT32)0x0C700u)
#define USB_DWC3_DCTL               ((UINT32)0x0C704u)
#define USB_DWC3_DEVTEN             ((UINT32)0x0C708u)
#define USB_DWC3_DSTS               ((UINT32)0x0C70Cu)
#define USB_DWC3_DALEPENA           ((UINT32)0x0C720u)
#define USB_DWC3_DEPCMD_BASE        ((UINT32)0x0C800u)
#define USB_DWC3_DEPCMD_STRIDE      ((UINT32)0x00000010u)

#define USB_DWC3_QSCRATCH_GENERAL_CFG  ((UINT32)0x0F8808u)
#define USB_DWC3_QSCRATCH_HS_PHY_CTRL  ((UINT32)0x0F8810u)
#define USB_DWC3_QSCRATCH_SS_PHY_CTRL  ((UINT32)0x0F8830u)

#define USB_DWC3_GCTL_DSBLCLKGTNG      BIT(0)
#define USB_DWC3_GCTL_CORESOFTRESET    BIT(11)
#define USB_DWC3_GCTL_PRTCAP_SHIFT     12u
#define USB_DWC3_GCTL_PRTCAP_MASK      ((UINT32)3u << 12)
#define USB_DWC3_GCTL_PRTCAP(x)        ((UINT32)(((x) & 3u) << 12))

#define USB_DWC3_ROLE_NONE             ((UINT32)0u)
#define USB_DWC3_ROLE_HOST             ((UINT32)1u)
#define USB_DWC3_ROLE_DEVICE           ((UINT32)2u)
#define USB_DWC3_ROLE_OTG              ((UINT32)3u)

#define USB_DWC3_GSTS_CURMOD_MASK      ((UINT32)3u)
#define USB_DWC3_GSTS_CURMOD_DEVICE    ((UINT32)0u)
#define USB_DWC3_GSTS_CURMOD_HOST      ((UINT32)1u)

#define USB_DWC3_DCTL_RUNSTOP          BIT(31)
#define USB_DWC3_DCTL_CSFTRST          BIT(30)
#define USB_DWC3_DSTS_DEVCTRLHLT       BIT(22)
#define USB_DWC3_DSTS_COREIDLE         BIT(23)
#define USB_DWC3_DSTS_CONNECTSPD_MASK  ((UINT32)7u)
#define USB_DWC3_DSTS_LINKSTATE_SHIFT  18u
#define USB_DWC3_DSTS_LINKSTATE_MASK   ((UINT32)0xFu)

#define USB_DWC3_GUSB2PHYCFG_SUSPHY    BIT(6)
#define USB_DWC3_GUSB2PHYCFG_ENBLSLPM  BIT(8)
#define USB_DWC3_GUSB3PIPECTL_SUSPHY   BIT(17)
#define USB_DWC3_GUCTL_HSTINAUTORETRY  BIT(14)
#define USB_DWC3_GUCTL1_RESUME_HS_HOST BIT(10)
#define USB_DWC3_GEVNTSIZ_INTMASK      BIT(31)

#define USB_DWC3_QS_GCFG_UTMI_MUX_CLEAR       BIT(9)
#define USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_SEL    BIT(0)
#define USB_DWC3_QS_GCFG_PIPE3_PHYSTATUS_SW   BIT(3)
#define USB_DWC3_QS_GCFG_PIPE_UTMI_CLK_DIS    BIT(8)

#define USB_DWC3_GSNPSID_IP(x)         ((UINT32)((x) >> 16))
#define USB_DWC3_IP_DWC3               ((UINT32)0x5533u)
#define USB_DWC3_IP_DWC31              ((UINT32)0x3331u)
#define USB_DWC3_IP_DWC32              ((UINT32)0x3332u)
#define USB_DWC3_VERSION_190A          ((UINT32)0x3139302Au)
#define USB_DWC3_VERSION_200A          ((UINT32)0x3230302Au)

/* ============================================================================================
 * 3. M31 eUSB2 PHY / QMP combo PHY / GCC / TCSR facts
 * ============================================================================================ */

#define USB_EUSB2_SIZE              ((UINT32)0x00001000u)

#define USB_QMP_WINDOW_BYTES        ((UINT32)0x00004000u)
#define USB_QMP_DP_PHY_OFF          ((UINT32)0x00003C00u)
#define USB_QMP_DP_POWER_DOWN       ((UINT32)0x00003C18u)
#define USB_QMP_DP_PHY_MODE         ((UINT32)0x00003C1Cu)
#define USB_QMP_DP_POWER_DOWN_PSR   BIT(1)

#define USB_QMP_COM_MODE            ((UINT32)0x00000000u)
#define USB_QMP_COM_SW_RESET        ((UINT32)0x00000004u)
#define USB_QMP_COM_POWER_DOWN      ((UINT32)0x00000008u)
#define USB_QMP_COM_SWI             ((UINT32)0x0000000Cu)
#define USB_QMP_COM_TYPEC           ((UINT32)0x00000010u)
#define USB_QMP_COM_TYPEC_PWRDN     ((UINT32)0x00000014u)
#define USB_QMP_COM_RESET_OVERRIDE  ((UINT32)0x0000001Cu)
#define USB_QMP_PCS_BASE            ((UINT32)0x00001E00u)
#define USB_QMP_PCS_SW_RESET        ((UINT32)0x00000000u)
#define USB_QMP_PCS_STATUS1         ((UINT32)0x00000014u)
#define USB_QMP_PCS_POWER_DOWN      ((UINT32)0x00000040u)
#define USB_QMP_PCS_START           ((UINT32)0x00000044u)
#define USB_QMP_PCS_PHYSTATUS       BIT(6)
#define USB_QMP_COM_TYPEC_VAL       BIT(0)
#define USB_QMP_COM_TYPEC_INVERT_CC BIT(2)

#define USB_GCC_USB30_GDSC          ((UINT32)0x00039004u)
#define USB_GCC_MASTER_CLK          ((UINT32)0x00039018u)
#define USB_GCC_SLEEP_CLK           ((UINT32)0x00039028u)
#define USB_GCC_MOCK_UTMI_CLK       ((UINT32)0x0003902Cu)
#define USB_GCC_PHY_AUX_CLK         ((UINT32)0x00039064u)
#define USB_GCC_PHY_COM_AUX_CLK     ((UINT32)0x00039068u)
#define USB_GCC_PHY_PIPE_CLK        ((UINT32)0x0003906Cu)
#define USB_GCC_PIPE_SOURCE         ((UINT32)0x00039070u)
#define USB_GCC_CFG_NOC_AXI_CLK     ((UINT32)0x0003908Cu)
#define USB_GCC_AGGRE_AXI_CLK       ((UINT32)0x00039090u)
#define USB_GCC_PHY_GDSC            ((UINT32)0x00050018u)
#define USB_GCC_PHY_BCR             ((UINT32)0x00050000u)
#define USB_GCC_PHY_COMMON_BCR      ((UINT32)0x00050008u)

#define USB_CLK_CBCR_ENABLE         BIT(0)
#define USB_CLK_CBCR_CLK_OFF        BIT(31)
#define USB_GDSCR_SW_COLLAPSE       BIT(0)
#define USB_GDSCR_PWR_ON            BIT(31)

/* TCSR window: nub maps 0x0F204000..+0x4000.  TCSRCC base 0x0F204008 is +8 inside it. */
#define USB_TCSR_WINDOW_BASE        0x0F204000ULL
#define USB_TCSR_WINDOW_BYTES       ((UINT32)0x00004000u)
#define USB_TCSRCC_BIAS             ((UINT32)0x00000008u)
#define USB_TCSR_USB2_CLKREF_OFF    ((UINT32)0x00002008u) /* 0x0F204008+0x2000 */
#define USB_TCSR_USB3_CLKREF_OFF    ((UINT32)0x00003008u) /* 0x0F204008+0x3000 */
#define USB_TCSRCC_USB2_CLKREF      ((UINT32)0x00002000u) /* with +8 bias  */
#define USB_TCSRCC_USB3_CLKREF      ((UINT32)0x00003000u) /* with +8 bias  */

/* ============================================================================================
 * 4. TLMM facts
 * ============================================================================================ */

#define USB_TLMM_GPIO_BASE_OFF      ((UINT32)0x00100000u) /* 0x0F100000 - 0x0F000000 */
#define USB_TLMM_GPIO_STRIDE        ((UINT32)0x00001000u)
#define USB_TLMM_GPIO_CTL           ((UINT32)0x00000000u)
#define USB_TLMM_GPIO_IO            ((UINT32)0x00000004u)
#define USB_TLMM_GPIO_IO_IN         BIT(0)
#define USB_ORIENTATION_GPIO        BOARD_PIN_USB_ORIENTATION_GPIO /* 61 */

/* ============================================================================================
 * 5. SMMU / SPMI / PMIC facts
 * ============================================================================================ */

#define USB_SMMU_SID                BOARD_SMMU_SID_DWC3_0 /* 0x0040 */
#define USB_SMMU_SID_MASK           ((UINT32)0x00007FFFu)

#define USB_SPMI_BUS                ((UINT32)0u)
#define USB_SPMI_OWNER_TAG          QCOM_ARBITER_TAG('U', 'S', 'B', 'C')
#define USB_SPMI_RETRIES            ((UINT32)4u)

#define USB_PPID_REPEATER           ((UINT16)0x07FDu) /* SID 7, addr 0xFD00 */
#define USB_PPID_PMIH_REVID         ((UINT16)0x0701u)
#define USB_PMIH_SID                ((UINT8)7u)
#define USB_PMIH_TYPE_REVID         ((UINT8)0x51u)
#define USB_PMIH_MODEL_A            ((UINT8)0x47u)
#define USB_PMIH_MODEL_B            ((UINT8)0x56u)
#define USB_PMIH_TYPE_CHARGER       ((UINT8)0x02u)
#define USB_PMIH_CHARGER_BLOCK      ((UINT16)0x0600u)
#define USB_PMIH_CHARGER_SHIFT_B    ((UINT16)0x0300u)
#define USB_TYPEC_REG_STATUS        ((UINT8)0x06u)
#define USB_TYPEC_STATUS_BYTES      ((UINT32)6u)
#define USB_TYPEC_MISC_ATTACHED     BIT(0)
#define USB_TYPEC_MISC_CC2          BIT(1)
#define USB_TYPEC_MISC_SOURCE       BIT(6)

#define USB_REPEATER_REG_STATUS     ((UINT8)0x08u)
#define USB_REPEATER_REG_ENABLE     ((UINT8)0x46u)
#define USB_REPEATER_REG_FORCE_EN5  ((UINT8)0xE8u)
#define USB_REPEATER_REG_FORCE_VAL5 ((UINT8)0xEDu)
#define USB_REPEATER_FORCE_19P2     BIT(6)
#define USB_REPEATER_READY          BIT(7)
#define USB_REPEATER_ENABLED        BIT(7)

/* ============================================================================================
 * 6. Portable shared enums (driver, xHCI host, C ABI and XNU properties)
 * ============================================================================================ */

typedef enum UsbLoanState {
    USB_LOAN_LOCKED    = 0, /* handoff disabled: device owns the controller */
    USB_LOAN_DEVICE    = 1, /* device mode, loan available */
    USB_LOAN_HOST      = 2, /* bounded host loan active */
    USB_LOAN_RETURNING = 3, /* ordered teardown in progress */
    USB_LOAN_PINNED    = 4, /* unconfirmed stop: fail-closed for the rest of the boot */
} UsbLoanState;

typedef enum UsbLoanEndReason {
    USB_LOAN_END_NONE          = 0,
    USB_LOAN_END_UNPLUG        = 1,
    USB_LOAN_END_ROLE_LOSS     = 2,
    USB_LOAN_END_OBSERVER_LOSS = 3,
    USB_LOAN_END_DEADLINE      = 4,
    USB_LOAN_END_HOST_FAILURE  = 5,
    USB_LOAN_END_RELEASE       = 6,
} UsbLoanEndReason;

typedef enum UsbTeardownStep {
    USB_TEARDOWN_DEVICE_HALT   = 0,
    USB_TEARDOWN_HOST_STOP     = 1,
    USB_TEARDOWN_XHCI_RESET    = 2,
    USB_TEARDOWN_DEVICE_ROLE   = 3,
    USB_TEARDOWN_GADGET_RECLAIM = 4,
    USB_TEARDOWN_DONE          = 5,
} UsbTeardownStep;

typedef enum UsbIdleTier {
    USB_IDLE_TIER_BUSY       = 0, /* control transfer, pending TX or recent activity */
    USB_IDLE_TIER_OPEN       = 1, /* configured and a port is open */
    USB_IDLE_TIER_CONFIGURED = 2, /* configured, no port open */
    USB_IDLE_TIER_NO_HOST    = 3, /* not configured: nothing on the bus */
} UsbIdleTier;

typedef enum UsbRecoveryAction {
    USB_RECOVERY_NONE       = 0,
    USB_RECOVERY_RESYNC     = 1, /* controller-side EP0 resync after a protocol stall */
    USB_RECOVERY_SOFT_RESET = 2, /* DWC3 core soft reset after a wedged EP0 */
    USB_RECOVERY_WEDGED     = 3, /* three timeouts: stop issuing commands */
} UsbRecoveryAction;

/* ============================================================================================
 * 7. Read-only Stage 1 survey
 * ============================================================================================ */

typedef struct UsbGccSurvey {
    UINT32 usb30Gdsc;
    UINT32 masterClk;
    UINT32 sleepClk;
    UINT32 mockUtmiClk;
    UINT32 phyAuxClk;
    UINT32 phyComAuxClk;
    UINT32 phyPipeClk;
    UINT32 cfgNocAxiClk;
    UINT32 aggreAxiClk;
    UINT32 phyGdsc;
    BOOL   usb30GdscOn;
    BOOL   masterClkRunning;
    BOOL   sleepClkRunning;
    BOOL   mockUtmiRunning;
    BOOL   phyAuxRunning;
    BOOL   phyComAuxRunning;
    BOOL   phyPipeRunning;
    BOOL   cfgNocRunning;
    BOOL   aggreAxiRunning;
    BOOL   phyGdscOn;
} UsbGccSurvey;

typedef struct UsbTcsrSurvey {
    UINT32 usb2Clkref;
    UINT32 usb3Clkref;
    BOOL   usb2ClkrefOn;
    BOOL   usb3ClkrefOn;
} UsbTcsrSurvey;

typedef struct UsbCoreSurvey {
    BOOL   probeOk;
    BOOL   known;
    UINT32 gsnpsid;
    UINT32 gctl;
    UINT32 gsts;
    UINT32 dctl;
    UINT32 dsts;
    UINT32 gusb2phycfg0;
    UINT32 gusb3pipectl0;
    UINT32 qscratchGeneral;
    UINT32 qscratchHs;
    UINT32 qscratchSs;
    UINT32 ghwarams0;
    UINT32 ghwarams1;
    UINT32 ghwarams6;
    UINT32 ghwarams7;
    UINT32 gversion;
    UINT32 prtcapdir;
    UINT32 curmod;
    UINT32 linkState;
    UINT32 connectSpeed;
} UsbCoreSurvey;

#define USB_MAX_PORTS_SURVEY 16u
#define USB_MAX_PORTS_HOST   16u

typedef struct UsbXhciSurvey {
    BOOL   capRead;       /* TRUE only when USB30 GDSC PWR_ON and master clock running */
    UINT32 caplength;
    UINT32 hcsparams1;
    UINT32 hcsparams2;
    UINT32 hcsparams3;
    UINT32 hccparams1;
    UINT32 dboff;
    UINT32 rtsoff;
    UINT32 hccparams2;
    UINT32 maxPorts;
    UINT32 maxSlots;
    UINT32 scratchpads;
    BOOL   opRead;        /* TRUE only in host/OTG PRTCAPDIR */
    UINT32 usbcmd;
    UINT32 usbsts;
    UINT32 pagesize;
    UINT32 config;
    UINT32 portCount;
    UINT32 portsc[USB_MAX_PORTS_SURVEY];
    UINT32 opOffset;
    UINT32 rtOffset;
} UsbXhciSurvey;

typedef struct UsbQmpSurvey {
    BOOL   read;          /* TRUE only when PHY GDSC PWR_ON and aux/com-aux clocks on */
    UINT32 comMode;
    UINT32 comSwReset;
    UINT32 comPowerDown;
    UINT32 comTypec;
    UINT32 comResetOverride;
    UINT32 dpPowerDown;
    UINT32 dpPhyMode;
    UINT32 pcsStatus1;
    UINT32 pcsStart;
    UINT32 pcsPowerDown;
    BOOL   pcsPhyStatusBusy;
} UsbQmpSurvey;

typedef struct UsbGpioSurvey {
    UINT32 gpio;
    BOOL   reserved;      /* TRUE: boardGpioIsReserved() refused the read (zero MMIO) */
    BOOL   readOk;
    UINT32 cfg;
    UINT32 io;
    BOOL   level;
} UsbGpioSurvey;

typedef struct UsbTypecSurvey {
    BOOL   pmicPresent;
    BOOL   typecValid;
    BOOL   attached;
    BOOL   sourceMode;
    BOOL   cc2;
    BOOL   snkSeen;
    BOOL   srcSeen;
    UINT8  snkStatus;
    UINT8  srcStatus;
    UINT8  smState;
    UINT8  smStatus;
    UINT8  misc;
    UINT8  legacy;
    UINT16 typecPpid;
} UsbTypecSurvey;

typedef struct UsbSpmiSurvey {
    BOOL   probed;
    BOOL   v7;
    UINT32 version;
    UINT32 apidCount;
    BOOL   repeaterFound;
    UINT16 repeaterApid;
    UINT32 repeaterOwner; /* SPMI owner (EE number) */
    BOOL   repeaterOwnerEe0;
    BOOL   repeaterStatusRead;
    BOOL   repeaterReady;
    BOOL   repeaterEnableRead;
    BOOL   repeaterEnabled;
    UINT8  repeaterStatus;
    UINT8  repeaterEnable;
    BOOL   observerArbiterOk;
    UINT32 observerReads;
} UsbSpmiSurvey;

typedef struct UsbSurvey {
    BOOL   valid;
    BOOL   probeOk;
    UINT32 runCount;
    UsbGccSurvey gcc;
    UsbTcsrSurvey tcsr;
    UsbCoreSurvey core;
    UsbXhciSurvey xhci;
    UsbQmpSurvey qmp;
    UsbGpioSurvey orientationGpio;
    UsbTypecSurvey typec;
    UsbSpmiSurvey spmi;
    UsbcOrientation orientation;
    BOOL   orientationKnown;
    BOOL   orientationConflict;
    UsbcRole proposedRole;
    BOOL   proposedRoleKnown;
} UsbSurvey;

typedef struct UsbDmaArena {
    UINT8 *cpu;          /* CPU-accessible, page-aligned, 16 KiB */
    UINT64 phys;         /* device-visible base (identity window or SMMU-translated) */
    UINT64 windowBase;   /* start of the identity DMA window that phys must live in */
    UINT64 windowBytes;
    UINT32 bytes;
} UsbDmaArena;

/* ============================================================================================
 * 8. Pure helpers
 * ============================================================================================ */

/* TRUE iff a TLMM access to `gpio` must be refused before any read. */
static inline BOOL usbGpioReadAllowed(UINT32 gpio)
{
    if (gpio >= BOARD_TLMM_GPIO_COUNT) {
        return (BOOL)0;
    }
    if (boardGpioIsReserved(gpio) != (BOOL)0) {
        return (BOOL)0;
    }
    return (BOOL)1;
}

/* TLMM GPIO cfg/io window offsets (relative to the 16 MiB TLMM window). */
static inline UINT32 usbGpioCfgOffset(UINT32 gpio)
{
    return USB_TLMM_GPIO_BASE_OFF + gpio * USB_TLMM_GPIO_STRIDE +
           USB_TLMM_GPIO_CTL;
}

static inline UINT32 usbGpioIoOffset(UINT32 gpio)
{
    return USB_TLMM_GPIO_BASE_OFF + gpio * USB_TLMM_GPIO_STRIDE +
           USB_TLMM_GPIO_IO;
}

static inline BOOL usbBranchRunning(UINT32 cbcr)
{
    return ((cbcr & USB_CLK_CBCR_CLK_OFF) == 0u) ? (BOOL)1 : (BOOL)0;
}

static inline BOOL usbGdscOn(UINT32 gdscr)
{
    return ((gdscr & USB_GDSCR_PWR_ON) != 0u) ? (BOOL)1 : (BOOL)0;
}

static inline UINT32 usbDwc3Role(UINT32 gctl)
{
    return (gctl >> USB_DWC3_GCTL_PRTCAP_SHIFT) & 3u;
}

static inline BOOL usbDwc3HostOrOtg(UINT32 gctl)
{
    const UINT32 role = usbDwc3Role(gctl);
    return (role == USB_DWC3_ROLE_HOST || role == USB_DWC3_ROLE_OTG) ? (BOOL)1
                                                                                 : (BOOL)0;
}

static inline UINT32 usbDwc3LinkState(UINT32 dsts)
{
    return (dsts >> USB_DWC3_DSTS_LINKSTATE_SHIFT) & USB_DWC3_DSTS_LINKSTATE_MASK;
}

static inline BOOL usbDwc3LinkAsleep(UINT32 linkState)
{
    return (linkState == 3u || linkState == 4u || linkState == 5u) ? (BOOL)1 : (BOOL)0;
}

#endif /* USB_HARDWARE_H */
