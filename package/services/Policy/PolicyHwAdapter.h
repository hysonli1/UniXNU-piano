/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PolicyHwAdapter.h — SPMI0 v7 + QcomBusArbiter adapter for PMK8550 SDAM2 BootMailbox.
 *
 * Ownership & safety invariants:
 *   - Uses QcomBusArbiter::spmiLock with owner tag QCOM_ARBITER_TAG('M','B','O','X');
 *     defaults to qcomBusArbiterGlobal() when no test arbiter is injected.
 *   - Discovers PMK8550 SDAM2 PPID 0x071 via qcomSpmiFindPpid() and records EE0 ownership.
 *   - Defense-in-depth SPMI0 write gate blocks every write to CORE, CNFG, and INTR,
 *     admits only EXT_READL commands on OBSRVR command offsets, and admits CHNLS writes
 *     ONLY when:
 *       1) writesEnabled_ is TRUE (both FEATURE_SW_POLICY and FEATURE_SW_MAILBOX ACTIVE),
 *       2) CHNLS window is bound,
 *       3) PPID 0x071 was found AND owned by EE0,
 *       4) target channel page matches sdam2Apid_,
 *       5) CH_CMD is 1-byte EXT_WRITEL targeting exclusively the validated 2-byte
 *          mailbox slot [allowedReg0_, allowedReg1_] (never 0x48 or stock DT cells).
 *
 * Zero IOKit, zero heap, zero static constructors.
 */
#pragma once
#ifndef SERVICES_POLICY_HW_ADAPTER_H
#define SERVICES_POLICY_HW_ADAPTER_H

#include "types.h"
#include "PolicyService.h"
#include "BootMailbox.h"
#include "PowerMap.h"
#include "spmi/QcomSpmiV7.h"
#include "arbiter/QcomBusArbiter.h"
#include "time/ArchTimer.h"

namespace policy_svc {

constexpr UINT32 kMailboxArbiterTag      = QCOM_ARBITER_TAG('M', 'B', 'O', 'X');
constexpr UINT32 kSpmiBus                = 0u;
constexpr UINT32 kDefaultStableTries     = QCOM_SPMI_DEFAULT_RETRIES;
constexpr UINT64 kSpmiLockTakeoverTicks  = QCOM_ARBITER_SPMI_TAKEOVER_TICKS;
constexpr UINT64 kSpmiLockTimeoutTicks   = QCOM_ARBITER_SPMI_TAKEOVER_TICKS * 2ULL;

/* Minimum mapped SPMI0 window lengths accepted by bind(). */
constexpr UINT32 kMinSpmiCoreSize        = QCOM_SPMI_CORE_BYTES;
constexpr UINT32 kMinSpmiCnfgSize        = 0x1000u;
constexpr UINT32 kMinSpmiObsrvrSize      = 0x1000u;
constexpr UINT32 kMinSpmiChnlsSize       = QCOM_SPMI_CHNL_STRIDE;

struct HwMmioWindow {
    volatile UINT32 *words;
    UINT32           sizeBytes;
    UINT32           outOfRangeReads;
    UINT32           outOfRangeWrites;
};

/* Production MMIO binding matching BootstrapDevices.def piano-policy windows [0..3]. */
struct HwAdapterConfig {
    VOID                 *coreBase;
    UINT32                coreSize;
    VOID                 *cnfgBase;
    UINT32                cnfgSize;
    VOID                 *obsrvrBase;
    UINT32                obsrvrSize;
    VOID                 *chnlsBase;         /* optional; required only for writes */
    UINT32                chnlsSize;
    BOOL                  allowWrites;       /* FALSE unless both switches are ACTIVE */
    QcomBusArbiter       *arbiter;           /* optional; NULL -> qcomBusArbiterGlobal() */
    QcomArbiterNowTicksFn nowTicks;          /* optional; NULL -> archTimerNowTicks() */
    UINT64              (*nowUs)(VOID *ctx); /* optional; NULL -> archTimerNowUs() */
    QcomArbiterDelayFn    delayUs;           /* optional */
    VOID                 *timeCtx;
    UINT32                stableTries;       /* optional; 0 -> kDefaultStableTries */
    UINT64                lockTimeoutTicks;  /* optional; 0 -> kSpmiLockTimeoutTicks */
    UINT64                lockTakeoverTicks; /* optional; 0 -> kSpmiLockTakeoverTicks */
};

/* Host-test callback binding with the same defense-in-depth SPMI0 write gates. */
struct HwAdapterIo {
    QcomSpmiIo            spmi;
    BOOL                  hasChnls;
    BOOL                  allowWrites;
    QcomBusArbiter       *arbiter;
    QcomArbiterNowTicksFn nowTicks;
    UINT64              (*nowUs)(VOID *ctx);
    QcomArbiterDelayFn    delayUs;
    VOID                 *timeCtx;
    UINT32                stableTries;
    UINT64                lockTimeoutTicks;
    UINT64                lockTakeoverTicks;
};

/* Trivially constructible so static/member instances emit zero static constructors. */
class HwAdapter {
public:
    VOID reset();

