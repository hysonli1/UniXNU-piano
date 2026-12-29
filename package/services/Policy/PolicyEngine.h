/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PolicyEngine.h — pure portable laptop-class policy state machine (L4 Policy).
 *
 * Clean-room C++20 design informed by the BSD Sm8750Policy state machine and adapted to
 * UniXNU-piano L2.5 Contracts (CeilingArbiter, DARK_IDLE_*, CROSS_PFN_SLEEP_CANCEL,
 * CROSS_PFN_PERF_INPUT). Zero IOKit, zero heap, zero static constructors.
 */
#pragma once
#ifndef PIANO_POLICY_ENGINE_H
#define PIANO_POLICY_ENGINE_H

#include "types.h"
#include "PolicyService.h"

namespace pianopolicy {

constexpr UINT32 kGpuDefaultMaxKhz      = 1100000u; /* Adreno 830 max kHz */
constexpr UINT32 kGpuLpmCeilingKhz      = 650000u;  /* matches ThermalPolicy.h */
constexpr UINT32 kPowerKeyLongPressMs   = 1500u;
constexpr UINT32 kKeyboardWakeHoldoffMs = 1000u;
constexpr UINT32 kDefaultPerfBoostMs    = 2000u;
constexpr UINT32 kMaxPerfBoostMs        = 10000u;

constexpr UINT32 kDarkIdleSleepMask =
    DARK_IDLE_DPU | DARK_IDLE_GPU | DARK_IDLE_THERMAL | DARK_IDLE_POLLERS;
constexpr UINT32 kDarkIdleDisplayOffMask =
    DARK_IDLE_DPU | DARK_IDLE_GPU | DARK_IDLE_POLLERS;

/* Trivially constructible policy state machine (zero static constructors). */
class PolicyEngine {
public:
    VOID reset()
    {
        UINT8 *bytes = reinterpret_cast<UINT8 *>(this);
        for (UINTN i = 0u; i < sizeof(PolicyEngine); ++i) {
            bytes[i] = 0u;
        }
        ceilingArbiterInit(&gpuArbiter_, kGpuDefaultMaxKhz);
        outputs_.gpuCeilingKhz = kGpuDefaultMaxKhz;
    }

    VOID evaluate(const PolicyInputs &in, UINT64 nowMs, PolicyOutputs *out)
    {
        PolicyOutputs next = {};
        const BOOL prevLidKnown = lastInputs_.lidKnown;
        const BOOL prevLidClosed = lastInputs_.lidClosed;
        const BOOL prevKbAttached = lastInputs_.keyboardAttached;
        const BOOL prevPowerKey = lastInputs_.powerKeyPressed;
        const BOOL prevDisplayKnown = lastInputs_.displayKnown;
        const BOOL prevDisplayOn = lastInputs_.displayOn;

        /* Track cover open history before clamshell sleep can ever be armed. */
        if (in.lidKnown != FALSE && in.lidClosed == FALSE) {
            seenLidOpen_ = TRUE;
        }

        /* Track display-off hold-off window for keyboard attach wake gating. */
        if (in.displayKnown != FALSE) {
            if (in.displayOn == FALSE) {
                if (prevDisplayKnown == FALSE || prevDisplayOn != FALSE) {
                    displayOffSinceMs_ = nowMs;
                }
            } else {
                keyboardWoke_ = FALSE;
            }
        }

        /* Expire temporary performance boost cleanly (wrap-safe via nowMs >= until). */
        if (perfBoostActive_ != FALSE && nowMs >= perfBoostUntilMs_) {
            perfBoostActive_ = FALSE;
            perfBoostUntilMs_ = 0u;
        }

        /* Clamshell sleep allowed only with verified open history, system sleep enabled,
         * lid wake armed, known power source, and not docked (AC + external display). */
        const BOOL dockedExternal =
            (in.acOnline != FALSE && in.externalDisplay != FALSE) ? TRUE : FALSE;
        next.clamshellSleepAllowed =
            (in.lidKnown != FALSE &&
             seenLidOpen_ != FALSE &&
             in.sleepCapable != FALSE &&
             (in.wakeMask & PIANO_WAKE_LID) != 0u &&
             in.acKnown != FALSE &&
             dockedExternal == FALSE)
                ? TRUE
                : FALSE;

        /* Lid transition edges. */
        if (in.lidKnown != FALSE && prevLidKnown != FALSE) {
            if (prevLidClosed == FALSE && in.lidClosed != FALSE) {
                if (next.clamshellSleepAllowed != FALSE &&
                    in.sleeping == FALSE &&
                    sleepCancelPending_ == FALSE) {
                    next.requestSleepNow = TRUE;
                }
            } else if (prevLidClosed != FALSE && in.lidClosed == FALSE) {
                next.requestDisplayWake = TRUE;
                sleepCancelPending_ = FALSE;
            }
        }

        /* Power key rising edge: short press toggles sleep/wake when sleep-capable. */
        if (in.powerKeyPressed != FALSE && prevPowerKey == FALSE) {
            powerKeyCount_++;
            applyPowerKey(in, in.powerKeyHeldMs, &next);
        }

        /* Keyboard attach rising edge wakes an off display only after hold-off. */
        if (in.keyboardAttached != FALSE && prevKbAttached == FALSE &&
            in.displayKnown != FALSE && in.displayOn == FALSE &&
            in.lidKnown != FALSE && in.lidClosed == FALSE &&
            keyboardWoke_ == FALSE &&
            nowMs >= displayOffSinceMs_ &&
            (nowMs - displayOffSinceMs_) >= kKeyboardWakeHoldoffMs) {
            keyboardWoke_ = TRUE;
            next.requestDisplayWake = TRUE;
        }

        if (sleepCancelPending_ != FALSE) {
            next.requestSleepNow = FALSE;
            next.sleepCancelled = TRUE;
        }

        next.perfBoostActive = perfBoostActive_;
        next.thermalProfile = computeProfile(in, perfBoostActive_);

        /* Min-wins GPU ceiling arbitration (Policy LPM slot is independent of thermal). */
        const UINT32 lpmLimit = (in.lpmEnabled != FALSE) ? kGpuLpmCeilingKhz : 0u;
        (VOID)ceilingArbiterSet(&gpuArbiter_, CEILING_SLOT_THERMAL,
                                in.thermalGpuCeilingKhz);
        (VOID)ceilingArbiterSet(&gpuArbiter_, CEILING_SLOT_POLICY_LPM, lpmLimit);
        (VOID)ceilingArbiterSet(&gpuArbiter_, CEILING_SLOT_BATTERY_GUARD,
                                in.batteryGuardGpuCeilingKhz);
        next.gpuLpmSlotKhz = lpmLimit;
        next.gpuCeilingKhz = ceilingArbiterEffective(&gpuArbiter_);

        /* Dark-idle domain mask. */
        if (in.sleeping != FALSE) {
            next.darkIdleMask = kDarkIdleSleepMask;
        } else if (in.displayKnown != FALSE && in.displayOn == FALSE) {
            next.darkIdleMask = kDarkIdleDisplayOffMask;
        } else {
            next.darkIdleMask = 0u;
        }

        lastInputs_ = in;
        outputs_ = next;
        evalCount_++;
        if (out != 0) {
            *out = next;
        }
    }

