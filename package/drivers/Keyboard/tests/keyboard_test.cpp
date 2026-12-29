/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* keyboard_test.cpp — ASan/UBSan host tests for Wn8030Protocol.h, KeyboardHid.h,
 * KeyboardDriver.{h,cpp}, and KeyboardHwAdapter.{h,cpp} (with real L1 QcomTlmm,
 * QcomBitI2c, QcomRpmh, and QcomBusArbiter).
 */
#include "types.h"
#include "Wn8030Protocol.h"
#include "KeyboardHid.h"
#include "KeyboardDriver.h"
#include "KeyboardHwAdapter.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"

#include <cstdio>
#include <cstring>
#include <vector>

using namespace pianokeyboard;

static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++gChecks;                                                           \
        if (!(cond)) {                                                       \
            ++gFailures;                                                     \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                    \
    } while (0)

/* ============================================================================================
 * Frame & Touchpad Helpers
 * ============================================================================================ */

static void makeWireFrame(UINT8 type, const UINT8 *payload, UINT32 payloadLen,
                          UINT8 out[kRxWireFrameBytes])
{
    std::memset(out, 0, kRxWireFrameBytes);
    out[2] = type;
    if (payload != nullptr && payloadLen > 0u) {
        std::memcpy(out + 3u, payload, payloadLen);
    }
    finalizeWireFrame68(out);
}

static void makeAttachVendor(UINT8 out[kWnVendor22Bytes], UINT8 attachByte,
                             BOOL badChecksum = FALSE)
{
    std::memset(out, 0, kWnVendor22Bytes);
    out[0] = kReportIdVendor22;
    out[1] = 0x00u;
    out[2] = kVendorRoute0;
    out[3] = kVendorRoute1;
    out[4] = kVendorKindAttach;
    out[5] = 4u; /* payload len: bytes 6..9, checksum at byte 10 */
    out[9] = attachByte;
    out[10] = sum8(out, 10u);
    if (badChecksum) {
        out[10] ^= 0xFFu;
    }
}

static void makeSleepVendor(UINT8 out[kWnVendor22Bytes], UINT8 stateByte)
{
    std::memset(out, 0, kWnVendor22Bytes);
    out[0] = kReportIdVendor22;
    out[2] = kVendorRoute0;
    out[3] = kVendorRoute1;
    out[4] = kVendorKindSleep;
    out[5] = 1u;
    out[6] = stateByte;
    out[7] = sum8(out, 7u);
}

struct TpSlotInput {
    UINT8  flags;
    UINT8  id;
    UINT16 x;
    UINT16 y;
};

static void makeTouchReport(UINT8 buttons, UINT8 contactCount,
                            const TpSlotInput *slots, UINT32 slotCount,
                            UINT8 out[kWnTouchpadBytes])
{
    std::memset(out, 0, kWnTouchpadBytes);
    out[0] = kReportIdTouchpad;
    out[1] = buttons;
    for (UINT32 i = 0u; i < slotCount && i < kTouchpadSlots; ++i) {
        UINT8 *p = out + 2u + 8u * i;
        p[0] = slots[i].flags;
        p[1] = slots[i].id;
        putLe16(p + 4u, slots[i].x);
        putLe16(p + 6u, slots[i].y);
    }
    out[kWnTouchpadBytes - 1u] = contactCount;
}

/* ============================================================================================
 * 1. Wn8030Protocol Tests
 * ============================================================================================ */

