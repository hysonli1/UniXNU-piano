/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* KeyboardDriver.cpp — Portable C++20 controller and C ABI for the L3 Keyboard driver.
 *
 * Zero heap allocation, zero static constructors, zero floating point, zero IOKit.
 * Global controller state lives in zero-initialized .bss and is populated strictly in
 * keyboard_init() / keyboard_reset().
 */
#include "types.h"
#include "KeyboardDriver.h"
#include "Wn8030Protocol.h"
#include "KeyboardHid.h"

namespace keyboard {

namespace {

constexpr UINT32 kMaxPollDrainFrames = 4u;
constexpr UINT32 kWakeIrqWaitMs      = 100u;
constexpr UINT32 kWakeIrqSettleMs    = 5u;

inline VOID CopyBytes(UINT8 *dst, const UINT8 *src, UINT32 n)
{
    for (UINT32 i = 0u; i < n; ++i) {
        dst[i] = src[i];
    }
}

inline VOID UpdateHallSuppressed(KeyboardHallState *hall)
{
    const BOOL lidClosed = (hall->lidValid && hall->lidClosed) ? TRUE : FALSE;
    const BOOL tableFolded = (hall->tableValid && hall->tableFolded) ? TRUE : FALSE;
    hall->suppressed = (lidClosed || tableFolded) ? TRUE : FALSE;
}

struct KeyboardController {
    KeyboardPlatformOps   ops;
    BOOL                  opsBound;
    DriverStage           stage;
    BOOL                  attached;
    BOOL                  detachedExplicit;
    BOOL                  sleeping;
    BOOL                  kbdReportedAsleep;
    BOOL                  capsLed;
    BOOL                  touchpadEnabled;
    UINT8                 backlightLevel;   /* configured target 0..100 */
    INT32                 backlightShown;   /* -1 unknown, 0 off, 1..100 lit */
    UINT32                blTimeoutS;       /* 0 = never auto-off */
    UINT64                lastInputMs;
    UINT64                lastNowMs;
    UINT64                nextKeepAliveMs;
    KeyboardHallState     hall;
    KeyboardSurveySnapshot survey;
    KeyboardStats         stats;
    KeyboardReportEncoder kbEnc;
    TouchpadDecoder       tpDec;
    UINT8                 lastKb9[kKeyboardReportBytes];
    UINT8                 lastKb8[kBootKeyboardReportBytes];
    UINT8                 lastConsumer3[kConsumerReportBytes];
    UINT8                 lastPointer7[kPointerReportBytes];
    BOOL                  hasKbReport;
    BOOL                  hasConsumerReport;
    BOOL                  hasPointerReport;

    VOID clearRuntimeState()
    {
        stage = DRV_STAGE_INERT;
        attached = FALSE;
        detachedExplicit = FALSE;
        sleeping = FALSE;
        kbdReportedAsleep = FALSE;
        capsLed = FALSE;
        touchpadEnabled = FALSE;
        backlightLevel = 0u;
        backlightShown = -1;
        blTimeoutS = 30u;
        lastInputMs = 0u;
        lastNowMs = 0u;
        nextKeepAliveMs = 0u;
        hall = {};
        survey = {};
        stats = {};
        kbEnc.reset();
        tpDec.reset();
        zeroBytes(lastKb9, kKeyboardReportBytes);
        zeroBytes(lastKb8, kBootKeyboardReportBytes);
        zeroBytes(lastConsumer3, kConsumerReportBytes);
        zeroBytes(lastPointer7, kPointerReportBytes);
        hasKbReport = FALSE;
        hasConsumerReport = FALSE;
        hasPointerReport = FALSE;
    }

    VOID clearAll()
    {
        ops = {};
        opsBound = FALSE;
        clearRuntimeState();
    }

    BOOL sendControl(UINT8 cmd, UINT8 value)
    {
        if (!opsBound || ops.i2cWriteCommand == 0) {
            return FALSE;
        }
        UINT8 pkt[kPacketBytes];
        if (!buildControlCommand66(pkt, cmd, value)) {
            ++stats.commandErrors;
            return FALSE;
        }
        const BOOL ok = ops.i2cWriteCommand(ops.ctx, pkt);
        if (ok) {
            ++stats.commandsSent;
        } else {
            ++stats.commandErrors;
        }
        return ok;
    }

