/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BootMailbox.h — pure Android + macOS dual-boot PMK8550 SDAM2 mailbox (L4 Policy).
 *
 * Dual-reference facts (verified read-only):
 *   - refs/kernel/kernel_devicetree/qcom/pmk8550.dtsi:
 *       pmk8550_sdam_2: sdam@7100 under qcom,pmk8550@0 (USID 0 -> PPID 0x071).
 *       Stock occupied cells inside nvmem window 0x40..0x7F:
 *         - 0x48 (1 B, bits <1 7>): restart_reason (2-byte slot must reject 0x47 & 0x48)
 *         - 0x58 (1 B): wr_thermal_flag
 *         - 0x59 (1 B): xo_calib_data
 *         - 0x76..0x7B (6 B): alarm_log
 *       Default offset 0x50 (bytes 0x50..0x51) is collision-free in pmk8550_sdam_2.
 *       (usb_mode@50 lives in pmk8550_sdam_71 @ 0xB600, not sdam@7100.)
 *   - Clean-room rewrite of the paired [target, ~target] one-shot codec from the BSD
 *     BootInventory/handoff references, restricted strictly to Android + macOS dual-boot
 *     (no Linux target 3, no Windows target).
 *
 * Zero IOKit, zero heap, zero static constructors (class BootMailbox is trivially
 * constructible so .bss instances emit zero __mod_init_func entries).
 */
#pragma once
#ifndef PIANO_POLICY_BOOT_MAILBOX_H
#define PIANO_POLICY_BOOT_MAILBOX_H

#include "types.h"
#include "PolicyService.h"
#include "spmi/QcomSpmiV7.h"