static void testProtocol(void)
{
    /* TX 66-byte runtime command & 67-byte wire. */
    UINT8 cmd66[kPacketBytes] = {};
    CHECK(buildKeepAliveCommand(cmd66, TRUE));
    CHECK(verifyCommand66(cmd66));
    CHECK(cmd66[0] == 0x32u && cmd66[2] == 0x4Eu && cmd66[3] == 0x31u &&
          cmd66[4] == 0x80u && cmd66[5] == 0x38u && cmd66[6] == kCmdKeyboardPower &&
          cmd66[7] == 1u && cmd66[8] == 1u && cmd66[9] == sum8(cmd66 + 2u, 7u));
    cmd66[9] ^= 1u;
    CHECK(!verifyCommand66(cmd66));

    UINT8 wire67[kCommandWireBytes] = {};
    CHECK(buildControlCommandWire67(wire67, kCmdIndicator, kLedCapsOn));
    CHECK(wire67[0] == kRegRuntime && verifyCommand66(wire67 + 1u));
    CHECK(wire67[7] == kCmdIndicator && wire67[9] == kLedCapsOn);

    /* Reject over-sized TX payload (> 57 bytes). */
    UINT8 bigPayload[kMaxCmdPayloadBytes + 1u] = {};
    CHECK(!buildCommand66(cmd66, kChannelControl, kCmdBacklight, bigPayload, sizeof(bigPayload)));
    CHECK(buildCommand66(cmd66, kChannelControl, kCmdBacklight, bigPayload, kMaxCmdPayloadBytes));
    CHECK(verifyCommand66(cmd66));

    /* Backlight clamp to 100. */
    CHECK(buildBacklightCommand(cmd66, 150u));
    CHECK(cmd66[8] == 100u && verifyCommand66(cmd66));

    /* Attach command list order: power, caps, touchpad, mic off, optional backlight. */
    ControlCommand list[5] = {};
    CHECK(buildAttachCommandList(TRUE, TRUE, 50u, list) == 5u);
    CHECK(list[0].cmd == kCmdKeyboardPower && list[0].value == 1u);
    CHECK(list[1].cmd == kCmdIndicator && list[1].value == kLedCapsOn);
    CHECK(list[2].cmd == kCmdTouchpad && list[2].value == 1u);
    CHECK(list[3].cmd == kCmdIndicator && list[3].value == kLedMicOff);
    CHECK(list[4].cmd == kCmdBacklight && list[4].value == 50u);
    CHECK(buildAttachCommandList(FALSE, FALSE, 101u, list) == 4u);
    CHECK(list[1].value == kLedCapsOff && list[2].value == 0u);

    /* Active-low Hall polarity. */
    CHECK(hallActiveFromRaw(FALSE, TRUE) == TRUE);
    CHECK(hallActiveFromRaw(TRUE, TRUE) == FALSE);
    CHECK(hallOpenFromRaw(TRUE, TRUE) == TRUE);
    CHECK(hallOpenFromRaw(FALSE, TRUE) == FALSE);
    CHECK(hallActiveFromRaw(TRUE, FALSE) == TRUE);

    /* RX 68-byte wire & 66-byte inner packet parsing. */
    UINT8 kb[kWnKeyboardBytes] = { kReportIdKeyboard, 0x02u, 0x00u, 0x04u, 0, 0, 0, 0, 0 };
    UINT8 wire[kRxWireFrameBytes] = {};
    makeWireFrame(kFrameType39, kb, sizeof(kb), wire);
    CHECK(verifyWireFrame68Checksum(wire));
    CHECK(verifyPacket66Checksum(wire + 2u));

    FrameReport reports[kMaxFrameReports] = {};
    UINT32 count = 0u;
    CHECK(unpackFrameAuto(wire, kRxWireFrameBytes, reports, kMaxFrameReports, &count) ==
          FrameStatus::Reports);
    CHECK(count == 1u && reports[0].id == kReportIdKeyboard && reports[0].length == 9u);

    /* 66-byte inner packet direct unpack. */
    CHECK(unpackFrameAuto(wire + 2u, kPacketBytes, reports, kMaxFrameReports, &count) ==
          FrameStatus::Reports);
    CHECK(count == 1u && reports[0].id == kReportIdKeyboard);

    /* Bad length, empty, bad magic, bad type, bad checksum. */
    CHECK(unpackFrameAuto(wire, 12u, reports, kMaxFrameReports, &count) == FrameStatus::BadLength);
    UINT8 emptyWire[kRxWireFrameBytes] = {};
    CHECK(unpackWireFrame68(emptyWire, reports, kMaxFrameReports, &count) == FrameStatus::Empty);
    emptyWire[0] = 0xFFu;
    CHECK(unpackWireFrame68(emptyWire, reports, kMaxFrameReports, &count) == FrameStatus::Empty);
    UINT8 badMagic[kRxWireFrameBytes] = {};
    std::memcpy(badMagic, wire, kRxWireFrameBytes);
    badMagic[0] = 0x12u;
    CHECK(unpackWireFrame68(badMagic, reports, kMaxFrameReports, &count) == FrameStatus::BadMagic);
    UINT8 badType[kRxWireFrameBytes] = {};
    makeWireFrame(0x22u, kb, sizeof(kb), badType);
    CHECK(unpackWireFrame68(badType, reports, kMaxFrameReports, &count) == FrameStatus::BadType);
    UINT8 badSum[kRxWireFrameBytes] = {};
    std::memcpy(badSum, wire, kRxWireFrameBytes);
    badSum[kRxWireFrameBytes - 1u] ^= 0x01u;
    CHECK(unpackWireFrame68(badSum, reports, kMaxFrameReports, &count) == FrameStatus::BadChecksum);

    /* Unknown report ID & overrun. */
    UINT8 unk = 0x7Au;
    makeWireFrame(kFrameType4A, &unk, 1u, badSum);
    CHECK(unpackWireFrame68(badSum, reports, kMaxFrameReports, &count) == FrameStatus::UnknownId);
    /* Place touchpad directly after two reports with zero gap so loop reaches it. */
    std::memset(badSum, 0, kRxWireFrameBytes);
    badSum[2] = kFrameType5B;
    badSum[3] = kReportIdVendor23; /* 32 bytes: 3..34 */
    badSum[35] = kReportIdVendor23; /* 32 bytes: 35..66 -> overruns end=67? 32 == 67-35 ok */
    finalizeWireFrame68(badSum);
    CHECK(unpackWireFrame68(badSum, reports, kMaxFrameReports, &count) == FrameStatus::Reports);
    badSum[3] = kReportIdMouse;    /* 8 bytes: 3..10 */
    badSum[11] = kReportIdVendor23; /* 32 bytes: 11..42 */
    badSum[43] = kReportIdTouchpad; /* 27 bytes needed, only 24 left */
    finalizeWireFrame68(badSum);
    CHECK(unpackWireFrame68(badSum, reports, kMaxFrameReports, &count) == FrameStatus::Overrun);

    /* Atomic preflight: bad touchpad count (>5) and bad attach checksum reject frame. */
    UINT8 tpBad[kWnTouchpadBytes] = {};
    makeTouchReport(0u, 6u, nullptr, 0u, tpBad);
    UINT8 mixed[kWnKeyboardBytes + kWnTouchpadBytes] = {};
    std::memcpy(mixed, kb, kWnKeyboardBytes);
    std::memcpy(mixed + kWnKeyboardBytes, tpBad, kWnTouchpadBytes);
    makeWireFrame(kFrameType6C, mixed, sizeof(mixed), badSum);
    CHECK(unpackWireFrame68(badSum, reports, kMaxFrameReports, &count) == FrameStatus::BadPayload);
    CHECK(count == 0u);

    UINT8 attBad[kWnVendor22Bytes] = {};
    makeAttachVendor(attBad, 0x23u, TRUE);
    makeWireFrame(kFrameType39, attBad, sizeof(attBad), badSum);
    CHECK(unpackWireFrame68(badSum, reports, kMaxFrameReports, &count) == FrameStatus::BadPayload);

    /* Valid attach/detach/sleep vendor decode. */
    UINT8 attOk[kWnVendor22Bytes] = {};
    makeAttachVendor(attOk, 0x23u, FALSE);
    makeWireFrame(kFrameType39, attOk, sizeof(attOk), wire);
    CHECK(unpackWireFrame68(wire, reports, kMaxFrameReports, &count) == FrameStatus::Reports);
    INT32 att = -1, kbdSleep = -1;
    UINT8 raw = 0u;
    CHECK(decodeVendor(reports[0], &att, &raw, &kbdSleep) == VendorKind::Attach);
    CHECK(att == 1 && raw == 0x23u);

    makeAttachVendor(attOk, 0x22u, FALSE);
    makeWireFrame(kFrameType39, attOk, sizeof(attOk), wire);
    CHECK(unpackWireFrame68(wire, reports, kMaxFrameReports, &count) == FrameStatus::Reports);
    CHECK(decodeVendor(reports[0], &att, &raw, &kbdSleep) == VendorKind::Attach && att == 0);

    UINT8 slp[kWnVendor22Bytes] = {};
    makeSleepVendor(slp, 0u);
    makeWireFrame(kFrameType39, slp, sizeof(slp), wire);
    CHECK(unpackWireFrame68(wire, reports, kMaxFrameReports, &count) == FrameStatus::Reports);
    CHECK(decodeVendor(reports[0], &att, &raw, &kbdSleep) == VendorKind::SleepState &&
          kbdSleep == 0);
}

/* ============================================================================================
 * 2. KeyboardHid: Keyboard, Consumer & 3-Slot Touchpad/Clickpad Edge Cases
 * ============================================================================================ */

static void testHidKeyboardConsumer(void)
{
    CHECK(kKeyboardHidDescriptor[0] == 0x05u && kKeyboardHidDescriptor[1] == 0x01u);
    CHECK(kConsumerHidDescriptor[0] == 0x05u && kConsumerHidDescriptor[1] == 0x0Cu);
    CHECK(kTouchpadHidDescriptor.length > 50u && kTouchpadHidDescriptor.length <= 112u);

    KeyboardReportEncoder enc = {};
    enc.reset();
    UINT8 wnKey[kWnKeyboardBytes] = { kReportIdKeyboard, 0x02u, 0u, 0x04u, 0x05u, 0, 0, 0, 0 };
    UINT8 rep9[kKeyboardReportBytes] = {};
    UINT8 rep8[kBootKeyboardReportBytes] = {};
    BOOL newKey = FALSE;
    enc.processReport(wnKey, rep9, rep8, &newKey);
    CHECK(newKey == TRUE);
    CHECK(rep9[0] == 0x05u && rep9[1] == 0x02u && rep9[3] == 0x04u && rep9[4] == 0x05u);
    CHECK(rep8[0] == 0x02u && rep8[2] == 0x04u && rep8[3] == 0x05u);
    /* NKRO bits: Left Shift (0xE1), A (0x04), B (0x05). */
    CHECK((enc.nkroBitmap()[0xE1u >> 3] & (1u << (0xE1u & 7u))) != 0u);
    CHECK((enc.nkroBitmap()[0] & ((1u << 4) | (1u << 5))) == ((1u << 4) | (1u << 5)));

    /* ErrorRollOver preserves keys while updating modifiers. */
    UINT8 rollover[kWnKeyboardBytes] = { kReportIdKeyboard, 0x01u, 0u, 0x01u, 0x01u, 0, 0, 0, 0 };
    enc.processReport(rollover, rep9, rep8, &newKey);
    CHECK(newKey == FALSE);
    CHECK(rep9[1] == 0x01u && rep9[3] == 0x04u && rep9[4] == 0x05u);

    /* Release clears everything. */
    enc.encodeRelease(rep9, rep8);
    CHECK(!enc.anyPressed() && rep9[1] == 0u && rep9[3] == 0u && enc.nkroBitmap()[0] == 0u);

    /* LED output report parsing (2-byte and 1-byte). */
    BOOL caps = FALSE;
    UINT8 led2[2] = { kReportIdKeyboard, kHidLedCapsLock };
    CHECK(parseLedOutputReport(led2, 2u, &caps) && caps == TRUE);
    UINT8 led1[1] = { 0x00u };
    CHECK(parseLedOutputReport(led1, 1u, &caps) && caps == FALSE);
    CHECK(!parseLedOutputReport(led2, 3u, &caps));

    /* Consumer 5B -> 3B encoding. */
    UINT8 wnCons[kWnConsumerBytes] = { kReportIdConsumer, 0x79u, 0x00u, 0x00u, 0x00u };
    UINT8 cons3[kConsumerReportBytes] = {};
    UINT16 usage = 0u;
    encodeConsumerReport(wnCons, cons3, &usage);
    CHECK(usage == kUsageKbdBlUp && cons3[0] == kReportIdConsumer &&
          cons3[1] == 0x79u && cons3[2] == 0x00u);
    encodeConsumerRelease(cons3);
    CHECK(cons3[0] == kReportIdConsumer && cons3[1] == 0u && cons3[2] == 0u);
}

