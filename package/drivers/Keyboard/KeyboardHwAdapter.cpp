/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* KeyboardHwAdapter.cpp — L1 binding (QcomBitI2c + QcomTlmm + QcomRpmh + QcomBusArbiter)
 * for the Nanosic WN8030 keyboard cover driver (L3 Keyboard).
 *
 * Zero heap allocation, zero static constructors, zero floating point, zero IOKit.
 */
#include "types.h"
#include "KeyboardHwAdapter.h"

namespace pianokeyboard {

namespace {

constexpr UINT32 kSurveyGpios[PIANO_KEYBOARD_SURVEY_PIN_COUNT] = {
    BOARD_PIN_SE6_I2C_SDA_GPIO,      /* 56 */
    BOARD_PIN_SE6_I2C_SCL_GPIO,      /* 57 */
    BOARD_PIN_NANOSIC_STATUS_GPIO,   /* 95 */
    BOARD_PIN_NANOSIC_IRQ_GPIO,      /* 97 */
    BOARD_PIN_NANOSIC_RST_GPIO,      /* 188 (active low) */
    BOARD_PIN_NANOSIC_SLEEP_GPIO,    /* 3   (active low) */
    BOARD_PIN_HALL_LID_GPIO,         /* 80  (active low) */
    BOARD_PIN_HALL_TABLE_GPIO        /* 11  (active low) */
};

inline BOOL WindowRangeOk(const HwMmioWindow *window, UINT32 offset)
{
    if (window == 0 || window->words == 0 || (offset & 3u) != 0u) {
        return FALSE;
    }
    if (offset > window->sizeBytes || (window->sizeBytes - offset) < 4u) {
        return FALSE;
    }
    return TRUE;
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
    return tlmmWindow_.outOfRangeReads + rscWindow_.outOfRangeReads;
}

UINT32 HwAdapter::outOfRangeWrites() const
{
    return tlmmWindow_.outOfRangeWrites + rscWindow_.outOfRangeWrites;
}

BOOL HwAdapter::bind(const HwAdapterConfig &config)
{
    HwAdapterIo io = {};
    reset();

    if (config.se6Base == 0 || config.se6Size < BOARD_BUS_QUP_SE_SIZE ||
        config.se13Base == 0 || config.se13Size < BOARD_BUS_QUP_SE_SIZE ||
        config.tlmmBase == 0 || config.tlmmSize < kHwTlmmMinSpan) {
        return FALSE;
    }

    tlmmWindow_.words = reinterpret_cast<volatile UINT32 *>(config.tlmmBase);
    tlmmWindow_.sizeBytes = config.tlmmSize;
    io.tlmm.ctx = this;
    io.tlmm.rd32 = &HwAdapter::TlmmMmioRead;
    io.tlmm.wr32 = &HwAdapter::TlmmMmioWrite;
    io.tlmm.udelay = 0;
    io.tlmmSize = config.tlmmSize;

    if (config.cmdDbBase != 0 && config.cmdDbSize >= QCOM_RPMH_CMD_DB_HEADER) {
        io.cmdDb = reinterpret_cast<const UINT8 *>(config.cmdDbBase);
        io.cmdDbSize = config.cmdDbSize;
    }

    if (config.rscBase != 0 && config.rscSize >= (QCOM_SOC_APPS_RSC_TCS_OFFSET + 0x100u)) {
        rscWindow_.words = reinterpret_cast<volatile UINT32 *>(config.rscBase);
        rscWindow_.sizeBytes = config.rscSize;
        io.rsc.ctx = this;
        io.rsc.rd32 = &HwAdapter::RscMmioRead;
        io.rsc.wr32 = &HwAdapter::RscMmioWrite;
        io.rsc.udelay = &HwAdapter::RpmhDelayUsTrampoline;
        io.rscSize = config.rscSize;
    }

    io.arbiter = config.arbiter;
    io.delayUs = config.delayUs;
    io.sleepMs = config.sleepMs;
    io.nowMs = config.nowMs;
    io.nowTicks = config.nowTicks;
    io.cbCtx = config.cbCtx;
    io.halfBitUs = config.halfBitUs;
    io.resetReleaseMs = config.resetReleaseMs;
    io.sleepReleaseMs = config.sleepReleaseMs;
    return bindCommon(io);
}

BOOL HwAdapter::bindIo(const HwAdapterIo &io)
{
    reset();
    return bindCommon(io);
}

BOOL HwAdapter::bindCommon(const HwAdapterIo &io)
{
    if (!qcomRegIoValid(&io.tlmm) || io.tlmmSize < kHwTlmmMinSpan) {
        reset();
        return FALSE;
    }

    UINT32 gpioCount = io.tlmmSize / BOARD_TLMM_GPIO_STRIDE;
    if (gpioCount > BOARD_TLMM_GPIO_COUNT) {
        gpioCount = BOARD_TLMM_GPIO_COUNT;
    }
    tlmmIo_ = io.tlmm;
    if (qcomTlmmInit(&tlmm_, &tlmmIo_, (UINT32)BOARD_TLMM_GPIO_BASE,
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
    tlmmReady_ = TRUE;

    delayUs_ = io.delayUs;
    sleepMs_ = io.sleepMs;
    nowMs_ = io.nowMs;
    nowTicks_ = io.nowTicks;
    cbCtx_ = io.cbCtx;
    halfBitUs_ = (io.halfBitUs != 0u) ? io.halfBitUs : kHwDefaultHalfBitUs;
    resetReleaseMs_ = (io.resetReleaseMs != 0u) ? io.resetReleaseMs : kHwDefaultResetMs;
    sleepReleaseMs_ = (io.sleepReleaseMs != 0u) ? io.sleepReleaseMs : kHwDefaultSleepMs;
    skipBootDelays_ = io.skipBootDelays;

    /* Bind L1 QcomBitI2c to SE6 SDA/SCL (side-effect-free on hardware). */
    if (qcomBitI2cBindTlmm(&bitI2c_, &bitI2cCtx_, &tlmm_,
                           BOARD_PIN_SE6_I2C_SDA_GPIO, BOARD_PIN_SE6_I2C_SCL_GPIO,
                           &HwAdapter::DelayUsTrampoline, this,
                           halfBitUs_, QCOM_BIT_I2C_DEFAULT_STRETCH_US,
                           QCOM_BIT_I2C_DEFAULT_BUS_FREE_US) != QCOM_OK) {
        reset();
        return FALSE;
    }
    bitI2cReady_ = TRUE;

    if (io.cmdDb != 0 && io.cmdDbSize >= QCOM_RPMH_CMD_DB_HEADER) {
        cmdDb_ = io.cmdDb;
        cmdDbSize_ = io.cmdDbSize;
        hasCmdDb_ = TRUE;
    }
    if (qcomRegIoValid(&io.rsc) && io.rscSize >= (QCOM_SOC_APPS_RSC_TCS_OFFSET + 0x100u)) {
        /* Route RSC reads/writes through this adapter so rscIo_.ctx is always HwAdapter*,
         * keeping RpmhNowTicksTrampoline and RpmhDelayUsTrampoline safe for bindIo fakes. */
        if (rscWindow_.words == 0) {
            rscIoExt_ = io.rsc;
            useRscIoExt_ = TRUE;
        }
        rscIo_.ctx = this;
        rscIo_.rd32 = &HwAdapter::RscMmioRead;
        rscIo_.wr32 = &HwAdapter::RscMmioWrite;
        rscIo_.udelay = &HwAdapter::RpmhDelayUsTrampoline;
        hasRsc_ = TRUE;
    }
    arbiter_ = (io.arbiter != 0) ? io.arbiter : qcomBusArbiterGlobal();

    ops_.ctx = this;
    ops_.surveyReadOnly = &HwAdapter::SurveyReadOnlyCb;
    ops_.powerUpAndProbe = &HwAdapter::PowerUpAndProbeCb;
    ops_.powerDown = &HwAdapter::PowerDownCb;
    ops_.readHall = &HwAdapter::ReadHallCb;
    ops_.readIrqLevel = &HwAdapter::ReadIrqLevelCb;
    ops_.setSleepLine = &HwAdapter::SetSleepLineCb;
    ops_.i2cWriteCommand = &HwAdapter::I2cWriteCommandCb;
    ops_.i2cReadFrame = &HwAdapter::I2cReadFrameCb;
    ops_.sleepMs = &HwAdapter::SleepMsCb;
    ops_.nowMs = &HwAdapter::NowMsCb;
    bound_ = TRUE;
    return TRUE;
}

VOID HwAdapter::sleepHelper(UINT32 ms)
{
    if (skipBootDelays_ || ms == 0u) {
        return;
    }
    if (sleepMs_ != 0) {
        sleepMs_(cbCtx_, ms);
    } else if (delayUs_ != 0) {
        delayUs_(cbCtx_, ms * 1000u);
    }
}

VOID HwAdapter::delayHelper(UINT32 us)
{
    if (delayUs_ != 0 && us != 0u) {
        delayUs_(cbCtx_, us);
    }
}

BOOL HwAdapter::parseRailsAndRsc(KeyboardSurveySnapshot *out)
{
    BOOL ok = TRUE;
    railsParsed_ = FALSE;
    rscReady_ = FALSE;

    if (hasCmdDb_) {
        const INT32 rc11 = qcomRpmhCmdDbParse(cmdDb_, cmdDbSize_, kRailVddioName, &railLdob11_);
        const INT32 rc14 = qcomRpmhCmdDbParse(cmdDb_, cmdDbSize_, kRailDvddName, &railLdob14_);
        if (rc11 == QCOM_OK && rc14 == QCOM_OK) {
            railsParsed_ = TRUE;
        } else {
            ok = FALSE;
        }
        if (out != 0) {
            out->cmdDbPresent = TRUE;
            out->ldob11Addr = railLdob11_.valid ? railLdob11_.address : 0u;
            out->ldob14Addr = railLdob14_.valid ? railLdob14_.address : 0u;
        }
    }

    if (hasRsc_) {
        if (qcomRpmhRscProbe(&rscIo_, 0u, &rscInfo_) == QCOM_OK &&
            qcomRpmhLayout(rscInfo_.hwMajor, rscInfo_.ncmd, &rscLayout_) == QCOM_OK) {
            rscReady_ = TRUE;
            if (out != 0) {
                out->rscPresent = TRUE;
                out->rscHwVersion = rscInfo_.hwVersion;
                out->rscNtcs = rscInfo_.ntcs;
                out->rscNcmd = rscInfo_.ncmd;
            }
        } else {
            ok = FALSE;
        }
    }
    return ok;
}

BOOL HwAdapter::sendVrmEnable(const QcomRpmhResource &res, UINT32 mv)
{
    if (!res.valid || res.address == 0u || !rscReady_ || arbiter_ == 0) {
        return FALSE;
    }
    /* VRM offsets verified against cmd-db / CoverPower: +8 mode=7 (HPM), +0 mV, +4 enable=1. */
    QcomRpmhCmd cmds[3];
    cmds[0].addr = res.address + kVrmRegModeOff;
    cmds[0].data = kVrmModeHpm;
    cmds[0].waitForCompletion = TRUE;
    cmds[1].addr = res.address + kVrmRegVoltageOff;
    cmds[1].data = mv;
    cmds[1].waitForCompletion = TRUE;
    cmds[2].addr = res.address + kVrmRegEnableOff;
    cmds[2].data = 1u;
    cmds[2].waitForCompletion = TRUE;

    QcomRpmhResult result = {};
    const INT32 rc = qcomArbiterRpmhSend(
        arbiter_, &rscIo_, 0u, &rscLayout_, cmds, 3u,
        kHwRpmhTimeoutUs, kHwRpmhPollUs, &result, kHwArbiterTag,
        (nowTicks_ != 0) ? &HwAdapter::RpmhNowTicksTrampoline : 0,
        (delayUs_ != 0) ? &HwAdapter::RpmhDelayUsTrampoline : 0,
        kHwRpmhLockWaitTicks, kHwRpmhTakeoverTicks);
    return (rc == QCOM_OK) ? TRUE : FALSE;
}

BOOL HwAdapter::sendVrmDisable(const QcomRpmhResource &res)
{
    if (!res.valid || res.address == 0u || !rscReady_ || arbiter_ == 0) {
        return FALSE;
    }
    QcomRpmhCmd cmd;
    cmd.addr = res.address + kVrmRegEnableOff;
    cmd.data = 0u;
    cmd.waitForCompletion = TRUE;

    QcomRpmhResult result = {};
    const INT32 rc = qcomArbiterRpmhSend(
        arbiter_, &rscIo_, 0u, &rscLayout_, &cmd, 1u,
        kHwRpmhTimeoutUs, kHwRpmhPollUs, &result, kHwArbiterTag,
        (nowTicks_ != 0) ? &HwAdapter::RpmhNowTicksTrampoline : 0,
        (delayUs_ != 0) ? &HwAdapter::RpmhDelayUsTrampoline : 0,
        kHwRpmhLockWaitTicks, kHwRpmhTakeoverTicks);
    return (rc == QCOM_OK) ? TRUE : FALSE;
}

BOOL HwAdapter::enableRails()
{
    if (!hasCmdDb_ || !hasRsc_) {
        return TRUE; /* optional windows absent: leave boot-stage rails untouched */
    }
    if (!railsParsed_ || !rscReady_) {
        if (!parseRailsAndRsc(0) || !railsParsed_ || !rscReady_) {
            return FALSE;
        }
    }
    /* Power-up order: ldob11 (1800 mV, vddio) first, then ldob14 (3296 mV, dvdd). */
    if (!sendVrmEnable(railLdob11_, kRailVddioMv)) {
        return FALSE;
    }
    if (!sendVrmEnable(railLdob14_, kRailDvddMv)) {
        (VOID)sendVrmDisable(railLdob11_);
        return FALSE;
    }
    railsEnabled_ = TRUE;
    sleepHelper(5u);
    return TRUE;
}

VOID HwAdapter::disableRails()
{
    if (!railsEnabled_) {
        return;
    }
    /* Power-down order: ldob14 (dvdd) first, then ldob11 (vddio). */
    (VOID)sendVrmDisable(railLdob14_);
    (VOID)sendVrmDisable(railLdob11_);
    railsEnabled_ = FALSE;
}

VOID HwAdapter::claimPinIfEgpio(UINT32 gpio)
{
    UINT32 cfg = 0u;
    if (qcomTlmmGetCfg(&tlmm_, gpio, &cfg) == QCOM_OK &&
        (cfg & QCOM_TLMM_EGPIO_PRESENT) != 0u &&
        (cfg & QCOM_TLMM_EGPIO_ENABLE) == 0u) {
        (VOID)qcomTlmmClaimGpio(&tlmm_, gpio);
    }
}

BOOL HwAdapter::driveOutput(UINT32 gpio, UINT32 pull, BOOL level)
{
    if (qcomTlmmSetOutput(&tlmm_, gpio, level) != QCOM_OK) {
        return FALSE;
    }
    return (qcomTlmmSetCfg(&tlmm_, gpio, pull, 0u, 0u, TRUE) == QCOM_OK) ? TRUE : FALSE;
}

BOOL HwAdapter::setInput(UINT32 gpio, UINT32 pull)
{
    return (qcomTlmmSetCfg(&tlmm_, gpio, pull, 0u, 0u, FALSE) == QCOM_OK) ? TRUE : FALSE;
}

BOOL HwAdapter::probeWn8030()
{
    /* 1. Try Boot ROM ID query (0x5C / 0x04 -> 0xC8). */
    UINT8 romCmd[2] = { kRegBoot, kRomId };
    ++i2cTxCount_;
    if (qcomBitI2cWrite(&bitI2c_, kI2cAddr, romCmd, 2u) == QCOM_OK) {
        sleepHelper(3u);
        UINT8 reg = kRegBoot;
        UINT8 id = 0u;
        ++i2cRxCount_;
        if (qcomBitI2cWriteRead(&bitI2c_, kI2cAddr, &reg, 1u, &id, 1u) == QCOM_OK &&
            id == kBootId) {
            return TRUE;
        }
    }

    /* 2. Fallback: probe runtime register 0x4C with a 68-byte frame read. */
    UINT8 reg = kRegRuntime;
    UINT8 frame[kRxWireFrameBytes];
    zeroBytes(frame, kRxWireFrameBytes);
    ++i2cRxCount_;
    if (qcomBitI2cWriteRead(&bitI2c_, kI2cAddr, &reg, 1u, frame, kRxWireFrameBytes) == QCOM_OK) {
        if (frame[0] == 0x00u || frame[0] == 0xFFu ||
            (frame[0] & kRxMagicMask) == kRxMagic) {
            return TRUE;
        }
    }
    return FALSE;
}

/* ---- KeyboardPlatformOps callbacks ----------------------------------------------------- */

BOOL HwAdapter::SurveyReadOnlyCb(VOID *ctx, KeyboardSurveySnapshot *out)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || !self->tlmmReady_ || out == 0) {
        return FALSE;
    }
    *out = {};
    /* Strictly read-only: TLMM CFG/IO reads + cmd-db parse + RSC ID probe only. */
    for (UINT32 i = 0u; i < PIANO_KEYBOARD_SURVEY_PIN_COUNT; ++i) {
        const UINT32 gpio = kSurveyGpios[i];
        UINT32 cfg = 0u;
        BOOL inLevel = FALSE;
        out->pins[i].gpio = gpio;
        if (qcomTlmmGetCfg(&self->tlmm_, gpio, &cfg) == QCOM_OK &&
            qcomTlmmGetInput(&self->tlmm_, gpio, &inLevel) == QCOM_OK) {
            out->pins[i].cfg = cfg;
            out->pins[i].io = inLevel ? 1u : 0u;
            out->pins[i].valid = TRUE;
            self->pinCfgSaved_[i] = cfg;
        }
    }
    (VOID)ReadHallCb(ctx, &out->hall);
    (VOID)self->parseRailsAndRsc(out);
    return TRUE;
}

BOOL HwAdapter::PowerUpAndProbeCb(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || !self->tlmmReady_ || !self->bitI2cReady_) {
        return FALSE;
    }
    self->claimPinIfEgpio(BOARD_PIN_NANOSIC_RST_GPIO);
    self->claimPinIfEgpio(BOARD_PIN_NANOSIC_SLEEP_GPIO);
    self->claimPinIfEgpio(BOARD_PIN_NANOSIC_STATUS_GPIO);
    self->claimPinIfEgpio(BOARD_PIN_NANOSIC_IRQ_GPIO);
    self->claimPinIfEgpio(BOARD_PIN_SE6_I2C_SDA_GPIO);
    self->claimPinIfEgpio(BOARD_PIN_SE6_I2C_SCL_GPIO);

