/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BtHardware.h — WCN7860 Bluetooth hardware facts for the QUP2 SE6 / UART14 path.
 *
 * Facts only (tables, offsets, bit positions, board wiring); zero MMIO, zero code that
 * touches hardware, zero static constructors. Sources:
 *   - Board BusMap.h / PinMap.h / SmmuMap.h / QcomSocConfig.h (L2 truth tables);
 *   - the stock SM8750 DT/DTBO: geniqup@8c0000 (QUP2 wrapper, clocks m-ahb gcc129 /
 *     s-ahb gcc130, iommus apps_smmu 0x423), serial@898000 (qcom,geni-uart, interrupts
 *     <0 461 4>, clock "se" gcc121, qup-uart14 pins), wcn7860-pmu (bt-enable-gpios
 *     pm8550ve-f gpio 3, wlan-enable-gpios tlmm 16, swctrl-gpios tlmm 18);
 *   - the SM8750 GCC driver's QUP2 branch votes, SE6 RCG/DFS table and parent map;
 *   - the PMIC GPIO (PGPIO) register layout, LV/MV subtypes 0x10..0x15;
 *   - the SPMI PMIC arbiter v7 geometry (APID map at CORE+0x2000, CNFG owner table).
 *
 * Hardware addresses below are window-local byte offsets relative to the 11 BoardNub
 * windows declared for "xiaomi,piano-bluetooth" in BootstrapDevices.def.
 */
#pragma once
#ifndef BLUETOOTH_BT_HARDWARE_H
#define BLUETOOTH_BT_HARDWARE_H

#include "types.h"
#include "BusMap.h"
#include "PinMap.h"
#include "SmmuMap.h"
#include "QcomSocConfig.h"