static void testHidTouchpadClickpad(void)
{
    TouchpadDecoder dec = {};
    dec.reset();
    UINT8 out[2][kPointerReportBytes] = {};
    UINT8 tp[kWnTouchpadBytes] = {};

    /* 1. 1-finger isotropic motion (dy=30 -> 20 counts via 2/3 ratio). */
    TpSlotInput s1[1] = { { 0x07u, 1u, 1000u, 1000u } };
    makeTouchReport(0u, 1u, s1, 1u, tp);
    CHECK(dec.processTouchpad(tp, 100u, out) == 0u);
    s1[0].x = 1015u;
    s1[0].y = 1030u;
    makeTouchReport(0u, 1u, s1, 1u, tp);
    CHECK(dec.processTouchpad(tp, 108u, out) == 1u);
    CHECK((INT16)le16(out[0] + 1u) == 15 && (INT16)le16(out[0] + 3u) == 20);

    /* 2. Finger-count change & slot reordering produce zero cursor jump. */
    TpSlotInput s2[2] = { { 0x07u, 2u, 2000u, 1000u }, { 0x07u, 1u, 1015u, 1030u } };
    makeTouchReport(0u, 2u, s2, 2u, tp);
    CHECK(dec.processTouchpad(tp, 116u, out) == 0u);
    /* Swap slots while keeping exact same coordinates. */
    TpSlotInput s2Swapped[2] = { s2[1], s2[0] };
    makeTouchReport(0u, 2u, s2Swapped, 2u, tp);
    CHECK(dec.processTouchpad(tp, 124u, out) == 0u);

    /* 3. Continuation frame (count 4 then 0) must NOT lift fingers. */
    TpSlotInput s3[3] = {
        { 0x07u, 1u, 1015u, 1030u },
        { 0x07u, 2u, 2000u, 1000u },
        { 0x07u, 3u, 1500u, 900u }
    };
    makeTouchReport(0u, 4u, s3, 3u, tp);
    (void)dec.processTouchpad(tp, 132u, out);
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 134u, out) == 0u);
    CHECK(dec.continuations() == 1u && dec.activeFingers() == 3u);

    /* Corrupt contactCount (>5) rejected cleanly. */
    makeTouchReport(0u, 6u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 140u, out) == 0u);

    /* Lift all. */
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    (void)dec.processTouchpad(tp, 500u, out);

    /* 4. Tap-to-click: 1-finger Left, 2-finger Right, 3-finger Middle. */
    dec.reset();
    TpSlotInput tap1[1] = { { 0x07u, 1u, 500u, 500u } };
    makeTouchReport(0u, 1u, tap1, 1u, tp);
    CHECK(dec.processTouchpad(tp, 1000u, out) == 0u);
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 1050u, out) == 2u);
    CHECK(out[0][0] == 1u && out[1][0] == 0u);

    TpSlotInput tap2[2] = { { 0x07u, 1u, 500u, 500u }, { 0x07u, 2u, 700u, 500u } };
    makeTouchReport(0u, 2u, tap2, 2u, tp);
    CHECK(dec.processTouchpad(tp, 1200u, out) == 0u);
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 1260u, out) == 2u);
    CHECK(out[0][0] == 2u && out[1][0] == 0u);

    TpSlotInput tap3[3] = {
        { 0x07u, 1u, 500u, 500u }, { 0x07u, 2u, 700u, 500u }, { 0x07u, 3u, 900u, 500u }
    };
    makeTouchReport(0u, 3u, tap3, 3u, tp);
    CHECK(dec.processTouchpad(tp, 1400u, out) == 0u);
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 1450u, out) == 2u);
    CHECK(out[0][0] == 4u && out[1][0] == 0u);

    /* Tap rejected if duration > 220 ms. */
    makeTouchReport(0u, 1u, tap1, 1u, tp);
    CHECK(dec.processTouchpad(tp, 2000u, out) == 0u);
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 2300u, out) == 0u);

    /* 5. Palm rejection: finger turning into unconfident palm disqualifies tap. */
    makeTouchReport(0u, 1u, tap1, 1u, tp);
    CHECK(dec.processTouchpad(tp, 3000u, out) == 0u);
    TpSlotInput palm1[1] = { { 0x03u, 1u, 500u, 500u } }; /* tip=1, conf=0 */
    makeTouchReport(0u, 1u, palm1, 1u, tp);
    CHECK(dec.processTouchpad(tp, 3020u, out) == 0u);
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 3040u, out) == 0u);

    /* 6. Resting thumb + index click registers as Left click (thumb ignored). */
    dec.reset();
    TpSlotInput thumbIdx[2] = {
        { 0x07u, 1u, 1200u, 1900u }, /* bottom fifth: >= 1708 */
        { 0x07u, 2u, 1250u, 800u }   /* active finger above */
    };
    makeTouchReport(0u, 2u, thumbIdx, 2u, tp);
    CHECK(dec.processTouchpad(tp, 4000u, out) == 0u);
    CHECK(dec.activeFingers() == 1u);
    makeTouchReport(0x01u, 2u, thumbIdx, 2u, tp);
    CHECK(dec.processTouchpad(tp, 4010u, out) == 1u && out[0][0] == 1u); /* Left! */
    /* Motion suppressed during 50 ms press settle window. */
    thumbIdx[1].x = 1280u;
    makeTouchReport(0x01u, 2u, thumbIdx, 2u, tp);
    CHECK(dec.processTouchpad(tp, 4030u, out) == 0u);
    /* Button stays latched even if index lifts while physical clickpad held. */
    TpSlotInput onlyThumb[1] = { { 0x07u, 1u, 1600u, 1900u } };
    makeTouchReport(0x01u, 1u, onlyThumb, 1u, tp);
    CHECK(dec.processTouchpad(tp, 4080u, out) == 0u && dec.buttons() == 1u);
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 4100u, out) == 1u && out[0][0] == 0u);

    /* 7. Close 2-finger click -> Right; wide (>45 mm = 1530 counts) 2-finger click -> Left. */
    TpSlotInput close2[2] = { { 0x07u, 1u, 1000u, 800u }, { 0x07u, 2u, 1300u, 800u } };
    makeTouchReport(0x01u, 2u, close2, 2u, tp);
    CHECK(dec.processTouchpad(tp, 5000u, out) == 1u && out[0][0] == 2u);
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 5050u, out) == 1u && out[0][0] == 0u);

    TpSlotInput wide2[2] = { { 0x07u, 1u, 200u, 800u }, { 0x07u, 2u, 2200u, 800u } };
    makeTouchReport(0x01u, 2u, wide2, 2u, tp);
    CHECK(dec.processTouchpad(tp, 5200u, out) == 1u && out[0][0] == 1u);
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    CHECK(dec.processTouchpad(tp, 5250u, out) == 1u && out[0][0] == 0u);

    /* 8. Two-finger vertical natural scroll (fingers up -> wheel positive) + axis lock. */
    dec.reset();
    TpSlotInput sc[2] = { { 0x07u, 1u, 1000u, 1000u }, { 0x07u, 2u, 1200u, 1000u } };
    makeTouchReport(0u, 2u, sc, 2u, tp);
    CHECK(dec.processTouchpad(tp, 6000u, out) == 0u);
    sc[0].y = 900u; sc[1].y = 900u; /* dy = -100 -> -200/3 = -66 X counts, locks vertical */
    sc[0].x = 1005u; sc[1].x = 1205u;
    makeTouchReport(0u, 2u, sc, 2u, tp);
    CHECK(dec.processTouchpad(tp, 6016u, out) == 1u);
    CHECK(dec.scrollLockAxis() == 1u);
    CHECK((INT8)out[0][5] > 0 && (INT8)out[0][6] == 0);

    /* Horizontal scroll axis lock (AC Pan). */
    makeTouchReport(0u, 0u, nullptr, 0u, tp);
    (void)dec.processTouchpad(tp, 6100u, out);
    TpSlotInput hsc[2] = { { 0x07u, 1u, 1000u, 1000u }, { 0x07u, 2u, 1200u, 1000u } };
    makeTouchReport(0u, 2u, hsc, 2u, tp);
    CHECK(dec.processTouchpad(tp, 6200u, out) == 0u);
    hsc[0].x = 1060u; hsc[1].x = 1260u;
    makeTouchReport(0u, 2u, hsc, 2u, tp);
    CHECK(dec.processTouchpad(tp, 6216u, out) == 1u);
    CHECK(dec.scrollLockAxis() == 2u);
    CHECK((INT8)out[0][5] == 0 && (INT8)out[0][6] > 0);

    /* 9. Disable-while-typing suppresses move, still permits mechanical press. */
    dec.reset();
    dec.notifyKeyTyped(7000u);
    TpSlotInput dwt[1] = { { 0x07u, 1u, 1000u, 1000u } };
    makeTouchReport(0u, 1u, dwt, 1u, tp);
    CHECK(dec.processTouchpad(tp, 7100u, out) == 0u);
    dwt[0].x = 1050u;
    makeTouchReport(0u, 1u, dwt, 1u, tp);
    CHECK(dec.processTouchpad(tp, 7116u, out) == 0u);
    makeTouchReport(0x01u, 1u, dwt, 1u, tp);
    CHECK(dec.processTouchpad(tp, 7124u, out) == 1u && out[0][0] == 1u);

    /* 10. Relative mouse passthrough with wheel clamp. */
    UINT8 mouse[kWnMouseBytes] = { kReportIdMouse, 0x03u, 0x05u, 0x00u, 0xFCu, 0xFFu, 0x00u, 0x02u };
    UINT8 mOut[kPointerReportBytes] = {};
    TouchpadDecoder::processMouse(mouse, mOut);
    CHECK(mOut[0] == 0x03u && (INT16)le16(mOut + 1u) == 5 &&
          (INT16)le16(mOut + 3u) == -4 && (INT8)mOut[5] == 127 && mOut[6] == 0);
}

