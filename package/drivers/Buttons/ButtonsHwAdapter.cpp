/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ButtonsHwAdapter.cpp — strictly read-only SPMI0 v7 + QcomBusArbiter adapter.
 *
 * All reads execute via qcomSpmiProbe / qcomSpmiFindPpid / qcomArbiterSpmiReadStable
 * under QcomBusArbiter::spmiLock with owner tag QCOM_ARBITER_TAG('B','T','N','S').
 * The internal QcomSpmiIo wrapper always passes `this` as `ctx` so arbiter callbacks
 * receive HwAdapter* in both bind() and bindIo() modes, and blocks every write except
 * an OBSRVR channel extended-read command word.
 *
 * Zero IOKit, zero heap, zero floating-point, zero static constructors.
 */
#include "types.h"
#include "ButtonsHwAdapter.h"

namespace piano_buttons {

namespace {

/* True when [offset, offset + 4) is an aligned 32-bit word within the window. */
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
    UINT32 total = 0u;
    for (UINT32 i = 0u; i < QCOM_SPMI_WIN_COUNT; ++i) {
        total += windows_[i].outOfRangeReads;
    }
    return total;
}

UINT32 HwAdapter::outOfRangeWrites() const
{
    UINT32 total = 0u;
    for (UINT32 i = 0u; i < QCOM_SPMI_WIN_COUNT; ++i) {
        total += windows_[i].outOfRangeWrites;
    }
    return total;
}

VOID HwAdapter::initCommon(QcomBusArbiter *arbiter,
                           QcomArbiterNowTicksFn nowTicks, VOID *clockCtx,
                           QcomArbiterDelayFn delayUs, VOID *delayCtx,
                           UINT32 stableTries, UINT64 lockTimeoutTicks,
                           UINT64 lockTakeoverTicks)
{
    arbiter_ = (arbiter != 0) ? arbiter : qcomBusArbiterGlobal();
    nowTicks_ = nowTicks;
    clockCtx_ = clockCtx;
    delayUs_ = delayUs;
    delayCtx_ = delayCtx;
    stableTries_ = (stableTries != 0u) ? stableTries : kDefaultStableTries;
    lockTimeoutTicks_ =
        (lockTimeoutTicks != 0u) ? lockTimeoutTicks : kDefaultLockTimeoutTicks;
    lockTakeoverTicks_ =
        (lockTakeoverTicks != 0u) ? lockTakeoverTicks : kDefaultTakeoverTicks;

    /* Always keep spmiIo_.ctx == this so qcomArbiterSpmiReadStable forwards HwAdapter*
     * into NowTicksCallback and DelayUsCallback on both bind() and bindIo(). */
    spmiIo_.ctx = this;
    spmiIo_.rd32 = &HwAdapter::SpmiRd32;
    spmiIo_.wr32 = &HwAdapter::SpmiWr32;
    spmiIo_.udelay = &HwAdapter::DelayUsCallback;

    ops_.ctx = this;
    ops_.probeArbiter = &HwAdapter::ProbeArbiterCallback;
    ops_.findPpid = &HwAdapter::FindPpidCallback;
    ops_.readReg = &HwAdapter::ReadRegCallback;
    bound_ = TRUE;
}

BOOL HwAdapter::bind(const HwAdapterConfig &config)
{
    reset();
    if (config.coreBase == 0 || config.coreSize < QCOM_SPMI_CORE_BYTES) {
        return FALSE;
    }
    if (config.cnfgBase == 0 || config.cnfgSize < QCOM_SPMI_CNFG_BYTES) {
        return FALSE;
    }
    if (config.obsrvrBase == 0 || config.obsrvrSize < QCOM_SPMI_OBS_BYTES) {
        return FALSE;
    }

    windows_[QCOM_SPMI_WIN_CORE].words =
        reinterpret_cast<volatile UINT32 *>(config.coreBase);
    windows_[QCOM_SPMI_WIN_CORE].sizeBytes = config.coreSize;
    windows_[QCOM_SPMI_WIN_CNFG].words =
        reinterpret_cast<volatile UINT32 *>(config.cnfgBase);
    windows_[QCOM_SPMI_WIN_CNFG].sizeBytes = config.cnfgSize;
    windows_[QCOM_SPMI_WIN_OBSRVR].words =
        reinterpret_cast<volatile UINT32 *>(config.obsrvrBase);
    windows_[QCOM_SPMI_WIN_OBSRVR].sizeBytes = config.obsrvrSize;

    if (config.intrBase != 0 && config.intrSize >= QCOM_SPMI_INTR_BYTES) {
        windows_[QCOM_SPMI_WIN_INTR].words =
            reinterpret_cast<volatile UINT32 *>(config.intrBase);
        windows_[QCOM_SPMI_WIN_INTR].sizeBytes = config.intrSize;
        intrBound_ = TRUE;
    }

    useExternalIo_ = FALSE;
    initCommon(config.arbiter, config.nowTicks, config.clockCtx,
               config.delayUs, config.delayCtx,
               config.stableTries, config.lockTimeoutTicks,
               config.lockTakeoverTicks);
    return TRUE;
}

BOOL HwAdapter::bindIo(const HwAdapterIo &io)
{
    reset();
    if (io.spmi.rd32 == 0 || io.spmi.wr32 == 0) {
        return FALSE;
    }
    externalIo_ = io.spmi;
    useExternalIo_ = TRUE;
    initCommon(io.arbiter, io.nowTicks, io.clockCtx,
               io.delayUs, io.delayCtx,
               io.stableTries, io.lockTimeoutTicks,
               io.lockTakeoverTicks);
    return TRUE;
}

/* ---- ButtonsBusOps callbacks ----------------------------------------------------------- */

BOOL HwAdapter::ProbeArbiterCallback(VOID *ctx, UINT32 *outVersion, UINT32 *outCount,
                                     BOOL *outV7)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    QcomSpmiArbiter info = {};
    INT32 rc;

