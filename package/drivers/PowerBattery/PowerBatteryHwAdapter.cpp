/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PowerBatteryHwAdapter.cpp — QcomBitI2c + QcomTlmm + QcomSpmiV7 + QcomBusArbiter adapter.
 *
 * Strictly read-only:
 *   - SPMI0 CHNLS is never mapped or written; SpmiGateWrite admits only EXT_READL commands
 *     targeting OBSRVR command registers on bus 0.
 *   - Bit-bang I2C reuses L1 QcomBitI2c bound via qcomBitI2cBindTlmm (no custom bit-bang
 *     implementation), issues only qcomBitI2cWriteRead with txLen == 1, and never calls
 *     qcomBitI2cWrite.
 *   - TLMM write gate blocks all writes in Stage 0/1 and permits only open-drain writes
 *     (CFG or IO with IO_OUT == 0) on GPIOs {12, 13, 52, 53} in Stage 2/3.
 *
 * Zero heap allocation, zero static constructors, zero floating point, zero IOKit.
 */
#include "types.h"
#include "PowerBatteryHwAdapter.h"
#include "time/ArchTimer.h"

namespace pianopower {

namespace {

constexpr UINT8  kRtcRegType         = 0x04u;
constexpr UINT8  kRtcRegEnCtl        = 0x46u;
constexpr UINT8  kRtcEnCtlEnabled    = 0x80u;
constexpr UINT8  kRtcRegRdata        = 0x48u;
constexpr UINT8  kSdamRestartReason  = 0x48u;
constexpr UINT8  kSdamRtcOffset      = 0x72u;
constexpr UINT32 kRtcUtcMin          = 1767225600u; /* 2026-01-01 */
constexpr UINT32 kRtcUtcMax          = 4102444800u; /* 2100-01-01 */
constexpr UINT8  kPonRegType         = 0x04u;
constexpr UINT8  kPonRegRtSts        = 0x10u;
constexpr UINT8  kPmihTypeRevid      = 0x51u;
constexpr UINT8  kPmihModelA         = 0x47u;
constexpr UINT8  kPmihModelB         = 0x56u;
constexpr UINT8  kPmihTypeCharger    = 0x02u;

inline UINT32 ReadLe32(const UINT8 b[4])
{
    return (UINT32)b[0] | ((UINT32)b[1] << 8) | ((UINT32)b[2] << 16) | ((UINT32)b[3] << 24);
}

inline BOOL WindowRangeOk(const HwMmioWindow *window, UINT32 offset)
{
    if (window == 0 || window->words == 0) {
        return FALSE;
    }
    if ((offset & 3u) != 0u) {
        return FALSE;
    }
    if (offset > window->sizeBytes || (window->sizeBytes - offset) < 4u) {
        return FALSE;
    }
    return TRUE;
}

inline BOOL IsBitI2cGpio(UINT32 gpio)
{
    return (gpio == BOARD_PIN_SE5_I2C_SDA_GPIO ||
            gpio == BOARD_PIN_SE5_I2C_SCL_GPIO ||
            gpio == BOARD_PIN_SE11_I2C_SDA_GPIO ||
            gpio == BOARD_PIN_SE11_I2C_SCL_GPIO) ? TRUE : FALSE;
}

inline BOOL IsPmihChargerSubtype(UINT8 subtype)
{
    return (subtype == 0x7Fu || subtype == 0xA8u || subtype == 0xBAu) ? TRUE : FALSE;
}

inline UINT16 PmihChargerShift(UINT8 subtype)
{
    return (subtype >= 0xBAu && subtype <= 0xC4u) ? 0x300u : 0u;
}

inline UINT32 RpBitsToMa(UINT8 rpBits)
{
    if ((rpBits & 0x02u) != 0u) {
        return 3000u;
    }
    if ((rpBits & 0x04u) != 0u) {
        return 1500u;
    }
    if ((rpBits & 0x08u) != 0u) {
        return 500u;
    }
    return 0u;
}

inline UINT32 SpmiWindowIndex(UINT32 window)
{
    if (window == QCOM_SPMI_WIN_CORE) {
        return 0u;
    }
    if (window == QCOM_SPMI_WIN_CNFG) {
        return 1u;
    }
    if (window == QCOM_SPMI_WIN_OBSRVR) {
        return 2u;
    }
    return 3u;
}

} /* namespace */

VOID HwAdapter::reset()
{
    UINT8 *bytes = reinterpret_cast<UINT8 *>(this);
    for (UINTN i = 0u; i < sizeof(HwAdapter); ++i) {
        bytes[i] = 0u;
    }
}

UINT32 HwAdapter::outOfRangeReads() const
{
    return spmiWindows_[0].outOfRangeReads + spmiWindows_[1].outOfRangeReads +
           spmiWindows_[2].outOfRangeReads + tlmmWindow_.outOfRangeReads;
}

UINT32 HwAdapter::outOfRangeWrites() const
{
    return spmiWindows_[0].outOfRangeWrites + spmiWindows_[1].outOfRangeWrites +
           spmiWindows_[2].outOfRangeWrites + tlmmWindow_.outOfRangeWrites;
}

BOOL HwAdapter::bind(const HwAdapterConfig &config)
{
    HwAdapterIo io = {};

    reset();
    if (config.spmiCoreBase == 0 || config.spmiCoreSize < kMinSpmiCoreSize ||
        config.spmiCnfgBase == 0 || config.spmiCnfgSize < kMinSpmiCnfgSize ||
        config.spmiObsrvrBase == 0 || config.spmiObsrvrSize < kMinSpmiObsrvrSize ||
        config.tlmmBase == 0 || config.tlmmSize < kMinTlmmGpioSize) {
        return FALSE;
    }

    spmiWindows_[0].words = reinterpret_cast<volatile UINT32 *>(config.spmiCoreBase);
    spmiWindows_[0].sizeBytes = config.spmiCoreSize;
    spmiWindows_[1].words = reinterpret_cast<volatile UINT32 *>(config.spmiCnfgBase);
    spmiWindows_[1].sizeBytes = config.spmiCnfgSize;
    spmiWindows_[2].words = reinterpret_cast<volatile UINT32 *>(config.spmiObsrvrBase);
    spmiWindows_[2].sizeBytes = config.spmiObsrvrSize;

    tlmmWindow_.words = reinterpret_cast<volatile UINT32 *>(config.tlmmBase);
    tlmmWindow_.sizeBytes = config.tlmmSize;

    io.spmi.ctx = this;
    io.spmi.rd32 = &HwAdapter::SpmiMmioRead;
    io.spmi.wr32 = &HwAdapter::SpmiMmioWrite;
    io.spmi.udelay = config.delayUs;

    io.tlmm.ctx = this;
    io.tlmm.rd32 = &HwAdapter::TlmmMmioRead;
    io.tlmm.wr32 = &HwAdapter::TlmmMmioWrite;
    io.tlmm.udelay = 0;
    io.tlmmSize = config.tlmmSize;

    io.arbiter = config.arbiter;
    io.nowTicks = config.nowTicks;
    io.delayUs = config.delayUs;
    io.nowContinuousUs = config.nowContinuousUs;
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
    if (io.spmi.rd32 == 0 || io.spmi.wr32 == 0 ||
        io.tlmm.rd32 == 0 || io.tlmm.wr32 == 0 ||
        io.tlmmSize < kMinTlmmGpioSize) {
        reset();
        return FALSE;
    }

    spmiRawIo_ = io.spmi;
    spmiGateIo_.ctx = this;
    spmiGateIo_.rd32 = &HwAdapter::SpmiGateRead;
    spmiGateIo_.wr32 = &HwAdapter::SpmiGateWrite;
    spmiGateIo_.udelay = &HwAdapter::SpmiGateDelay;

    tlmmRawIo_ = io.tlmm;
    tlmmGateIo_.ctx = this;
    tlmmGateIo_.rd32 = &HwAdapter::TlmmGateRead;
    tlmmGateIo_.wr32 = &HwAdapter::TlmmGateWrite;
    tlmmGateIo_.udelay = 0;

    arbiter_ = (io.arbiter != 0) ? io.arbiter : qcomBusArbiterGlobal();
    nowTicks_ = io.nowTicks;
    delayUs_ = io.delayUs;
    nowContinuousUs_ = io.nowContinuousUs;
    timeCtx_ = io.timeCtx;

    UINT32 gpioCount = io.tlmmSize / BOARD_TLMM_GPIO_STRIDE;
    if (gpioCount > BOARD_TLMM_GPIO_COUNT) {
        gpioCount = BOARD_TLMM_GPIO_COUNT;
    }
    if (qcomTlmmInit(&tlmm_, &tlmmGateIo_, (UINT32)BOARD_TLMM_GPIO_BASE,
                     io.tlmmSize, gpioCount) != QCOM_OK) {
        reset();
        return FALSE;
    }
    for (UINT32 i = 0u; i < BOARD_RESERVED_GPIO_COUNT; ++i) {
        if (qcomTlmmReserve(&tlmm_, kBoardReservedGpios[i]) != QCOM_OK) {
            reset();
            return FALSE;
        }
    }

    /* Reuse L1 QcomBitI2c bound to QcomTlmm (side-effect-free until Stage 2/3 transfers). */
    if (qcomBitI2cBindTlmm(&se5Bus_, &se5TlmmCtx_, &tlmm_,
                           BOARD_PIN_SE5_I2C_SDA_GPIO, BOARD_PIN_SE5_I2C_SCL_GPIO,
                           io.delayUs, io.timeCtx,
                           QCOM_BIT_I2C_DEFAULT_HALF_US,
                           QCOM_BIT_I2C_DEFAULT_STRETCH_US,
                           QCOM_BIT_I2C_DEFAULT_BUS_FREE_US) != QCOM_OK) {
        reset();
        return FALSE;
    }
    if (qcomBitI2cBindTlmm(&se11Bus_, &se11TlmmCtx_, &tlmm_,
                           BOARD_PIN_SE11_I2C_SDA_GPIO, BOARD_PIN_SE11_I2C_SCL_GPIO,
                           io.delayUs, io.timeCtx,
                           QCOM_BIT_I2C_DEFAULT_HALF_US,
                           QCOM_BIT_I2C_DEFAULT_STRETCH_US,
                           QCOM_BIT_I2C_DEFAULT_BUS_FREE_US) != QCOM_OK) {
        reset();
        return FALSE;
    }

    ops_.ctx = this;
    ops_.setBitI2cEnabled = &HwAdapter::SetBitI2cEnabledCb;
    ops_.surveySpmi = &HwAdapter::SurveySpmiCb;
    ops_.surveyGpios = &HwAdapter::SurveyGpiosCb;
    ops_.readGaugeWord = &HwAdapter::ReadGaugeWordCb;
    ops_.readSc8541Reg = &HwAdapter::ReadSc8541RegCb;
    ops_.readSc8541Block = &HwAdapter::ReadSc8541BlockCb;
    ops_.readSc8541Int = &HwAdapter::ReadSc8541IntCb;
    ops_.nowContinuousUs = &HwAdapter::NowContinuousUsCb;
    bound_ = TRUE;
    return TRUE;
}

/* ---- PowerBatteryBusOps callbacks ------------------------------------------------------- */

VOID HwAdapter::SetBitI2cEnabledCb(VOID *ctx, BOOL enabled)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return;
    }
    self->bitI2cEnabled_ = enabled ? TRUE : FALSE;
}