/* ============================================================================================
 * 3. KeyboardDriver Stage Ladder, Keep-Alive, Backlight Timeout, Hall Suppression & Sleep
 * ============================================================================================ */

struct FakeDriverCtx {
    UINT32 surveyCalls;
    UINT32 probeCalls;
    UINT32 powerDownCalls;
    BOOL   probeOk;
    KeyboardHallState hall;
    INT32  irqLevel;
    UINT32 sleepLineCalls;
    BOOL   sleepLineAsserted;
    UINT64 nowMs;
    std::vector<std::pair<UINT8, UINT8>> cmds;
    std::vector<std::vector<UINT8>> rxQueue;
    UINT32 kbDeliveries;
    UINT32 consDeliveries;
    UINT32 ptrDeliveries;
    UINT8  lastKb9[kKeyboardReportBytes];
    UINT8  lastPtr7[kPointerReportBytes];
};

static BOOL fdSurvey(VOID *ctx, KeyboardSurveySnapshot *out)
{
    FakeDriverCtx *f = static_cast<FakeDriverCtx *>(ctx);
    ++f->surveyCalls;
    *out = {};
    out->hall = f->hall;
    return TRUE;
}
static BOOL fdProbe(VOID *ctx)
{
    FakeDriverCtx *f = static_cast<FakeDriverCtx *>(ctx);
    ++f->probeCalls;
    return f->probeOk;
}
static VOID fdPowerDown(VOID *ctx) { ++static_cast<FakeDriverCtx *>(ctx)->powerDownCalls; }
static BOOL fdReadHall(VOID *ctx, KeyboardHallState *out)
{
    *out = static_cast<FakeDriverCtx *>(ctx)->hall;
    return TRUE;
}
static INT32 fdReadIrq(VOID *ctx) { return static_cast<FakeDriverCtx *>(ctx)->irqLevel; }
static BOOL fdSleepLine(VOID *ctx, BOOL assertSleep)
{
    FakeDriverCtx *f = static_cast<FakeDriverCtx *>(ctx);
    ++f->sleepLineCalls;
    f->sleepLineAsserted = assertSleep;
    if (!assertSleep) {
        f->irqLevel = 1;
    }
    return TRUE;
}
static BOOL fdWriteCmd(VOID *ctx, const UINT8 cmd66[66])
{
    FakeDriverCtx *f = static_cast<FakeDriverCtx *>(ctx);
    f->cmds.push_back({ cmd66[6], cmd66[8] });
    return TRUE;
}
static BOOL fdReadFrame(VOID *ctx, UINT8 outFrame68[68])
{
    FakeDriverCtx *f = static_cast<FakeDriverCtx *>(ctx);
    if (f->rxQueue.empty()) {
        return FALSE;
    }
    std::memcpy(outFrame68, f->rxQueue.front().data(), kRxWireFrameBytes);
    f->rxQueue.erase(f->rxQueue.begin());
    return TRUE;
}
static VOID fdSleepMs(VOID *ctx, UINT32 ms)
{
    FakeDriverCtx *f = static_cast<FakeDriverCtx *>(ctx);
    f->nowMs += ms;
}
static UINT64 fdNowMs(VOID *ctx) { return static_cast<FakeDriverCtx *>(ctx)->nowMs; }
static VOID fdOnKb(VOID *ctx, const UINT8 r9[9], const UINT8 *)
{
    FakeDriverCtx *f = static_cast<FakeDriverCtx *>(ctx);
    ++f->kbDeliveries;
    std::memcpy(f->lastKb9, r9, 9u);
}
static VOID fdOnCons(VOID *ctx, const UINT8 *)
{
    ++static_cast<FakeDriverCtx *>(ctx)->consDeliveries;
}
static VOID fdOnPtr(VOID *ctx, const UINT8 r7[7])
{
    FakeDriverCtx *f = static_cast<FakeDriverCtx *>(ctx);
    ++f->ptrDeliveries;
    std::memcpy(f->lastPtr7, r7, 7u);
}