namespace pianopolicy {

constexpr UINT16 kSdam2Ppid               = 0x071u;
constexpr UINT8  kSdamMinOffset           = 0x40u;
constexpr UINT8  kSdamMaxOffset           = 0x7Eu; /* 2 bytes: [0x7E, 0x7F] <= 0x7F */
constexpr UINT8  kSdamDefaultOffset       = 0x50u; /* verified collision-free in sdam@7100 */
constexpr UINT8  kSdamRestartReasonOffset = 0x48u; /* pmk8550.dtsi restart@48 bits <1 7> */
constexpr UINT8  kSdamWrThermalOffset     = 0x58u; /* pmk8550.dtsi wr_thermal-flag@58 */
constexpr UINT8  kSdamXoCalibOffset       = 0x59u; /* pmk8550.dtsi xo_calib-data@59 */
constexpr UINT8  kSdamAlarmLogStart       = 0x76u; /* pmk8550.dtsi alarm-log@76 len 6 */
constexpr UINT8  kSdamAlarmLogEnd         = 0x7Bu;

constexpr BOOL isSdam2ByteReserved(UINT8 reg)
{
    return (reg == kSdamRestartReasonOffset ||
            reg == kSdamWrThermalOffset ||
            reg == kSdamXoCalibOffset ||
            (reg >= kSdamAlarmLogStart && reg <= kSdamAlarmLogEnd))
               ? TRUE
               : FALSE;
}

/* Validates a 2-byte mailbox slot [offset, offset + 1] inside PMK8550 SDAM2 0x40..0x7F.
 * Rejects 0x47 (overlaps 0x48), 0x48 (restart_reason), 0x57..0x59, and 0x75..0x7B. */
constexpr BOOL isSdam2OffsetValid(UINT8 offset)
{
    if (offset < kSdamMinOffset || offset > kSdamMaxOffset) {
        return FALSE;
    }
    const UINT8 next = (UINT8)(offset + 1u);
    if (isSdam2ByteReserved(offset) != FALSE || isSdam2ByteReserved(next) != FALSE) {
        return FALSE;
    }
    return TRUE;
}

/* Android + macOS dual-boot targets only. Value 3 (and >= 6) are explicitly rejected. */
constexpr BOOL isTargetValidForPiano(UINT32 raw)
{
    return (raw == (UINT32)PIANO_BOOT_TARGET_ANDROID ||
            raw == (UINT32)PIANO_BOOT_TARGET_MACOS ||
            raw == (UINT32)PIANO_BOOT_TARGET_MENU ||
            raw == (UINT32)PIANO_BOOT_TARGET_FASTBOOT)
               ? TRUE
               : FALSE;
}

constexpr BOOL isOsTarget(UINT32 raw)
{
    return (raw == (UINT32)PIANO_BOOT_TARGET_ANDROID ||
            raw == (UINT32)PIANO_BOOT_TARGET_MACOS)
               ? TRUE
               : FALSE;
}

inline BOOL decodeInstalledOsMask(const UINT8 *bytes, UINT32 len, UINT32 *outMask)
{
    if (outMask == 0) {
        return FALSE;
    }
    *outMask = 0u;
    if (bytes == 0 || len != 4u) {
        return FALSE;
    }
    const UINT32 raw = (UINT32)bytes[0] |
                       ((UINT32)bytes[1] << 8) |
                       ((UINT32)bytes[2] << 16) |
                       ((UINT32)bytes[3] << 24);
    /* Mask strictly to Android + macOS bits (strip any foreign OS bits). */
    *outMask = raw & PIANO_BOOT_OS_DUAL_MASK;
    return TRUE;
}

constexpr BOOL isRequestAllowed(UINT32 installedOsMask, UINT32 target)
{
    if (isTargetValidForPiano(target) == FALSE) {
        return FALSE;
    }
    if (isOsTarget(target) == FALSE) {
        return TRUE; /* MENU and FASTBOOT are always permitted when target is valid */
    }
    return ((installedOsMask & BIT(target)) != 0u) ? TRUE : FALSE;
}

inline CHAR8 asciiLower(CHAR8 ch)
{
    return (ch >= 'A' && ch <= 'Z') ? (CHAR8)(ch + ('a' - 'A')) : ch;
}

inline BOOL asciiEqNoCase(const CHAR8 *a, const CHAR8 *b)
{
    if (a == 0 || b == 0) {
        return FALSE;
    }
    UINT32 i = 0u;
    while (a[i] != '\0' && b[i] != '\0') {
        if (asciiLower(a[i]) != asciiLower(b[i])) {
            return FALSE;
        }
        ++i;
    }
    return (a[i] == '\0' && b[i] == '\0') ? TRUE : FALSE;
}

inline BOOL parseTargetName(const CHAR8 *name, PianoBootTarget *outTarget)
{
    if (outTarget != 0) {
        *outTarget = PIANO_BOOT_TARGET_NONE;
    }
    if (name == 0 || outTarget == 0) {
        return FALSE;
    }
    if (asciiEqNoCase(name, "none") != FALSE) {
        *outTarget = PIANO_BOOT_TARGET_NONE;
        return TRUE;
    }
    if (asciiEqNoCase(name, "android") != FALSE) {
        *outTarget = PIANO_BOOT_TARGET_ANDROID;
        return TRUE;
    }
    if (asciiEqNoCase(name, "macos") != FALSE) {
        *outTarget = PIANO_BOOT_TARGET_MACOS;
        return TRUE;
    }
    if (asciiEqNoCase(name, "menu") != FALSE) {
        *outTarget = PIANO_BOOT_TARGET_MENU;
        return TRUE;
    }
    if (asciiEqNoCase(name, "fastboot") != FALSE) {
        *outTarget = PIANO_BOOT_TARGET_FASTBOOT;
        return TRUE;
    }
    /* All other OS names (including unsupported third-OS names) are explicitly rejected. */
    return FALSE;
}

inline const CHAR8 *targetName(PianoBootTarget target)
{
    switch (target) {
    case PIANO_BOOT_TARGET_ANDROID:
        return "android";
    case PIANO_BOOT_TARGET_MACOS:
        return "macos";
    case PIANO_BOOT_TARGET_MENU:
        return "menu";
    case PIANO_BOOT_TARGET_FASTBOOT:
        return "fastboot";
    default:
        return 0;
    }
}

/* Encodes [target, ~target] for active targets or [0x00, 0x00] for NONE/clear. */
inline BOOL encodePair(PianoBootTarget target, UINT8 outPair[2])
{
    if (outPair == 0) {
        return FALSE;
    }
    if (target == PIANO_BOOT_TARGET_NONE) {
        outPair[0] = 0x00u;
        outPair[1] = 0x00u;
        return TRUE;
    }
    if (isTargetValidForPiano((UINT32)target) == FALSE) {
        return FALSE;
    }
    const UINT8 val = (UINT8)target;
    outPair[0] = val;
    outPair[1] = (UINT8)(~val);
    return TRUE;
}

/* Decodes a 2-byte SDAM2 mailbox pair truthfully:
 *   - [0x00, 0x00]                   -> NONE, corrupted=FALSE, returns TRUE;
 *   - [t, ~t] with valid piano t     -> t,    corrupted=FALSE, returns TRUE;
 *   - unpaired or unsupported target -> NONE, corrupted=TRUE,  returns FALSE. */
inline BOOL decodePair(UINT8 b0, UINT8 b1, PianoBootTarget *outTarget, BOOL *outCorrupted)
{
    if (outTarget != 0) {
        *outTarget = PIANO_BOOT_TARGET_NONE;
    }
    if (outCorrupted != 0) {
        *outCorrupted = FALSE;
    }
    if (b0 == 0x00u && b1 == 0x00u) {
        return TRUE;
    }
    if ((UINT8)(b0 ^ b1) == 0xFFu && isTargetValidForPiano((UINT32)b0) != FALSE) {
        if (outTarget != 0) {
            *outTarget = (PianoBootTarget)b0;
        }
        return TRUE;
    }
    if (outCorrupted != 0) {
        *outCorrupted = TRUE;
    }
    return FALSE;
}

/* Trivially constructible dual-boot SDAM2 mailbox state machine (zero static ctors). */
class BootMailbox {
public:
    VOID reset()
    {
        UINT8 *bytes = reinterpret_cast<UINT8 *>(this);
        for (UINTN i = 0u; i < sizeof(BootMailbox); ++i) {
            bytes[i] = 0u;
        }
        sdamPpid_ = kSdam2Ppid;
        sdamOffset_ = kSdamDefaultOffset;
        installedOsMask_ = PIANO_BOOT_OS_DUAL_MASK;
        pendingTarget_ = PIANO_BOOT_TARGET_NONE;
    }

