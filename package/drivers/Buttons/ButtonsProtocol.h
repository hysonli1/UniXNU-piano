/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ButtonsProtocol.h — pure portable hardware constants, key decoder, per-key debounce
 * with first-release arming, adaptive poll scheduler, HID Consumer Control descriptor
 * and codec, and controller state machine for Xiaomi Pad 8 Pro (piano, SM8750).
 *
 * Clean-room implementation from open-source Linux DT/driver facts (pm8941-pwrkey.c,
 * pinctrl-spmi-gpio.c, pmk8550.dtsi, pm8550.dtsi, sm8750-xiaomi-common.dtsi) and
 * HID 1.11 / Consumer Page (0x0C) Usage Tables.
 *
 * Freestanding C++20: zero heap, zero floating-point, zero static constructors,
 * zero IOKit/STL/libc includes.
 */
#pragma once
#ifndef PIANO_BUTTONS_PROTOCOL_H
#define PIANO_BUTTONS_PROTOCOL_H

#include "types.h"
#include "ButtonsDriver.h"

namespace piano_buttons {

/* ---- SM8750 SPMI0 PMIC button topology ------------------------------------------------- */
inline constexpr UINT32 kSpmiBus = 0u;

/* PMK8550 PON HLOS (SID 0, base 0x1300 -> PPID 0x013). */
inline constexpr UINT32 kPonSid  = 0u;
inline constexpr UINT32 kPonBase = 0x1300u;
inline constexpr UINT16 kPonPpid = 0x013u;

/* PM8550 GPIO6 (SID 1, pinctrl base 0x8800 + (6 - 1) * 0x100 = 0x8D00 -> PPID 0x18D). */
inline constexpr UINT32 kVolUpGpioSid  = 1u;
inline constexpr UINT32 kVolUpGpioBase = 0x8D00u;
inline constexpr UINT16 kVolUpGpioPpid = 0x18Du;

/* Read-only peripheral register offsets (never written). */
inline constexpr UINT8 kRegType            = 0x04u;
inline constexpr UINT8 kRegSubtype         = 0x05u;
inline constexpr UINT8 kRegIntRtSts        = 0x10u;
inline constexpr UINT8 kRegIntSetType      = 0x11u;
inline constexpr UINT8 kRegIntPolarityHigh = 0x12u;
inline constexpr UINT8 kRegIntPolarityLow  = 0x13u;
inline constexpr UINT8 kRegIntEnable       = 0x15u;
inline constexpr UINT8 kRegIntLatched      = 0x18u;
inline constexpr UINT8 kRegIntPending      = 0x19u;
inline constexpr UINT8 kRegGpioModeCtl     = 0x40u;
inline constexpr UINT8 kRegGpioEnCtl       = 0x46u;

/* Expected/informational peripheral IDs from Linux pm8941-pwrkey.c and pinctrl-spmi-gpio.c. */
inline constexpr UINT8 kPonTypeExpected   = 0x01u;
inline constexpr UINT8 kPonSubtypeGen3Hlos = 0x09u;
inline constexpr UINT8 kGpioTypeExpected  = 0x10u;
inline constexpr UINT8 kGpioEnMasterBit   = 0x80u;

/* INT_RT_STS (0x10) live level bits. */
inline constexpr UINT8 kPonBitPower      = 0x80u; /* KPDPWR: bit 7, active high */
inline constexpr UINT8 kPonBitVolumeDown = 0x40u; /* RESIN:  bit 6, active high */
inline constexpr UINT8 kGpioBitLevel     = 0x01u; /* GPIO6:  bit 0, active low  */

/* ---- timing constants (milliseconds) --------------------------------------------------- */
inline constexpr UINT32 kActivePollMs      = 10u;
inline constexpr UINT32 kDebounceMs        = 32u;
inline constexpr UINT32 kActiveHoldMs      = 1000u;
inline constexpr UINT32 kIdlePollMinMs     = 10u;
inline constexpr UINT32 kIdlePollDefaultMs = 40u;
inline constexpr UINT32 kIdlePollMaxMs     = 200u;

/* ---- logical key bits ------------------------------------------------------------------ */
inline constexpr UINT8  kKeyPower      = PIANO_BTN_POWER;
inline constexpr UINT8  kKeyVolumeUp   = PIANO_BTN_VOLUME_UP;
inline constexpr UINT8  kKeyVolumeDown = PIANO_BTN_VOLUME_DOWN;
inline constexpr UINT8  kKeysAll       = PIANO_BTN_ALL_MASK;
inline constexpr UINT32 kKeyCount      = 3u;
inline constexpr UINT8  kKeyBits[kKeyCount] = {
    kKeyPower,
    kKeyVolumeUp,
    kKeyVolumeDown,
};

/* ---- HID Consumer Control identity, descriptor & codec (HID 1.11 page 0x0C) ------------ */
inline constexpr UINT32 kHidVendorId        = 0x1AF4u;
inline constexpr UINT32 kHidProductId       = 0x5042u;     /* 'PB' */
inline constexpr UINT32 kHidLocationId      = 0x5042544Eu; /* 'PBTN' */
inline constexpr UINT32 kHidUsagePage       = 0x0Cu;       /* Consumer */
inline constexpr UINT32 kHidUsage           = 0x01u;       /* Consumer Control */
inline constexpr UINT8  kHidUsagePower      = 0x30u;       /* Power (bit 0) */
inline constexpr UINT8  kHidUsageVolumeUp   = 0xE9u;       /* Volume Increment (bit 1) */
inline constexpr UINT8  kHidUsageVolumeDown = 0xEAu;       /* Volume Decrement (bit 2) */
inline constexpr UINT32 kHidReportBytes     = PIANO_BUTTONS_HID_REPORT_BYTES;

inline constexpr UINT8 kButtonsHidDescriptor[PIANO_BUTTONS_HID_DESC_BYTES] = {
    0x05u, 0x0Cu, /* Usage Page (Consumer) */
    0x09u, 0x01u, /* Usage (Consumer Control) */
    0xA1u, 0x01u, /* Collection (Application) */
    0x15u, 0x00u, /*   Logical Minimum (0) */
    0x25u, 0x01u, /*   Logical Maximum (1) */
    0x75u, 0x01u, /*   Report Size (1) */
    0x95u, 0x03u, /*   Report Count (3) */
    0x09u, 0x30u, /*   Usage (Power)             - bit 0 */
    0x09u, 0xE9u, /*   Usage (Volume Increment)  - bit 1 */
    0x09u, 0xEAu, /*   Usage (Volume Decrement)  - bit 2 */
    0x81u, 0x02u, /*   Input (Data, Variable, Absolute) */
    0x95u, 0x05u, /*   Report Count (5) */
    0x81u, 0x01u, /*   Input (Constant)          - padding bits 3..7 */
    0xC0u,        /* End Collection */
};
static_assert(sizeof(kButtonsHidDescriptor) == PIANO_BUTTONS_HID_DESC_BYTES,
              "buttons HID descriptor length mismatch");

inline VOID encodeHidReport(UINT8 keyMask, UINT8 outReport[kHidReportBytes])
{
    if (outReport == 0) {
        return;
    }
    outReport[0] = (UINT8)(keyMask & kKeysAll);
}

inline UINT8 decodeHidReport(const UINT8 report[kHidReportBytes])
{
    if (report == 0) {
        return 0u;
    }
    return (UINT8)(report[0] & kKeysAll);
}

inline const CHAR8 *keyName(UINT8 bit)
{
    if (bit == kKeyPower) {
        return "power";
    }
    if (bit == kKeyVolumeUp) {
        return "vol+";
    }
    if (bit == kKeyVolumeDown) {
        return "vol-";
    }
    return "?";
}

/* Decode raw INT_RT_STS readings into the piano logical key mask. */
inline UINT8 decodeKeys(UINT8 ponRtSts, UINT8 gpioRtSts)
{
    UINT8 mask = 0u;
    if ((ponRtSts & kPonBitPower) != 0u) {
        mask = (UINT8)(mask | kKeyPower);
    }
    if ((ponRtSts & kPonBitVolumeDown) != 0u) {
        mask = (UINT8)(mask | kKeyVolumeDown);
    }
    if ((gpioRtSts & kGpioBitLevel) == 0u) {
        mask = (UINT8)(mask | kKeyVolumeUp);
    }
    return mask;
}

/* ---- per-key independent debounce with first-release arming ---------------------------- */
/* Trivially constructible so global .bss instances emit zero static constructors. */
class Debounce {
public:
    VOID reset()
    {
        UINT8 *bytes = reinterpret_cast<UINT8 *>(this);
        for (UINTN i = 0u; i < sizeof(Debounce); ++i) {
            bytes[i] = 0u;
        }
    }