static KeyboardPlatformOps makeFakeOps(FakeDriverCtx *f)
{
    KeyboardPlatformOps ops = {};
    ops.ctx = f;
    ops.surveyReadOnly = fdSurvey;
    ops.powerUpAndProbe = fdProbe;
    ops.powerDown = fdPowerDown;
    ops.readHall = fdReadHall;
    ops.readIrqLevel = fdReadIrq;
    ops.setSleepLine = fdSleepLine;
    ops.i2cWriteCommand = fdWriteCmd;
    ops.i2cReadFrame = fdReadFrame;
    ops.sleepMs = fdSleepMs;
    ops.nowMs = fdNowMs;
    ops.onKeyboardReport = fdOnKb;
    ops.onConsumerReport = fdOnCons;
    ops.onPointerReport = fdOnPtr;
    return ops;
}

static void testDriverStagesAndRuntime(void)
{
    FakeDriverCtx f = {};
    f.probeOk = TRUE;
    f.hall = { TRUE, FALSE, TRUE, FALSE, FALSE };
    f.irqLevel = 0;
    f.nowMs = 1000u;
    const KeyboardPlatformOps ops = makeFakeOps(&f);

    /* Stage 0: zero callbacks touched. */
    bootArgsStoreReset();
    piano_keyboard_bind_ops(&ops);
    CHECK(piano_keyboard_init() == FALSE);
    CHECK(piano_keyboard_stage() == DRV_STAGE_INERT);
    CHECK(f.surveyCalls == 0u && f.probeCalls == 0u && f.cmds.empty());

    /* Stage 1: strictly surveyReadOnly. */
    CHECK(bootArgsStoreInit("piano-kb=1", ""));
    CHECK(piano_keyboard_init() == TRUE);
    CHECK(piano_keyboard_stage() == DRV_STAGE_SURVEY);
    CHECK(f.surveyCalls == 1u && f.probeCalls == 0u && f.cmds.empty());
    CHECK(piano_keyboard_set_backlight(50u) == FALSE);

    /* Stage 2 probe failure -> calls powerDown and stays INERT. */
    f.probeOk = FALSE;
    CHECK(bootArgsStoreInit("piano-kb=2", ""));
    CHECK(piano_keyboard_init() == FALSE);
    CHECK(piano_keyboard_stage() == DRV_STAGE_INERT);
    CHECK(f.probeCalls == 1u && f.powerDownCalls == 1u);

    /* Stage 3 with 5 s backlight timeout. */
    f.probeOk = TRUE;
    f.cmds.clear();
    CHECK(bootArgsStoreInit("piano-kb=3 piano-kb-bl-timeout=5", ""));
    CHECK(piano_keyboard_init() == TRUE);
    CHECK(piano_keyboard_stage() == DRV_STAGE_ACTIVE);

    /* Attach frame -> sends power/caps/touchpad/mic/backlight. */
    UINT8 att[kWnVendor22Bytes] = {};
    makeAttachVendor(att, 0x23u);
    UINT8 wire[kRxWireFrameBytes] = {};
    makeWireFrame(kFrameType39, att, sizeof(att), wire);
    CHECK(piano_keyboard_handle_frame(wire, kRxWireFrameBytes, 1000u));
    CHECK(piano_keyboard_attached() == TRUE);
    CHECK(f.cmds.size() == 5u);
    CHECK(f.cmds[0].first == kCmdKeyboardPower && f.cmds[0].second == 1u);
    CHECK(f.cmds[2].first == kCmdTouchpad && f.cmds[2].second == 1u);
    CHECK(f.cmds[4].first == kCmdBacklight && f.cmds[4].second == 0u);

    /* Set backlight 60% and Caps LED on. */
    f.cmds.clear();
    CHECK(piano_keyboard_set_backlight(60u));
    CHECK(piano_keyboard_backlight_level() == 60u && piano_keyboard_backlight_active());
    CHECK(piano_keyboard_set_caps_led(TRUE));
    CHECK(piano_keyboard_caps_led() == TRUE);
    CHECK(f.cmds.size() == 2u && f.cmds[0].first == kCmdBacklight && f.cmds[0].second == 60u);
    CHECK(f.cmds[1].first == kCmdIndicator && f.cmds[1].second == kLedCapsOn);

    /* Backlight idle timeout at +5000 ms. */
    f.cmds.clear();
    CHECK(piano_keyboard_poll_once(5999u));
    CHECK(piano_keyboard_backlight_active() == TRUE);
    CHECK(piano_keyboard_poll_once(6000u));
    CHECK(piano_keyboard_backlight_active() == FALSE);
    CHECK(f.cmds.size() == 1u && f.cmds[0].first == kCmdBacklight && f.cmds[0].second == 0u);

    /* Keypress restores backlight & updates keyboard report. */
    f.cmds.clear();
    UINT8 keyDown[kWnKeyboardBytes] = { kReportIdKeyboard, 0x02u, 0u, 0x04u, 0, 0, 0, 0, 0 };
    makeWireFrame(kFrameType4A, keyDown, sizeof(keyDown), wire);
    CHECK(piano_keyboard_handle_frame(wire, kRxWireFrameBytes, 7000u));
    CHECK(piano_keyboard_backlight_active() == TRUE);
    CHECK(f.lastKb9[3] == 0x04u);

    /* Consumer backlight step down (0x7A: 60 -> 50) & toggle (0x7C: 50 -> 0 -> 50). */
    UINT8 cons[kWnConsumerBytes] = { kReportIdConsumer, 0x7Au, 0x00u, 0u, 0u };
    makeWireFrame(kFrameType4A, cons, sizeof(cons), wire);
    CHECK(piano_keyboard_handle_frame(wire, kRxWireFrameBytes, 7500u));
    CHECK(piano_keyboard_backlight_level() == 50u);
    cons[1] = 0x7Cu;
    makeWireFrame(kFrameType4A, cons, sizeof(cons), wire);
    CHECK(piano_keyboard_handle_frame(wire, kRxWireFrameBytes, 7600u));
    CHECK(piano_keyboard_backlight_level() == 0u);
    CHECK(piano_keyboard_handle_frame(wire, kRxWireFrameBytes, 7700u));
    CHECK(piano_keyboard_backlight_level() == 50u);

    /* 5 s backlight timeout fires at 7700 + 5000 = 12700; 12 s keep-alive at 1000 + 12000 = 13000. */
    f.cmds.clear();
    CHECK(piano_keyboard_poll_once(12700u));
    CHECK(f.cmds.size() == 1u && f.cmds[0].first == kCmdBacklight && f.cmds[0].second == 0u);
    CHECK(piano_keyboard_backlight_active() == FALSE);
    f.cmds.clear();
    CHECK(piano_keyboard_poll_once(12999u));
    CHECK(f.cmds.empty());
    CHECK(piano_keyboard_poll_once(13000u));
    CHECK(f.cmds.size() == 1u && f.cmds[0].first == kCmdKeyboardPower && f.cmds[0].second == 1u);

    /* Lid hall close suppresses input, releases held key, turns off BL + TP. */
    f.cmds.clear();
    f.hall.lidClosed = TRUE;
    CHECK(piano_keyboard_poll_once(14000u));
    CHECK(piano_keyboard_is_suppressed() == TRUE);
    CHECK(f.lastKb9[1] == 0u && f.lastKb9[3] == 0u); /* released! */
    CHECK(piano_keyboard_handle_frame(wire, kRxWireFrameBytes, 14100u)); /* suppressed consumer */
    KeyboardStats st = {};
    piano_keyboard_stats(&st);
    CHECK(st.suppressedReports == 1u && st.hallSuppressEvents == 1u);

    /* Reopen lid -> restores TP + BL; table hall fold suppresses again. */
    f.cmds.clear();
    f.hall.lidClosed = FALSE;
    CHECK(piano_keyboard_poll_once(15000u));
    CHECK(piano_keyboard_is_suppressed() == FALSE);
    CHECK(piano_keyboard_backlight_active() == TRUE);
    f.hall.tableFolded = TRUE;
    CHECK(piano_keyboard_poll_once(16000u));
    CHECK(piano_keyboard_is_suppressed() == TRUE);
    f.hall.tableFolded = FALSE;
    CHECK(piano_keyboard_poll_once(17000u));
    CHECK(piano_keyboard_is_suppressed() == FALSE);

    /* Vendor 0x28=0 (already asleep) skips 0x25=0 on sleep transition. */
    UINT8 slp0[kWnVendor22Bytes] = {};
    makeSleepVendor(slp0, 0u);
    makeWireFrame(kFrameType39, slp0, sizeof(slp0), wire);
    CHECK(piano_keyboard_handle_frame(wire, kRxWireFrameBytes, 18000u));
    f.cmds.clear();
    CHECK(piano_keyboard_set_sleep(TRUE, 18000u));
    CHECK(piano_keyboard_is_sleeping() == TRUE && f.sleepLineAsserted == TRUE);
    BOOL sawPowerOff = FALSE;
    for (const auto &c : f.cmds) {
        if (c.first == kCmdKeyboardPower && c.second == 0u) {
            sawPowerOff = TRUE;
        }
    }
    CHECK(!sawPowerOff);
    /* Frames rejected while sleeping. */
    CHECK(!piano_keyboard_handle_frame(wire, kRxWireFrameBytes, 18500u));

    /* Wake releases sleep line and restores attach commands. */
    f.cmds.clear();
    CHECK(piano_keyboard_set_sleep(FALSE, 19000u));
    CHECK(piano_keyboard_is_sleeping() == FALSE && f.sleepLineAsserted == FALSE);
    CHECK(f.cmds.size() == 5u && f.cmds[0].first == kCmdKeyboardPower && f.cmds[0].second == 1u);

    /* Timeout = 0 never auto-offs backlight. */
    piano_keyboard_shutdown();
    CHECK(piano_keyboard_stage() == DRV_STAGE_INERT);
    CHECK(bootArgsStoreInit("piano-kb=3 piano-kb-bl-timeout=0", ""));
    CHECK(piano_keyboard_init() == TRUE);
    makeAttachVendor(att, 0x23u);
    makeWireFrame(kFrameType39, att, sizeof(att), wire);
    CHECK(piano_keyboard_handle_frame(wire, kRxWireFrameBytes, 0u));
    CHECK(piano_keyboard_set_backlight(80u));
    CHECK(piano_keyboard_poll_once(900000u));
    CHECK(piano_keyboard_backlight_active() == TRUE);

    piano_keyboard_shutdown();
    piano_keyboard_bind_ops(nullptr);
}

