/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* KeyboardHwAdapter.h — Hardware adapter binding KeyboardPlatformOps to SM8750 L1 blocks:
 *   - QcomTlmm + QcomBitI2c on SE6 GPIO 56 (SDA) / GPIO 57 (SCL) for WN8030 @ 0x4C;
 *   - Hall switches GPIO 80 (lid_hall) / GPIO 11 (table_hall), active low;
 *   - Control/IRQ/status GPIOs 95 (status), 97 (irq), 188 (rst, active low), 3 (sleep, active low);
 *   - QcomRpmh + QcomBusArbiter ('KEYB') for "ldob11" (1800 mV) and "ldob14" (3296 mV).
 *
 * Stage 1 surveyReadOnly() performs zero TLMM writes, zero I2C traffic, and zero RPMh votes.
 * Power-down asserts SLEEP/RST low, floats SDA/SCL (PULL_NONE) before disabling ldob14/ldob11
 * to prevent leakage into an unpowered MCU. Zero heap, zero static constructors, zero IOKit.
 */
#pragma once
#ifndef PIANO_KEYBOARD_HW_ADAPTER_H
#define PIANO_KEYBOARD_HW_ADAPTER_H

#include "types.h"
#include "KeyboardDriver.h"
#include "Wn8030Protocol.h"
#include "Board/BusMap.h"
#include "Board/PinMap.h"
#include "pinctrl/QcomTlmm.h"
#include "pinctrl/QcomBitI2c.h"
#include "rpmh/QcomRpmh.h"
#include "arbiter/QcomBusArbiter.h"

namespace pianokeyboard {

constexpr UINT32 kHwArbiterTag      = QCOM_ARBITER_TAG('K', 'E', 'Y', 'B');
constexpr UINT32 kHwTlmmMinSpan     = (BOARD_PIN_NANOSIC_RST_GPIO + 1u) * BOARD_TLMM_GPIO_STRIDE;
constexpr UINT32 kHwRpmhTimeoutUs   = 100000u;
constexpr UINT32 kHwRpmhPollUs      = 10u;
constexpr UINT64 kHwRpmhLockWaitTicks = 38400000ULL; /* 2 s @ 19.2 MHz */
constexpr UINT64 kHwRpmhTakeoverTicks = 38400000ULL;
constexpr UINT32 kHwDefaultHalfBitUs  = 5u;
constexpr UINT32 kHwDefaultResetMs    = 500u;
constexpr UINT32 kHwDefaultSleepMs    = 50u;

struct HwMmioWindow {
    volatile UINT32 *words;
    UINT32           sizeBytes;
    UINT32           outOfRangeReads;
    UINT32           outOfRangeWrites;
};

/* Production mapping config matching BootstrapDevices.def (5 windows). */
struct HwAdapterConfig {
    VOID           *se6Base;
    UINT32          se6Size;
    VOID           *se13Base;
    UINT32          se13Size;
    VOID           *tlmmBase;       /* GPIO 0 control block (0x0F100000) */
    UINT32          tlmmSize;
    const VOID     *cmdDbBase;      /* optional QCOM_SOC_CMD_DB_BASE */
    UINT32          cmdDbSize;
    VOID           *rscBase;        /* optional QCOM_SOC_APPS_RSC_DRV2_BASE */
    UINT32          rscSize;
    QcomBusArbiter *arbiter;        /* optional; defaults to qcomBusArbiterGlobal() */
    VOID          (*delayUs)(VOID *ctx, UINT32 us);
    VOID          (*sleepMs)(VOID *ctx, UINT32 ms);
    UINT64        (*nowMs)(VOID *ctx);
    UINT64        (*nowTicks)(VOID *ctx);
    VOID           *cbCtx;
    UINT32          halfBitUs;      /* 0 -> kHwDefaultHalfBitUs */
    UINT32          resetReleaseMs; /* 0 -> kHwDefaultResetMs */
    UINT32          sleepReleaseMs; /* 0 -> kHwDefaultSleepMs */
};

/* Callback-injected config for host tests (fake TLMM, fake cmd-db, fake RSC). */
struct HwAdapterIo {
    QcomRegIo       tlmm;
    UINT32          tlmmSize;
    const UINT8    *cmdDb;          /* optional */
    UINT32          cmdDbSize;
    QcomRegIo       rsc;            /* optional */
    UINT32          rscSize;
    QcomBusArbiter *arbiter;        /* optional; defaults to qcomBusArbiterGlobal() */
    VOID          (*delayUs)(VOID *ctx, UINT32 us);
    VOID          (*sleepMs)(VOID *ctx, UINT32 ms);
    UINT64        (*nowMs)(VOID *ctx);
    UINT64        (*nowTicks)(VOID *ctx);
    VOID           *cbCtx;
    UINT32          halfBitUs;      /* 0 -> kHwDefaultHalfBitUs */
    UINT32          resetReleaseMs; /* 0 -> kHwDefaultResetMs */
    UINT32          sleepReleaseMs; /* 0 -> kHwDefaultSleepMs */
    BOOL            skipBootDelays; /* host-test convenience: skip multi-ms power waits */
};

class HwAdapter {
public:
    VOID reset();
    BOOL bind(const HwAdapterConfig &config);
    BOOL bindIo(const HwAdapterIo &io);