    /* Assert RST (188) and SLEEP (3) LOW; keep SDA/SCL unpulled inputs until rails are up. */
    if (!self->driveOutput(BOARD_PIN_NANOSIC_RST_GPIO, QCOM_TLMM_PULL_NONE, FALSE) ||
        !self->driveOutput(BOARD_PIN_NANOSIC_SLEEP_GPIO, QCOM_TLMM_PULL_DOWN, FALSE) ||
        !self->setInput(BOARD_PIN_NANOSIC_STATUS_GPIO, QCOM_TLMM_PULL_NONE) ||
        !self->setInput(BOARD_PIN_NANOSIC_IRQ_GPIO, self->pinCfgSaved_[3] & QCOM_TLMM_PULL_MASK)) {
        return FALSE;
    }
    (VOID)qcomTlmmSetOutput(&self->tlmm_, BOARD_PIN_SE6_I2C_SDA_GPIO, FALSE);
    (VOID)qcomTlmmSetOutput(&self->tlmm_, BOARD_PIN_SE6_I2C_SCL_GPIO, FALSE);
    (VOID)self->setInput(BOARD_PIN_SE6_I2C_SDA_GPIO, QCOM_TLMM_PULL_NONE);
    (VOID)self->setInput(BOARD_PIN_SE6_I2C_SCL_GPIO, QCOM_TLMM_PULL_NONE);
    self->delayHelper(50u);