    VOID emitKeyboard(const UINT8 rep9[kKeyboardReportBytes],
                      const UINT8 rep8[kBootKeyboardReportBytes])
    {
        CopyBytes(lastKb9, rep9, kKeyboardReportBytes);
        CopyBytes(lastKb8, rep8, kBootKeyboardReportBytes);
        hasKbReport = TRUE;
        ++stats.keyboardReports;
        if (ops.onKeyboardReport != 0) {
            ops.onKeyboardReport(ops.ctx, lastKb9, lastKb8);
        }
    }

    VOID emitConsumer(const UINT8 rep3[kConsumerReportBytes])
    {
        CopyBytes(lastConsumer3, rep3, kConsumerReportBytes);
        hasConsumerReport = TRUE;
        ++stats.consumerReports;
        if (ops.onConsumerReport != 0) {
            ops.onConsumerReport(ops.ctx, lastConsumer3);
        }
    }

    VOID emitPointer(const UINT8 rep7[kPointerReportBytes])
    {
        CopyBytes(lastPointer7, rep7, kPointerReportBytes);
        hasPointerReport = TRUE;
        ++stats.pointerReports;
        if (ops.onPointerReport != 0) {
            ops.onPointerReport(ops.ctx, lastPointer7);
        }
    }

    VOID releaseAllInputs()
    {
        if (kbEnc.anyPressed() || hasKbReport) {
            UINT8 rep9[kKeyboardReportBytes];
            UINT8 rep8[kBootKeyboardReportBytes];
            kbEnc.encodeRelease(rep9, rep8);
            emitKeyboard(rep9, rep8);
        } else {
            kbEnc.reset();
        }
        if (hasConsumerReport && (lastConsumer3[1] != 0u || lastConsumer3[2] != 0u)) {
            UINT8 rep3[kConsumerReportBytes];
            encodeConsumerRelease(rep3);
            emitConsumer(rep3);
        }
        UINT8 ptrRel[kPointerReportBytes];
        BOOL emitRel = FALSE;
        tpDec.releaseAndReset(ptrRel, &emitRel);
        if (emitRel) {
            emitPointer(ptrRel);
        }
    }

    VOID applyBacklightHardware(UINT8 level)
    {
        if (backlightShown == (INT32)level) {
            return;
        }
        if (sendControl(kCmdBacklight, level)) {
            backlightShown = (INT32)level;
        }
    }

    VOID sendAttachSequence(UINT64 nowMs)
    {
        const BOOL tpOn = hall.suppressed ? FALSE : TRUE;
        const UINT8 blTarget = hall.suppressed ? 0u : backlightLevel;
        ControlCommand list[5] = {};
        const UINT32 n = buildAttachCommandList(capsLed, tpOn, blTarget, list);
        for (UINT32 i = 0u; i < n; ++i) {
            (VOID)sendControl(list[i].cmd, list[i].value);
        }
        touchpadEnabled = tpOn;
        backlightShown = (INT32)blTarget;
        lastInputMs = nowMs;
        nextKeepAliveMs = nowMs + kKeepAliveIntervalMs;
    }

    VOID noteInputActivity(UINT64 nowMs)
    {
        lastInputMs = nowMs;
        if (attached && !sleeping && !hall.suppressed &&
            backlightLevel > 0u && backlightShown == 0) {
            applyBacklightHardware(backlightLevel);
        }
    }

    VOID handleConsumerBacklight(UINT16 usage, UINT64 nowMs)
    {
        UINT32 level = (backlightLevel <= kBacklightMax) ? backlightLevel : 0u;
        if (usage == kUsageKbdBlUp) {
            level = (level + 10u > kBacklightMax) ? kBacklightMax : (level + 10u);
        } else if (usage == kUsageKbdBlDown) {
            level = (level < 10u) ? 0u : (level - 10u);
        } else if (usage == kUsageKbdBlToggle) {
            level = (level != 0u) ? 0u : 50u;
        } else {
            return;
        }
        backlightLevel = (UINT8)level;
        lastInputMs = nowMs;
        if (attached && !sleeping && !hall.suppressed) {
            applyBacklightHardware(backlightLevel);
        }
    }