    if (self == 0 || self->bound_ == FALSE || self->arbiter_ == 0) {
        return FALSE;
    }
    rc = qcomArbiterLockAcquire(&self->arbiter_->spmiLock, kArbiterOwnerTag,
                                &HwAdapter::NowTicksCallback, &HwAdapter::DelayUsCallback,
                                self, self->lockTimeoutTicks_, self->lockTakeoverTicks_);
    if (rc != QCOM_OK) {
        self->lastSpmiRc_ = rc;
        return FALSE;
    }
    rc = qcomSpmiProbe(&self->spmiIo_, kSpmiBus, &info);
    (VOID)qcomArbiterLockRelease(&self->arbiter_->spmiLock, kArbiterOwnerTag);

    self->lastSpmiRc_ = rc;
    if (outVersion != 0) {
        *outVersion = info.version;
    }
    if (outCount != 0) {
        *outCount = info.count;
    }
    if (outV7 != 0) {
        *outV7 = info.v7;
    }
    return (rc == QCOM_OK && info.v7 != FALSE) ? TRUE : FALSE;
}

BOOL HwAdapter::FindPpidCallback(VOID *ctx, UINT16 ppid, UINT32 *outApid,
                                 UINT32 *outOwner)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    QcomSpmiApid entry = {};
    INT32 rc;

    if (self == 0 || self->bound_ == FALSE || self->arbiter_ == 0) {
        return FALSE;
    }
    rc = qcomArbiterLockAcquire(&self->arbiter_->spmiLock, kArbiterOwnerTag,
                                &HwAdapter::NowTicksCallback, &HwAdapter::DelayUsCallback,
                                self, self->lockTimeoutTicks_, self->lockTakeoverTicks_);
    if (rc != QCOM_OK) {
        self->lastSpmiRc_ = rc;
        return FALSE;
    }
    rc = qcomSpmiFindPpid(&self->spmiIo_, kSpmiBus, ppid, &entry);
    (VOID)qcomArbiterLockRelease(&self->arbiter_->spmiLock, kArbiterOwnerTag);

    self->lastSpmiRc_ = rc;
    if (rc != QCOM_OK || entry.found == FALSE) {
        return FALSE;
    }
    if (outApid != 0) {
        *outApid = entry.apid;
    }
    if (outOwner != 0) {
        *outOwner = entry.owner;
    }
    return TRUE;
}