BOOL HwAdapter::SurveySpmiCb(VOID *ctx, PowerSpmiSurvey *out)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || out == 0 || !self->bound_ || self->arbiter_ == 0) {
        return FALSE;
    }

    UINT8 *bytes = reinterpret_cast<UINT8 *>(out);
    for (UINTN i = 0u; i < sizeof(PowerSpmiSurvey); ++i) {
        bytes[i] = 0u;
    }

    const UINT64 lockTicks = QCOM_ARBITER_SPMI_TAKEOVER_TICKS;
    UINT32 status = 0u;
    QcomSpmiArbiter arbInfo = {};
    QcomSpmiApid rtcApid = {};
    QcomSpmiApid sdamApid = {};
    QcomSpmiApid ponApid = {};
    QcomSpmiApid hist0Apid = {};
    QcomSpmiApid hist1Apid = {};
    QcomSpmiApid pmihRevid = {};
    UINT16 typecPpid = 0u;
    BOOL haveTypecPpid = FALSE;

    /* Phase A: single arbiter critical section for probe, carry-safe RTC, PON history
     * presence, and SID 7 peripheral discovery (never nests qcomArbiterSpmiReadStable). */
    if (qcomArbiterLockAcquire(&self->arbiter_->spmiLock, kPowerArbiterOwnerTag,
                               &HwAdapter::ArbiterNowTicks, &HwAdapter::ArbiterDelayUs,
                               self, lockTicks, lockTicks) != QCOM_OK) {
        return FALSE;
    }

    if (qcomSpmiProbe(&self->spmiGateIo_, 0u, &arbInfo) != QCOM_OK || !arbInfo.v7) {
        (VOID)qcomArbiterLockRelease(&self->arbiter_->spmiLock, kPowerArbiterOwnerTag);
        return FALSE;
    }
    out->arbiterOk = TRUE;
    out->arbiterVersion = arbInfo.version;
    out->apidCount = arbInfo.count;

    if (qcomSpmiFindPpid(&self->spmiGateIo_, 0u, kPmkRtcPpid, &rtcApid) == QCOM_OK &&
        rtcApid.found) {
        UINT8 v[4] = {};
        UINT8 low = 0u;
        out->rtcFound = TRUE;
        if (qcomSpmiRead(&self->spmiGateIo_, 0u, rtcApid.apid, kRtcRegRdata,
                         v, 4u, &status) == QCOM_OK &&
            qcomSpmiRead8(&self->spmiGateIo_, 0u, rtcApid.apid, kRtcRegRdata,
                          &low, &status) == QCOM_OK) {
            if (low < v[0]) {
                (VOID)qcomSpmiRead(&self->spmiGateIo_, 0u, rtcApid.apid, kRtcRegRdata,
                                   v, 4u, &status);
            }
            out->rtcCount = ReadLe32(v);
        }
    }

    if (qcomSpmiFindPpid(&self->spmiGateIo_, 0u, kPmkSdam2Ppid, &sdamApid) == QCOM_OK &&
        sdamApid.found) {
        out->sdamFound = TRUE;
    }
    if (qcomSpmiFindPpid(&self->spmiGateIo_, 0u, kPmkPonHlosPpid, &ponApid) == QCOM_OK &&
        ponApid.found) {
        out->ponHlosFound = TRUE;
    }
    if (qcomSpmiFindPpid(&self->spmiGateIo_, 0u, kPmkPonHist0Ppid, &hist0Apid) == QCOM_OK &&
        hist0Apid.found &&
        qcomSpmiFindPpid(&self->spmiGateIo_, 0u, kPmkPonHist1Ppid, &hist1Apid) == QCOM_OK &&
        hist1Apid.found) {
        out->ponHistoryFound = TRUE;
    }

    /* Count SID 7 peripherals and locate lowest charger block for Type-C discovery. */
    UINT16 bestChargerAddr = 0u;
    UINT8 bestChargerSubtype = 0u;
    BOOL haveCharger = FALSE;
    for (UINT32 apid = 0u; apid < arbInfo.count; ++apid) {
        const UINT32 map = self->spmiGateIo_.rd32(self->spmiGateIo_.ctx, 0u,
                                                  QCOM_SPMI_WIN_CORE,
                                                  QCOM_SPMI_APID_MAP_OFF + 4u * apid);
        if (map == 0u) {
            continue;
        }
        const UINT16 ppid = (UINT16)((map >> QCOM_SPMI_PPID_SHIFT) & QCOM_SPMI_PPID_MASK);
        if ((ppid >> 8) != kPmihSid) {
            continue;
        }
        out->pmihPeripherals++;
        const UINT16 addr = (UINT16)((ppid & 0xFFu) << 8);
        if (!haveCharger || addr < bestChargerAddr) {
            UINT8 kind[2] = {};
            if (qcomSpmiRead(&self->spmiGateIo_, 0u, apid, 0x04u, kind, 2u, &status) == QCOM_OK &&
                kind[0] == kPmihTypeCharger && IsPmihChargerSubtype(kind[1])) {
                bestChargerAddr = addr;
                bestChargerSubtype = kind[1];
                haveCharger = TRUE;
            }
        }
    }
    if (qcomSpmiFindPpid(&self->spmiGateIo_, 0u, kPmihRevidPpid, &pmihRevid) == QCOM_OK &&
        pmihRevid.found) {
        UINT8 rev[2] = {};
        if (qcomSpmiRead(&self->spmiGateIo_, 0u, pmihRevid.apid, 0x04u,
                         rev, 2u, &status) == QCOM_OK) {
            out->pmihRevType = rev[0];
            out->pmihModel = rev[1];
            if (rev[0] == kPmihTypeRevid &&
                (rev[1] == kPmihModelA || rev[1] == kPmihModelB)) {
                out->pmihPresent = TRUE;
            }
        }
    }
    if (out->pmihPresent && haveCharger) {
        const UINT16 typecAddr =
            (UINT16)(bestChargerAddr + PmihChargerShift(bestChargerSubtype) + 0x600u);
        typecPpid = (UINT16)(((UINT16)kPmihSid << 8) | (typecAddr >> 8));
        haveTypecPpid = TRUE;
    }

    (VOID)qcomArbiterLockRelease(&self->arbiter_->spmiLock, kPowerArbiterOwnerTag);

    /* Phase B: serialized stable reads via qcomArbiterSpmiReadStable. */
    if (out->rtcFound) {
        UINT8 rtcId[2] = {};
        UINT8 enCtl = 0u;
        if (qcomArbiterSpmiReadStable(self->arbiter_, &self->spmiGateIo_, 0u, kPmkRtcPpid,
                                      kRtcRegType, rtcId, 2u, QCOM_SPMI_DEFAULT_RETRIES,
                                      &status, kPowerArbiterOwnerTag,
                                      &HwAdapter::ArbiterNowTicks, &HwAdapter::ArbiterDelayUs,
                                      lockTicks, lockTicks) == QCOM_OK) {
            out->rtcType = rtcId[0];
            out->rtcSubtype = rtcId[1];
        }
        if (qcomArbiterSpmiReadStable(self->arbiter_, &self->spmiGateIo_, 0u, kPmkRtcPpid,
                                      kRtcRegEnCtl, &enCtl, 1u, QCOM_SPMI_DEFAULT_RETRIES,
                                      &status, kPowerArbiterOwnerTag,
                                      &HwAdapter::ArbiterNowTicks, &HwAdapter::ArbiterDelayUs,
                                      lockTicks, lockTicks) == QCOM_OK) {
            out->rtcEnCtl = enCtl;
            out->rtcEnabled = ((enCtl & kRtcEnCtlEnabled) != 0u) ? TRUE : FALSE;
        }
    }
    if (out->sdamFound) {
        UINT8 restartRaw = 0u;
        UINT8 offBytes[4] = {};
        if (qcomArbiterSpmiReadStable(self->arbiter_, &self->spmiGateIo_, 0u, kPmkSdam2Ppid,
                                      kSdamRestartReason, &restartRaw, 1u,
                                      QCOM_SPMI_DEFAULT_RETRIES, &status,
                                      kPowerArbiterOwnerTag,
                                      &HwAdapter::ArbiterNowTicks, &HwAdapter::ArbiterDelayUs,
                                      lockTicks, lockTicks) == QCOM_OK) {
            out->restartReasonRaw = restartRaw;
            out->restartReasonCode = (UINT8)(restartRaw >> 1);
        }
        if (qcomArbiterSpmiReadStable(self->arbiter_, &self->spmiGateIo_, 0u, kPmkSdam2Ppid,
                                      kSdamRtcOffset, offBytes, 4u,
                                      QCOM_SPMI_DEFAULT_RETRIES, &status,
                                      kPowerArbiterOwnerTag,
                                      &HwAdapter::ArbiterNowTicks, &HwAdapter::ArbiterDelayUs,
                                      lockTicks, lockTicks) == QCOM_OK) {
            out->sdamOffset = ReadLe32(offBytes);
            out->sdamOffsetValid = TRUE;
            if (out->rtcFound) {
                out->rtcUtc = out->rtcCount + out->sdamOffset;
                out->rtcDated = (out->rtcUtc >= kRtcUtcMin &&
                                 out->rtcUtc < kRtcUtcMax) ? TRUE : FALSE;
            }
        }
    }
    if (out->ponHlosFound) {
        UINT8 ponId[2] = {};
        UINT8 rtSts = 0u;
        if (qcomArbiterSpmiReadStable(self->arbiter_, &self->spmiGateIo_, 0u, kPmkPonHlosPpid,
                                      kPonRegType, ponId, 2u, QCOM_SPMI_DEFAULT_RETRIES,
                                      &status, kPowerArbiterOwnerTag,
                                      &HwAdapter::ArbiterNowTicks, &HwAdapter::ArbiterDelayUs,
                                      lockTicks, lockTicks) == QCOM_OK) {
            out->ponHlosType = ponId[0];
            out->ponHlosSubtype = ponId[1];
        }
        if (qcomArbiterSpmiReadStable(self->arbiter_, &self->spmiGateIo_, 0u, kPmkPonHlosPpid,
                                      kPonRegRtSts, &rtSts, 1u, QCOM_SPMI_DEFAULT_RETRIES,
                                      &status, kPowerArbiterOwnerTag,
                                      &HwAdapter::ArbiterNowTicks, &HwAdapter::ArbiterDelayUs,
                                      lockTicks, lockTicks) == QCOM_OK) {
            out->ponHlosRtSts = rtSts;
        }
    }
    if (haveTypecPpid) {
        UINT8 typec[6] = {};
        if (qcomArbiterSpmiReadStable(self->arbiter_, &self->spmiGateIo_, 0u, typecPpid,
                                      0x06u, typec, 6u, QCOM_SPMI_DEFAULT_RETRIES,
                                      &status, kPowerArbiterOwnerTag,
                                      &HwAdapter::ArbiterNowTicks, &HwAdapter::ArbiterDelayUs,
                                      lockTicks, lockTicks) == QCOM_OK) {
            const UINT8 snk = typec[0];
            const UINT8 src = typec[2];
            const UINT8 misc = typec[5];
            out->typecValid = TRUE;
            out->typecAttached = ((misc & 1u) != 0u) ? TRUE : FALSE;
            out->typecCc = out->typecAttached ? (UINT8)(((misc & 2u) != 0u) ? 2u : 1u) : 0u;
            out->typecRpBits = (UINT8)(snk & 0x0Eu);
            out->typecRpMa = RpBitsToMa(out->typecRpBits);
            out->sourceSeen = (out->typecAttached && out->typecRpBits != 0u) ? TRUE : FALSE;
            out->sinkSeen = (out->typecAttached && (src & 0x0Cu) != 0u &&
                             (snk & 0x0Fu) == 0u) ? TRUE : FALSE;
        }
    }
    return TRUE;
}

