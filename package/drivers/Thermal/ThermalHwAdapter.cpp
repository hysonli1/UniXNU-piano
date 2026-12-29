/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ThermalHwAdapter.cpp — SM8750 TSENS v2, PMK8550 ADC5-Gen3 SDAM + SPMI v7 + BusArbiter,
 * and CPUCP SCMI PERF adapter implementation.
 *
 * Zero IOKit, zero heap, zero static constructors, zero floating point.
 */
#include "types.h"
#include "ThermalHwAdapter.h"

namespace pianothermal {

namespace {

constexpr UINT32 kSdamStatusBytes = 5u; /* 0x46 STATUS1 .. 0x4A EOC_STS */

inline BOOL WindowRangeOk(const HwMmioWindow *w, UINT32 offset)
{
    if (w == 0 || w->words == 0 || (offset & 3u) != 0u) {
        return FALSE;
    }
    if (offset > w->sizeBytes || (w->sizeBytes - offset) < 4u) {
        return FALSE;
    }
    return TRUE;
}

} /* namespace */

VOID HwAdapter::reset()
{
    UINT8 *p = reinterpret_cast<UINT8 *>(this);
    for (UINTN i = 0u; i < sizeof(HwAdapter); ++i) {
        p[i] = 0u;
    }
}

UINT32 HwAdapter::WinRead32(HwMmioWindow *w, UINT32 offset)
{
    if (WindowRangeOk(w, offset) == FALSE) {
        if (w != 0) {
            w->outOfRangeReads++;
        }
        return 0u;
    }
    return w->words[offset >> 2];
}

VOID HwAdapter::WinWrite32(HwMmioWindow *w, UINT32 offset, UINT32 value)
{
    if (WindowRangeOk(w, offset) == FALSE) {
        if (w != 0) {
            w->outOfRangeWrites++;
        }
        return;
    }
    w->words[offset >> 2] = value;
}

UINT32 HwAdapter::TsensMmioRead(VOID *ctx, UINT32 offset)
{
    return WinRead32(static_cast<HwMmioWindow *>(ctx), offset);
}

VOID HwAdapter::TsensMmioWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    /* TSENS v2 is strictly read-only; count and refuse any write without touching MMIO. */
    HwMmioWindow *w = static_cast<HwMmioWindow *>(ctx);
    (VOID)offset;
    (VOID)value;
    if (w != 0) {
        w->refusedWrites++;
    }
}

UINT32 HwAdapter::tsensWriteAttempts() const
{
    UINT32 total = 0u;
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        total += tsensTmWin_[c].refusedWrites + tsensSrotWin_[c].refusedWrites;
    }
    return total;
}

UINT32 HwAdapter::SpmiMmioRead(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || bus != 0u) {
        return 0u;
    }
    switch (window) {
    case QCOM_SPMI_WIN_CORE:
        return WinRead32(&self->spmiCoreWin_, offset);
    case QCOM_SPMI_WIN_CNFG:
        return WinRead32(&self->spmiCnfgWin_, offset);
    case QCOM_SPMI_WIN_OBSRVR:
        return WinRead32(&self->spmiObsrvrWin_, offset);
    case QCOM_SPMI_WIN_CHNLS:
        return WinRead32(&self->spmiChnlsWin_, offset);
    default:
        return 0u;
    }
}

VOID HwAdapter::SpmiMmioWrite(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                              UINT32 value)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || bus != 0u) {
        return;
    }
    switch (window) {
    case QCOM_SPMI_WIN_OBSRVR:
        WinWrite32(&self->spmiObsrvrWin_, offset, value);
        break;
    case QCOM_SPMI_WIN_CHNLS:
        if (self->spmiChnlsReady_ != FALSE) {
            WinWrite32(&self->spmiChnlsWin_, offset, value);
        } else {
            self->spmiWriteRefusals_++;
        }
        break;
    default:
        /* CORE and CNFG are never written. */
        self->spmiWriteRefusals_++;
        break;
    }
}

