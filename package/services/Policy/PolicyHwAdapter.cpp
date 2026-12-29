/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PolicyHwAdapter.cpp — SPMI0 v7 + QcomBusArbiter adapter for PMK8550 SDAM2 BootMailbox.
 *
 * Zero IOKit, zero heap, zero floating-point, zero static constructors.
 */
#include "types.h"
#include "PolicyHwAdapter.h"

namespace pianopolicy {

namespace {

/* True when [offset, offset + 4) is a 4-byte aligned word inside the mapped window. */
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

VOID HwAdapter::initCommon(BOOL hasChnls, BOOL allowWrites,
                           QcomBusArbiter *arbiter,
                           QcomArbiterNowTicksFn nowTicks,
                           UINT64 (*nowUs)(VOID *ctx),
                           QcomArbiterDelayFn delayUs,
                           VOID *timeCtx,
                           UINT32 stableTries,
                           UINT64 lockTimeoutTicks,
                           UINT64 lockTakeoverTicks)
{
    arbiter_ = (arbiter != 0) ? arbiter : qcomBusArbiterGlobal();
    nowTicks_ = nowTicks;
    nowUs_ = nowUs;
    delayUs_ = delayUs;
    timeCtx_ = timeCtx;
    stableTries_ = (stableTries != 0u) ? stableTries : kDefaultStableTries;
    lockTimeoutTicks_ =
        (lockTimeoutTicks != 0u) ? lockTimeoutTicks : kSpmiLockTimeoutTicks;
    lockTakeoverTicks_ =
        (lockTakeoverTicks != 0u) ? lockTakeoverTicks : kSpmiLockTakeoverTicks;

    chnlsBound_ = hasChnls;
    allowWritesRequested_ = allowWrites;
    /* Writes remain strictly disabled until BootMailbox confirms BOTH switches ACTIVE
     * and ProbeSdam2Cb confirms EE0 owns PMK8550 SDAM2 PPID 0x071. */
    writesEnabled_ = FALSE;
    allowedReg0_ = kSdamDefaultOffset;
    allowedReg1_ = (UINT8)(kSdamDefaultOffset + 1u);
    allowedOffsetValid_ = isSdam2OffsetValid(kSdamDefaultOffset);

    /* Keep spmiGateIo_.ctx == this so qcomArbiterSpmiReadStable forwards HwAdapter*
     * into ArbiterNowTicks and ArbiterDelayUs in both bind() and bindIo() modes. */
    spmiGateIo_.ctx = this;
    spmiGateIo_.rd32 = &HwAdapter::SpmiGateRead;
    spmiGateIo_.wr32 = &HwAdapter::SpmiGateWrite;
    spmiGateIo_.udelay = &HwAdapter::ArbiterDelayUs;

    ops_.ctx = this;
    ops_.probeSdam2 = &HwAdapter::ProbeSdam2Cb;
    ops_.readSdam8 = &HwAdapter::ReadSdam8Cb;
    ops_.writeSdam8 = &HwAdapter::WriteSdam8Cb;
    ops_.setWritesAllowed = &HwAdapter::SetWritesAllowedCb;
    ops_.setAllowedOffset = &HwAdapter::SetAllowedOffsetCb;
    ops_.nowMs = &HwAdapter::NowMsCb;
    ops_.nowContinuousUs = &HwAdapter::NowContinuousUsCb;
    bound_ = TRUE;
}

BOOL HwAdapter::bind(const HwAdapterConfig &config)
{
    reset();
    if (config.coreBase == 0 || config.coreSize < kMinSpmiCoreSize) {
        return FALSE;
    }
    if (config.cnfgBase == 0 || config.cnfgSize < kMinSpmiCnfgSize) {
        return FALSE;
    }
    if (config.obsrvrBase == 0 || config.obsrvrSize < kMinSpmiObsrvrSize) {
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

    BOOL hasChnls = FALSE;
    if (config.chnlsBase != 0 && config.chnlsSize >= kMinSpmiChnlsSize) {
        windows_[QCOM_SPMI_WIN_CHNLS].words =
            reinterpret_cast<volatile UINT32 *>(config.chnlsBase);
        windows_[QCOM_SPMI_WIN_CHNLS].sizeBytes = config.chnlsSize;
        hasChnls = TRUE;
    }

    useExternalIo_ = FALSE;
    initCommon(hasChnls, config.allowWrites, config.arbiter,
               config.nowTicks, config.nowUs, config.delayUs, config.timeCtx,
               config.stableTries, config.lockTimeoutTicks, config.lockTakeoverTicks);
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
    initCommon(io.hasChnls, io.allowWrites, io.arbiter,
               io.nowTicks, io.nowUs, io.delayUs, io.timeCtx,
               io.stableTries, io.lockTimeoutTicks, io.lockTakeoverTicks);
    return TRUE;
}

BOOL HwAdapter::isAllowedMailboxReg(UINT8 reg) const
{
    if (allowedOffsetValid_ == FALSE) {
        return FALSE;
    }
    return (reg == allowedReg0_ || reg == allowedReg1_) ? TRUE : FALSE;
}

/* ---- PolicyPlatformOps callbacks ------------------------------------------------------- */

BOOL HwAdapter::ProbeSdam2Cb(VOID *ctx, BOOL *outFound, UINT32 *outApid,
                             UINT32 *outOwner)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (outFound != 0) {
        *outFound = FALSE;
    }
    if (outApid != 0) {
        *outApid = 0u;
    }
    if (outOwner != 0) {
        *outOwner = 0u;
    }
    if (self == 0 || self->bound_ == FALSE || self->arbiter_ == 0) {
        return FALSE;
    }

    self->sdam2Found_ = FALSE;
    self->sdam2Ee0Owned_ = FALSE;
    self->sdam2Apid_ = 0u;
    self->sdam2Owner_ = 0u;
    self->writesEnabled_ = FALSE;

    INT32 rc = qcomArbiterLockAcquire(&self->arbiter_->spmiLock, kMailboxArbiterTag,
                                      &HwAdapter::ArbiterNowTicks,
                                      &HwAdapter::ArbiterDelayUs,
                                      self, self->lockTimeoutTicks_,
                                      self->lockTakeoverTicks_);
    if (rc != QCOM_OK) {
        self->lastSpmiRc_ = rc;
        return FALSE;
    }

    QcomSpmiArbiter arbInfo = {};
    QcomSpmiApid entry = {};
    rc = qcomSpmiProbe(&self->spmiGateIo_, kSpmiBus, &arbInfo);
    if (rc == QCOM_OK && arbInfo.v7 != FALSE) {
        rc = qcomSpmiFindPpid(&self->spmiGateIo_, kSpmiBus, kSdam2Ppid, &entry);
    } else if (rc == QCOM_OK) {
        rc = QCOM_ERR_UNSUPPORTED;
    }
    (VOID)qcomArbiterLockRelease(&self->arbiter_->spmiLock, kMailboxArbiterTag);

    self->lastSpmiRc_ = rc;
    if (rc != QCOM_OK || entry.found == FALSE) {
        return FALSE;
    }

    self->sdam2Found_ = TRUE;
    self->sdam2Apid_ = entry.apid;
    self->sdam2Owner_ = entry.owner;
    self->sdam2Ee0Owned_ = (entry.owner == QCOM_SPMI_EE_AP) ? TRUE : FALSE;

    if (outFound != 0) {
        *outFound = TRUE;
    }
    if (outApid != 0) {
        *outApid = entry.apid;
    }
    if (outOwner != 0) {
        *outOwner = entry.owner;
    }
    return TRUE;
}

BOOL HwAdapter::ReadSdam8Cb(VOID *ctx, UINT8 reg, UINT8 *outVal)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || self->bound_ == FALSE || self->arbiter_ == 0 ||
        self->sdam2Found_ == FALSE || outVal == 0) {
        return FALSE;
    }