BOOL HwAdapter::SurveyGpiosCb(VOID *ctx, PowerGpioSurvey *out)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || out == 0 || !self->bound_) {
        return FALSE;
    }

    UINT8 *bytes = reinterpret_cast<UINT8 *>(out);
    for (UINTN i = 0u; i < sizeof(PowerGpioSurvey); ++i) {
        bytes[i] = 0u;
    }

    UINT32 okCount = 0u;
    for (UINT32 i = 0u; i < PIANO_POWER_GPIO_SURVEY_COUNT; ++i) {
        const UINT32 gpio = kPowerSurveyGpios[i];
        BOOL level = FALSE;
        UINT32 cfg = 0u;
        const BOOL levelOk = (qcomTlmmGetInput(&self->tlmm_, gpio, &level) == QCOM_OK)
            ? TRUE : FALSE;
        const BOOL cfgOk = (qcomTlmmGetCfg(&self->tlmm_, gpio, &cfg) == QCOM_OK)
            ? TRUE : FALSE;
        out->pins[i].gpio = gpio;
        out->pins[i].valid = (levelOk && cfgOk) ? TRUE : FALSE;
        out->pins[i].level = level;
        out->pins[i].cfg = cfg;
        if (out->pins[i].valid) {
            okCount++;
        }
        if (gpio == BOARD_PIN_SC8541_INT_GPIO && levelOk) {
            out->sc8541IntLow = (level == FALSE) ? TRUE : FALSE;
        }
    }
    out->count = PIANO_POWER_GPIO_SURVEY_COUNT;
    out->valid = (okCount == PIANO_POWER_GPIO_SURVEY_COUNT) ? TRUE : FALSE;
    return out->valid;
}

