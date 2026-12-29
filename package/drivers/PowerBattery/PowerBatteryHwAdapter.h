/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PowerBatteryHwAdapter.h — L1 hardware adapter for PowerBattery (Phase 1, zero IOKit).
 *
 * Binds PowerBatteryBusOps directly to L1 Qcom subsystems:
 *   - QcomBitI2c + QcomTlmm for open-drain dual BQ27Z561 + SC8541 monitoring:
 *       SE5  : GPIO 52 SDA / GPIO 53 SCL (Pack 0 @ 0x55 + SC8541 @ 0x6A)
 *       SE11 : GPIO 12 SDA / GPIO 13 SCL (Pack 1 @ 0x55)
 *   - QcomSpmiV7 + QcomBusArbiter ('PWRB') for strictly read-only SPMI0 survey:
 *       PMK8550 (SID 0): RTC_RW (0x061), SDAM2 (0x071), PON_HLOS (0x013),
 *                        PON history SDAM5/SDAM6 (0x074 / 0x075)
 *       PMIH010x (SID 7): REVID (0x701), charger/Type-C discovery
 *
 * Defense-in-depth hardware gates (enforced on BOTH bind() and bindIo()):
 *   - SPMI0 write gate: admits ONLY bus 0, QCOM_SPMI_WIN_OBSRVR, OBS_CMD offset, and
 *     QCOM_SPMI_OP_EXT_READL opcode. CHNLS/CORE/CNFG/INTR writes are always blocked.
 *   - TLMM write gate: blocks ALL writes while bit-bang I2C is disabled (Stage 0/1). When
 *     enabled (Stage 2/3), admits ONLY CFG or IO-low (IO_OUT == 0) on {12, 13, 52, 53}.
 *     GPIO 68, 112, 113, reserved pads, and all other pins are strictly unreachable.
 *
 * Zero heap allocation, zero static constructors, zero floating point, zero IOKit.
 */
#pragma once
#ifndef PIANO_POWER_BATTERY_HW_ADAPTER_H
#define PIANO_POWER_BATTERY_HW_ADAPTER_H

#include "types.h"
#include "PowerBatteryDriver.h"
#include "Bq27z561Protocol.h"
#include "Sc8541Safety.h"
#include "Board/BusMap.h"
#include "Board/PinMap.h"
#include "Board/PowerMap.h"
#include "pinctrl/QcomTlmm.h"
#include "pinctrl/QcomBitI2c.h"
#include "spmi/QcomSpmiV7.h"
#include "arbiter/QcomBusArbiter.h"

namespace pianopower {

constexpr UINT32 kPowerArbiterOwnerTag = QCOM_ARBITER_TAG('P', 'W', 'R', 'B');

/* Verified PMIC PPIDs (pmk8550.dtsi, pmih010x.dtsi, PmicRtc.h, PonHistory.h, ChargerPmic.h). */
constexpr UINT16 kPmkRtcPpid           = 0x061u;
constexpr UINT16 kPmkSdam2Ppid         = 0x071u;
constexpr UINT16 kPmkPonHlosPpid       = 0x013u;
constexpr UINT16 kPmkPonHist0Ppid      = 0x074u;
constexpr UINT16 kPmkPonHist1Ppid      = 0x075u;
constexpr UINT16 kPmihRevidPpid        = 0x701u;
constexpr UINT8  kPmihSid              = 7u;

/* Minimum accepted mapped window lengths. */
constexpr UINT32 kMinSpmiCoreSize      = QCOM_SOC_SPMI_CORE_SIZE;
constexpr UINT32 kMinSpmiCnfgSize      = QCOM_SOC_SPMI_CNFG_SIZE;
constexpr UINT32 kMinSpmiObsrvrSize    = QCOM_SPMI_MAX_APIDS * QCOM_SPMI_OBS_STRIDE;
constexpr UINT32 kMinTlmmGpioSize      =
    (BOARD_PIN_BQ27_SLAVE_CTL_GPIO + 1u) * BOARD_TLMM_GPIO_STRIDE;

constexpr UINT32 kPowerSurveyGpios[PIANO_POWER_GPIO_SURVEY_COUNT] = {
    BOARD_PIN_SC8541_INT_GPIO,      /* 68  */
    BOARD_PIN_BQ27_MASTER_CTL_GPIO, /* 112 */
    BOARD_PIN_BQ27_SLAVE_CTL_GPIO,  /* 113 */
    BOARD_PIN_SE5_I2C_SDA_GPIO,     /* 52  */
    BOARD_PIN_SE5_I2C_SCL_GPIO,     /* 53  */
    BOARD_PIN_SE11_I2C_SDA_GPIO,    /* 12  */
    BOARD_PIN_SE11_I2C_SCL_GPIO,    /* 13  */
};

struct HwMmioWindow {
    volatile UINT32 *words;
    UINT32           sizeBytes;
    UINT32           outOfRangeReads;
    UINT32           outOfRangeWrites;
};

/* Production binding: mapped SPMI0 CORE/CNFG/OBSRVR (NO CHNLS!) and TLMM GPIO block
 * (already shifted to 0x0F100000). */
struct HwAdapterConfig {
    VOID                 *spmiCoreBase;
    UINT32                spmiCoreSize;
    VOID                 *spmiCnfgBase;
    UINT32                spmiCnfgSize;
    VOID                 *spmiObsrvrBase;
    UINT32                spmiObsrvrSize;
    VOID                 *tlmmBase;
    UINT32                tlmmSize;
    QcomBusArbiter       *arbiter;        /* NULL -> qcomBusArbiterGlobal() */
    QcomArbiterNowTicksFn nowTicks;       /* NULL -> archTimerNowTicks */
    VOID                (*delayUs)(VOID *ctx, UINT32 us);
    UINT64              (*nowContinuousUs)(VOID *ctx);
    VOID                 *timeCtx;
};

/* Callback binding for host tests (same read-only SPMI + TLMM gates apply). */
struct HwAdapterIo {
    QcomSpmiIo            spmi;
    QcomRegIo             tlmm;
    UINT32                tlmmSize;
    QcomBusArbiter       *arbiter;        /* NULL -> qcomBusArbiterGlobal() */
    QcomArbiterNowTicksFn nowTicks;       /* NULL -> archTimerNowTicks */
    VOID                (*delayUs)(VOID *ctx, UINT32 us);
    UINT64              (*nowContinuousUs)(VOID *ctx);
    VOID                 *timeCtx;
};

class HwAdapter {
public:
    VOID reset();
    BOOL bind(const HwAdapterConfig &config);
    BOOL bindIo(const HwAdapterIo &io);