    BOOL bind(const HwAdapterConfig &config);
    BOOL bindIo(const HwAdapterIo &io);

    const PolicyPlatformOps *platformOps() const { return &ops_; }

    BOOL   bound() const { return bound_; }
    BOOL   chnlsBound() const { return chnlsBound_; }
    BOOL   writesEnabled() const { return writesEnabled_; }
    BOOL   sdam2Found() const { return sdam2Found_; }
    BOOL   sdam2Ee0Owned() const { return sdam2Ee0Owned_; }
    UINT32 sdam2Apid() const { return sdam2Apid_; }
    UINT32 sdam2Owner() const { return sdam2Owner_; }

    UINT32 observerReadCmds() const { return observerReadCmds_; }
    UINT32 chnlWrites() const { return chnlWrites_; }
    UINT32 blockedWrites() const { return blockedWrites_; }
    UINT32 outOfRangeReads() const;
    UINT32 outOfRangeWrites() const;
    INT32  lastSpmiRc() const { return lastSpmiRc_; }
    UINT32 lastSpmiStatus() const { return lastSpmiStatus_; }

private:
    VOID initCommon(BOOL hasChnls, BOOL allowWrites,
                    QcomBusArbiter *arbiter,
                    QcomArbiterNowTicksFn nowTicks,
                    UINT64 (*nowUs)(VOID *ctx),
                    QcomArbiterDelayFn delayUs,
                    VOID *timeCtx,
                    UINT32 stableTries,
                    UINT64 lockTimeoutTicks,
                    UINT64 lockTakeoverTicks);

    BOOL isAllowedMailboxReg(UINT8 reg) const;

    static BOOL   ProbeSdam2Cb(VOID *ctx, BOOL *outFound, UINT32 *outApid,
                               UINT32 *outOwner);
    static BOOL   ReadSdam8Cb(VOID *ctx, UINT8 reg, UINT8 *outVal);
    static BOOL   WriteSdam8Cb(VOID *ctx, UINT8 reg, UINT8 val);
    static VOID   SetWritesAllowedCb(VOID *ctx, BOOL allowed);
    static VOID   SetAllowedOffsetCb(VOID *ctx, UINT8 offset);
    static UINT64 NowMsCb(VOID *ctx);
    static UINT64 NowContinuousUsCb(VOID *ctx);

    static UINT32 SpmiGateRead(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset);
    static VOID   SpmiGateWrite(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                                UINT32 value);
    static UINT64 ArbiterNowTicks(VOID *ctx);
    static VOID   ArbiterDelayUs(VOID *ctx, UINT32 microseconds);

    HwMmioWindow          windows_[QCOM_SPMI_WIN_COUNT];
    QcomSpmiIo            externalIo_;
    QcomSpmiIo            spmiGateIo_;
    QcomBusArbiter       *arbiter_;
    QcomArbiterNowTicksFn nowTicks_;
    UINT64              (*nowUs_)(VOID *ctx);
    QcomArbiterDelayFn    delayUs_;
    VOID                 *timeCtx_;
    UINT64                lockTimeoutTicks_;
    UINT64                lockTakeoverTicks_;
    UINT64                hostDelayTicks_;
    PolicyPlatformOps     ops_;
    UINT32                stableTries_;
    UINT32                sdam2Apid_;
    UINT32                sdam2Owner_;
    UINT32                observerReadCmds_;
    UINT32                chnlWrites_;
    UINT32                blockedWrites_;
    UINT32                lastSpmiStatus_;
    INT32                 lastSpmiRc_;
    UINT8                 allowedReg0_;
    UINT8                 allowedReg1_;
    BOOL                  allowedOffsetValid_;
    BOOL                  useExternalIo_;
    BOOL                  chnlsBound_;
    BOOL                  allowWritesRequested_;
    BOOL                  writesEnabled_;
    BOOL                  sdam2Found_;
    BOOL                  sdam2Ee0Owned_;
    BOOL                  bound_;
};

} /* namespace policy_svc */

#endif /* SERVICES_POLICY_HW_ADAPTER_H */