BOOL HwAdapter::ReadGaugeWordCb(VOID *ctx, UINT32 packIndex, UINT8 cmd, UINT16 *outWord)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || outWord == 0 || !self->bound_ || !self->bitI2cEnabled_) {
        return FALSE;
    }
    if (packIndex >= PIANO_POWER_PACK_COUNT || !isReadOnlyGaugeCommand(cmd)) {
        return FALSE;
    }
    QcomBitI2c *bus = (packIndex == 0u) ? &self->se5Bus_ : &self->se11Bus_;
    UINT8 rx[2] = {};
    if (qcomBitI2cWriteRead(bus, BOARD_I2C_ADDR_BQ27Z561, &cmd, 1u, rx, 2u) != QCOM_OK) {
        return FALSE;
    }
    *outWord = decodeLe16(rx[0], rx[1]);
    return TRUE;
}

BOOL HwAdapter::ReadSc8541RegCb(VOID *ctx, UINT8 reg, UINT8 *outVal)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || outVal == 0 || !self->bound_ || !self->bitI2cEnabled_) {
        return FALSE;
    }
    return (qcomBitI2cWriteRead(&self->se5Bus_, BOARD_I2C_ADDR_SC8541,
                               &reg, 1u, outVal, 1u) == QCOM_OK) ? TRUE : FALSE;
}