/* ============================================================================================
 * 4. KeyboardHwAdapter Full L1 Integration (Fake TLMM + Bit-Bang I2C Slave + cmd-db + RSC)
 * ============================================================================================ */

struct FakeL1Rig {
    UINT32 tlmmRegs[kHwTlmmMinSpan / 4u];
    UINT8  cmdDb[0x1000];
    UINT32 rscRegs[0x2000 / 4u];
    UINT32 tlmmWrites;
    UINT32 rscWrites;
    UINT32 powerEvents;

    /* Event log to verify exact ordering (e.g. SDA/SCL PULL_NONE before rail disable). */
    std::vector<const char *> events;
    struct RpmhCmdRec { UINT32 addr; UINT32 data; UINT32 tag; };
    std::vector<RpmhCmdRec> rpmhCmds;
    QcomBusArbiter arbiter;

    /* Simulated bit-bang I2C slave on GPIO 56 (SDA) / GPIO 57 (SCL). */
    BOOL   mcuPresent;
    BOOL   bootRomMode;
    UINT8  rxFrame[kRxWireFrameBytes];
    std::vector<UINT8> lastWriteBytes;
    BOOL   prevSda;
    BOOL   prevScl;
    BOOL   slaveDriveLow;
    enum State { Idle, Addr, RxByte, TxByte, RxAck, TxAck } state;
    UINT8  shift;
    UINT32 bitIdx;
    BOOL   isRead;
    UINT8  regSelected;
    UINT32 txIdx;
    std::vector<UINT8> curTx;

    void reset(BOOL present, BOOL bootRom)
    {
        std::memset(tlmmRegs, 0, sizeof(tlmmRegs));
        std::memset(cmdDb, 0, sizeof(cmdDb));
        std::memset(rscRegs, 0, sizeof(rscRegs));
        tlmmWrites = 0u;
        rscWrites = 0u;
        powerEvents = 0u;
        events.clear();
        rpmhCmds.clear();
        lastWriteBytes.clear();
        qcomBusArbiterReset(&arbiter);

        /* Default Hall GPIOs HIGH (open / not folded). */
        tlmmRegs[(BOARD_PIN_HALL_LID_GPIO * BOARD_TLMM_GPIO_STRIDE + 4u) >> 2] = 1u;
        tlmmRegs[(BOARD_PIN_HALL_TABLE_GPIO * BOARD_TLMM_GPIO_STRIDE + 4u) >> 2] = 1u;

        /* Build AOP cmd-db with "ldob11" @ 0x30000 and "ldob14" @ 0x40000. */
        putLe32(cmdDb + 4u, QCOM_RPMH_CMD_DB_MAGIC);
        putLe16(cmdDb + 8u, 1u);
        putLe16(cmdDb + 10u, 0u);
        putLe16(cmdDb + 12u, 0x200u);
        putLe16(cmdDb + 14u, 2u);
        std::memcpy(cmdDb + 144u, "ldob11", 6u);
        putLe32(cmdDb + 144u + 16u, 0x30000u);
        std::memcpy(cmdDb + 144u + 24u, "ldob14", 6u);
        putLe32(cmdDb + 144u + 24u + 16u, 0x40000u);

        /* RSC DRV2 v3: 3 active TCS, 4 cmds each. */
        rscRegs[0] = 0x00030000u;
        rscRegs[0xCu / 4u] = (3u << 12) | (4u << 27);

        mcuPresent = present;
        bootRomMode = bootRom;
        std::memset(rxFrame, 0, sizeof(rxFrame));
        rxFrame[0] = kRxMagic;
        rxFrame[1] = kRxLenByte;
        finalizeWireFrame68(rxFrame);
        prevSda = TRUE;
        prevScl = TRUE;
        slaveDriveLow = FALSE;
        state = Idle;
        shift = 0u;
        bitIdx = 0u;
        isRead = FALSE;
        regSelected = 0u;
        txIdx = 0u;
        curTx.clear();
    }