    UINT32 status = 0u;
    const INT32 rc = qcomArbiterSpmiReadStable(
        self->arbiter_, &self->spmiGateIo_, kSpmiBus, kSdam2Ppid, reg, outVal, 1u,
        self->stableTries_, &status, kMailboxArbiterTag,
        &HwAdapter::ArbiterNowTicks, &HwAdapter::ArbiterDelayUs,
        self->lockTimeoutTicks_, self->lockTakeoverTicks_);
    self->lastSpmiStatus_ = status;
    self->lastSpmiRc_ = rc;
    return (rc == QCOM_OK) ? TRUE : FALSE;
}

BOOL HwAdapter::WriteSdam8Cb(VOID *ctx, UINT8 reg, UINT8 val)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || self->bound_ == FALSE || self->arbiter_ == 0) {
        return FALSE;
    }
    if (self->writesEnabled_ == FALSE || self->chnlsBound_ == FALSE ||
        self->sdam2Found_ == FALSE || self->sdam2Ee0Owned_ == FALSE ||
        self->isAllowedMailboxReg(reg) == FALSE) {
        self->blockedWrites_++;
        self->lastSpmiRc_ = QCOM_ERR_PERM;
        return FALSE;
    }

    INT32 rc = qcomArbiterLockAcquire(&self->arbiter_->spmiLock, kMailboxArbiterTag,
                                      &HwAdapter::ArbiterNowTicks,
                                      &HwAdapter::ArbiterDelayUs,
                                      self, self->lockTimeoutTicks_,
                                      self->lockTakeoverTicks_);
    if (rc != QCOM_OK) {
        self->lastSpmiRc_ = rc;
        return FALSE;
    }

    UINT32 status = 0u;
    rc = qcomSpmiWrite8(&self->spmiGateIo_, kSpmiBus, self->sdam2Apid_, reg, val, &status);
    (VOID)qcomArbiterLockRelease(&self->arbiter_->spmiLock, kMailboxArbiterTag);

    self->lastSpmiStatus_ = status;
    self->lastSpmiRc_ = rc;
    return (rc == QCOM_OK) ? TRUE : FALSE;
}