BOOL HwAdapter::ReadSc8541BlockCb(VOID *ctx, UINT8 reg, UINT8 *dst, UINT32 len)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || dst == 0 || len == 0u || len > QCOM_BIT_I2C_MAX_TRANSFER ||
        !self->bound_ || !self->bitI2cEnabled_) {
        return FALSE;
    }
    return (qcomBitI2cWriteRead(&self->se5Bus_, BOARD_I2C_ADDR_SC8541,
                               &reg, 1u, dst, len) == QCOM_OK) ? TRUE : FALSE;
}

INT32 HwAdapter::ReadSc8541IntCb(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    BOOL level = FALSE;
    if (self == 0 || !self->bound_) {
        return -1;
    }
    if (qcomTlmmGetInput(&self->tlmm_, BOARD_PIN_SC8541_INT_GPIO, &level) != QCOM_OK) {
        return -1;
    }
    return level ? 1 : 0;
}

UINT64 HwAdapter::NowContinuousUsCb(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self != 0 && self->nowContinuousUs_ != 0) {
        return self->nowContinuousUs_(self->timeCtx_);
    }
    return archTimerNowUs();
}

/* ---- bounds-checked volatile MMIO callbacks --------------------------------------------- */

UINT32 HwAdapter::SpmiMmioRead(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || bus != 0u) {
        return 0u;
    }
    const UINT32 idx = SpmiWindowIndex(window);
    if (idx >= 3u) {
        return 0u;
    }
    HwMmioWindow *w = &self->spmiWindows_[idx];
    if (!WindowRangeOk(w, offset)) {
        w->outOfRangeReads++;
        return 0u;
    }
    return w->words[offset >> 2];
}

