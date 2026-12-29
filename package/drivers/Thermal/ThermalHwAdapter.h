/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ThermalHwAdapter.h — hardware adapter binding ThermalOps to:
 *   1. 4x SM8750 TSENS v2 controllers (strictly read-only via QcomTsens);
 *   2. PMK8550 ADC5-Gen3 SDAM PPID 0x090 via QcomAdc5Gen3 + QcomSpmiV7 + QcomBusArbiter
 *      serialized under QCOM_ARBITER_TAG('T','H','R','M');
 *   3. CPUCP SCMI PERF (protocol 0x13) via QcomScmiPerf (doorbell at TX + 0x104).
 *
 * Zero IOKit, zero heap, zero static constructors, zero floating point.
 */
#pragma once
#ifndef PIANO_THERMAL_HW_ADAPTER_H
#define PIANO_THERMAL_HW_ADAPTER_H

#include "types.h"
#include "ThermalDriver.h"
#include "ThermalPolicy.h"
#include "QcomSocConfig.h"
#include "time/ArchTimer.h"
#include "arbiter/QcomBusArbiter.h"
#include "spmi/QcomSpmiV7.h"
#include "adc/QcomAdc5Gen3.h"
#include "tsens/QcomTsens.h"
#include "scmi/QcomScmiPerf.h"

namespace pianothermal {

constexpr UINT32 kThermalArbiterTag = QCOM_ARBITER_TAG('T', 'H', 'R', 'M');
constexpr UINT32 kCpucpDoorbellOffset =
    0x100u + 8u * QCOM_SOC_SCMI_MBOX_TX_CH + 4u; /* 0x104 */
/* Acquire timeout is half the 20 ms stale-owner takeover window so fresh contention
 * times out cleanly while genuinely stale locks are taken over boundedly. */
constexpr UINT64 kSpmiLockTimeoutTicks = QCOM_ARBITER_SPMI_TAKEOVER_TICKS / 2u;
constexpr UINT64 kSpmiLockTakeoverTicks = QCOM_ARBITER_SPMI_TAKEOVER_TICKS;
constexpr UINT32 kAdcReadyMaxPolls = 150u;
constexpr UINT32 kAdcEocMaxPolls   = 600u;
constexpr UINT32 kScmiFreeWaitUs   = 10000u;
constexpr UINT32 kScmiReplyWaitUs  = 50000u;

struct HwMmioWindow {
    volatile UINT32 *words;
    UINT32           sizeBytes;
    UINT32           outOfRangeReads;
    UINT32           outOfRangeWrites;
    UINT32           refusedWrites;
};

/* Production binding from mapped virtual windows (matching BootstrapDevices.def). */
struct HwAdapterConfig {
    VOID           *tsensTmBase[QCOM_SOC_TSENS_COUNT];
    UINT32          tsensTmSize[QCOM_SOC_TSENS_COUNT];
    VOID           *tsensSrotBase[QCOM_SOC_TSENS_COUNT];
    UINT32          tsensSrotSize[QCOM_SOC_TSENS_COUNT];

    VOID           *spmiCoreBase;
    UINT32          spmiCoreSize;
    VOID           *spmiCnfgBase;
    UINT32          spmiCnfgSize;
    VOID           *spmiObsrvrBase;
    UINT32          spmiObsrvrSize;
    VOID           *spmiChnlsBase;
    UINT32          spmiChnlsSize;

    VOID           *scmiShmemBase;
    UINT32          scmiShmemSize;
    VOID           *cpucpTxBase;
    UINT32          cpucpTxSize;

    QcomBusArbiter *arbiter;
    UINT64        (*nowTicks)(VOID *ctx);
    UINT64        (*nowUs)(VOID *ctx);
    VOID          (*delayUs)(VOID *ctx, UINT32 us);
    VOID           *timeCtx;
};

/* Host-test / injected-IO binding with caller-provided register callbacks. */
struct HwAdapterIo {
    QcomRegIo       tsensTm[QCOM_SOC_TSENS_COUNT];
    QcomRegIo       tsensSrot[QCOM_SOC_TSENS_COUNT];

    BOOL            hasSpmi;
    BOOL            hasSpmiChnls;
    QcomSpmiIo      spmi;

    BOOL            hasScmi;
    QcomScmiIo      scmi;

    QcomBusArbiter *arbiter;
    UINT64        (*nowTicks)(VOID *ctx);
    UINT64        (*nowUs)(VOID *ctx);
    VOID          (*delayUs)(VOID *ctx, UINT32 us);
    VOID           *timeCtx;
};

class HwAdapter {
public:
    VOID reset();

    BOOL bind(const HwAdapterConfig &config);
    BOOL bindIo(const HwAdapterIo &io);

    const ThermalOps *thermalOps() const { return &ops_; }

    BOOL   bound() const { return bound_; }
    BOOL   spmiReady() const { return spmiReady_; }
    BOOL   spmiChnlsReady() const { return spmiChnlsReady_; }
    BOOL   scmiReady() const { return scmiReady_; }
    BOOL   adcSdamValid() const { return adcSdamValid_; }
    BOOL   adcEe0Owned() const { return adcEe0Owned_; }
    UINT32 adcApid() const { return adcApid_; }
    UINT32 adcOwner() const { return adcOwner_; }