    VOID handlePowerKey(UINT32 heldMs, UINT64 nowMs, PolicyOutputs *out)
    {
        if (perfBoostActive_ != FALSE && nowMs >= perfBoostUntilMs_) {
            perfBoostActive_ = FALSE;
            perfBoostUntilMs_ = 0u;
            outputs_.perfBoostActive = FALSE;
            outputs_.thermalProfile = computeProfile(lastInputs_, FALSE);
        }
        powerKeyCount_++;
        outputs_.requestSleepNow = FALSE;
        outputs_.requestDisplayWake = FALSE;
        applyPowerKey(lastInputs_, heldMs, &outputs_);
        if (sleepCancelPending_ != FALSE) {
            outputs_.requestSleepNow = FALSE;
            outputs_.sleepCancelled = TRUE;
        }
        if (out != 0) {
            *out = outputs_;
        }
    }

    VOID cancelSleep()
    {
        sleepCancelPending_ = TRUE;
        outputs_.requestSleepNow = FALSE;
        outputs_.sleepCancelled = TRUE;
        sleepCancelCount_++;
    }

    VOID triggerPerfInput(UINT32 durationMs, UINT64 nowMs)
    {
        perfInputCount_++;
        if (durationMs == 0u) {
            perfBoostActive_ = FALSE;
            perfBoostUntilMs_ = 0u;
        } else {
            const UINT32 clamped =
                (durationMs > kMaxPerfBoostMs) ? kMaxPerfBoostMs : durationMs;
            perfBoostActive_ = TRUE;
            perfBoostUntilMs_ = nowMs + (UINT64)clamped;
        }
        outputs_.perfBoostActive = perfBoostActive_;
        outputs_.thermalProfile = computeProfile(lastInputs_, perfBoostActive_);
    }

    BOOL seenLidOpen() const { return seenLidOpen_; }
    const PolicyInputs &lastInputs() const { return lastInputs_; }
    const PolicyOutputs &outputs() const { return outputs_; }
    UINT32 evalCount() const { return evalCount_; }
    UINT32 sleepCancelCount() const { return sleepCancelCount_; }
    UINT32 perfInputCount() const { return perfInputCount_; }
    UINT32 powerKeyCount() const { return powerKeyCount_; }

private:
    static PianoPolicyProfile computeProfile(const PolicyInputs &in, BOOL perfBoost)
    {
        if (in.lpmEnabled != FALSE ||
            (in.thermalKnown != FALSE && in.thermalPressure >= 2u)) {
            return PIANO_POLICY_PROFILE_POWER_SAVER;
        }
        if (perfBoost != FALSE &&
            (in.thermalKnown == FALSE || in.thermalPressure == 0u)) {
            return PIANO_POLICY_PROFILE_PERFORMANCE;
        }
        return PIANO_POLICY_PROFILE_BALANCED;
    }

    VOID applyPowerKey(const PolicyInputs &in, UINT32 heldMs, PolicyOutputs *out) const
    {
        if (heldMs >= kPowerKeyLongPressMs || in.sleepCapable == FALSE) {
            return; /* pass through to macOS long-press / non-sleep handling */
        }
        if (in.sleeping != FALSE || (in.displayKnown != FALSE && in.displayOn == FALSE)) {
            out->requestDisplayWake = TRUE;
        } else if (sleepCancelPending_ == FALSE) {
            out->requestSleepNow = TRUE;
        }
    }

    CeilingArbiter gpuArbiter_;
    PolicyInputs   lastInputs_;
    PolicyOutputs  outputs_;
    UINT64         displayOffSinceMs_;
    UINT64         perfBoostUntilMs_;
    UINT32         evalCount_;
    UINT32         sleepCancelCount_;
    UINT32         perfInputCount_;
    UINT32         powerKeyCount_;
    BOOL           seenLidOpen_;
    BOOL           keyboardWoke_;
    BOOL           sleepCancelPending_;
    BOOL           perfBoostActive_;
};

} /* namespace pianopolicy */

#endif /* PIANO_POLICY_ENGINE_H */