    BOOL bound() const { return bound_; }
    BOOL bitI2cEnabled() const { return bitI2cEnabled_; }
    const PowerBatteryBusOps *busOps() const { return &ops_; }

    UINT32 outOfRangeReads() const;
    UINT32 outOfRangeWrites() const;
    UINT32 blockedSpmiWrites() const { return blockedSpmiWrites_; }
    UINT32 blockedTlmmWrites() const { return blockedTlmmWrites_; }
    UINT32 tlmmWriteCount() const { return tlmmWriteCount_; }

private:
    BOOL bindCommon(const HwAdapterIo &io);

    static VOID  SetBitI2cEnabledCb(VOID *ctx, BOOL enabled);
    static BOOL  SurveySpmiCb(VOID *ctx, PowerSpmiSurvey *out);
    static BOOL  SurveyGpiosCb(VOID *ctx, PowerGpioSurvey *out);
    static BOOL  ReadGaugeWordCb(VOID *ctx, UINT32 packIndex, UINT8 cmd, UINT16 *outWord);
    static BOOL  ReadSc8541RegCb(VOID *ctx, UINT8 reg, UINT8 *outVal);
    static BOOL  ReadSc8541BlockCb(VOID *ctx, UINT8 reg, UINT8 *dst, UINT32 len);
    static INT32 ReadSc8541IntCb(VOID *ctx);
    static UINT64 NowContinuousUsCb(VOID *ctx);

    static UINT32 SpmiMmioRead(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset);
    static VOID   SpmiMmioWrite(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                                UINT32 value);
    static UINT32 TlmmMmioRead(VOID *ctx, UINT32 offset);
    static VOID   TlmmMmioWrite(VOID *ctx, UINT32 offset, UINT32 value);

    static UINT32 SpmiGateRead(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset);
    static VOID   SpmiGateWrite(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                                UINT32 value);
    static VOID   SpmiGateDelay(VOID *ctx, UINT32 us);
    static UINT32 TlmmGateRead(VOID *ctx, UINT32 offset);
    static VOID   TlmmGateWrite(VOID *ctx, UINT32 offset, UINT32 value);
    static UINT64 ArbiterNowTicks(VOID *ctx);
    static VOID   ArbiterDelayUs(VOID *ctx, UINT32 us);

    HwMmioWindow        spmiWindows_[3]; /* 0: CORE, 1: CNFG0, 2: OBSRVR */
    HwMmioWindow        tlmmWindow_;
    QcomSpmiIo          spmiRawIo_;
    QcomSpmiIo          spmiGateIo_;
    QcomRegIo           tlmmRawIo_;
    QcomRegIo           tlmmGateIo_;
    QcomTlmm            tlmm_;
    QcomBitI2cTlmmCtx   se5TlmmCtx_;
    QcomBitI2cTlmmCtx   se11TlmmCtx_;
    QcomBitI2c          se5Bus_;
    QcomBitI2c          se11Bus_;
    QcomBusArbiter     *arbiter_;
    QcomArbiterNowTicksFn nowTicks_;
    VOID              (*delayUs_)(VOID *ctx, UINT32 us);
    UINT64            (*nowContinuousUs_)(VOID *ctx);
    VOID               *timeCtx_;
    PowerBatteryBusOps  ops_;
    UINT32              blockedSpmiWrites_;
    UINT32              blockedTlmmWrites_;
    UINT32              tlmmWriteCount_;
    BOOL                bitI2cEnabled_;
    BOOL                bound_;
};

} /* namespace pianopower */

#endif /* PIANO_POWER_BATTERY_HW_ADAPTER_H */