UINT32 HwAdapter::ScmiMmioRead(VOID *ctx, UINT32 offset)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    return (self != 0) ? WinRead32(&self->scmiShmemWin_, offset) : 0u;
}

VOID HwAdapter::ScmiMmioWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self != 0) {
        WinWrite32(&self->scmiShmemWin_, offset, value);
    }
}

VOID HwAdapter::ScmiMmioRing(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self != 0) {
        WinWrite32(&self->cpucpTxWin_, kCpucpDoorbellOffset, 1u);
    }
}

UINT32 HwAdapter::WrappedScmiRead(VOID *ctx, UINT32 offset)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    return (self != 0 && self->scmiOrigIo_.rd32 != 0)
               ? self->scmiOrigIo_.rd32(self->scmiOrigIo_.ctx, offset)
               : 0u;
}

VOID HwAdapter::WrappedScmiWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self != 0 && self->scmiOrigIo_.wr32 != 0) {
        self->scmiOrigIo_.wr32(self->scmiOrigIo_.ctx, offset, value);
    }
}

VOID HwAdapter::WrappedScmiRing(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || self->scmiOrigIo_.ring == 0) {
        return;
    }
    self->scmiDoorbells_++;
    self->scmiOrigIo_.ring(self->scmiOrigIo_.ctx);
}

UINT64 HwAdapter::WrappedScmiNowUs(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    return (self != 0 && self->scmiOrigIo_.nowUs != 0)
               ? self->scmiOrigIo_.nowUs(self->scmiOrigIo_.ctx)
               : 0u;
}

VOID HwAdapter::WrappedScmiPause(VOID *ctx, UINT32 us)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self != 0 && self->scmiOrigIo_.pause != 0) {
        self->scmiOrigIo_.pause(self->scmiOrigIo_.ctx, us);
    }
}

UINT64 HwAdapter::ScmiNowUs(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    return (self != 0 && self->nowUs_ != 0) ? self->nowUs_(self->timeCtx_) : 0u;
}

VOID HwAdapter::ScmiPauseUs(VOID *ctx, UINT32 us)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self != 0 && self->delayUs_ != 0) {
        self->delayUs_(self->timeCtx_, us);
    }
}

UINT64 HwAdapter::AdapterNowTicks(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    return (self != 0 && self->nowTicks_ != 0) ? self->nowTicks_(self->timeCtx_) : 0u;
}

UINT64 HwAdapter::AdapterNowUs(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    return (self != 0 && self->nowUs_ != 0) ? self->nowUs_(self->timeCtx_) : 0u;
}

VOID HwAdapter::AdapterDelayUs(VOID *ctx, UINT32 us)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self != 0 && self->delayUs_ != 0) {
        self->delayUs_(self->timeCtx_, us);
    }
}

UINT64 HwAdapter::DefaultNowTicks(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowTicks();
}

UINT64 HwAdapter::DefaultNowUs(VOID *ctx)
{
    (VOID)ctx;
    return archTimerNowUs();
}