namespace bt {

/* ============================================================================================
 * 1. BoardNub windows (order MUST match BootstrapDevices.def bluetooth entry)
 * ============================================================================================ */
enum Window : UINT32 {
    kWinSe14Uart     = 0,  /* BOARD_BUS_SE14_4UART_BASE  0x00898000, 0x4000  QUP2 SE6 / UART14 */
    kWinQup2Wrap     = 1,  /* BOARD_BUS_QUP_WRAP2_BASE   0x008C0000, 0x2000  QUPv3 wrapper common */
    kWinGcc          = 2,  /* QCOM_SOC_GCC_BASE          0x00100000          GCC */
    kWinTlmm         = 3,  /* QCOM_SOC_TLMM_BASE         0x0F000000          TLMM */
    kWinAppsSmmu     = 4,  /* QCOM_SOC_APPS_SMMU_BASE    0x15000000          Apps SMMU */
    kWinCmdDb        = 5,  /* QCOM_SOC_CMD_DB_BASE       0x81C60000          AOP cmd-db */
    kWinRscDrv2      = 6,  /* QCOM_SOC_APPS_RSC_DRV2_BASE 0x16520000         RPMh DRV-2 */
    kWinSpmiCore     = 7,  /* QCOM_SOC_SPMI_CORE_BASE    0x0C400000          SPMI CORE */
    kWinSpmiCnfg     = 8,  /* QCOM_SOC_SPMI0_CNFG_BASE   0x0C42D000          SPMI0 CNFG */
    kWinSpmiObsrvr   = 9,  /* QCOM_SOC_SPMI_OBSRVR_BASE  0x0C440000          SPMI OBSRVR */
    kWinSpmiChnls    = 10, /* QCOM_SOC_SPMI_CHNLS_BASE   0x0C500000          SPMI CHNLS */
    kWindowCount     = 11
};
static_assert(kWindowCount == 11u, "BoardNub bluetooth exposes 11 windows");
static_assert(BOARD_BUS_SE14_4UART_BASE == 0x00898000ULL, "QUP2 SE6 window");
static_assert(BOARD_BUS_QUP_WRAP2_BASE == 0x008C0000ULL, "QUP2 wrapper window");
static_assert(BOARD_BUS_SE14_4UART_GIC_SPI == 461u, "UART14 GIC SPI 461");
static_assert(BOARD_SMMU_SID_QUPV3_2 == 0x423u, "QUP2 SMMU stream 0x423");

/* GIC INTID (SPI + 32) of UART14. */
constexpr UINT32 kUart14Spi = BOARD_BUS_SE14_4UART_GIC_SPI;      /* 461 */
constexpr UINT32 kUart14Intid = BOARD_BUS_SE14_4UART_GIC_SPI + 32u; /* 493 */

/* Minimum bytes each mapped window must provide for the accesses this driver makes. */
constexpr UINT32 kSeWindowBytes = BOARD_BUS_QUP_SE_SIZE;        /* 0x4000 */
constexpr UINT32 kWrapWindowBytes = BOARD_BUS_QUP_WRAP_SIZE;    /* 0x2000 */
constexpr UINT32 kGccAccessBytes = 0x24000u;                    /* up to branch 0x232B4 */
constexpr UINT32 kTlmmAccessBytes = 0x120000u;                  /* TLMM base + gpio 0..28 ctl/io */
constexpr UINT32 kSmmuAccessBytes = QCOM_SOC_APPS_SMMU_SIZE;
constexpr UINT32 kCmdDbBytes = QCOM_SOC_CMD_DB_SIZE;
constexpr UINT32 kRscDrv2Bytes = QCOM_SOC_APPS_RSC_DRV_SIZE;
constexpr UINT32 kSpmiCoreBytes = QCOM_SOC_SPMI_CORE_SIZE;
constexpr UINT32 kSpmiCnfgBytes = QCOM_SOC_SPMI_CNFG_SIZE;
constexpr UINT32 kSpmiObsBytes = QCOM_SOC_SPMI_OBSRVR_SIZE;
constexpr UINT32 kSpmiChnlsBytes = QCOM_SOC_SPMI_CHNLS_SIZE;

/* The QUPv3 wrapper's QUPV3_HW_VER register offset (major 31:28, minor 27:16, step 15:0). */
constexpr UINT32 kQupHwVersionReg = 0x004u;

/* ============================================================================================
 * 2. GCC: QUP2 wrapper votes, five branch CBCRs, SE6 RCG + DFS table
 * ============================================================================================ */
/* One shared set-only vote word, one bit per branch (OR into it, never clear). */
constexpr UINT32 kGccQup2VoteReg = 0x52010u;
constexpr UINT32 kVoteCore     = 1u << 0;
constexpr UINT32 kVoteSAhb     = 1u << 1;
constexpr UINT32 kVoteMAhb     = 1u << 2;
constexpr UINT32 kVoteCore2x   = 1u << 3;
constexpr UINT32 kVoteS6       = 1u << 10;
constexpr UINT32 kGccQup2VoteBits = kVoteCore | kVoteSAhb | kVoteMAhb | kVoteCore2x | kVoteS6;

struct Branch {
    const CHAR8 *name;
    UINT32       cbcr;   /* CBCR register offset inside GCC */
    UINT32       vote;   /* matching bit in kGccQup2VoteReg */
    BOOL         hwcg;   /* AHB branch may report CLK_OFF while hardware-gated */
};
constexpr Branch kBranches[] = {
    { "m-ahb",  0x23298u, kVoteMAhb,   TRUE  },
    { "s-ahb",  0x2329Cu, kVoteSAhb,   TRUE  },
    { "core",   0x232A0u, kVoteCore,   FALSE },
    { "core2x", 0x232B4u, kVoteCore2x, FALSE },
    { "s6",     0x1E76Cu, kVoteS6,     FALSE },
};
constexpr UINT32 kBranchCount = 5u;
enum BranchIndex : UINT32 { kBrMAhb = 0, kBrSAhb = 1, kBrCore = 2, kBrCore2x = 3, kBrS6 = 4 };

constexpr UINT32 kCbcrClkOff   = 1u << 31;
constexpr UINT32 kCbcrHwCtl    = 1u << 1;
constexpr UINT32 kCbcrEnable   = 1u << 0;

/* SE6 clock source: gcc_qupv3_wrap2_s6_clk_src, an RCG with DFS at 0x1E77C. */
constexpr UINT32 kGccS6Rcg = 0x1E77Cu;
constexpr UINT32 kRcgCmdOff       = 0x00u;
constexpr UINT32 kRcgCfgOff       = 0x04u;
constexpr UINT32 kRcgMOff         = 0x08u;
constexpr UINT32 kRcgNOff         = 0x0Cu;
constexpr UINT32 kRcgDOff         = 0x10u;
constexpr UINT32 kRcgDfsCmdOff    = 0x14u;
constexpr UINT32 kRcgDfsPerfOff   = 0x1Cu;  /* PERF_DFSR(l) = +0x1C + 4l */
constexpr UINT32 kRcgDfsMOff      = 0x5Cu;  /* PERF_M_DFSR(l) = +0x5C + 4l */
constexpr UINT32 kRcgDfsNOff      = 0x9Cu;  /* PERF_N_DFSR(l) = +0x9C + 4l */
constexpr UINT32 kRcgDfsLevels    = 8u;

/* Parent map 5 of gcc-sm8750.c. 0 = unknown/unused here. */
constexpr UINT32 kRcgParentHz[8] = {
    19200000u, 600000000u, 0u, 0u, 0u, 0u, 300000000u, 0u
};

/* CFG fields: half divider [4:0] (2d-1), source [10:8], M/N mode [13:12], hw ctl [20]. */
constexpr UINT32 kRcgCfgHalfMask   = 0x1Fu;
constexpr UINT32 kRcgCfgSourceShift = 8u;
constexpr UINT32 kRcgCfgSourceMask  = 7u;
constexpr UINT32 kRcgCfgModeShift   = 12u;
constexpr UINT32 kRcgCfgModeMask    = 3u;
constexpr UINT32 kRcgCfgHwCtl       = 1u << 20;
constexpr UINT32 kRcgCfgOwnedMask   = kRcgCfgHalfMask | (kRcgCfgSourceMask << kRcgCfgSourceShift) |
                                       (kRcgCfgModeMask << kRcgCfgModeShift) | kRcgCfgHwCtl;
constexpr UINT32 kRcgCmdUpdate   = 1u << 0;
constexpr UINT32 kRcgCmdRootOff  = 1u << 31;
constexpr UINT32 kRcgUpdatePolls = 500u;

struct RcgEntry {
    UINT32 hz;
    UINT8  source;        /* parent map 5 source index */
    UINT8  halfDivider;   /* CFG[4:0] (2 * divider - 1) */
    UINT16 m;
    UINT16 n;
};
constexpr RcgEntry kS6Table[] = {
    { 7372800u,   6u,  1u,  384u,  15625u },
    { 14745600u,  6u,  1u,  768u,  15625u },
    { 19200000u,  0u,  1u,  0u,    0u     },
    { 29491200u,  6u,  1u,  1536u, 15625u },
    { 32000000u,  6u,  1u,  8u,    75u    },
    { 48000000u,  6u,  1u,  4u,    25u    },
    { 51200000u,  6u,  1u,  64u,   375u   },
    { 64000000u,  6u,  1u,  16u,   75u    },
    { 75000000u,  6u,  7u,  0u,    0u     },
    { 80000000u,  6u,  1u,  4u,    15u    },
    { 96000000u,  6u,  1u,  8u,    25u    },
    { 100000000u, 1u,  11u, 0u,    0u     },
    { 102400000u, 6u,  1u,  128u,  375u   },
    { 112000000u, 6u,  1u,  28u,   75u    },
    { 117964800u, 6u,  1u,  6144u, 15625u },
    { 128000000u, 1u,  1u,  16u,   75u    },
};
constexpr UINT32 kS6RateCount = 16u;
static_assert(sizeof(kS6Table) / sizeof(kS6Table[0]) == kS6RateCount, "16 SE6 rates");

/* Baud rates used on this link: 115200 x 16 = 1.8432 MHz = 7.3728 MHz / 4;
 * 3200000 x 16 = 51.2 MHz = the 51.2 MHz table entry itself. */
constexpr UINT32 kInitBaud = 115200u;
constexpr UINT32 kMaxBaud = 3200000u;
constexpr UINT32 kMinBaud = 115200u;
constexpr UINT32 kUartOversampling = 16u;
constexpr UINT32 kSerClockDivMax = 0x0FFFu;

/* Decode an RCG output rate (parent map 5): 0 when the source or M/N is unusable. */
static inline UINT32 rcgRate(UINT32 cfg, UINT32 mReg, UINT32 nReg)
{
    UINT64 hz = kRcgParentHz[(cfg >> kRcgCfgSourceShift) & kRcgCfgSourceMask];
    const UINT32 hid = cfg & kRcgCfgHalfMask;
    const UINT32 mode = (cfg >> kRcgCfgModeShift) & kRcgCfgModeMask;

    if (hz == 0u) {
        return 0u;
    }
    if (hid != 0u) {
        hz = hz * 2u / (hid + 1u);
    }
    if (mode != 0u) {
        const UINT32 m = mReg & 0xFFFFu;
        const UINT32 n = ((~nReg) & 0xFFFFu) + m;
        if (m == 0u || n == 0u || m > n) {
            return 0u;
        }
        hz = hz * m / n;
    }
    return (UINT32)hz;
}

/* ============================================================================================
 * 3. TLMM: four UART pins (24..27) + read-only WLAN_EN (16) / SW_CTRL (18)
 * ============================================================================================ */
/* Pin n: CTL at gpioBase + n*0x1000 (pull [1:0] 0 none/1 down/2 keeper/3 up, function [5:2],
 * drive [8:6] = (v+1)*2 mA, output-enable [9]); IO at CTL+4 (input bit 0, output bit 1). */
constexpr UINT32 kTlmmGpioOffset = (UINT32)(BOARD_TLMM_GPIO_BASE - BOARD_TLMM_BASE); /* 0x100000 */
constexpr UINT32 kTlmmPinStride = BOARD_TLMM_GPIO_STRIDE;
constexpr UINT32 kTlmmPinCtlOff = BOARD_TLMM_GPIO_CTL_OFFSET;
constexpr UINT32 kTlmmPinIoOff = BOARD_TLMM_GPIO_IO_OFFSET;
constexpr UINT32 kTlmmFuncShift = 2u;
constexpr UINT32 kTlmmFuncMask = 0xFu;
constexpr UINT32 kTlmmDriveShift = 6u;
constexpr UINT32 kTlmmDriveMask = 7u;
constexpr UINT32 kTlmmOutputEnable = 1u << 9;
constexpr UINT32 kTlmmPullMask = 3u;
constexpr UINT32 kTlmmPullNone = 0u;
constexpr UINT32 kTlmmPullDown = 1u;
constexpr UINT32 kTlmmPullKeeper = 2u;
constexpr UINT32 kTlmmPullUp = 3u;
constexpr UINT32 kUartPinFunction = 1u;
constexpr UINT32 kUartDriveField = 0u;  /* (0 + 1) * 2 mA */
constexpr UINT32 kUartDriveMa = 2u;

struct PinFact {
    const CHAR8 *name;
    UINT32       gpio;
    UINT32       function;
    UINT32       pull;      /* DT state pull encoding */
    BOOL         writable;  /* this driver may configure it; FALSE = read-only */
};
constexpr PinFact kPins[] = {
    { "CTS",     BOARD_PIN_BT_UART_CTS_GPIO, kUartPinFunction, kTlmmPullDown, TRUE  },
    { "RTS",     BOARD_PIN_BT_UART_RTS_GPIO, kUartPinFunction, kTlmmPullDown, TRUE  },
    { "TX",      BOARD_PIN_BT_UART_TX_GPIO,  kUartPinFunction, kTlmmPullUp,   TRUE  },
    { "RX",      BOARD_PIN_BT_UART_RX_GPIO,  kUartPinFunction, kTlmmPullUp,   TRUE  },
    { "WLAN_EN", BOARD_PIN_WLAN_EN_GPIO,     0u,               kTlmmPullDown, FALSE },
    { "SW_CTRL", BOARD_PIN_BT_SW_GPIO,       0u,               kTlmmPullNone, FALSE },
};
constexpr UINT32 kPinCount = 6u;
enum PinIndex : UINT32 {
    kPinCts = 0, kPinRts = 1, kPinTx = 2, kPinRx = 3, kPinWlanEn = 4, kPinSwCtrl = 5
};
static_assert(BOARD_PIN_BT_UART_CTS_GPIO == 24u && BOARD_PIN_BT_UART_RTS_GPIO == 25u &&
              BOARD_PIN_BT_UART_TX_GPIO == 26u && BOARD_PIN_BT_UART_RX_GPIO == 27u,
              "UART pin map 24..27");
static_assert(BOARD_PIN_WLAN_EN_GPIO == 16u && BOARD_PIN_BT_SW_GPIO == 18u,
              "WLAN_EN / SW_CTRL pins");

/* ============================================================================================
 * 4. BT_EN: pm8550ve "f" (SPMI SID 5) GPIO 3 -> PPID 0x58A, PGPIO registers
 * ============================================================================================ */
constexpr UINT32 kBtEnSid = 5u;
constexpr UINT32 kBtEnPage = 0x8Au;                     /* 0x88 + (gpio 3 - 1) */
constexpr UINT16 kBtEnPpid = (UINT16)((kBtEnSid << 8) | kBtEnPage); /* 0x058A */
constexpr UINT32 kBtEnPpid32 = kBtEnPpid;
static_assert(kBtEnPpid == 0x58Au, "BT_EN PPID");

/* PGPIO register offsets. */
constexpr UINT8 kPgType = 0x04u;
constexpr UINT8 kPgSubtype = 0x05u;
constexpr UINT8 kPgStatus1 = 0x08u;
constexpr UINT8 kPgRtSts = 0x10u;
constexpr UINT8 kPgMode = 0x40u;
constexpr UINT8 kPgVin = 0x41u;
constexpr UINT8 kPgPull = 0x42u;
constexpr UINT8 kPgDigIn = 0x43u;
constexpr UINT8 kPgOutSrc = 0x44u;
constexpr UINT8 kPgDigOut = 0x45u;
constexpr UINT8 kPgEn = 0x46u;

/* The ONLY PGPIO registers this driver may ever write (defense-in-depth allow list). */
constexpr UINT8 kPgWriteRegs[] = { 0x41u, 0x42u, 0x40u, 0x44u, 0x46u };
constexpr UINT32 kPgWriteRegCount = 5u;

/* Register values used to drive BT_EN as a plain output high. */
constexpr UINT8 kPgTypeGpio = 0x10u;
constexpr UINT8 kPgSubtypeFirst = 0x10u;
constexpr UINT8 kPgSubtypeLast = 0x15u;
constexpr UINT8 kPgModeOutput = 1u;
constexpr UINT8 kPgVin1 = 1u;
constexpr UINT8 kPgPullNone = 5u;
constexpr UINT8 kPgOutLevel = 0x80u;
constexpr UINT8 kPgEnabled = 0x80u;

/* Timing: BT_EN low for 100 ms before it rises again if it was already high; the PMU
 * needs 50 ms after the enable pin rises before the controller answers. */
constexpr UINT32 kBtEnLowMs = 100u;
constexpr UINT32 kPmuPowerUpMs = 50u;

/* ============================================================================================
 * 5. Apps SMMU: stream 0x423 (QUPV3_2) — read-only survey geometry
 * ============================================================================================ */
constexpr UINT16 kSmmuSid = BOARD_SMMU_SID_QUPV3_2;      /* 0x423 */
constexpr UINT32 kSmmuIdr0 = 0x020u;
constexpr UINT32 kSmmuIdr1 = 0x024u;
constexpr UINT32 kSmmuIdr2 = 0x028u;
constexpr UINT32 kSmmuSmrBase = 0x800u;
constexpr UINT32 kSmmuS2CrBase = 0xC00u;
constexpr UINT32 kSmmuMaxSmr = 128u;
constexpr UINT32 kSmmuSmrValid = 1u << 31;
constexpr UINT32 kSmmuSidMask = BOARD_APPS_SMMU_SID_MASK;

/* ============================================================================================
 * 6. RPMh WCN rails: six shared PMU rails voted over the AOP cmd-db + APPS RSC DRV-2
 * ============================================================================================ */
struct RailFact {
    const CHAR8 *resource;  /* cmd-db / RPMh resource name */
    UINT32       millivolts; /* DT minimum set point */
};
constexpr RailFact kRails[] = {
    { "ldof3", 1800u }, /* pmu vddio      */
    { "ldof2", 1200u }, /* pmu vddio1p2   */
    { "smpf5", 876u  }, /* pmu vddaon     */
    { "smpd4", 876u  }, /* pmu vddig      */
    { "smpi7", 1312u }, /* pmu vddrfa1p2  */
    { "smpg3", 1864u }, /* pmu vddrfa1p8  */
};
constexpr UINT32 kRailCount = 6u;
constexpr UINT32 kRailVrmVoltageOff = 0u;
constexpr UINT32 kRailVrmEnableOff = 4u;
constexpr UINT32 kRailVrmModeOff = 8u;
constexpr UINT32 kRailVrmModeNpm = 7u;
constexpr UINT32 kRpmhSendTimeoutUs = 100000u;
constexpr UINT32 kRpmhSendPollUs = 10u;

/* ============================================================================================
 * 7. SPMI v7 on this board: bus 0 / EE 0 (AP) owns BT_EN
 * ============================================================================================ */
constexpr UINT32 kSpmiBus = 0u;
constexpr UINT32 kSpmiEeAp = 0u;      /* QCOM_SPMI_EE_AP */
constexpr UINT32 kSpmiReadTries = 4u;

/* ============================================================================================
 * 8. WCN7860 controller link (boot-time defaults; oper baud comes from FEATURE_PARAM_BT_BAUD)
 * ============================================================================================ */
constexpr UINT32 kQcaSegmentMax = 243u;     /* firmware bytes per EDL segment command */
constexpr UINT32 kFirmwareMaxBytes = 16u * 1024u; /* NVM buffer ceiling */
constexpr UINT8 kStockRom = 0x20u;          /* gngbtfw20.mbn / gngbtnv20.* */
constexpr UINT32 kLoopbackBytes = 6u;
constexpr UINT8 kLoopbackPattern[kLoopbackBytes] = { 0x55u, 0xAAu, 0x00u, 0xFFu, 0x31u, 0x7Eu };
constexpr UINT32 kLoopbackTimeoutUs = 2000u;
constexpr UINT32 kUartTimeoutUs = 20000u;

/* QUPv3 HW version at which the UART samples 16 times per bit. */
constexpr UINT32 kQupVersion25 = 0x20050000u;

/* ============================================================================================
 * 9. Small pure helpers
 * ============================================================================================ */
static inline UINT32 tlmmCtlOffset(UINT32 gpio)
{
    return kTlmmGpioOffset + gpio * kTlmmPinStride + kTlmmPinCtlOff;
}
static inline UINT32 tlmmIoOffset(UINT32 gpio)
{
    return kTlmmGpioOffset + gpio * kTlmmPinStride + kTlmmPinIoOff;
}

/* TRUE for the four UART pads only. WLAN_EN (16) and SW_CTRL (18) are NEVER writable. */
static inline BOOL tlmmPinWritable(UINT32 gpio)
{
    return (gpio == BOARD_PIN_BT_UART_CTS_GPIO || gpio == BOARD_PIN_BT_UART_RTS_GPIO ||
            gpio == BOARD_PIN_BT_UART_TX_GPIO || gpio == BOARD_PIN_BT_UART_RX_GPIO) ? TRUE : FALSE;
}

/* TRUE only for the five BT_EN PGPIO registers in kPgWriteRegs. */
static inline BOOL pgWriteRegAllowed(UINT8 reg)
{
    for (UINT32 i = 0u; i < kPgWriteRegCount; ++i) {
        if (kPgWriteRegs[i] == reg) {
            return TRUE;
        }
    }
    return FALSE;
}

} /* namespace bt */

#endif /* BLUETOOTH_BT_HARDWARE_H */