VOID HwAdapter::SetWritesAllowedCb(VOID *ctx, BOOL allowed)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return;
    }
    self->writesEnabled_ =
        (allowed != FALSE &&
         self->allowWritesRequested_ != FALSE &&
         self->chnlsBound_ != FALSE &&
         self->sdam2Found_ != FALSE &&
         self->sdam2Ee0Owned_ != FALSE &&
         self->allowedOffsetValid_ != FALSE)
            ? TRUE
            : FALSE;
}

VOID HwAdapter::SetAllowedOffsetCb(VOID *ctx, UINT8 offset)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return;
    }
    if (isSdam2OffsetValid(offset) == FALSE) {
        self->allowedOffsetValid_ = FALSE;
        self->allowedReg0_ = 0u;
        self->allowedReg1_ = 0u;
        self->writesEnabled_ = FALSE;
        return;
    }
    self->allowedReg0_ = offset;
    self->allowedReg1_ = (UINT8)(offset + 1u);
    self->allowedOffsetValid_ = TRUE;
}

UINT64 HwAdapter::NowMsCb(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self != 0 && self->nowUs_ != 0) {
        return self->nowUs_(self->timeCtx_) / 1000ULL;
    }
    return archTimerNowMs();
}

UINT64 HwAdapter::NowContinuousUsCb(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self != 0 && self->nowUs_ != 0) {
        return self->nowUs_(self->timeCtx_);
    }
    return archTimerNowUs();
}

/* ---- defense-in-depth SPMI0 I/O gate --------------------------------------------------- */