BOOL HwAdapter::bind(const HwAdapterConfig &config)
{
    HwAdapterIo io = {};

    reset();
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        if (config.tsensTmBase[c] == 0 ||
            config.tsensTmSize[c] < QCOM_SOC_TSENS_WINDOW_SIZE) {
            return FALSE;
        }
        if (config.tsensSrotBase[c] == 0 ||
            config.tsensSrotSize[c] < QCOM_SOC_TSENS_WINDOW_SIZE) {
            return FALSE;
        }
        tsensTmWin_[c].words = reinterpret_cast<volatile UINT32 *>(config.tsensTmBase[c]);
        tsensTmWin_[c].sizeBytes = config.tsensTmSize[c];
        tsensSrotWin_[c].words = reinterpret_cast<volatile UINT32 *>(config.tsensSrotBase[c]);
        tsensSrotWin_[c].sizeBytes = config.tsensSrotSize[c];

        io.tsensTm[c].ctx = &tsensTmWin_[c];
        io.tsensTm[c].rd32 = &HwAdapter::TsensMmioRead;
        io.tsensTm[c].wr32 = &HwAdapter::TsensMmioWrite;
        io.tsensSrot[c].ctx = &tsensSrotWin_[c];
        io.tsensSrot[c].rd32 = &HwAdapter::TsensMmioRead;
        io.tsensSrot[c].wr32 = &HwAdapter::TsensMmioWrite;
    }

    if (config.spmiCoreBase != 0 && config.spmiCoreSize >= QCOM_SOC_SPMI_CORE_SIZE &&
        config.spmiCnfgBase != 0 && config.spmiCnfgSize >= 0x1000u &&
        config.spmiObsrvrBase != 0 && config.spmiObsrvrSize >= QCOM_SPMI_OBS_STRIDE) {
        spmiCoreWin_.words = reinterpret_cast<volatile UINT32 *>(config.spmiCoreBase);
        spmiCoreWin_.sizeBytes = config.spmiCoreSize;
        spmiCnfgWin_.words = reinterpret_cast<volatile UINT32 *>(config.spmiCnfgBase);
        spmiCnfgWin_.sizeBytes = config.spmiCnfgSize;
        spmiObsrvrWin_.words = reinterpret_cast<volatile UINT32 *>(config.spmiObsrvrBase);
        spmiObsrvrWin_.sizeBytes = config.spmiObsrvrSize;
        io.hasSpmi = TRUE;

        if (config.spmiChnlsBase != 0 && config.spmiChnlsSize >= QCOM_SPMI_CHNL_STRIDE) {
            spmiChnlsWin_.words = reinterpret_cast<volatile UINT32 *>(config.spmiChnlsBase);
            spmiChnlsWin_.sizeBytes = config.spmiChnlsSize;
            io.hasSpmiChnls = TRUE;
        }
        io.spmi.ctx = this;
        io.spmi.rd32 = &HwAdapter::SpmiMmioRead;
        io.spmi.wr32 = &HwAdapter::SpmiMmioWrite;
        io.spmi.udelay = &HwAdapter::AdapterDelayUs;
    }

    if (config.scmiShmemBase != 0 && config.scmiShmemSize >= QCOM_SOC_SCMI_SHMEM_TX_SIZE &&
        config.cpucpTxBase != 0 && config.cpucpTxSize >= QCOM_SOC_CPUCP_TX_SIZE) {
        scmiShmemWin_.words = reinterpret_cast<volatile UINT32 *>(config.scmiShmemBase);
        scmiShmemWin_.sizeBytes = config.scmiShmemSize;
        cpucpTxWin_.words = reinterpret_cast<volatile UINT32 *>(config.cpucpTxBase);
        cpucpTxWin_.sizeBytes = config.cpucpTxSize;
        io.hasScmi = TRUE;
        io.scmi.ctx = this;
        io.scmi.rd32 = &HwAdapter::ScmiMmioRead;
        io.scmi.wr32 = &HwAdapter::ScmiMmioWrite;
        io.scmi.ring = &HwAdapter::ScmiMmioRing;
        io.scmi.nowUs = &HwAdapter::ScmiNowUs;
        io.scmi.pause = &HwAdapter::ScmiPauseUs;
    }

    io.arbiter = config.arbiter;
    io.nowTicks = config.nowTicks;
    io.nowUs = config.nowUs;
    io.delayUs = config.delayUs;
    io.timeCtx = config.timeCtx;
    return bindCommon(io);
}

BOOL HwAdapter::bindIo(const HwAdapterIo &io)
{
    reset();
    return bindCommon(io);
}