BOOL HwAdapter::ReadRegCallback(VOID *ctx, UINT16 ppid, UINT8 reg, UINT8 *outVal)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    UINT32 status = 0u;
    INT32 rc;

    if (self == 0 || self->bound_ == FALSE || self->arbiter_ == 0 || outVal == 0) {
        return FALSE;
    }
    rc = qcomArbiterSpmiReadStable(self->arbiter_, &self->spmiIo_, kSpmiBus, ppid, reg,
                                   outVal, 1u, self->stableTries_, &status,
                                   kArbiterOwnerTag,
                                   &HwAdapter::NowTicksCallback,
                                   &HwAdapter::DelayUsCallback,
                                   self->lockTimeoutTicks_, self->lockTakeoverTicks_);
    self->lastSpmiStatus_ = status;
    self->lastSpmiRc_ = rc;
    return (rc == QCOM_OK) ? TRUE : FALSE;
}

/* ---- strictly read-only SPMI0 I/O wrapper ---------------------------------------------- */

UINT32 HwAdapter::SpmiRd32(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);

    if (self == 0 || bus != kSpmiBus || window >= QCOM_SPMI_WIN_COUNT ||
        window == QCOM_SPMI_WIN_CHNLS) {
        return 0u;
    }
    if (self->useExternalIo_ != FALSE) {
        return self->externalIo_.rd32(self->externalIo_.ctx, bus, window, offset);
    }
    if (WindowRangeOk(&self->windows_[window], offset) == FALSE) {
        self->windows_[window].outOfRangeReads++;
        return 0u;
    }
    return self->windows_[window].words[offset >> 2];
}

VOID HwAdapter::SpmiWr32(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                         UINT32 value)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    BOOL allowed;

    if (self == 0) {
        return;
    }
    /* Strictly read-only gate: the ONLY permitted write is an EXT_READL command word to
     * an EE0 observer channel command register (+0x00, stride 0x20). */
    allowed = (bus == kSpmiBus &&
               window == QCOM_SPMI_WIN_OBSRVR &&
               (offset % QCOM_SPMI_OBS_STRIDE) == QCOM_SPMI_OBS_CMD &&
               (value >> QCOM_SPMI_CMD_OPCODE_SHIFT) == QCOM_SPMI_OP_EXT_READL)
                  ? TRUE
                  : FALSE;
    if (allowed == FALSE) {
        self->blockedWrites_++;
        return;
    }
    if (self->useExternalIo_ != FALSE) {
        self->observerReadCmds_++;
        self->externalIo_.wr32(self->externalIo_.ctx, bus, window, offset, value);
        return;
    }
    if (WindowRangeOk(&self->windows_[QCOM_SPMI_WIN_OBSRVR], offset) == FALSE) {
        self->windows_[QCOM_SPMI_WIN_OBSRVR].outOfRangeWrites++;
        return;
    }
    self->observerReadCmds_++;
    self->windows_[QCOM_SPMI_WIN_OBSRVR].words[offset >> 2] = value;
}

UINT64 HwAdapter::NowTicksCallback(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);

    if (self == 0) {
        return archTimerNowTicks();
    }
    if (self->nowTicks_ != 0) {
        return self->nowTicks_(self->clockCtx_);
    }
#if defined(ARCH_TIMER_HOST)
    return archTimerNowTicks() + self->hostDelayTicks_;
#else
    return archTimerNowTicks();
#endif
}

VOID HwAdapter::DelayUsCallback(VOID *ctx, UINT32 microseconds)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);

    if (self == 0) {
        return;
    }
    if (self->delayUs_ != 0) {
        self->delayUs_(self->delayCtx_, microseconds);
    } else if (self->useExternalIo_ != FALSE && self->externalIo_.udelay != 0) {
        self->externalIo_.udelay(self->externalIo_.ctx, microseconds);
    }
#if defined(ARCH_TIMER_HOST)
    if (self->nowTicks_ == 0) {
        self->hostDelayTicks_ +=
            archTimerUsToTicks((UINT64)microseconds, ARCH_TIMER_CNTFRQ_HZ);
    }
#endif
}

} /* namespace piano_buttons */