    BOOL bound() const { return bound_; }
    const KeyboardPlatformOps *platformOps() const { return &ops_; }
    const QcomTlmm *tlmm() const { return &tlmm_; }
    const QcomBitI2c *bitI2c() const { return &bitI2c_; }
    BOOL railsEnabled() const { return railsEnabled_; }

    UINT32 outOfRangeReads() const;
    UINT32 outOfRangeWrites() const;
    UINT32 tlmmReadCount() const { return tlmmReads_; }
    UINT32 tlmmWriteCount() const { return tlmmWrites_; }
    UINT32 rpmhReadCount() const { return rpmhReads_; }
    UINT32 rpmhWriteCount() const { return rpmhWrites_; }
    UINT32 i2cTxCount() const { return i2cTxCount_; }
    UINT32 i2cRxCount() const { return i2cRxCount_; }

private:
    BOOL bindCommon(const HwAdapterIo &io);
    BOOL parseRailsAndRsc(KeyboardSurveySnapshot *out);
    BOOL sendVrmEnable(const QcomRpmhResource &res, UINT32 mv);
    BOOL sendVrmDisable(const QcomRpmhResource &res);
    BOOL enableRails();
    VOID disableRails();
    VOID claimPinIfEgpio(UINT32 gpio);
    BOOL driveOutput(UINT32 gpio, UINT32 pull, BOOL level);
    BOOL setInput(UINT32 gpio, UINT32 pull);
    BOOL probeWn8030();
    VOID sleepHelper(UINT32 ms);
    VOID delayHelper(UINT32 us);

    /* Platform ops trampolines. */
    static BOOL SurveyReadOnlyCb(VOID *ctx, KeyboardSurveySnapshot *out);
    static BOOL PowerUpAndProbeCb(VOID *ctx);
    static VOID PowerDownCb(VOID *ctx);
    static BOOL ReadHallCb(VOID *ctx, KeyboardHallState *out);
    static INT32 ReadIrqLevelCb(VOID *ctx);
    static BOOL SetSleepLineCb(VOID *ctx, BOOL assertSleep);
    static BOOL I2cWriteCommandCb(VOID *ctx, const UINT8 cmd66[66]);
    static BOOL I2cReadFrameCb(VOID *ctx, UINT8 outFrame68[68]);
    static VOID SleepMsCb(VOID *ctx, UINT32 ms);
    static UINT64 NowMsCb(VOID *ctx);

    /* L1 register/timing trampolines. */
    static UINT32 TlmmMmioRead(VOID *ctx, UINT32 offset);
    static VOID   TlmmMmioWrite(VOID *ctx, UINT32 offset, UINT32 value);
    static UINT32 RscMmioRead(VOID *ctx, UINT32 offset);
    static VOID   RscMmioWrite(VOID *ctx, UINT32 offset, UINT32 value);
    static VOID   DelayUsTrampoline(VOID *ctx, UINT32 us);
    static UINT64 RpmhNowTicksTrampoline(VOID *ctx);
    static VOID   RpmhDelayUsTrampoline(VOID *ctx, UINT32 us);

    HwMmioWindow        tlmmWindow_;
    HwMmioWindow        rscWindow_;
    QcomRegIo           tlmmIo_;
    QcomRegIo           rscIo_;
    QcomRegIo           rscIoExt_;
    BOOL                useRscIoExt_;
    QcomTlmm            tlmm_;
    QcomBitI2cTlmmCtx   bitI2cCtx_;
    QcomBitI2c          bitI2c_;
    const UINT8        *cmdDb_;
    UINT32              cmdDbSize_;
    QcomRpmhResource    railLdob11_;
    QcomRpmhResource    railLdob14_;
    QcomRpmhRscInfo     rscInfo_;
    QcomRpmhTcsLayout   rscLayout_;
    QcomBusArbiter     *arbiter_;
    KeyboardPlatformOps ops_;

    VOID              (*delayUs_)(VOID *ctx, UINT32 us);
    VOID              (*sleepMs_)(VOID *ctx, UINT32 ms);
    UINT64            (*nowMs_)(VOID *ctx);
    UINT64            (*nowTicks_)(VOID *ctx);
    VOID               *cbCtx_;
    UINT32              halfBitUs_;
    UINT32              resetReleaseMs_;
    UINT32              sleepReleaseMs_;
    UINT32              pinCfgSaved_[PIANO_KEYBOARD_SURVEY_PIN_COUNT];

    UINT32              tlmmReads_;
    UINT32              tlmmWrites_;
    UINT32              rpmhReads_;
    UINT32              rpmhWrites_;
    UINT32              i2cTxCount_;
    UINT32              i2cRxCount_;
    BOOL                tlmmReady_;
    BOOL                bitI2cReady_;
    BOOL                hasCmdDb_;
    BOOL                hasRsc_;
    BOOL                railsParsed_;
    BOOL                rscReady_;
    BOOL                railsEnabled_;
    BOOL                skipBootDelays_;
    BOOL                bound_;
};

} /* namespace pianokeyboard */

#endif /* PIANO_KEYBOARD_HW_ADAPTER_H */