BOOL HwAdapter::bindCommon(const HwAdapterIo &io)
{
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        if (io.tsensTm[c].rd32 == 0 || io.tsensSrot[c].rd32 == 0) {
            reset();
            return FALSE;
        }
        tsensTmIo_[c] = io.tsensTm[c];
        tsensSrotIo_[c] = io.tsensSrot[c];
    }

    arbiter_ = (io.arbiter != 0) ? io.arbiter : qcomBusArbiterGlobal();
    nowTicks_ = (io.nowTicks != 0) ? io.nowTicks : &HwAdapter::DefaultNowTicks;
    nowUs_ = (io.nowUs != 0) ? io.nowUs : &HwAdapter::DefaultNowUs;
    delayUs_ = io.delayUs;
    timeCtx_ = io.timeCtx;

    if (io.hasSpmi != FALSE && io.spmi.rd32 != 0 && io.spmi.wr32 != 0) {
        spmiIo_ = io.spmi;
        spmiReady_ = TRUE;
        spmiChnlsReady_ = io.hasSpmiChnls;
    }

    if (io.hasScmi != FALSE && io.scmi.rd32 != 0 && io.scmi.wr32 != 0 &&
        io.scmi.ring != 0 && io.scmi.nowUs != 0 && io.scmi.pause != 0) {
        scmiOrigIo_ = io.scmi;
        scmiIo_.ctx = this;
        scmiIo_.rd32 = &HwAdapter::WrappedScmiRead;
        scmiIo_.wr32 = &HwAdapter::WrappedScmiWrite;
        scmiIo_.ring = &HwAdapter::WrappedScmiRing;
        scmiIo_.nowUs = &HwAdapter::WrappedScmiNowUs;
        scmiIo_.pause = &HwAdapter::WrappedScmiPause;
        if (qcomScmiChannelInit(&scmiChannel_, &scmiIo_,
                                kScmiFreeWaitUs, kScmiReplyWaitUs) == QCOM_OK) {
            scmiReady_ = TRUE;
        }
    }

    ops_.ctx = this;
    ops_.readTsensStatus = &HwAdapter::ReadTsensStatusCb;
    ops_.readTsensSrot = &HwAdapter::ReadTsensSrotCb;
    ops_.surveyAdc = (spmiReady_ != FALSE) ? &HwAdapter::SurveyAdcCb : 0;
    ops_.convertAdc = (spmiReady_ != FALSE) ? &HwAdapter::ConvertAdcCb : 0;
    ops_.surveyScmi = (scmiReady_ != FALSE) ? &HwAdapter::SurveyScmiCb : 0;
    ops_.describeLevels = (scmiReady_ != FALSE) ? &HwAdapter::DescribeLevelsCb : 0;
    ops_.setLevel = (scmiReady_ != FALSE) ? &HwAdapter::SetLevelCb : 0;
    ops_.nowUs = &HwAdapter::NowUsCb;

    bound_ = TRUE;
    return TRUE;
}

UINT32 HwAdapter::outOfRangeReads() const
{
    UINT32 total = spmiCoreWin_.outOfRangeReads + spmiCnfgWin_.outOfRangeReads +
                   spmiObsrvrWin_.outOfRangeReads + spmiChnlsWin_.outOfRangeReads +
                   scmiShmemWin_.outOfRangeReads + cpucpTxWin_.outOfRangeReads;
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        total += tsensTmWin_[c].outOfRangeReads + tsensSrotWin_[c].outOfRangeReads;
    }
    return total;
}

UINT32 HwAdapter::outOfRangeWrites() const
{
    UINT32 total = spmiCoreWin_.outOfRangeWrites + spmiCnfgWin_.outOfRangeWrites +
                   spmiObsrvrWin_.outOfRangeWrites + spmiChnlsWin_.outOfRangeWrites +
                   scmiShmemWin_.outOfRangeWrites + cpucpTxWin_.outOfRangeWrites;
    for (UINT32 c = 0u; c < QCOM_SOC_TSENS_COUNT; ++c) {
        total += tsensTmWin_[c].outOfRangeWrites + tsensSrotWin_[c].outOfRangeWrites;
    }
    return total;
}