    if (!self->enableRails()) {
        return FALSE;
    }

    /* Release bus lines to pull-ups, then release RST and SLEEP (both active low). */
    (VOID)self->setInput(BOARD_PIN_SE6_I2C_SCL_GPIO, QCOM_TLMM_PULL_UP);
    (VOID)self->setInput(BOARD_PIN_SE6_I2C_SDA_GPIO, QCOM_TLMM_PULL_UP);
    self->sleepHelper(2u);
    (VOID)self->driveOutput(BOARD_PIN_NANOSIC_RST_GPIO, QCOM_TLMM_PULL_NONE, TRUE);
    self->sleepHelper(self->resetReleaseMs_);
    (VOID)self->driveOutput(BOARD_PIN_NANOSIC_SLEEP_GPIO, QCOM_TLMM_PULL_DOWN, TRUE);
    self->sleepHelper(self->sleepReleaseMs_);

    BOOL sdaHigh = FALSE;
    BOOL sclHigh = FALSE;
    (VOID)qcomTlmmGetInput(&self->tlmm_, BOARD_PIN_SE6_I2C_SDA_GPIO, &sdaHigh);
    (VOID)qcomTlmmGetInput(&self->tlmm_, BOARD_PIN_SE6_I2C_SCL_GPIO, &sclHigh);
    if (!sdaHigh || !sclHigh) {
        (VOID)qcomBitI2cRecover(&self->bitI2c_);
    }