    INT32 configure(UINT8 offset, UINT32 installedOsMask, const PolicyPlatformOps *ops)
    {
        if (isSdam2OffsetValid(offset) == FALSE) {
            return PIANO_MAILBOX_ERR_INVALID_TARGET;
        }
        sdamOffset_ = offset;
        installedOsMask_ = installedOsMask & PIANO_BOOT_OS_DUAL_MASK;
        if (ops != 0 && ops->setAllowedOffset != 0) {
            ops->setAllowedOffset(ops->ctx, sdamOffset_);
        }
        updateWritable(ops);
        return PIANO_MAILBOX_OK;
    }

    VOID init(DriverStage policyStage, DriverStage mailboxStage,
              const PolicyPlatformOps *ops)
    {
        policyStage_ = policyStage;
        mailboxStage_ = mailboxStage;
        surveyed_ = FALSE;
        ppidFound_ = FALSE;
        ee0Owned_ = FALSE;
        writable_ = FALSE;
        apid_ = 0u;
        owner_ = 0u;
        pendingTarget_ = PIANO_BOOT_TARGET_NONE;
        corrupted_ = FALSE;
        rawBytes_[0] = 0u;
        rawBytes_[1] = 0u;

        if (ops != 0 && ops->setWritesAllowed != 0) {
            ops->setWritesAllowed(ops->ctx, FALSE);
        }
        if (ops != 0 && ops->setAllowedOffset != 0) {
            ops->setAllowedOffset(ops->ctx,
                                  (isSdam2OffsetValid(sdamOffset_) != FALSE) ? sdamOffset_ : 0u);
        }
        if (policyStage_ == DRV_STAGE_INERT) {
            return;
        }

        if (ops != 0 && ops->probeSdam2 != 0) {
            BOOL found = FALSE;
            UINT32 apid = 0u;
            UINT32 owner = 0u;
            if (ops->probeSdam2(ops->ctx, &found, &apid, &owner) != FALSE && found != FALSE) {
                ppidFound_ = TRUE;
                apid_ = apid;
                owner_ = owner;
                ee0Owned_ = (owner == QCOM_SPMI_EE_AP) ? TRUE : FALSE;
            }
            surveyed_ = TRUE;
        }

        updateWritable(ops);
        if (ops != 0 && ops->setWritesAllowed != 0) {
            ops->setWritesAllowed(ops->ctx, writable_);
        }

        if (ppidFound_ != FALSE && ops != 0 && ops->readSdam8 != 0) {
            PianoBootTarget target = PIANO_BOOT_TARGET_NONE;
            BOOL corrupted = FALSE;
            (VOID)readPending(ops, &target, &corrupted);
        }
    }