BOOL HwAdapter::ReadTsensStatusCb(VOID *ctx, UINT32 ctrl, UINT32 sensor, UINT32 *outRaw)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    UINT32 tmBase = 0u;
    if (self == 0 || outRaw == 0 ||
        qcomTsensControllerInfo(ctrl, &tmBase, 0, 0, 0) != QCOM_OK ||
        sensor >= kTsensControllers[ctrl].sensorCount) {
        return FALSE;
    }
    (VOID)tmBase;
    const UINT32 off = QCOM_TSENS_STATUS_BASE + QCOM_TSENS_STATUS_STRIDE * sensor;
    *outRaw = self->tsensTmIo_[ctrl].rd32(self->tsensTmIo_[ctrl].ctx, off);
    return TRUE;
}

BOOL HwAdapter::ReadTsensSrotCb(VOID *ctx, UINT32 ctrl, UINT32 *outVersion, UINT32 *outCtrl)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    UINT32 srotBase = 0u;
    if (self == 0 || qcomTsensControllerInfo(ctrl, 0, &srotBase, 0, 0) != QCOM_OK) {
        return FALSE;
    }
    (VOID)srotBase;
    if (outVersion != 0) {
        *outVersion = self->tsensSrotIo_[ctrl].rd32(self->tsensSrotIo_[ctrl].ctx, 0x00u);
    }
    if (outCtrl != 0) {
        *outCtrl = self->tsensSrotIo_[ctrl].rd32(self->tsensSrotIo_[ctrl].ctx, 0x04u);
    }
    return TRUE;
}

INT32 HwAdapter::sdamRead(UINT8 reg, UINT8 *dst, UINT32 len)
{
    UINT32 status = 0u;
    return qcomSpmiRead(&spmiIo_, 0u, adcApid_, reg, dst, len, &status);
}

INT32 HwAdapter::sdamWrite(UINT8 reg, const UINT8 *src, UINT32 len)
{
    if (adcEe0Owned_ == FALSE || spmiChnlsReady_ == FALSE) {
        spmiWriteRefusals_++;
        return QCOM_ERR_PERM;
    }
    if (adcWriteOffsetAllowed(reg, len) == FALSE) {
        spmiWriteRefusals_++;
        return QCOM_ERR_PERM;
    }
    UINT32 status = 0u;
    return qcomSpmiWrite(&spmiIo_, 0u, adcApid_, reg, src, len, &status);
}

INT32 HwAdapter::sdamWaitReady()
{
    for (UINT32 i = 0u; i < kAdcReadyMaxPolls; ++i) {
        UINT8 hs = 0u;
        UINT8 req = 0u;
        INT32 rc = sdamRead(QCOM_ADC5_REG_HS, &hs, 1u);
        if (rc != QCOM_OK) {
            return rc;
        }
        if (hs == QCOM_ADC5_HS_READY) {
            rc = sdamRead(QCOM_ADC5_REG_CONV_REQ, &req, 1u);
            if (rc != QCOM_OK) {
                return rc;
            }
            if (req == 0u) {
                return QCOM_OK;
            }
        }
        if (delayUs_ != 0) {
            delayUs_(timeCtx_, 100u);
        }
    }
    return QCOM_ERR_TIMEOUT;
}

INT32 HwAdapter::sdamClearStatus(UINT8 clearReg, UINT8 value)
{
    const UINT8 zero = 0u;
    const UINT8 start = QCOM_ADC5_CONV_REQ_START;
    INT32 rc = sdamWrite(clearReg, &value, 1u);
    if (rc == QCOM_OK) {
        rc = sdamWrite(QCOM_ADC5_REG_PERPH_CH, &zero, 1u);
    }
    if (rc == QCOM_OK) {
        rc = sdamWrite(QCOM_ADC5_REG_CONV_REQ, &start, 1u);
    }
    return rc;
}