    return self->probeWn8030();
}

VOID HwAdapter::PowerDownCb(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || !self->tlmmReady_) {
        return;
    }
    /* Leakage prevention order: assert SLEEP/RST LOW, float SDA/SCL with PULL_NONE
     * BEFORE turning off ldob14 then ldob11. */
    (VOID)self->driveOutput(BOARD_PIN_NANOSIC_SLEEP_GPIO, QCOM_TLMM_PULL_DOWN, FALSE);
    (VOID)self->driveOutput(BOARD_PIN_NANOSIC_RST_GPIO, QCOM_TLMM_PULL_NONE, FALSE);
    (VOID)self->setInput(BOARD_PIN_SE6_I2C_SDA_GPIO, QCOM_TLMM_PULL_NONE);
    (VOID)self->setInput(BOARD_PIN_SE6_I2C_SCL_GPIO, QCOM_TLMM_PULL_NONE);
    self->disableRails();
}

BOOL HwAdapter::ReadHallCb(VOID *ctx, KeyboardHallState *out)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || !self->tlmmReady_ || out == 0) {
        return FALSE;
    }
    BOOL lidRaw = FALSE;
    BOOL tableRaw = FALSE;
    *out = {};
    if (qcomTlmmGetInput(&self->tlmm_, BOARD_PIN_HALL_LID_GPIO, &lidRaw) == QCOM_OK) {
        out->lidValid = TRUE;
        out->lidClosed = hallActiveFromRaw(lidRaw, TRUE);
    }
    if (qcomTlmmGetInput(&self->tlmm_, BOARD_PIN_HALL_TABLE_GPIO, &tableRaw) == QCOM_OK) {
        out->tableValid = TRUE;
        out->tableFolded = hallActiveFromRaw(tableRaw, TRUE);
    }
    out->suppressed = ((out->lidValid && out->lidClosed) ||
                       (out->tableValid && out->tableFolded)) ? TRUE : FALSE;
    return (out->lidValid || out->tableValid) ? TRUE : FALSE;
}