VOID HwAdapter::SpmiMmioWrite(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                              UINT32 value)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || bus != 0u) {
        return;
    }
    const UINT32 idx = SpmiWindowIndex(window);
    if (idx >= 3u) {
        self->blockedSpmiWrites_++;
        return;
    }
    HwMmioWindow *w = &self->spmiWindows_[idx];
    if (!WindowRangeOk(w, offset)) {
        w->outOfRangeWrites++;
        return;
    }
    w->words[offset >> 2] = value;
}

UINT32 HwAdapter::TlmmMmioRead(VOID *ctx, UINT32 offset)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return 0u;
    }
    if (!WindowRangeOk(&self->tlmmWindow_, offset)) {
        self->tlmmWindow_.outOfRangeReads++;
        return 0u;
    }
    return self->tlmmWindow_.words[offset >> 2];
}

VOID HwAdapter::TlmmMmioWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return;
    }
    if (!WindowRangeOk(&self->tlmmWindow_, offset)) {
        self->tlmmWindow_.outOfRangeWrites++;
        return;
    }
    self->tlmmWindow_.words[offset >> 2] = value;
}

/* ---- defense-in-depth read-only SPMI0 + open-drain TLMM gates --------------------------- */

UINT32 HwAdapter::SpmiGateRead(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || self->spmiRawIo_.rd32 == 0) {
        return 0u;
    }
    return self->spmiRawIo_.rd32(self->spmiRawIo_.ctx, bus, window, offset);
}