    /* Advance debounce state with one sample taken at monotonic timestamp `nowMs`.
     *   - Bus faults (`valid == FALSE`) count as all keys up so stuck keys release once
     *     the fault lasts at least kDebounceMs.
     *   - First-release arming: a key held down at boot / first stable state is NOT
     *     reported until it has settled released at least once. */
    UINT8 update(BOOL valid, UINT8 rawKeys, UINT64 nowMs)
    {
        UINT8 reported = 0u;
        for (UINT32 i = 0u; i < kKeyCount; ++i) {
            KeyState &k = keys_[i];
            const BOOL pressed =
                (valid != FALSE && (rawKeys & kKeyBits[i]) != 0u) ? TRUE : FALSE;

            if (k.primed == FALSE || pressed != k.candidate || nowMs < k.sinceMs) {
                k.candidate = pressed;
                k.sinceMs = nowMs;
                k.primed = TRUE;
            } else if ((nowMs - k.sinceMs) >= (UINT64)kDebounceMs) {
                k.stable = pressed;
                k.settled = TRUE;
                if (pressed == FALSE) {
                    k.armed = TRUE;
                }
            }
            if (k.stable != FALSE && k.armed != FALSE) {
                reported = (UINT8)(reported | kKeyBits[i]);
            }
        }
        return reported;
    }