    DriverStage stage() const { return mailboxStage_; }

    BOOL isWritable(const PolicyPlatformOps *ops) const
    {
        return (policyStage_ == DRV_STAGE_ACTIVE &&
                mailboxStage_ == DRV_STAGE_ACTIVE &&
                surveyed_ != FALSE &&
                ppidFound_ != FALSE &&
                ee0Owned_ != FALSE &&
                isSdam2OffsetValid(sdamOffset_) != FALSE &&
                ops != 0 &&
                ops->writeSdam8 != 0)
                   ? TRUE
                   : FALSE;
    }

    INT32 readPending(const PolicyPlatformOps *ops, PianoBootTarget *outTarget,
                      BOOL *outCorrupted)
    {
        if (outTarget != 0) {
            *outTarget = PIANO_BOOT_TARGET_NONE;
        }
        if (outCorrupted != 0) {
            *outCorrupted = FALSE;
        }
        if (policyStage_ == DRV_STAGE_INERT) {
            return PIANO_MAILBOX_ERR_NOT_READY;
        }
        if (ops == 0 || ops->readSdam8 == 0 || ppidFound_ == FALSE ||
            isSdam2OffsetValid(sdamOffset_) == FALSE) {
            return PIANO_MAILBOX_ERR_NOT_READY;
        }

        UINT8 b0 = 0u;
        UINT8 b1 = 0u;
        if (ops->readSdam8(ops->ctx, sdamOffset_, &b0) == FALSE ||
            ops->readSdam8(ops->ctx, (UINT8)(sdamOffset_ + 1u), &b1) == FALSE) {
            return PIANO_MAILBOX_ERR_IO;
        }
        readCount_ += 2u;
        rawBytes_[0] = b0;
        rawBytes_[1] = b1;

        PianoBootTarget target = PIANO_BOOT_TARGET_NONE;
        BOOL corrupted = FALSE;
        (VOID)decodePair(b0, b1, &target, &corrupted);
        pendingTarget_ = target;
        corrupted_ = corrupted;

        if (outTarget != 0) {
            *outTarget = target;
        }
        if (outCorrupted != 0) {
            *outCorrupted = corrupted;
        }
        return PIANO_MAILBOX_OK;
    }