    BOOL masterLineHigh(UINT32 gpio) const
    {
        const UINT32 cfg = tlmmRegs[(gpio * BOARD_TLMM_GPIO_STRIDE) >> 2];
        const UINT32 io = tlmmRegs[(gpio * BOARD_TLMM_GPIO_STRIDE + 4u) >> 2];
        if ((cfg & QCOM_TLMM_OE_BIT) != 0u && (io & QCOM_TLMM_IO_OUT) == 0u) {
            return FALSE;
        }
        return TRUE;
    }

    void updateBus()
    {
        const BOOL sda = masterLineHigh(BOARD_PIN_SE6_I2C_SDA_GPIO) && !slaveDriveLow;
        const BOOL scl = masterLineHigh(BOARD_PIN_SE6_I2C_SCL_GPIO);
        if (prevScl && scl && prevSda && !sda) {
            /* START / repeated START */
            state = Addr;
            shift = 0u;
            bitIdx = 0u;
            slaveDriveLow = FALSE;
        } else if (prevScl && scl && !prevSda && sda) {
            /* STOP */
            if (!isRead && !curTx.empty()) {
                lastWriteBytes = curTx;
                if (curTx.size() >= 1u) {
                    regSelected = curTx[0];
                }
            }
            curTx.clear();
            state = Idle;
            slaveDriveLow = FALSE;
        } else if (!prevScl && scl) {
            /* SCL rising edge */
            if (state == Addr || state == RxByte) {
                shift = (UINT8)((shift << 1) | (sda ? 1u : 0u));
                ++bitIdx;
            } else if (state == RxAck) {
                /* master reads slave ACK */
            } else if (state == TxAck) {
                /* master sends ACK (low) or NACK (high) */
                if (!sda) {
                    ++txIdx;
                    state = TxByte;
                    bitIdx = 0u;
                } else {
                    state = Idle;
                }
            }
        } else if (prevScl && !scl) {
            /* SCL falling edge */
            if (state == Addr && bitIdx == 8u) {
                const UINT8 addr7 = (UINT8)(shift >> 1);
                isRead = ((shift & 1u) != 0u) ? TRUE : FALSE;
                if (mcuPresent && addr7 == kI2cAddr) {
                    slaveDriveLow = TRUE;
                    state = RxAck;
                    if (!isRead) {
                        curTx.clear();
                    } else {
                        txIdx = 0u;
                    }
                } else {
                    slaveDriveLow = FALSE;
                    state = Idle;
                }
            } else if (state == RxByte && bitIdx == 8u) {
                curTx.push_back(shift);
                slaveDriveLow = TRUE;
                state = RxAck;
            } else if (state == RxAck) {
                if (!isRead) {
                    slaveDriveLow = FALSE;
                    state = RxByte;
                    shift = 0u;
                    bitIdx = 0u;
                } else {
                    state = TxByte;
                    bitIdx = 0u;
                    UINT8 b = currentReadByte();
                    slaveDriveLow = (((b >> 7) & 1u) == 0u) ? TRUE : FALSE;
                    bitIdx = 1u;
                }
            } else if (state == TxByte) {
                if (bitIdx < 8u) {
                    UINT8 b = currentReadByte();
                    slaveDriveLow = (((b >> (7u - bitIdx)) & 1u) == 0u) ? TRUE : FALSE;
                    ++bitIdx;
                } else {
                    slaveDriveLow = FALSE;
                    state = TxAck;
                }
            }
        }
        prevSda = masterLineHigh(BOARD_PIN_SE6_I2C_SDA_GPIO) && !slaveDriveLow;
        prevScl = scl;
    }

    UINT8 currentReadByte() const
    {
        if (regSelected == kRegBoot) {
            return bootRomMode ? kBootId : 0x00u;
        }
        if (txIdx < kRxWireFrameBytes) {
            return rxFrame[txIdx];
        }
        return 0u;
    }
};

static UINT32 rigTlmmRd(VOID *ctx, UINT32 off)
{
    FakeL1Rig *r = static_cast<FakeL1Rig *>(ctx);
    if (off + 4u > sizeof(r->tlmmRegs)) {
        return 0u;
    }
    UINT32 val = r->tlmmRegs[off >> 2];
    const UINT32 reg = off & 0xFFCu;
    if (reg == QCOM_TLMM_REG_IO) {
        const UINT32 gpio = off / BOARD_TLMM_GPIO_STRIDE;
        if (gpio == BOARD_PIN_SE6_I2C_SDA_GPIO) {
            const BOOL high = r->masterLineHigh(gpio) && !r->slaveDriveLow;
            val = (val & ~QCOM_TLMM_IO_IN) | (high ? QCOM_TLMM_IO_IN : 0u);
        } else if (gpio == BOARD_PIN_SE6_I2C_SCL_GPIO) {
            const BOOL high = r->masterLineHigh(gpio);
            val = (val & ~QCOM_TLMM_IO_IN) | (high ? QCOM_TLMM_IO_IN : 0u);
        }
    }
    return val;
}

static VOID rigTlmmWr(VOID *ctx, UINT32 off, UINT32 val)
{
    FakeL1Rig *r = static_cast<FakeL1Rig *>(ctx);
    ++r->tlmmWrites;
    if (off + 4u > sizeof(r->tlmmRegs)) {
        return;
    }
    r->tlmmRegs[off >> 2] = val;
    const UINT32 gpio = off / BOARD_TLMM_GPIO_STRIDE;
    if (gpio == BOARD_PIN_SE6_I2C_SDA_GPIO && (off & 0xFFCu) == QCOM_TLMM_REG_CFG) {
        if ((val & QCOM_TLMM_OE_BIT) == 0u && (val & QCOM_TLMM_PULL_MASK) == QCOM_TLMM_PULL_NONE) {
            r->events.push_back("SDA_FLOAT");
        }
    }
    if (gpio == BOARD_PIN_SE6_I2C_SDA_GPIO || gpio == BOARD_PIN_SE6_I2C_SCL_GPIO) {
        r->updateBus();
    }
}

static UINT32 rigRscRd(VOID *ctx, UINT32 off)
{
    FakeL1Rig *r = static_cast<FakeL1Rig *>(ctx);
    return (off + 4u <= sizeof(r->rscRegs)) ? r->rscRegs[off >> 2] : 0u;
}

static VOID rigRscWr(VOID *ctx, UINT32 off, UINT32 val)
{
    FakeL1Rig *r = static_cast<FakeL1Rig *>(ctx);
    ++r->rscWrites;
    if (off + 4u > sizeof(r->rscRegs)) {
        return;
    }
    const UINT32 tcs0 = QCOM_SOC_APPS_RSC_TCS_OFFSET;
    if (off >= tcs0 && ((off - tcs0) % QCOM_SOC_APPS_RSC_TCS_DISTANCE) == 0x24u) {
        const UINT32 slot = (off - tcs0) / QCOM_SOC_APPS_RSC_TCS_DISTANCE;
        const UINT32 base = tcs0 + slot * QCOM_SOC_APPS_RSC_TCS_DISTANCE;
        if ((val & QCOM_RPMH_TCS_AMC_TRIGGER) != 0u) {
            const UINT32 en = r->rscRegs[(base + 0x2Cu) >> 2];
            r->rscRegs[(base + 0x28u) >> 2] = 1u;
            for (UINT32 i = 0u; i < 4u; ++i) {
                if ((en & (1u << i)) != 0u) {
                    const UINT32 addr = r->rscRegs[(base + 0x38u + i * 24u) >> 2];
                    const UINT32 data = r->rscRegs[(base + 0x3Cu + i * 24u) >> 2];
                    r->rpmhCmds.push_back({ addr, data, r->arbiter.rpmhLock.ownerTag });
                    if (addr == 0x30004u) {
                        r->events.push_back(data ? "L11_ON" : "L11_OFF");
                    } else if (addr == 0x40004u) {
                        r->events.push_back(data ? "L14_ON" : "L14_OFF");
                    }
                    r->rscRegs[(base + 0x40u + i * 24u) >> 2] = 0x00010100u;
                }
            }
        } else if (val == 0u) {
            r->rscRegs[(base + 0x28u) >> 2] = 0u;
        }
    }
    r->rscRegs[off >> 2] = val;
}