VOID HwAdapter::SpmiGateWrite(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                              UINT32 value)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || self->spmiRawIo_.wr32 == 0) {
        return;
    }
    /* Admit ONLY extended-read commands to the EE0 observer window on bus 0. */
    const UINT32 chOff = offset & (QCOM_SPMI_OBS_STRIDE - 1u);
    const UINT32 opcode = value >> QCOM_SPMI_CMD_OPCODE_SHIFT;
    if (bus != 0u || window != QCOM_SPMI_WIN_OBSRVR ||
        chOff != QCOM_SPMI_OBS_CMD || opcode != QCOM_SPMI_OP_EXT_READL) {
        self->blockedSpmiWrites_++;
        return;
    }
    self->spmiRawIo_.wr32(self->spmiRawIo_.ctx, bus, window, offset, value);
}

VOID HwAdapter::SpmiGateDelay(VOID *ctx, UINT32 us)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || us == 0u) {
        return;
    }
    if (self->spmiRawIo_.udelay != 0) {
        self->spmiRawIo_.udelay(self->spmiRawIo_.ctx, us);
    } else if (self->delayUs_ != 0) {
        self->delayUs_(self->timeCtx_, us);
    }
}

UINT32 HwAdapter::TlmmGateRead(VOID *ctx, UINT32 offset)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || self->tlmmRawIo_.rd32 == 0) {
        return 0u;
    }
    return self->tlmmRawIo_.rd32(self->tlmmRawIo_.ctx, offset);
}