    /* TRUE while any key reads down, is latched down, or has not yet settled. */
    BOOL busy() const
    {
        for (UINT32 i = 0u; i < kKeyCount; ++i) {
            const KeyState &k = keys_[i];
            if (k.candidate != FALSE || k.stable != FALSE || k.settled == FALSE ||
                k.candidate != k.stable) {
                return TRUE;
            }
        }
        return FALSE;
    }

    UINT8 stableMask() const
    {
        UINT8 mask = 0u;
        for (UINT32 i = 0u; i < kKeyCount; ++i) {
            if (keys_[i].stable != FALSE) {
                mask = (UINT8)(mask | kKeyBits[i]);
            }
        }
        return mask;
    }

    UINT8 armedMask() const
    {
        UINT8 mask = 0u;
        for (UINT32 i = 0u; i < kKeyCount; ++i) {
            if (keys_[i].armed != FALSE) {
                mask = (UINT8)(mask | kKeyBits[i]);
            }
        }
        return mask;
    }

private:
    struct KeyState {
        UINT64 sinceMs;
        BOOL   candidate;
        BOOL   stable;
        BOOL   armed;
        BOOL   primed;
        BOOL   settled;
    };

    KeyState keys_[kKeyCount];
};

/* ---- adaptive poll scheduler ----------------------------------------------------------- */
/* Trivially constructible so global .bss instances emit zero static constructors. */
class PollScheduler {
public:
    static constexpr UINT32 clampIdleMs(UINT32 ms)
    {
        if (ms < kIdlePollMinMs) {
            return kIdlePollMinMs;
        }
        if (ms > kIdlePollMaxMs) {
            return kIdlePollMaxMs;
        }
        return ms;
    }

    VOID reset()
    {
        idleMs_ = 0u;
        lastActivityMs_ = 0u;
        hasActivity_ = FALSE;
    }

    VOID configure(UINT32 idleMs)
    {
        reset();
        idleMs_ = clampIdleMs(idleMs);
    }

    UINT32 idleMs() const
    {
        return (idleMs_ != 0u) ? idleMs_ : kIdlePollDefaultMs;
    }

    BOOL adaptive() const
    {
        return (idleMs() > kActivePollMs) ? TRUE : FALSE;
    }

    BOOL isFast(UINT64 nowMs) const
    {
        if (hasActivity_ == FALSE) {
            return FALSE;
        }
        const UINT64 elapsed = (nowMs >= lastActivityMs_) ? (nowMs - lastActivityMs_) : 0u;
        return (elapsed < (UINT64)kActiveHoldMs) ? TRUE : FALSE;
    }

    UINT32 nextPollMs(BOOL busy, UINT64 nowMs)
    {
        if (busy != FALSE) {
            lastActivityMs_ = nowMs;
            hasActivity_ = TRUE;
            return kActivePollMs;
        }
        if (isFast(nowMs) != FALSE) {
            return kActivePollMs;
        }
        return idleMs();
    }

private:
    UINT32 idleMs_;
    UINT64 lastActivityMs_;
    BOOL   hasActivity_;
};

/* ---- portable button controller -------------------------------------------------------- */
/* Trivially constructible so global .bss instances emit zero static constructors. */
class Controller {
public:
    VOID reset()
    {
        UINT8 *bytes = reinterpret_cast<UINT8 *>(this);
        for (UINTN i = 0u; i < sizeof(Controller); ++i) {
            bytes[i] = 0u;
        }
    }