static void testHwAdapterL1(void)
{
    static FakeL1Rig rig;
    rig.reset(TRUE, TRUE);

    /* Reject undersized/missing windows in bind(). */
    HwAdapter adapter = {};
    UINT8 se6[BOARD_BUS_QUP_SE_SIZE] = {};
    UINT8 se13[BOARD_BUS_QUP_SE_SIZE] = {};
    HwAdapterConfig badCfg = {};
    CHECK(!adapter.bind(badCfg));
    badCfg.se6Base = se6; badCfg.se6Size = 0x1000u;
    badCfg.se13Base = se13; badCfg.se13Size = BOARD_BUS_QUP_SE_SIZE;
    badCfg.tlmmBase = rig.tlmmRegs; badCfg.tlmmSize = sizeof(rig.tlmmRegs);
    CHECK(!adapter.bind(badCfg));

    /* Full L1 bind via bindIo. */
    HwAdapterIo io = {};
    io.tlmm = { &rig, rigTlmmRd, rigTlmmWr, 0 };
    io.tlmmSize = sizeof(rig.tlmmRegs);
    io.cmdDb = rig.cmdDb;
    io.cmdDbSize = sizeof(rig.cmdDb);
    io.rsc = { &rig, rigRscRd, rigRscWr, 0 };
    io.rscSize = sizeof(rig.rscRegs);
    io.arbiter = &rig.arbiter;
    io.skipBootDelays = TRUE;
    CHECK(adapter.bindIo(io));

    /* Reserved GPIO guard (GPIO 36 refused). */
    CHECK(qcomTlmmIsReserved(adapter.tlmm(), 36u));

    /* Stage 1 strictly read-only survey: zero TLMM writes, zero RSC writes, zero I2C. */
    KeyboardSurveySnapshot snap = {};
    CHECK(adapter.platformOps()->surveyReadOnly(adapter.platformOps()->ctx, &snap));
    CHECK(rig.tlmmWrites == 0u && rig.rscWrites == 0u);
    CHECK(adapter.i2cTxCount() == 0u && adapter.i2cRxCount() == 0u);
    CHECK(snap.cmdDbPresent && snap.ldob11Addr == 0x30000u && snap.ldob14Addr == 0x40000u);
    CHECK(snap.rscPresent && snap.rscNtcs == 3u && snap.rscNcmd == 4u);
    CHECK(snap.hall.lidValid && !snap.hall.lidClosed &&
          snap.hall.tableValid && !snap.hall.tableFolded);

    /* Stage 2 powerUpAndProbe: ldob11 (1800 mV) then ldob14 (3296 mV) with 'KEYB' tag. */
    CHECK(adapter.platformOps()->powerUpAndProbe(adapter.platformOps()->ctx));
    CHECK(adapter.railsEnabled());
    CHECK(rig.rpmhCmds.size() == 6u);
    CHECK(rig.rpmhCmds[0].addr == 0x30008u && rig.rpmhCmds[0].data == 7u &&
          rig.rpmhCmds[0].tag == kHwArbiterTag);
    CHECK(rig.rpmhCmds[1].addr == 0x30000u && rig.rpmhCmds[1].data == 1800u);
    CHECK(rig.rpmhCmds[2].addr == 0x30004u && rig.rpmhCmds[2].data == 1u);
    CHECK(rig.rpmhCmds[3].addr == 0x40008u && rig.rpmhCmds[3].data == 7u);
    CHECK(rig.rpmhCmds[4].addr == 0x40000u && rig.rpmhCmds[4].data == 3296u);
    CHECK(rig.rpmhCmds[5].addr == 0x40004u && rig.rpmhCmds[5].data == 1u);

    /* Stage 3 bit-banged TX 67B command & RX 68B frame. */
    UINT8 cmd66[kPacketBytes] = {};
    CHECK(buildKeepAliveCommand(cmd66, TRUE));
    CHECK(adapter.platformOps()->i2cWriteCommand(adapter.platformOps()->ctx, cmd66));
    CHECK(rig.lastWriteBytes.size() == kCommandWireBytes &&
          rig.lastWriteBytes[0] == kRegRuntime &&
          rig.lastWriteBytes[7] == kCmdKeyboardPower);

    UINT8 att[kWnVendor22Bytes] = {};
    makeAttachVendor(att, 0x23u);
    makeWireFrame(kFrameType39, att, sizeof(att), rig.rxFrame);
    UINT8 rx[kRxWireFrameBytes] = {};
    CHECK(adapter.platformOps()->i2cReadFrame(adapter.platformOps()->ctx, rx));
    CHECK(framesEqual68(rx, rig.rxFrame));

    /* Power-down leakage prevention: SDA_FLOAT precedes L14_OFF precedes L11_OFF. */
    rig.events.clear();
    adapter.platformOps()->powerDown(adapter.platformOps()->ctx);
    CHECK(!adapter.railsEnabled());
    INT32 idxFloat = -1, idxL14Off = -1, idxL11Off = -1;
    for (UINT32 i = 0u; i < (UINT32)rig.events.size(); ++i) {
        if (std::strcmp(rig.events[i], "SDA_FLOAT") == 0 && idxFloat < 0) idxFloat = (INT32)i;
        if (std::strcmp(rig.events[i], "L14_OFF") == 0 && idxL14Off < 0) idxL14Off = (INT32)i;
        if (std::strcmp(rig.events[i], "L11_OFF") == 0 && idxL11Off < 0) idxL11Off = (INT32)i;
    }
    CHECK(idxFloat >= 0 && idxL14Off > idxFloat && idxL11Off > idxL14Off);

    /* Absent MCU probe returns FALSE. */
    rig.reset(FALSE, FALSE);
    CHECK(adapter.bindIo(io));
    CHECK(!adapter.platformOps()->powerUpAndProbe(adapter.platformOps()->ctx));

    /* Runtime-only MCU probe (boot ROM returns 0x00, runtime 0x4C returns 0x57 frame). */
    rig.reset(TRUE, FALSE);
    CHECK(adapter.bindIo(io));
    CHECK(adapter.platformOps()->powerUpAndProbe(adapter.platformOps()->ctx));

    /* MMIO bounds check on bind() path. */
    HwAdapterConfig cfg = {};
    cfg.se6Base = se6; cfg.se6Size = sizeof(se6);
    cfg.se13Base = se13; cfg.se13Size = sizeof(se13);
    cfg.tlmmBase = rig.tlmmRegs; cfg.tlmmSize = sizeof(rig.tlmmRegs);
    CHECK(adapter.bind(cfg));
    CHECK(adapter.outOfRangeReads() == 0u && adapter.outOfRangeWrites() == 0u);
}

int main(void)
{
    testProtocol();
    testHidKeyboardConsumer();
    testHidTouchpadClickpad();
    testDriverStagesAndRuntime();
    testHwAdapterL1();

    if (gFailures != 0) {
        std::fprintf(stderr, "keyboard_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    std::printf("keyboard_test: PASS: %d checks\n", gChecks);
    return 0;
}