    UINT32 tsensWriteAttempts() const;
    UINT32 spmiWriteRefusals() const { return spmiWriteRefusals_; }
    UINT32 scmiDoorbells() const { return scmiDoorbells_; }
    UINT32 outOfRangeReads() const;
    UINT32 outOfRangeWrites() const;

private:
    BOOL bindCommon(const HwAdapterIo &io);

    /* Bounds-checked volatile MMIO callbacks. */
    static UINT32 WinRead32(HwMmioWindow *w, UINT32 offset);
    static VOID   WinWrite32(HwMmioWindow *w, UINT32 offset, UINT32 value);
    static UINT32 TsensMmioRead(VOID *ctx, UINT32 offset);
    static VOID   TsensMmioWrite(VOID *ctx, UINT32 offset, UINT32 value);
    static UINT32 SpmiMmioRead(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset);
    static VOID   SpmiMmioWrite(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                                UINT32 value);
    static UINT32 ScmiMmioRead(VOID *ctx, UINT32 offset);
    static VOID   ScmiMmioWrite(VOID *ctx, UINT32 offset, UINT32 value);
    static VOID   ScmiMmioRing(VOID *ctx);
    static UINT64 ScmiNowUs(VOID *ctx);
    static VOID   ScmiPauseUs(VOID *ctx, UINT32 us);
    static UINT32 WrappedScmiRead(VOID *ctx, UINT32 offset);
    static VOID   WrappedScmiWrite(VOID *ctx, UINT32 offset, UINT32 value);
    static VOID   WrappedScmiRing(VOID *ctx);
    static UINT64 WrappedScmiNowUs(VOID *ctx);
    static VOID   WrappedScmiPause(VOID *ctx, UINT32 us);
    static UINT64 AdapterNowTicks(VOID *ctx);
    static UINT64 AdapterNowUs(VOID *ctx);
    static VOID   AdapterDelayUs(VOID *ctx, UINT32 us);
    static UINT64 DefaultNowTicks(VOID *ctx);
    static UINT64 DefaultNowUs(VOID *ctx);

    /* ThermalOps callbacks. */
    static BOOL ReadTsensStatusCb(VOID *ctx, UINT32 ctrl, UINT32 sensor, UINT32 *outRaw);
    static BOOL ReadTsensSrotCb(VOID *ctx, UINT32 ctrl, UINT32 *outVersion, UINT32 *outCtrl);
    static BOOL SurveyAdcCb(VOID *ctx, BOOL *outSdamValid, BOOL *outEe0Owned);
    static BOOL ConvertAdcCb(VOID *ctx, UINT32 channelIndex, INT32 *outMilliC);
    static BOOL SurveyScmiCb(VOID *ctx, BOOL *outChannelFree);
    static BOOL DescribeLevelsCb(VOID *ctx, UINT32 domain, UINT32 *outLevels,
                                 UINT32 maxLevels, UINT32 *outCount);
    static BOOL SetLevelCb(VOID *ctx, UINT32 domain, UINT32 level);
    static UINT64 NowUsCb(VOID *ctx);

    /* Internal SDAM helpers (caller holds arbiter_->spmiLock). */
    INT32 sdamRead(UINT8 reg, UINT8 *dst, UINT32 len);
    INT32 sdamWrite(UINT8 reg, const UINT8 *src, UINT32 len);
    INT32 sdamWaitReady();
    INT32 sdamClearStatus(UINT8 clearReg, UINT8 value);

    HwMmioWindow    tsensTmWin_[QCOM_SOC_TSENS_COUNT];
    HwMmioWindow    tsensSrotWin_[QCOM_SOC_TSENS_COUNT];
    HwMmioWindow    spmiCoreWin_;
    HwMmioWindow    spmiCnfgWin_;
    HwMmioWindow    spmiObsrvrWin_;
    HwMmioWindow    spmiChnlsWin_;
    HwMmioWindow    scmiShmemWin_;
    HwMmioWindow    cpucpTxWin_;

    QcomRegIo       tsensTmIo_[QCOM_SOC_TSENS_COUNT];
    QcomRegIo       tsensSrotIo_[QCOM_SOC_TSENS_COUNT];
    QcomSpmiIo      spmiIo_;
    QcomScmiIo      scmiOrigIo_;
    QcomScmiIo      scmiIo_;
    QcomScmiChannel scmiChannel_;
    QcomBusArbiter *arbiter_;

    UINT64        (*nowTicks_)(VOID *ctx);
    UINT64        (*nowUs_)(VOID *ctx);
    VOID          (*delayUs_)(VOID *ctx, UINT32 us);
    VOID           *timeCtx_;

    ThermalOps      ops_;
    BOOL            bound_;
    BOOL            spmiReady_;
    BOOL            spmiChnlsReady_;
    BOOL            scmiReady_;
    BOOL            adcSdamValid_;
    BOOL            adcEe0Owned_;
    UINT32          adcApid_;
    UINT32          adcOwner_;
    UINT32          spmiWriteRefusals_;
    UINT32          scmiDoorbells_;
};

} /* namespace pianothermal */

#endif /* PIANO_THERMAL_HW_ADAPTER_H */