UINT32 HwAdapter::SpmiGateRead(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0 || bus != kSpmiBus || window >= QCOM_SPMI_WIN_COUNT ||
        window == QCOM_SPMI_WIN_INTR) {
        return 0u;
    }
    if (window == QCOM_SPMI_WIN_CHNLS) {
        /* Never touch CHNLS while mailbox is read-only or non-EE0 owned. */
        if (self->writesEnabled_ == FALSE || self->chnlsBound_ == FALSE ||
            self->sdam2Found_ == FALSE || self->sdam2Ee0Owned_ == FALSE) {
            return 0u;
        }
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

VOID HwAdapter::SpmiGateWrite(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                              UINT32 value)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return;
    }
    if (bus != kSpmiBus) {
        self->blockedWrites_++;
        return;
    }

    BOOL allowed = FALSE;
    if (window == QCOM_SPMI_WIN_OBSRVR) {
        allowed = ((offset % QCOM_SPMI_OBS_STRIDE) == QCOM_SPMI_OBS_CMD &&
                   (value >> QCOM_SPMI_CMD_OPCODE_SHIFT) == QCOM_SPMI_OP_EXT_READL)
                      ? TRUE
                      : FALSE;
    } else if (window == QCOM_SPMI_WIN_CHNLS) {
        if (self->writesEnabled_ != FALSE &&
            self->chnlsBound_ != FALSE &&
            self->sdam2Found_ != FALSE &&
            self->sdam2Ee0Owned_ != FALSE &&
            (offset / QCOM_SPMI_CHNL_STRIDE) == self->sdam2Apid_) {
            const UINT32 chOff = offset % QCOM_SPMI_CHNL_STRIDE;
            if (chOff == QCOM_SPMI_CH_WDATA0 || chOff == QCOM_SPMI_CH_WDATA1) {
                allowed = TRUE;
            } else if (chOff == QCOM_SPMI_CH_CMD) {
                const UINT32 opcode = value >> QCOM_SPMI_CMD_OPCODE_SHIFT;
                const UINT32 bc = value & QCOM_SPMI_CMD_BC_MASK;
                const UINT8 reg =
                    (UINT8)((value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK);
                if (opcode == QCOM_SPMI_OP_EXT_WRITEL &&
                    bc == 0u &&
                    self->isAllowedMailboxReg(reg) != FALSE) {
                    allowed = TRUE;
                }
            }
        }
    }

    if (allowed == FALSE) {
        self->blockedWrites_++;
        return;
    }

    if (self->useExternalIo_ != FALSE) {
        if (window == QCOM_SPMI_WIN_OBSRVR) {
            self->observerReadCmds_++;
        } else {
            self->chnlWrites_++;
        }
        self->externalIo_.wr32(self->externalIo_.ctx, bus, window, offset, value);
        return;
    }

    if (WindowRangeOk(&self->windows_[window], offset) == FALSE) {
        self->windows_[window].outOfRangeWrites++;
        return;
    }
    if (window == QCOM_SPMI_WIN_OBSRVR) {
        self->observerReadCmds_++;
    } else {
        self->chnlWrites_++;
    }
    self->windows_[window].words[offset >> 2] = value;
}

UINT64 HwAdapter::ArbiterNowTicks(VOID *ctx)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return archTimerNowTicks();
    }
    if (self->nowTicks_ != 0) {
        return self->nowTicks_(self->timeCtx_);
    }
#if defined(ARCH_TIMER_HOST)
    return archTimerNowTicks() + self->hostDelayTicks_;
#else
    return archTimerNowTicks();
#endif
}

VOID HwAdapter::ArbiterDelayUs(VOID *ctx, UINT32 microseconds)
{
    HwAdapter *self = reinterpret_cast<HwAdapter *>(ctx);
    if (self == 0) {
        return;
    }
    if (self->delayUs_ != 0) {
        self->delayUs_(self->timeCtx_, microseconds);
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

} /* namespace pianopolicy */