    VOID configure(const ButtonsBusOps *ops, UINT32 idleMs)
    {
        reset();
        ops_ = ops;
        scheduler_.configure(idleMs);
        lastNextPollMs_ = scheduler_.idleMs();
    }

    VOID setStage(DriverStage stage) { stage_ = stage; }
    DriverStage stage() const { return stage_; }
    UINT32 idleMs() const { return scheduler_.idleMs(); }
    BOOL surveyAttempted() const { return surveyAttempted_; }
    BOOL surveyValid() const { return survey_.valid; }
    const ButtonsSurvey &surveyData() const { return survey_; }
    UINT8 reportedKeyMask() const { return reportedKeyMask_; }
    UINT8 latestReportByte() const { return latestReport_[0]; }
    UINT32 nextPollMs() const
    {
        return (lastNextPollMs_ != 0u) ? lastNextPollMs_ : scheduler_.idleMs();
    }
    UINT32 pollCount() const { return pollCount_; }
    UINT32 readErrorCount() const { return readErrorCount_; }
    UINT32 reportChangeCount() const { return reportChangeCount_; }

    /* Read-only startup survey across SPMI arbiter v7, PMK8550 PON, and PM8550 GPIO6. */
    BOOL survey()
    {
        ButtonsSurvey empty = {};
        survey_ = empty;
        surveyAttempted_ = TRUE;

        if (ops_ == 0 || ops_->readReg == 0) {
            return FALSE;
        }

        if (ops_->probeArbiter != 0) {
            UINT32 version = 0u;
            UINT32 count = 0u;
            BOOL v7 = FALSE;
            if (ops_->probeArbiter(ops_->ctx, &version, &count, &v7) == FALSE) {
                survey_.arbiterVersion = version;
                survey_.arbiterApidCount = count;
                survey_.arbiterV7 = FALSE;
                return FALSE;
            }
            survey_.arbiterVersion = version;
            survey_.arbiterApidCount = count;
            survey_.arbiterV7 = v7;
            if (v7 == FALSE) {
                return FALSE;
            }
        } else {
            survey_.arbiterV7 = TRUE;
        }

        if (ops_->findPpid != 0) {
            UINT32 apid = 0u;
            UINT32 owner = 0u;
            if (ops_->findPpid(ops_->ctx, kPonPpid, &apid, &owner) != FALSE) {
                survey_.ponFound = TRUE;
                survey_.ponApid = apid;
                survey_.ponOwner = owner;
            }
            apid = 0u;
            owner = 0u;
            if (ops_->findPpid(ops_->ctx, kVolUpGpioPpid, &apid, &owner) != FALSE) {
                survey_.gpioFound = TRUE;
                survey_.gpioApid = apid;
                survey_.gpioOwner = owner;
            }
        } else {
            survey_.ponFound = TRUE;
            survey_.gpioFound = TRUE;
        }

        if (survey_.ponFound != FALSE) {
            UINT8 val = 0u;
            if (ops_->readReg(ops_->ctx, kPonPpid, kRegType, &val) != FALSE) {
                survey_.ponType = val;
                survey_.readMask = (UINT8)(survey_.readMask | PIANO_BTN_SURVEY_PON_TYPE);
            }
            if (ops_->readReg(ops_->ctx, kPonPpid, kRegSubtype, &val) != FALSE) {
                survey_.ponSubtype = val;
                survey_.readMask = (UINT8)(survey_.readMask | PIANO_BTN_SURVEY_PON_SUBTYPE);
            }
            if (ops_->readReg(ops_->ctx, kPonPpid, kRegIntRtSts, &val) != FALSE) {
                survey_.ponRtSts = val;
                survey_.readMask = (UINT8)(survey_.readMask | PIANO_BTN_SURVEY_PON_RT);
            }
        }

        if (survey_.gpioFound != FALSE) {
            UINT8 val = 0u;
            if (ops_->readReg(ops_->ctx, kVolUpGpioPpid, kRegType, &val) != FALSE) {
                survey_.gpioType = val;
                survey_.readMask = (UINT8)(survey_.readMask | PIANO_BTN_SURVEY_GPIO_TYPE);
            }
            if (ops_->readReg(ops_->ctx, kVolUpGpioPpid, kRegSubtype, &val) != FALSE) {
                survey_.gpioSubtype = val;
                survey_.readMask = (UINT8)(survey_.readMask | PIANO_BTN_SURVEY_GPIO_SUBTYPE);
            }
            if (ops_->readReg(ops_->ctx, kVolUpGpioPpid, kRegIntRtSts, &val) != FALSE) {
                survey_.gpioRtSts = val;
                survey_.readMask = (UINT8)(survey_.readMask | PIANO_BTN_SURVEY_GPIO_RT);
            }
            if (ops_->readReg(ops_->ctx, kVolUpGpioPpid, kRegGpioModeCtl, &val) != FALSE) {
                survey_.gpioMode = val;
                survey_.readMask = (UINT8)(survey_.readMask | PIANO_BTN_SURVEY_GPIO_MODE);
            }
            if (ops_->readReg(ops_->ctx, kVolUpGpioPpid, kRegGpioEnCtl, &val) != FALSE) {
                survey_.gpioEnable = val;
                survey_.readMask = (UINT8)(survey_.readMask | PIANO_BTN_SURVEY_GPIO_ENABLE);
            }
        }

        const UINT8 requiredMask =
            (UINT8)(PIANO_BTN_SURVEY_PON_RT | PIANO_BTN_SURVEY_GPIO_RT);
        survey_.valid =
            (survey_.arbiterV7 != FALSE &&
             survey_.ponFound != FALSE &&
             survey_.gpioFound != FALSE &&
             (survey_.readMask & requiredMask) == requiredMask)
                ? TRUE
                : FALSE;
        if (survey_.valid != FALSE) {
            survey_.initialRawKeys = decodeKeys(survey_.ponRtSts, survey_.gpioRtSts);
        }
        return survey_.valid;
    }