VOID HwAdapter::TlmmGateWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self == 0 || self->tlmmRawIo_.wr32 == 0) {
        return;
    }
    const UINT32 gpio = offset / BOARD_TLMM_GPIO_STRIDE;
    const UINT32 regOff = offset % BOARD_TLMM_GPIO_STRIDE;
    const BOOL allowedReg = (regOff == QCOM_TLMM_REG_CFG ||
                             (regOff == QCOM_TLMM_REG_IO &&
                              (value & QCOM_TLMM_IO_OUT) == 0u)) ? TRUE : FALSE;

    if (!self->bitI2cEnabled_ || !IsBitI2cGpio(gpio) || !allowedReg) {
        self->blockedTlmmWrites_++;
        return;
    }
    self->tlmmWriteCount_++;
    self->tlmmRawIo_.wr32(self->tlmmRawIo_.ctx, offset, value);
}

UINT64 HwAdapter::ArbiterNowTicks(VOID *ctx)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self != 0 && self->nowTicks_ != 0) {
        return self->nowTicks_(self->timeCtx_);
    }
    return archTimerNowTicks();
}

VOID HwAdapter::ArbiterDelayUs(VOID *ctx, UINT32 us)
{
    HwAdapter *self = static_cast<HwAdapter *>(ctx);
    if (self != 0 && self->delayUs_ != 0 && us != 0u) {
        self->delayUs_(self->timeCtx_, us);
    }
}

} /* namespace pianopower */