BOOL HwAdapter::SurveyAdcCb(VOID *ctx, BOOL *outSdamValid, BOOL *outEe0Owned)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (outSdamValid != 0) {
        *outSdamValid = FALSE;
    }
    if (outEe0Owned != 0) {
        *outEe0Owned = FALSE;
    }
    if (self == 0 || self->spmiReady_ == FALSE || self->arbiter_ == 0) {
        return FALSE;
    }

    self->adcSdamValid_ = FALSE;
    self->adcEe0Owned_ = FALSE;
    self->adcApid_ = 0u;
    self->adcOwner_ = 0u;

    INT32 rc = qcomArbiterLockAcquire(&self->arbiter_->spmiLock, kThermalArbiterTag,
                                      &HwAdapter::AdapterNowTicks,
                                      &HwAdapter::AdapterDelayUs, self,
                                      kSpmiLockTimeoutTicks, kSpmiLockTakeoverTicks);
    if (rc != QCOM_OK) {
        return FALSE;
    }

    QcomSpmiArbiter arb = {};
    QcomSpmiApid apid = {};
    BOOL ok = FALSE;
    UINT8 hdr[2] = {};
    UINT8 sdamSts[3] = {};
    UINT8 eoc = 0u;
    UINT8 convReq = 0u;

    rc = qcomSpmiProbe(&self->spmiIo_, 0u, &arb);
    if (rc == QCOM_OK) {
        rc = qcomSpmiFindPpid(&self->spmiIo_, 0u, QCOM_ADC5_PMK8550_PPID, &apid);
    }
    if (rc == QCOM_OK) {
        self->adcApid_ = apid.apid;
        self->adcOwner_ = apid.owner;
        /* Stage 1 survey: strictly observer reads, zero SPMI writes. */
        rc = self->sdamRead(QCOM_ADC5_REG_TYPE, hdr, 2u);
    }
    if (rc == QCOM_OK) {
        (VOID)self->sdamRead(QCOM_ADC5_REG_SDAM_SIZE, sdamSts, 3u);
        (VOID)self->sdamRead(QCOM_ADC5_REG_EOC_STS, &eoc, 1u);
        (VOID)self->sdamRead(QCOM_ADC5_REG_CONV_REQ, &convReq, 1u);
        self->adcSdamValid_ = qcomAdc5ValidateSdam(hdr[0], hdr[1]);
        self->adcEe0Owned_ = (self->adcSdamValid_ != FALSE &&
                              apid.owner == QCOM_SPMI_EE_AP &&
                              self->spmiChnlsReady_ != FALSE)
                                 ? TRUE
                                 : FALSE;
        ok = TRUE;
    }

    (VOID)qcomArbiterLockRelease(&self->arbiter_->spmiLock, kThermalArbiterTag);
    if (outSdamValid != 0) {
        *outSdamValid = self->adcSdamValid_;
    }
    if (outEe0Owned != 0) {
        *outEe0Owned = self->adcEe0Owned_;
    }
    return ok;
}