INT32 HwAdapter::ReadIrqLevelCb(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    BOOL level = FALSE;
    if (self == 0 || !self->tlmmReady_) {
        return -1;
    }
    if (qcomTlmmGetInput(&self->tlmm_, BOARD_PIN_NANOSIC_IRQ_GPIO, &level) != QCOM_OK) {
        return -1;
    }
    return level ? 1 : 0;
}

BOOL HwAdapter::SetSleepLineCb(VOID *ctx, BOOL assertSleep)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || !self->tlmmReady_) {
        return FALSE;
    }
    /* Active low: assertSleep=TRUE drives LOW, assertSleep=FALSE drives HIGH. */
    return self->driveOutput(BOARD_PIN_NANOSIC_SLEEP_GPIO, QCOM_TLMM_PULL_DOWN,
                             assertSleep ? FALSE : TRUE);
}

BOOL HwAdapter::I2cWriteCommandCb(VOID *ctx, const UINT8 cmd66[66])
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || !self->bitI2cReady_ || cmd66 == 0) {
        return FALSE;
    }
    UINT8 wire[kCommandWireBytes];
    wire[0] = kRegRuntime;
    for (UINT32 i = 0u; i < kPacketBytes; ++i) {
        wire[1u + i] = cmd66[i];
    }
    INT32 rc = qcomBitI2cWrite(&self->bitI2c_, kI2cAddr, wire, kCommandWireBytes);
    ++self->i2cTxCount_;
    if (rc == QCOM_ERR_BUSY || rc == QCOM_ERR_TIMEOUT) {
        (VOID)qcomBitI2cRecover(&self->bitI2c_);
        rc = qcomBitI2cWrite(&self->bitI2c_, kI2cAddr, wire, kCommandWireBytes);
        ++self->i2cTxCount_;
    }
    return (rc == QCOM_OK) ? TRUE : FALSE;
}