    INT32 requestNext(const PolicyPlatformOps *ops, const CallerCreds *creds,
                      PianoBootTarget target)
    {
        if (callerPrivAllowed(creds, CALLER_PRIV_CONSOLE) == FALSE) {
            deniedWriteCount_++;
            return PIANO_MAILBOX_ERR_PERM;
        }
        if (target == PIANO_BOOT_TARGET_NONE) {
            return clearPending(ops, creds);
        }
        if (isTargetValidForPiano((UINT32)target) == FALSE) {
            return PIANO_MAILBOX_ERR_INVALID_TARGET;
        }
        if (isRequestAllowed(installedOsMask_, (UINT32)target) == FALSE) {
            return PIANO_MAILBOX_ERR_NOT_INSTALLED;
        }
        if (policyStage_ == DRV_STAGE_INERT) {
            return PIANO_MAILBOX_ERR_NOT_READY;
        }
        if (isWritable(ops) == FALSE) {
            deniedWriteCount_++;
            return PIANO_MAILBOX_ERR_READ_ONLY;
        }

        UINT8 pair[2] = { 0u, 0u };
        if (encodePair(target, pair) == FALSE) {
            return PIANO_MAILBOX_ERR_INVALID_TARGET;
        }
        /* Write complement byte first so a torn write never decodes as a valid pair. */
        const UINT8 reg0 = sdamOffset_;
        const UINT8 reg1 = (UINT8)(sdamOffset_ + 1u);
        if (ops->writeSdam8(ops->ctx, reg1, pair[1]) == FALSE ||
            ops->writeSdam8(ops->ctx, reg0, pair[0]) == FALSE) {
            return PIANO_MAILBOX_ERR_IO;
        }
        writeCount_ += 2u;

        if (ops->readSdam8 != 0) {
            UINT8 rb0 = (UINT8)(~pair[0]);
            UINT8 rb1 = (UINT8)(~pair[1]);
            if (ops->readSdam8(ops->ctx, reg0, &rb0) == FALSE ||
                ops->readSdam8(ops->ctx, reg1, &rb1) == FALSE) {
                return PIANO_MAILBOX_ERR_IO;
            }
            readCount_ += 2u;
            rawBytes_[0] = rb0;
            rawBytes_[1] = rb1;
            if (rb0 != pair[0] || rb1 != pair[1]) {
                PianoBootTarget decoded = PIANO_BOOT_TARGET_NONE;
                BOOL corrupted = FALSE;
                (VOID)decodePair(rb0, rb1, &decoded, &corrupted);
                pendingTarget_ = decoded;
                corrupted_ = corrupted;
                return PIANO_MAILBOX_ERR_IO;
            }
        } else {
            rawBytes_[0] = pair[0];
            rawBytes_[1] = pair[1];
        }

        pendingTarget_ = target;
        corrupted_ = FALSE;
        return PIANO_MAILBOX_OK;
    }

    INT32 clearPending(const PolicyPlatformOps *ops, const CallerCreds *creds)
    {
        if (callerPrivAllowed(creds, CALLER_PRIV_CONSOLE) == FALSE) {
            deniedWriteCount_++;
            return PIANO_MAILBOX_ERR_PERM;
        }
        if (policyStage_ == DRV_STAGE_INERT) {
            return PIANO_MAILBOX_ERR_NOT_READY;
        }
        return clearPendingInternal(ops);
    }

    /* Power-off safety: clear any pending FASTBOOT request so cold boot cannot trap in
     * fastboot. Zero writes occur for non-FASTBOOT targets or when mailbox is read-only. */
    BOOL handleSystemWillPowerOff(const PolicyPlatformOps *ops)
    {
        if (policyStage_ == DRV_STAGE_INERT) {
            return TRUE;
        }
        if (ppidFound_ != FALSE && ops != 0 && ops->readSdam8 != 0) {
            PianoBootTarget target = PIANO_BOOT_TARGET_NONE;
            BOOL corrupted = FALSE;
            (VOID)readPending(ops, &target, &corrupted);
        }
        if (pendingTarget_ != PIANO_BOOT_TARGET_FASTBOOT) {
            return TRUE;
        }
        if (isWritable(ops) == FALSE) {
            deniedWriteCount_++;
            return FALSE;
        }
        return (clearPendingInternal(ops) == PIANO_MAILBOX_OK) ? TRUE : FALSE;
    }

