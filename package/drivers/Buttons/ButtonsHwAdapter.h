/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ButtonsHwAdapter.h — strictly read-only SPMI0 v7 + QcomBusArbiter adapter binding
 * L3 ButtonsBusOps for Xiaomi Pad 8 Pro (piano, SM8750).
 *
 * Ownership & safety invariants:
 *   - Uses QcomBusArbiter with owner tag QCOM_ARBITER_TAG('B','T','N','S'); defaults to
 *     qcomBusArbiterGlobal() when no test arbiter is injected.
 *   - Strictly READ-ONLY: the only allowed store anywhere in this adapter is an
 *     extended-read command word (QCOM_SPMI_OP_EXT_READL) written to an EE0 OBSRVR
 *     channel command register (+0x00, stride 0x20). Any store to CORE, CNFG, CHNLS,
 *     INTR, non-CMD observer offsets, or any non-READL opcode is blocked and counted.
 *   - Production `bind()` validates mandatory window sizes (CORE/CNFG/OBSRVR) and
 *     optional INTR window size, and guards every MMIO access with alignment + bounds
 *     checks. Host-test `bindIo()` accepts an injected QcomSpmiIo with the same guards.
 *
 * Zero IOKit, zero heap, zero floating-point, zero static constructors.
 */
#pragma once
#ifndef PIANO_BUTTONS_HW_ADAPTER_H
#define PIANO_BUTTONS_HW_ADAPTER_H

#include "types.h"
#include "ButtonsDriver.h"
#include "ButtonsProtocol.h"
#include "Board/PowerMap.h"
#include "spmi/QcomSpmiV7.h"
#include "arbiter/QcomBusArbiter.h"
#include "time/ArchTimer.h"

namespace piano_buttons {

inline constexpr UINT32 kArbiterOwnerTag = QCOM_ARBITER_TAG('B', 'T', 'N', 'S');
inline constexpr UINT32 kDefaultStableTries = QCOM_SPMI_DEFAULT_RETRIES;
inline constexpr UINT64 kDefaultTakeoverTicks = QCOM_ARBITER_SPMI_TAKEOVER_TICKS;
inline constexpr UINT64 kDefaultLockTimeoutTicks = QCOM_ARBITER_SPMI_TAKEOVER_TICKS * 2ULL;

/* Bounds-checked 32-bit volatile MMIO window descriptor. */
struct HwMmioWindow {
    volatile UINT32 *words;
    UINT32           sizeBytes;
    UINT32           outOfRangeReads;
    UINT32           outOfRangeWrites;
};

/* Production binding: mapped SPMI0 arbiter windows (CORE/CNFG/OBSRVR required, INTR optional). */
struct HwAdapterConfig {
    VOID                 *coreBase;
    UINT32                coreSize;
    VOID                 *cnfgBase;
    UINT32                cnfgSize;
    VOID                 *obsrvrBase;
    UINT32                obsrvrSize;
    VOID                 *intrBase;
    UINT32                intrSize;
    QcomBusArbiter       *arbiter;           /* optional; NULL -> qcomBusArbiterGlobal() */
    QcomArbiterNowTicksFn nowTicks;          /* optional; NULL -> archTimerNowTicks() */
    VOID                 *clockCtx;
    QcomArbiterDelayFn    delayUs;           /* optional */
    VOID                 *delayCtx;
    UINT32                stableTries;       /* optional; 0 -> kDefaultStableTries */
    UINT64                lockTimeoutTicks;  /* optional; 0 -> kDefaultLockTimeoutTicks */
    UINT64                lockTakeoverTicks; /* optional; 0 -> kDefaultTakeoverTicks */
};

/* Core/host-test binding with caller-provided QcomSpmiIo and optional injected arbiter. */
struct HwAdapterIo {
    QcomSpmiIo            spmi;
    QcomBusArbiter       *arbiter;           /* optional; NULL -> qcomBusArbiterGlobal() */
    QcomArbiterNowTicksFn nowTicks;          /* optional; NULL -> archTimerNowTicks() */
    VOID                 *clockCtx;
    QcomArbiterDelayFn    delayUs;           /* optional */
    VOID                 *delayCtx;
    UINT32                stableTries;       /* optional; 0 -> kDefaultStableTries */
    UINT64                lockTimeoutTicks;  /* optional; 0 -> kDefaultLockTimeoutTicks */
    UINT64                lockTakeoverTicks; /* optional; 0 -> kDefaultTakeoverTicks */
};

/* Trivially constructible so global/member instances emit zero static constructors. */
class HwAdapter {
public:
    VOID reset();

    BOOL bind(const HwAdapterConfig &config);
    BOOL bindIo(const HwAdapterIo &io);

    BOOL bound() const { return bound_; }
    const ButtonsBusOps *busOps() const { return &ops_; }
    const QcomSpmiIo *spmiIo() const { return &spmiIo_; }
    QcomBusArbiter *arbiter() const { return arbiter_; }
    BOOL intrWindowBound() const { return intrBound_; }

    UINT32 observerReadCmds() const { return observerReadCmds_; }
    UINT32 blockedWrites() const { return blockedWrites_; }
    UINT32 outOfRangeReads() const;
    UINT32 outOfRangeWrites() const;
    UINT32 lastSpmiStatus() const { return lastSpmiStatus_; }
    INT32  lastSpmiRc() const { return lastSpmiRc_; }

private:
    VOID initCommon(QcomBusArbiter *arbiter,
                    QcomArbiterNowTicksFn nowTicks, VOID *clockCtx,
                    QcomArbiterDelayFn delayUs, VOID *delayCtx,
                    UINT32 stableTries, UINT64 lockTimeoutTicks,
                    UINT64 lockTakeoverTicks);

    static BOOL   ProbeArbiterCallback(VOID *ctx, UINT32 *outVersion, UINT32 *outCount,
                                       BOOL *outV7);
    static BOOL   FindPpidCallback(VOID *ctx, UINT16 ppid, UINT32 *outApid,
                                   UINT32 *outOwner);
    static BOOL   ReadRegCallback(VOID *ctx, UINT16 ppid, UINT8 reg, UINT8 *outVal);

    static UINT32 SpmiRd32(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset);
    static VOID   SpmiWr32(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset,
                           UINT32 value);
    static UINT64 NowTicksCallback(VOID *ctx);
    static VOID   DelayUsCallback(VOID *ctx, UINT32 microseconds);

    HwMmioWindow          windows_[QCOM_SPMI_WIN_COUNT];
    QcomSpmiIo            externalIo_;
    QcomSpmiIo            spmiIo_;
    QcomBusArbiter       *arbiter_;
    QcomArbiterNowTicksFn nowTicks_;
    VOID                 *clockCtx_;
    QcomArbiterDelayFn    delayUs_;
    VOID                 *delayCtx_;
    UINT64                lockTimeoutTicks_;
    UINT64                lockTakeoverTicks_;
    UINT64                hostDelayTicks_;
    ButtonsBusOps         ops_;
    UINT32                stableTries_;
    UINT32                observerReadCmds_;
    UINT32                blockedWrites_;
    UINT32                lastSpmiStatus_;
    INT32                 lastSpmiRc_;
    BOOL                  useExternalIo_;
    BOOL                  intrBound_;
    BOOL                  bound_;
};

} /* namespace piano_buttons */

#endif /* PIANO_BUTTONS_HW_ADAPTER_H */