BOOL HwAdapter::I2cReadFrameCb(VOID *ctx, UINT8 outFrame68[68])
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || !self->bitI2cReady_ || outFrame68 == 0) {
        return FALSE;
    }
    const UINT8 reg = kRegRuntime;
    INT32 rc = qcomBitI2cWriteRead(&self->bitI2c_, kI2cAddr, &reg, 1u,
                                   outFrame68, kRxWireFrameBytes);
    ++self->i2cRxCount_;
    if (rc == QCOM_ERR_BUSY || rc == QCOM_ERR_TIMEOUT) {
        (VOID)qcomBitI2cRecover(&self->bitI2c_);
        rc = qcomBitI2cWriteRead(&self->bitI2c_, kI2cAddr, &reg, 1u,
                                outFrame68, kRxWireFrameBytes);
        ++self->i2cRxCount_;
    }
    return (rc == QCOM_OK) ? TRUE : FALSE;
}

VOID HwAdapter::SleepMsCb(VOID *ctx, UINT32 ms)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self != 0) {
        self->sleepHelper(ms);
    }
}

UINT64 HwAdapter::NowMsCb(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self != 0 && self->nowMs_ != 0) {
        return self->nowMs_(self->cbCtx_);
    }
    return 0u;
}

/* ---- MMIO and timing trampolines ------------------------------------------------------- */