    VOID snapshot(BootMailboxState *out) const
    {
        if (out == 0) {
            return;
        }
        out->stage = mailboxStage_;
        out->sdamPpid = sdamPpid_;
        out->sdamOffset = sdamOffset_;
        out->installedOsMask = installedOsMask_;
        out->surveyed = surveyed_;
        out->ppidFound = ppidFound_;
        out->ee0Owned = ee0Owned_;
        out->writable = writable_;
        out->apid = apid_;
        out->owner = owner_;
        out->pendingTarget = pendingTarget_;
        out->corrupted = corrupted_;
        out->rawBytes[0] = rawBytes_[0];
        out->rawBytes[1] = rawBytes_[1];
        out->readCount = readCount_;
        out->writeCount = writeCount_;
        out->deniedWriteCount = deniedWriteCount_;
    }

private:
    VOID updateWritable(const PolicyPlatformOps *ops)
    {
        writable_ = isWritable(ops);
    }

    INT32 clearPendingInternal(const PolicyPlatformOps *ops)
    {
        if (isWritable(ops) == FALSE) {
            deniedWriteCount_++;
            return PIANO_MAILBOX_ERR_READ_ONLY;
        }
        const UINT8 reg0 = sdamOffset_;
        const UINT8 reg1 = (UINT8)(sdamOffset_ + 1u);
        /* Zero value byte first so a torn clear never decodes as a valid pair. */
        if (ops->writeSdam8(ops->ctx, reg0, 0x00u) == FALSE ||
            ops->writeSdam8(ops->ctx, reg1, 0x00u) == FALSE) {
            return PIANO_MAILBOX_ERR_IO;
        }
        writeCount_ += 2u;

        if (ops->readSdam8 != 0) {
            UINT8 rb0 = 0xFFu;
            UINT8 rb1 = 0xFFu;
            if (ops->readSdam8(ops->ctx, reg0, &rb0) == FALSE ||
                ops->readSdam8(ops->ctx, reg1, &rb1) == FALSE) {
                return PIANO_MAILBOX_ERR_IO;
            }
            readCount_ += 2u;
            rawBytes_[0] = rb0;
            rawBytes_[1] = rb1;
            if (rb0 != 0x00u || rb1 != 0x00u) {
                PianoBootTarget decoded = PIANO_BOOT_TARGET_NONE;
                BOOL corrupted = FALSE;
                (VOID)decodePair(rb0, rb1, &decoded, &corrupted);
                pendingTarget_ = decoded;
                corrupted_ = corrupted;
                return PIANO_MAILBOX_ERR_IO;
            }
        } else {
            rawBytes_[0] = 0x00u;
            rawBytes_[1] = 0x00u;
        }

        pendingTarget_ = PIANO_BOOT_TARGET_NONE;
        corrupted_ = FALSE;
        return PIANO_MAILBOX_OK;
    }

    DriverStage     policyStage_;
    DriverStage     mailboxStage_;
    UINT16          sdamPpid_;
    UINT8           sdamOffset_;
    UINT32          installedOsMask_;
    BOOL            surveyed_;
    BOOL            ppidFound_;
    BOOL            ee0Owned_;
    BOOL            writable_;
    UINT32          apid_;
    UINT32          owner_;
    PianoBootTarget pendingTarget_;
    BOOL            corrupted_;
    UINT8           rawBytes_[2];
    UINT32          readCount_;
    UINT32          writeCount_;
    UINT32          deniedWriteCount_;
};

} /* namespace pianopolicy */

#endif /* PIANO_POLICY_BOOT_MAILBOX_H */