BOOL HwAdapter::ConvertAdcCb(VOID *ctx, UINT32 channelIndex, INT32 *outMilliC)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || outMilliC == 0 ||
        self->spmiReady_ == FALSE || self->arbiter_ == 0 ||
        self->adcSdamValid_ == FALSE || self->adcEe0Owned_ == FALSE ||
        channelIndex >= BOARD_ADC_CORE_THERM_COUNT) {
        return FALSE;
    }

    const QcomAdc5Channel ch = adcChannelSpec(channelIndex);
    INT32 rc = qcomArbiterLockAcquire(&self->arbiter_->spmiLock, kThermalArbiterTag,
                                      &HwAdapter::AdapterNowTicks,
                                      &HwAdapter::AdapterDelayUs, self,
                                      kSpmiLockTimeoutTicks, kSpmiLockTakeoverTicks);
    if (rc != QCOM_OK) {
        return FALSE;
    }

    UINT8 status[kSdamStatusBytes] = {};
    UINT8 found[QCOM_ADC5_CONFIG_BYTES] = {};
    UINT8 cmd[QCOM_ADC5_CONFIG_BYTES] = {};
    UINT8 readback[QCOM_ADC5_CONFIG_BYTES] = {};
    UINT8 data[2] = {};
    UINT16 code = 0u;
    const UINT8 start = QCOM_ADC5_CONV_REQ_START;

    rc = self->sdamWaitReady();
    if (rc == QCOM_OK) {
        rc = self->sdamRead(QCOM_ADC5_REG_STATUS1, status, kSdamStatusBytes);
    }
    if (rc == QCOM_OK && (status[0] & QCOM_ADC5_STATUS1_FAULT) != 0u) {
        rc = self->sdamClearStatus(QCOM_ADC5_REG_CONV_ERR_CLR, QCOM_ADC5_CLEAR_REQ);
        if (rc == QCOM_OK) {
            rc = self->sdamWaitReady();
        }
        if (rc == QCOM_OK) {
            rc = self->sdamRead(QCOM_ADC5_REG_STATUS1, status, kSdamStatusBytes);
        }
        if (rc == QCOM_OK && (status[0] & QCOM_ADC5_STATUS1_FAULT) != 0u) {
            rc = QCOM_ERR_IO;
        }
    }
    if (rc == QCOM_OK && (status[4] & QCOM_ADC5_EOC_CHANNEL0) != 0u) {
        rc = self->sdamClearStatus(QCOM_ADC5_REG_EOC_CLR, QCOM_ADC5_EOC_CHANNEL0);
        if (rc == QCOM_OK) {
            rc = self->sdamWaitReady();
        }
        if (rc == QCOM_OK) {
            rc = self->sdamRead(QCOM_ADC5_REG_STATUS1, status, kSdamStatusBytes);
        }
        if (rc == QCOM_OK && (status[4] & QCOM_ADC5_EOC_CHANNEL0) != 0u) {
            rc = QCOM_ERR_IO;
        }
    }
    if (rc == QCOM_OK) {
        rc = self->sdamRead(QCOM_ADC5_REG_SID, found, QCOM_ADC5_CONFIG_BYTES);
    }
    if (rc == QCOM_OK) {
        rc = qcomAdc5EncodeCommand(&ch, found, cmd);
    }
    if (rc == QCOM_OK) {
        rc = self->sdamWrite(QCOM_ADC5_REG_SID, cmd, QCOM_ADC5_CONFIG_BYTES);
    }
    if (rc == QCOM_OK) {
        rc = self->sdamRead(QCOM_ADC5_REG_SID, readback, QCOM_ADC5_CONFIG_BYTES);
        if (rc == QCOM_OK) {
            for (UINT32 i = 0u; i < QCOM_ADC5_CONFIG_BYTES; ++i) {
                if (readback[i] != cmd[i]) {
                    rc = QCOM_ERR_IO;
                    break;
                }
            }
        }
    }
    if (rc == QCOM_OK) {
        rc = self->sdamWrite(QCOM_ADC5_REG_CONV_REQ, &start, 1u);
    }
    if (rc == QCOM_OK) {
        BOOL gotEoc = FALSE;
        for (UINT32 i = 0u; i < kAdcEocMaxPolls; ++i) {
            rc = self->sdamRead(QCOM_ADC5_REG_STATUS1, status, kSdamStatusBytes);
            if (rc != QCOM_OK) {
                break;
            }
            if ((status[0] & QCOM_ADC5_STATUS1_FAULT) != 0u) {
                (VOID)self->sdamClearStatus(QCOM_ADC5_REG_CONV_ERR_CLR,
                                            QCOM_ADC5_CLEAR_REQ);
                rc = QCOM_ERR_IO;
                break;
            }
            if ((status[4] & QCOM_ADC5_EOC_CHANNEL0) != 0u) {
                gotEoc = TRUE;
                break;
            }
            if (self->delayUs_ != 0) {
                self->delayUs_(self->timeCtx_, 1000u);
            }
        }
        if (rc == QCOM_OK && gotEoc == FALSE) {
            rc = QCOM_ERR_TIMEOUT;
        }
    }
    if (rc == QCOM_OK) {
        rc = self->sdamRead(QCOM_ADC5_REG_DATA0, data, 2u);
        if (rc == QCOM_OK) {
            code = (UINT16)((UINT32)data[0] | ((UINT32)data[1] << 8));
            (VOID)self->sdamClearStatus(QCOM_ADC5_REG_EOC_CLR, QCOM_ADC5_EOC_CHANNEL0);
        }
    }

    (VOID)qcomArbiterLockRelease(&self->arbiter_->spmiLock, kThermalArbiterTag);
    if (rc != QCOM_OK) {
        return FALSE;
    }

    QcomAdc5Sample sample = {};
    if (qcomAdc5DecodeThermistor(code, adcChannelFullScale(ch.gen4),
                                 QCOM_ADC5_PULL_UP_OHMS, ch.gen4,
                                 &sample) != QCOM_OK) {
        return FALSE;
    }
    *outMilliC = sample.milliC;
    return TRUE;
}