    VOID updateHall(const KeyboardHallState &next, UINT64 nowMs)
    {
        const BOOL prevSuppressed = hall.suppressed;
        hall = next;
        UpdateHallSuppressed(&hall);

        if (!prevSuppressed && hall.suppressed) {
            ++stats.hallSuppressEvents;
            releaseAllInputs();
            if (attached && !sleeping) {
                applyBacklightHardware(0u);
                if (touchpadEnabled) {
                    (VOID)sendControl(kCmdTouchpad, 0u);
                    touchpadEnabled = FALSE;
                }
            }
        } else if (prevSuppressed && !hall.suppressed) {
            if (attached && !sleeping) {
                if (!touchpadEnabled) {
                    (VOID)sendControl(kCmdTouchpad, 1u);
                    touchpadEnabled = TRUE;
                }
                lastInputMs = nowMs;
                applyBacklightHardware(backlightLevel);
            }
        }
    }

    VOID handleVendorReport(const FrameReport &r, UINT64 nowMs)
    {
        INT32 att = -1;
        INT32 kbdSleep = -1;
        const VendorKind kind = decodeVendor(r, &att, 0, &kbdSleep);
        if (kind == VendorKind::Attach) {
            if (att == 1) {
                if (!attached) {
                    attached = TRUE;
                    detachedExplicit = FALSE;
                    kbdReportedAsleep = FALSE;
                    ++stats.attachEvents;
                    sendAttachSequence(nowMs);
                }
            } else if (att == 0) {
                const BOOL wasAttached = attached;
                const BOOL wasDetached = detachedExplicit;
                attached = FALSE;
                detachedExplicit = TRUE;
                if (wasAttached || !wasDetached) {
                    ++stats.detachEvents;
                    releaseAllInputs();
                    if (wasAttached && !sleeping) {
                        applyBacklightHardware(0u);
                        if (touchpadEnabled) {
                            (VOID)sendControl(kCmdTouchpad, 0u);
                            touchpadEnabled = FALSE;
                        }
                        if (!kbdReportedAsleep) {
                            (VOID)sendControl(kCmdKeyboardPower, 0u);
                        }
                    }
                    backlightShown = -1;
                    kbdReportedAsleep = FALSE;
                }
            }
        } else if (kind == VendorKind::SleepState && kbdSleep >= 0) {
            kbdReportedAsleep = (kbdSleep == 0) ? TRUE : FALSE;
        }
    }

    BOOL processDecodedReport(const FrameReport &r, UINT64 nowMs)
    {
        switch (r.id) {
        case kReportIdVendor22:
        case kReportIdVendor23:
        case kReportIdVendor24:
        case kReportIdVendor26:
            handleVendorReport(r, nowMs);
            return TRUE;

        case kReportIdKeyboard:
            if (hall.suppressed || detachedExplicit) {
                ++stats.suppressedReports;
                return TRUE;
            }
            {
                UINT8 rep9[kKeyboardReportBytes];
                UINT8 rep8[kBootKeyboardReportBytes];
                BOOL newKey = FALSE;
                kbEnc.processReport(r.bytes, rep9, rep8, &newKey);
                if (newKey) {
                    tpDec.notifyKeyTyped(nowMs);
                }
                noteInputActivity(nowMs);
                emitKeyboard(rep9, rep8);
            }
            return TRUE;

        case kReportIdConsumer:
            if (hall.suppressed || detachedExplicit) {
                ++stats.suppressedReports;
                return TRUE;
            }
            {
                UINT8 rep3[kConsumerReportBytes];
                UINT16 usage = 0u;
                encodeConsumerReport(r.bytes, rep3, &usage);
                noteInputActivity(nowMs);
                if (usage == kUsageKbdBlUp || usage == kUsageKbdBlDown ||
                    usage == kUsageKbdBlToggle) {
                    handleConsumerBacklight(usage, nowMs);
                }
                emitConsumer(rep3);
            }
            return TRUE;

        case kReportIdTouchpad:
            if (hall.suppressed || detachedExplicit) {
                ++stats.suppressedReports;
                return TRUE;
            }
            {
                UINT8 outPtr[2][kPointerReportBytes];
                const UINT32 n = tpDec.processTouchpad(r.bytes, nowMs, outPtr);
                noteInputActivity(nowMs);
                for (UINT32 i = 0u; i < n; ++i) {
                    emitPointer(outPtr[i]);
                }
            }
            return TRUE;

        case kReportIdMouse:
            if (hall.suppressed || detachedExplicit) {
                ++stats.suppressedReports;
                return TRUE;
            }
            {
                UINT8 outPtr[kPointerReportBytes];
                TouchpadDecoder::processMouse(r.bytes, outPtr);
                noteInputActivity(nowMs);
                emitPointer(outPtr);
            }
            return TRUE;

        default:
            return FALSE;
        }
    }