UINT32 HwAdapter::TlmmMmioRead(VOID *ctx, UINT32 offset)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return 0u;
    }
    ++self->tlmmReads_;
    if (!WindowRangeOk(&self->tlmmWindow_, offset)) {
        ++self->tlmmWindow_.outOfRangeReads;
        return 0u;
    }
    return self->tlmmWindow_.words[offset >> 2];
}

VOID HwAdapter::TlmmMmioWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return;
    }
    ++self->tlmmWrites_;
    if (!WindowRangeOk(&self->tlmmWindow_, offset)) {
        ++self->tlmmWindow_.outOfRangeWrites;
        return;
    }
    self->tlmmWindow_.words[offset >> 2] = value;
}

UINT32 HwAdapter::RscMmioRead(VOID *ctx, UINT32 offset)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return 0u;
    }
    ++self->rpmhReads_;
    if (self->useRscIoExt_) {
        return self->rscIoExt_.rd32(self->rscIoExt_.ctx, offset);
    }
    if (!WindowRangeOk(&self->rscWindow_, offset)) {
        ++self->rscWindow_.outOfRangeReads;
        return 0u;
    }
    return self->rscWindow_.words[offset >> 2];
}

VOID HwAdapter::RscMmioWrite(VOID *ctx, UINT32 offset, UINT32 value)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return;
    }
    ++self->rpmhWrites_;
    if (self->useRscIoExt_) {
        self->rscIoExt_.wr32(self->rscIoExt_.ctx, offset, value);
        return;
    }
    if (!WindowRangeOk(&self->rscWindow_, offset)) {
        ++self->rscWindow_.outOfRangeWrites;
        return;
    }
    self->rscWindow_.words[offset >> 2] = value;
}

VOID HwAdapter::DelayUsTrampoline(VOID *ctx, UINT32 us)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self != 0) {
        self->delayHelper(us);
    }
}

UINT64 HwAdapter::RpmhNowTicksTrampoline(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self != 0 && self->nowTicks_ != 0) {
        return self->nowTicks_(self->cbCtx_);
    }
    return 0u;
}

VOID HwAdapter::RpmhDelayUsTrampoline(VOID *ctx, UINT32 us)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self != 0) {
        self->delayHelper(us);
    }
}

} /* namespace pianokeyboard */