    /* One debounced read-only poll cycle (ACTIVE stage only). */
    BOOL poll(UINT64 nowMs, ButtonsPollResult *outResult)
    {
        if (stage_ != DRV_STAGE_ACTIVE || ops_ == 0 || ops_->readReg == 0 ||
            survey_.valid == FALSE) {
            return FALSE;
        }

        UINT8 ponRt = 0u;
        UINT8 gpioRt = 0u;
        const BOOL ponOk = ops_->readReg(ops_->ctx, kPonPpid, kRegIntRtSts, &ponRt);
        const BOOL gpioOk = ops_->readReg(ops_->ctx, kVolUpGpioPpid, kRegIntRtSts, &gpioRt);
        const BOOL busValid = (ponOk != FALSE && gpioOk != FALSE) ? TRUE : FALSE;

        if (ponOk == FALSE) {
            ponRt = 0u;
        }
        if (gpioOk == FALSE) {
            gpioRt = 0u;
        }
        if (busValid == FALSE) {
            readErrorCount_++;
        }

        const UINT8 rawKeys = (busValid != FALSE) ? decodeKeys(ponRt, gpioRt) : 0u;
        const UINT8 newReported = debounce_.update(busValid, rawKeys, nowMs);
        const BOOL busy = debounce_.busy();
        const UINT32 nextMs = scheduler_.nextPollMs(busy, nowMs);
        const BOOL changed =
            (havePolled_ == FALSE)
                ? ((newReported != 0u) ? TRUE : FALSE)
                : ((newReported != reportedKeyMask_) ? TRUE : FALSE);

        reportedKeyMask_ = newReported;
        encodeHidReport(newReported, latestReport_);
        lastNextPollMs_ = nextMs;
        pollCount_++;
        havePolled_ = TRUE;
        if (changed != FALSE) {
            reportChangeCount_++;
        }

        if (outResult != 0) {
            outResult->rawPonRtSts = ponRt;
            outResult->rawGpioRtSts = gpioRt;
            outResult->rawKeyMask = rawKeys;
            outResult->reportedKeyMask = newReported;
            outResult->hidReport[0] = latestReport_[0];
            outResult->nextPollMs = nextMs;
            outResult->busValid = busValid;
            outResult->reportChanged = changed;
            outResult->busy = busy;
        }
        return TRUE;
    }

private:
    const ButtonsBusOps *ops_;
    DriverStage          stage_;
    ButtonsSurvey        survey_;
    Debounce             debounce_;
    PollScheduler        scheduler_;
    UINT8                reportedKeyMask_;
    UINT8                latestReport_[kHidReportBytes];
    UINT32               lastNextPollMs_;
    UINT32               pollCount_;
    UINT32               readErrorCount_;
    UINT32               reportChangeCount_;
    BOOL                 surveyAttempted_;
    BOOL                 havePolled_;
};

} /* namespace piano_buttons */

#endif /* PIANO_BUTTONS_PROTOCOL_H */