    VOID waitForWakeIrq()
    {
        if (ops.readIrqLevel == 0) {
            return;
        }
        UINT32 waited = 0u;
        while (ops.readIrqLevel(ops.ctx) <= 0) {
            if (waited >= kWakeIrqWaitMs) {
                return;
            }
            if (ops.sleepMs != 0) {
                ops.sleepMs(ops.ctx, 1u);
            }
            ++waited;
        }
        if (waited > 0u && ops.sleepMs != 0) {
            ops.sleepMs(ops.ctx, kWakeIrqSettleMs);
        }
    }
};

/* Zero-initialized .bss singleton: zero static constructors. */
KeyboardController gController;

} /* namespace */

} /* namespace keyboard */

extern "C" {

VOID keyboard_reset(VOID)
{
    keyboard::gController.clearRuntimeState();
}

VOID keyboard_bind_ops(const KeyboardPlatformOps *ops)
{
    keyboard::gController.clearAll();
    if (ops != 0) {
        keyboard::gController.ops = *ops;
        keyboard::gController.opsBound = TRUE;
    }
}

BOOL keyboard_init(VOID)
{
    keyboard::KeyboardController &c = keyboard::gController;
    const DriverStage req = featureGetStage(FEATURE_SW_KEYBOARD);
    c.clearRuntimeState();
    if (req == DRV_STAGE_INERT) {
        return FALSE; /* Stage 0: decline with zero callbacks invoked. */
    }
    if (!c.opsBound || c.ops.surveyReadOnly == 0) {
        return FALSE;
    }

    /* Stage 1: strictly read-only survey. */
    if (!c.ops.surveyReadOnly(c.ops.ctx, &c.survey)) {
        return FALSE;
    }
    c.hall = c.survey.hall;
    keyboard::UpdateHallSuppressed(&c.hall);
    if (req == DRV_STAGE_SURVEY) {
        c.stage = DRV_STAGE_SURVEY;
        return TRUE;
    }

    /* Stage 2: power up rails and probe WN8030. */
    if (c.ops.powerUpAndProbe == 0 || !c.ops.powerUpAndProbe(c.ops.ctx)) {
        if (c.ops.powerDown != 0) {
            c.ops.powerDown(c.ops.ctx);
        }
        c.stage = DRV_STAGE_INERT;
        return FALSE;
    }
    if (req == DRV_STAGE_INIT) {
        c.stage = DRV_STAGE_INIT;
        return TRUE;
    }

    /* Stage 3: ACTIVE runtime service. */
    c.blTimeoutS = featureGetParam(FEATURE_PARAM_KB_BL_TIMEOUT_S);
    if (c.ops.nowMs != 0) {
        c.lastNowMs = c.ops.nowMs(c.ops.ctx);
        c.lastInputMs = c.lastNowMs;
        c.nextKeepAliveMs = c.lastNowMs + keyboard::kKeepAliveIntervalMs;
    }
    c.stage = DRV_STAGE_ACTIVE;
    return TRUE;
}

DriverStage keyboard_stage(VOID)
{
    return keyboard::gController.stage;
}

BOOL keyboard_attached(VOID)
{
    return keyboard::gController.attached;
}

VOID keyboard_hall_state(KeyboardHallState *out)
{
    if (out != 0) {
        *out = keyboard::gController.hall;
    }
}

BOOL keyboard_is_suppressed(VOID)
{
    return keyboard::gController.hall.suppressed;
}

BOOL keyboard_is_sleeping(VOID)
{
    return keyboard::gController.sleeping;
}

UINT8 keyboard_backlight_level(VOID)
{
    return keyboard::gController.backlightLevel;
}

BOOL keyboard_backlight_active(VOID)
{
    const keyboard::KeyboardController &c = keyboard::gController;
    return (c.stage == DRV_STAGE_ACTIVE && c.attached && !c.sleeping &&
            !c.hall.suppressed && c.backlightShown > 0) ? TRUE : FALSE;
}

BOOL keyboard_caps_led(VOID)
{
    return keyboard::gController.capsLed;
}

BOOL keyboard_set_backlight(UINT8 level)
{
    keyboard::KeyboardController &c = keyboard::gController;
    if (c.stage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    const UINT8 clamped = (level > keyboard::kBacklightMax)
                              ? keyboard::kBacklightMax : level;
    c.backlightLevel = clamped;
    c.lastInputMs = c.lastNowMs;
    if (c.attached && !c.sleeping && !c.hall.suppressed) {
        c.applyBacklightHardware(clamped);
    } else {
        c.backlightShown = (clamped == 0u) ? 0 : -1;
    }
    return TRUE;
}

BOOL keyboard_set_caps_led(BOOL on)
{
    keyboard::KeyboardController &c = keyboard::gController;
    if (c.stage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    const BOOL norm = on ? TRUE : FALSE;
    c.capsLed = norm;
    if (c.attached && !c.sleeping) {
        return c.sendControl(keyboard::kCmdIndicator,
                             norm ? keyboard::kLedCapsOn : keyboard::kLedCapsOff);
    }
    return TRUE;
}

BOOL keyboard_set_sleep(BOOL sleeping, UINT64 nowMs)
{
    keyboard::KeyboardController &c = keyboard::gController;
    if (c.stage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    c.lastNowMs = nowMs;
    const BOOL wantSleep = sleeping ? TRUE : FALSE;
    if (c.sleeping == wantSleep) {
        return TRUE;
    }

    if (wantSleep) {
        c.releaseAllInputs();
        if (c.attached) {
            c.applyBacklightHardware(0u);
            if (c.hall.lidValid && c.hall.lidClosed && c.touchpadEnabled) {
                (VOID)c.sendControl(keyboard::kCmdTouchpad, 0u);
                c.touchpadEnabled = FALSE;
            }
            if (!c.kbdReportedAsleep) {
                (VOID)c.sendControl(keyboard::kCmdKeyboardPower, 0u);
            }
        }
        if (c.ops.setSleepLine != 0) {
            (VOID)c.ops.setSleepLine(c.ops.ctx, TRUE);
        }
        c.sleeping = TRUE;
        c.backlightShown = 0;
        ++c.stats.sleepTransitions;
        return TRUE;
    }

    /* Wake from sleep: release sleep pin, await IRQ ready, re-sample Hall, restore state. */
    if (c.ops.setSleepLine != 0) {
        (VOID)c.ops.setSleepLine(c.ops.ctx, FALSE);
    }
    c.waitForWakeIrq();
    c.sleeping = FALSE;
    c.kbdReportedAsleep = FALSE;
    ++c.stats.wakeTransitions;
    if (c.ops.readHall != 0) {
        KeyboardHallState hs = {};
        if (c.ops.readHall(c.ops.ctx, &hs)) {
            c.updateHall(hs, nowMs);
        }
    }
    if (c.attached) {
        c.sendAttachSequence(nowMs);
    } else {
        (VOID)c.sendControl(keyboard::kCmdKeyboardPower, 1u);
        c.nextKeepAliveMs = nowMs + keyboard::kKeepAliveIntervalMs;
    }
    return TRUE;
}

BOOL keyboard_handle_frame(const UINT8 *frame, UINT32 len, UINT64 nowMs)
{
    keyboard::KeyboardController &c = keyboard::gController;
    if (c.stage != DRV_STAGE_ACTIVE || c.sleeping || frame == 0) {
        return FALSE;
    }
    c.lastNowMs = nowMs;
    keyboard::FrameReport reports[keyboard::kMaxFrameReports];
    UINT32 count = 0u;
    const keyboard::FrameStatus st = keyboard::unpackFrameAuto(
        frame, len, reports, keyboard::kMaxFrameReports, &count);
    if (st == keyboard::FrameStatus::Empty) {
        ++c.stats.framesEmpty;
        return FALSE;
    }
    if (st != keyboard::FrameStatus::Reports) {
        ++c.stats.framesRejected;
        return FALSE;
    }
    ++c.stats.framesAccepted;
    for (UINT32 i = 0u; i < count; ++i) {
        (VOID)c.processDecodedReport(reports[i], nowMs);
    }
    return TRUE;
}

BOOL keyboard_poll_once(UINT64 nowMs)
{
    keyboard::KeyboardController &c = keyboard::gController;
    if (c.stage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    c.lastNowMs = nowMs;

    /* 1. Sample Hall switches (lid GPIO 80 + table GPIO 11, active-low). */
    if (c.ops.readHall != 0) {
        KeyboardHallState hs = {};
        if (c.ops.readHall(c.ops.ctx, &hs)) {
            c.updateHall(hs, nowMs);
        }
    }

    if (c.sleeping) {
        return TRUE;
    }

    /* 2. Drain pending frames when IRQ is asserted (or when IRQ callback is absent). */
    if (c.ops.i2cReadFrame != 0) {
        for (UINT32 i = 0u; i < keyboard::kMaxPollDrainFrames; ++i) {
            if (c.ops.readIrqLevel != 0 && c.ops.readIrqLevel(c.ops.ctx) == 0) {
                break;
            }
            UINT8 frame[keyboard::kRxWireFrameBytes];
            if (!c.ops.i2cReadFrame(c.ops.ctx, frame)) {
                break;
            }
            if (!keyboard_handle_frame(frame, keyboard::kRxWireFrameBytes, nowMs)) {
                break;
            }
        }
    }

    /* 3. Periodic 12 s power keep-alive while attached. */
    if (c.attached && nowMs >= c.nextKeepAliveMs) {
        if (c.sendControl(keyboard::kCmdKeyboardPower, 1u)) {
            ++c.stats.keepAlivesSent;
        }
        c.nextKeepAliveMs = nowMs + keyboard::kKeepAliveIntervalMs;
    }

    /* 4. Backlight idle timeout (FEATURE_PARAM_KB_BL_TIMEOUT_S; 0 = never auto-off). */
    if (c.blTimeoutS > 0u && c.attached && !c.hall.suppressed &&
        c.backlightLevel > 0u && c.backlightShown > 0 && nowMs >= c.lastInputMs) {
        const UINT64 timeoutMs = (UINT64)c.blTimeoutS * 1000ULL;
        if ((nowMs - c.lastInputMs) >= timeoutMs) {
            c.applyBacklightHardware(0u);
            ++c.stats.backlightTimeouts;
        }
    }

    return TRUE;
}

VOID keyboard_shutdown(VOID)
{
    keyboard::KeyboardController &c = keyboard::gController;
    if (c.stage == DRV_STAGE_INERT) {
        return;
    }
    const BOOL wasActive = (c.stage == DRV_STAGE_ACTIVE) ? TRUE : FALSE;
    const BOOL wasAttached = c.attached;
    const BOOL wasSleeping = c.sleeping;
    if (wasActive) {
        c.releaseAllInputs();
        if (wasAttached && !wasSleeping) {
            c.applyBacklightHardware(0u);
            if (c.touchpadEnabled) {
                (VOID)c.sendControl(keyboard::kCmdTouchpad, 0u);
                c.touchpadEnabled = FALSE;
            }
            if (!c.kbdReportedAsleep) {
                (VOID)c.sendControl(keyboard::kCmdKeyboardPower, 0u);
            }
        }
    }
    if (c.stage >= DRV_STAGE_INIT && c.opsBound && c.ops.powerDown != 0) {
        c.ops.powerDown(c.ops.ctx);
    }
    c.attached = FALSE;
    c.sleeping = FALSE;
    c.backlightShown = -1;
    c.stage = DRV_STAGE_INERT;
}

BOOL keyboard_latest_keyboard_report(UINT8 out9[9], UINT8 out8[8])
{
    const keyboard::KeyboardController &c = keyboard::gController;
    if (!c.hasKbReport) {
        return FALSE;
    }
    if (out9 != 0) {
        keyboard::CopyBytes(out9, c.lastKb9, keyboard::kKeyboardReportBytes);
    }
    if (out8 != 0) {
        keyboard::CopyBytes(out8, c.lastKb8, keyboard::kBootKeyboardReportBytes);
    }
    return TRUE;
}

BOOL keyboard_latest_consumer_report(UINT8 out3[3])
{
    const keyboard::KeyboardController &c = keyboard::gController;
    if (!c.hasConsumerReport) {
        return FALSE;
    }
    if (out3 != 0) {
        keyboard::CopyBytes(out3, c.lastConsumer3, keyboard::kConsumerReportBytes);
    }
    return TRUE;
}

BOOL keyboard_latest_pointer_report(UINT8 out7[7])
{
    const keyboard::KeyboardController &c = keyboard::gController;
    if (!c.hasPointerReport) {
        return FALSE;
    }
    if (out7 != 0) {
        keyboard::CopyBytes(out7, c.lastPointer7, keyboard::kPointerReportBytes);
    }
    return TRUE;
}

VOID keyboard_stats(KeyboardStats *out)
{
    if (out != 0) {
        *out = keyboard::gController.stats;
    }
}

} /* extern "C" */