BOOL HwAdapter::SurveyScmiCb(VOID *ctx, BOOL *outChannelFree)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (outChannelFree != 0) {
        *outChannelFree = FALSE;
    }
    if (self == 0 || self->scmiReady_ == FALSE || self->scmiOrigIo_.rd32 == 0) {
        return FALSE;
    }
    /* Stage 1 survey: read channel status word only (zero shmem writes, zero doorbells). */
    const UINT32 sts = self->scmiOrigIo_.rd32(self->scmiOrigIo_.ctx, QCOM_SCMI_OFF_STATUS);
    const BOOL isFree = ((sts & QCOM_SCMI_STATUS_FREE) != 0u &&
                         (sts & QCOM_SCMI_STATUS_ERROR) == 0u)
                            ? TRUE
                            : FALSE;
    if (outChannelFree != 0) {
        *outChannelFree = isFree;
    }
    return TRUE;
}

BOOL HwAdapter::DescribeLevelsCb(VOID *ctx, UINT32 domain, UINT32 *outLevels,
                                 UINT32 maxLevels, UINT32 *outCount)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (outCount != 0) {
        *outCount = 0u;
    }
    if (self == 0 || self->scmiReady_ == FALSE || outLevels == 0 ||
        outCount == 0 || maxLevels == 0u || domain >= PIANO_THERMAL_CPU_DOMAINS) {
        return FALSE;
    }
    const UINT32 cap = (maxLevels > PIANO_THERMAL_MAX_OPP_LEVELS)
                           ? PIANO_THERMAL_MAX_OPP_LEVELS
                           : maxLevels;
    QcomScmiPerfLevel levels[PIANO_THERMAL_MAX_OPP_LEVELS] = {};
    UINT32 num = 0u;
    UINT32 flags = 0u;
    if (qcomScmiPerfDescribeLevels(&self->scmiChannel_, domain, levels, cap,
                                   &num, &flags) != QCOM_OK ||
        num == 0u) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < num; ++i) {
        outLevels[i] = levels[i].level;
    }
    *outCount = num;
    return TRUE;
}

BOOL HwAdapter::SetLevelCb(VOID *ctx, UINT32 domain, UINT32 level)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || self->scmiReady_ == FALSE || domain >= PIANO_THERMAL_CPU_DOMAINS) {
        return FALSE;
    }
    return (qcomScmiPerfLevelSet(&self->scmiChannel_, domain, level) == QCOM_OK)
               ? TRUE
               : FALSE;
}

UINT64 HwAdapter::NowUsCb(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    return (self != 0 && self->nowUs_ != 0) ? self->nowUs_(self->timeCtx_) : 0u;
}

} /* namespace pianothermal */
