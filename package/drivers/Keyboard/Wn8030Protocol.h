/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Wn8030Protocol.h — Nanosic WN8030 keyboard cover protocol codec (L3 Keyboard).
 *
 * Pure header-only C++20 packet framing, checksum verification, command builders,
 * vendor-message decoding, and Hall polarity helpers for Xiaomi Pad 8 Pro (piano).
 *
 * Wire framing facts (cross-checked against piano-sm8750.dtsi and mccding/PianoKeyboard):
 *   - 7-bit I2C slave address: BOARD_I2C_ADDR_NANOSIC803 (0x4C) on QUP1 SE6 (GPIO 56/57).
 *   - Runtime TX command packet: 66 bytes inner payload:
 *       {0x32, 0x00, channel, 0x31, 0x80, 0x38, cmd, len, payload[0..len-1], sum8, 0...}
 *     where sum8 covers bytes 2..(7 + len), max payload = 57 bytes, channel = 0x4E
 *     (control) or 0x4F (auth). On I2C wire, register byte 0x4C precedes it (67 bytes).
 *   - RX 68-byte wire frame (read from register 0x4C):
 *       byte 0: magic (byte 0 & 0x7F == 0x57; 0x00 / 0xFF means empty/nothing pending)
 *       byte 1: payload length (0x42 = 66)
 *       bytes 2..67: 66-byte inner packet:
 *         byte 0 (= wire[2]): frame type (0x00 empty, or 0x39/0x4A/0x5B/0x6C)
 *         bytes 1..64 (= wire[3..66]): packed HID/vendor sub-reports (ID 0 ends stream)
 *         byte 65 (= wire[67]): trailer checksum = sum8 of inner bytes 0..64 (wire[2..66])
 *   - Boot ROM: commands {0x5C, cmd} (0x04 id, 0x05 state, 0x08 verify, 0x09 boot);
 *     expected boot ROM ID is 0xC8 in state 0 (idle).
 *   - Power rails (cmd-db VRM): "ldob11" (1800 mV, vddio) and "ldob14" (3296 mV, dvdd),
 *     VRM register offsets +0x0 mV, +0x4 enable, +0x8 mode (7 = HPM).
 *
 * Zero heap, zero static constructors, zero floating point, zero IOKit/STL/libc.
 */
#pragma once
#ifndef PIANO_KEYBOARD_WN8030_PROTOCOL_H
#define PIANO_KEYBOARD_WN8030_PROTOCOL_H

#include "types.h"
#include "Board/BusMap.h"
#include "Board/PinMap.h"

namespace pianokeyboard {

/* ============================================================================================
 * 1. Hardware, Addressing, Frame Geometry & Power Rail Constants
 * ============================================================================================ */

constexpr UINT8  kI2cAddr            = BOARD_I2C_ADDR_NANOSIC803; /* 0x4C */
constexpr UINT8  kRegBoot            = 0x5Cu;
constexpr UINT8  kRegRuntime         = 0x4Cu;
constexpr UINT8  kBootId             = 0xC8u;

/* Boot ROM command bytes and expected states. */
constexpr UINT8  kRomId              = 0x04u;
constexpr UINT8  kRomState           = 0x05u;
constexpr UINT8  kRomHeader          = 0x06u;
constexpr UINT8  kRomData            = 0x07u;
constexpr UINT8  kRomVerify          = 0x08u;
constexpr UINT8  kRomBoot            = 0x09u;
constexpr UINT8  kStateIdle          = 0x00u;
constexpr UINT8  kStateHeader        = 0x01u;
constexpr UINT8  kStateVerified      = 0x03u;

/* Packet & wire lengths. */
constexpr UINT32 kPacketBytes        = 66u; /* 66B runtime command payload & 66B RX inner packet */
constexpr UINT32 kCommandWireBytes   = 67u; /* 0x4C register byte + 66B command payload */
constexpr UINT32 kRxWireFrameBytes   = 68u; /* [0x57, 0x42] + 66B inner packet */
constexpr UINT32 kMaxCmdPayloadBytes = kPacketBytes - 9u; /* 57 bytes */

/* RX framing constants. */
constexpr UINT8  kRxMagic            = 0x57u;
constexpr UINT8  kRxMagicMask        = 0x7Fu;
constexpr UINT8  kRxLenByte          = 0x42u; /* 66 */
constexpr UINT8  kFrameTypeEmpty     = 0x00u;
constexpr UINT8  kFrameType39        = 0x39u;
constexpr UINT8  kFrameType4A        = 0x4Au;
constexpr UINT8  kFrameType5B        = 0x5Bu;
constexpr UINT8  kFrameType6C        = 0x6Cu;

/* TX runtime command header/channels. */
constexpr UINT8  kTxHeader0          = 0x32u;
constexpr UINT8  kTxHeader1          = 0x00u;
constexpr UINT8  kChannelControl     = 0x4Eu;
constexpr UINT8  kChannelAuth        = 0x4Fu;
constexpr UINT8  kTxRoute0           = 0x31u;
constexpr UINT8  kTxRoute1           = 0x80u;
constexpr UINT8  kTxRoute2           = 0x38u;

/* Runtime control command IDs. */
constexpr UINT8  kCmdQueryVersion    = 0x01u;
constexpr UINT8  kCmdTouchpad        = 0x21u;
constexpr UINT8  kCmdBacklight       = 0x23u;
constexpr UINT8  kCmdKeyboardPower   = 0x25u;
constexpr UINT8  kCmdIndicator       = 0x2Eu;
constexpr UINT8  kCmdQueryAttach     = 0xA1u;

/* Indicator LED command values (command 0x2E). */
constexpr UINT8  kLedCapsOn          = 0xFDu;
constexpr UINT8  kLedCapsOff         = 0xFCu;
constexpr UINT8  kLedMicOn           = 0xF7u;
constexpr UINT8  kLedMicOff          = 0xF3u;

/* Backlight and periodic keep-alive timing. */
constexpr UINT8  kBacklightMax       = 100u;
constexpr UINT64 kKeepAliveIntervalMs = 12000ULL;

/* Sub-report IDs and lengths inside a WN8030 frame. */
constexpr UINT8  kReportIdMouse      = 0x02u;
constexpr UINT8  kReportIdKeyboard   = 0x05u;
constexpr UINT8  kReportIdConsumer   = 0x06u;
constexpr UINT8  kReportIdTouchpad   = 0x19u;
constexpr UINT8  kReportIdVendor22   = 0x22u;
constexpr UINT8  kReportIdVendor23   = 0x23u;
constexpr UINT8  kReportIdVendor24   = 0x24u;
constexpr UINT8  kReportIdVendor26   = 0x26u;

constexpr UINT32 kWnMouseBytes       = 8u;
constexpr UINT32 kWnKeyboardBytes    = 9u;
constexpr UINT32 kWnConsumerBytes    = 5u;
constexpr UINT32 kWnTouchpadBytes    = 27u;
constexpr UINT32 kWnVendor22Bytes    = 16u;
constexpr UINT32 kWnVendor23Bytes    = 32u;
constexpr UINT32 kMaxFrameReports    = 24u;

/* Vendor message sub-kinds (route bytes[2..3] == {0x38, 0x80}, kind = bytes[4]). */
constexpr UINT8  kVendorRoute0       = 0x38u;
constexpr UINT8  kVendorRoute1       = 0x80u;
constexpr UINT8  kVendorKindAttach   = 0xA2u;
constexpr UINT8  kVendorKindSleep    = 0x28u;
constexpr UINT8  kVendorKindAccel    = 0x64u;
constexpr UINT8  kVendorKindAuthReq  = 0x24u;
constexpr UINT8  kVendorKindAuthInit = 0x31u;
constexpr UINT8  kVendorKindAuthChal = 0x32u;
constexpr UINT8  kVendorKindAck      = 0xF0u;

/* Power rails (cmd-db VRM resources) and VRM register offsets. */
constexpr const CHAR8 *kRailVddioName = "ldob11";
constexpr UINT32 kRailVddioMv        = 1800u;
constexpr const CHAR8 *kRailDvddName  = "ldob14";
constexpr UINT32 kRailDvddMv         = 3296u;
constexpr UINT32 kVrmRegVoltageOff   = 0x0u;
constexpr UINT32 kVrmRegEnableOff    = 0x4u;
constexpr UINT32 kVrmRegModeOff      = 0x8u;
constexpr UINT32 kVrmModeHpm         = 7u;

/* ============================================================================================
 * 2. Pure Byte & Polarity Helpers
 * ============================================================================================ */

inline UINT8 sum8(const UINT8 *p, UINT32 n)
{
    UINT8 s = 0u;
    if (p == 0) {
        return 0u;
    }
    for (UINT32 i = 0u; i < n; ++i) {
        s = (UINT8)(s + p[i]);
    }
    return s;
}

inline UINT16 le16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | (UINT16)((UINT16)p[1] << 8));
}

inline UINT32 le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

inline VOID putLe16(UINT8 *p, UINT16 v)
{
    p[0] = (UINT8)(v & 0xFFu);
    p[1] = (UINT8)((v >> 8) & 0xFFu);
}

inline VOID putLe32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFu);
    p[1] = (UINT8)((v >> 8) & 0xFFu);
    p[2] = (UINT8)((v >> 16) & 0xFFu);
    p[3] = (UINT8)((v >> 24) & 0xFFu);
}

inline VOID zeroBytes(UINT8 *p, UINT32 n)
{
    if (p == 0) {
        return;
    }
    for (UINT32 i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
}

/* Active-low Hall switch polarity (piano-sm8750.dtsi xiaomi_hall: GPIO_ACTIVE_LOW).
 * For lid_hall (GPIO 80): active = cover closed (raw 0).
 * For table_hall (GPIO 11): active = folded back / tablet mode (raw 0). */
inline BOOL hallActiveFromRaw(BOOL rawHigh, BOOL activeLow)
{
    return activeLow ? (rawHigh ? FALSE : TRUE) : (rawHigh ? TRUE : FALSE);
}

inline BOOL hallOpenFromRaw(BOOL rawHigh, BOOL activeLow)
{
    return hallActiveFromRaw(rawHigh, activeLow) ? FALSE : TRUE;
}

inline BOOL validFrameType(UINT8 type)
{
    return (type == kFrameType39 || type == kFrameType4A ||
            type == kFrameType5B || type == kFrameType6C) ? TRUE : FALSE;
}

inline UINT32 reportSizeForId(UINT8 id, UINT32 remaining)
{
    switch (id) {
    case kReportIdMouse:    return kWnMouseBytes;
    case kReportIdKeyboard: return kWnKeyboardBytes;
    case kReportIdConsumer: return kWnConsumerBytes;
    case kReportIdTouchpad: return kWnTouchpadBytes;
    case kReportIdVendor22: return kWnVendor22Bytes;
    case kReportIdVendor23: return kWnVendor23Bytes;
    case kReportIdVendor24:
    case kReportIdVendor26: return remaining;
    default:                return 0u;
    }
}

/* ============================================================================================
 * 3. TX 66-Byte Command Packet & 67-Byte Wire Builders
 * ============================================================================================ */

inline BOOL buildCommand66(UINT8 out[kPacketBytes], UINT8 channel, UINT8 cmd,
                           const UINT8 *payload, UINT32 payloadLen)
{
    if (out == 0 || payloadLen > kMaxCmdPayloadBytes || (payloadLen != 0u && payload == 0)) {
        return FALSE;
    }
    zeroBytes(out, kPacketBytes);
    out[0] = kTxHeader0;
    out[1] = kTxHeader1;
    out[2] = channel;
    out[3] = kTxRoute0;
    out[4] = kTxRoute1;
    out[5] = kTxRoute2;
    out[6] = cmd;
    out[7] = (UINT8)payloadLen;
    for (UINT32 i = 0u; i < payloadLen; ++i) {
        out[8u + i] = payload[i];
    }
    out[8u + payloadLen] = sum8(out + 2u, 6u + payloadLen);
    return TRUE;
}

inline BOOL verifyCommand66(const UINT8 pkt[kPacketBytes])
{
    if (pkt == 0) {
        return FALSE;
    }
    if (pkt[0] != kTxHeader0 || pkt[1] != kTxHeader1 ||
        pkt[3] != kTxRoute0 || pkt[4] != kTxRoute1 || pkt[5] != kTxRoute2) {
        return FALSE;
    }
    const UINT32 len = pkt[7];
    if (len > kMaxCmdPayloadBytes) {
        return FALSE;
    }
    return (sum8(pkt + 2u, 6u + len) == pkt[8u + len]) ? TRUE : FALSE;
}

inline BOOL buildCommandWire67(UINT8 out[kCommandWireBytes], UINT8 channel, UINT8 cmd,
                               const UINT8 *payload, UINT32 payloadLen)
{
    if (out == 0) {
        return FALSE;
    }
    out[0] = kRegRuntime;
    return buildCommand66(out + 1u, channel, cmd, payload, payloadLen);
}

inline BOOL buildControlCommand66(UINT8 out[kPacketBytes], UINT8 cmd, UINT8 value)
{
    return buildCommand66(out, kChannelControl, cmd, &value, 1u);
}

inline BOOL buildControlCommandWire67(UINT8 out[kCommandWireBytes], UINT8 cmd, UINT8 value)
{
    return buildCommandWire67(out, kChannelControl, cmd, &value, 1u);
}

inline BOOL buildKeepAliveCommand(UINT8 out[kPacketBytes], BOOL on)
{
    return buildControlCommand66(out, kCmdKeyboardPower, on ? 1u : 0u);
}

inline BOOL buildCapsLedCommand(UINT8 out[kPacketBytes], BOOL on)
{
    return buildControlCommand66(out, kCmdIndicator, on ? kLedCapsOn : kLedCapsOff);
}

inline BOOL buildMicLedCommand(UINT8 out[kPacketBytes], BOOL on)
{
    return buildControlCommand66(out, kCmdIndicator, on ? kLedMicOn : kLedMicOff);
}

inline BOOL buildBacklightCommand(UINT8 out[kPacketBytes], UINT8 level)
{
    const UINT8 clamped = (level > kBacklightMax) ? kBacklightMax : level;
    return buildControlCommand66(out, kCmdBacklight, clamped);
}

inline BOOL buildTouchpadEnableCommand(UINT8 out[kPacketBytes], BOOL on)
{
    return buildControlCommand66(out, kCmdTouchpad, on ? 1u : 0u);
}

inline BOOL buildQueryAttachCommand(UINT8 out[kPacketBytes])
{
    return buildControlCommand66(out, kCmdQueryAttach, 1u);
}

struct ControlCommand {
    UINT8 cmd;
    UINT8 value;
};

/* Standard attach initialization sequence: power on, Caps LED, touchpad on,
 * mic LED off, and optional backlight level (values > 100 omit the backlight write). */
inline UINT32 buildAttachCommandList(BOOL capsOn, BOOL touchpadOn, UINT32 backlightLevel,
                                     ControlCommand out[5])
{
    UINT32 n = 0u;
    if (out == 0) {
        return 0u;
    }
    out[n].cmd = kCmdKeyboardPower;
    out[n].value = 1u;
    ++n;
    out[n].cmd = kCmdIndicator;
    out[n].value = capsOn ? kLedCapsOn : kLedCapsOff;
    ++n;
    out[n].cmd = kCmdTouchpad;
    out[n].value = touchpadOn ? 1u : 0u;
    ++n;
    out[n].cmd = kCmdIndicator;
    out[n].value = kLedMicOff;
    ++n;
    if (backlightLevel <= kBacklightMax) {
        out[n].cmd = kCmdBacklight;
        out[n].value = (UINT8)backlightLevel;
        ++n;
    }
    return n;
}

/* ============================================================================================
 * 4. RX 66-Byte Inner Packet & 68-Byte Wire Frame Verification & Unpacking
 * ============================================================================================ */

struct FrameReport {
    UINT8        id;
    UINT8        length;
    const UINT8 *bytes;
};

enum class FrameStatus : UINT8 {
    Empty = 0,
    Reports,
    BadLength,
    BadMagic,
    BadType,
    BadChecksum,
    UnknownId,
    Overrun,
    BadPayload
};

enum class VendorKind : UINT8 {
    None = 0,
    Attach,
    SleepState,
    Accel,
    AuthRequest,
    AuthInit,
    AuthChallenge,
    Ack,
    CommandState,
    Other
};

inline BOOL verifyPacket66Checksum(const UINT8 pkt[kPacketBytes])
{
    if (pkt == 0) {
        return FALSE;
    }
    return (sum8(pkt, kPacketBytes - 1u) == pkt[kPacketBytes - 1u]) ? TRUE : FALSE;
}

inline BOOL verifyWireFrame68Checksum(const UINT8 wire[kRxWireFrameBytes])
{
    if (wire == 0) {
        return FALSE;
    }
    return (sum8(wire + 2u, kPacketBytes - 1u) == wire[kRxWireFrameBytes - 1u]) ? TRUE : FALSE;
}

inline VOID finalizePacket66(UINT8 pkt[kPacketBytes])
{
    if (pkt != 0) {
        pkt[kPacketBytes - 1u] = sum8(pkt, kPacketBytes - 1u);
    }
}

inline VOID finalizeWireFrame68(UINT8 wire[kRxWireFrameBytes])
{
    if (wire != 0) {
        wire[0] = kRxMagic;
        wire[1] = kRxLenByte;
        wire[kRxWireFrameBytes - 1u] = sum8(wire + 2u, kPacketBytes - 1u);
    }
}

inline VendorKind decodeVendor(const FrameReport &r, INT32 *outAttached,
                               UINT8 *outAttachRaw, INT32 *outKbdSleepState)
{
    if (outAttached != 0) {
        *outAttached = -1;
    }
    if (outAttachRaw != 0) {
        *outAttachRaw = 0u;
    }
    if (outKbdSleepState != 0) {
        *outKbdSleepState = -1;
    }
    if (r.id != kReportIdVendor22 && r.id != kReportIdVendor23 &&
        r.id != kReportIdVendor24 && r.id != kReportIdVendor26) {
        return VendorKind::None;
    }
    if (r.bytes == 0 || r.length < 12u ||
        r.bytes[2] != kVendorRoute0 || r.bytes[3] != kVendorRoute1) {
        return VendorKind::Other;
    }
    switch (r.bytes[4]) {
    case kVendorKindAttach:
        if (outAttachRaw != 0) {
            *outAttachRaw = r.bytes[9];
        }
        if (outAttached != 0) {
            *outAttached = ((r.bytes[9] & 1u) != 0u) ? 1 : 0;
        }
        return VendorKind::Attach;
    case kVendorKindSleep:
        if (outKbdSleepState != 0 && r.bytes[5] >= 1u) {
            *outKbdSleepState = (r.bytes[6] != 0u) ? 1 : 0;
        }
        return VendorKind::SleepState;
    case kVendorKindAccel:
        return VendorKind::Accel;
    case kVendorKindAuthReq:
        return VendorKind::AuthRequest;
    case kVendorKindAuthInit:
        return VendorKind::AuthInit;
    case kVendorKindAuthChal:
        return VendorKind::AuthChallenge;
    case kVendorKindAck:
        return VendorKind::Ack;
    case kCmdTouchpad:
    case kCmdBacklight:
    case kCmdKeyboardPower:
    case kCmdIndicator:
        return VendorKind::CommandState;
    default:
        return VendorKind::Other;
    }
}

/* Atomic preflight over every unpacked report before dispatching any report. */
inline BOOL validateFramePayloads(const FrameReport *reports, UINT32 count)
{
    for (UINT32 i = 0u; i < count; ++i) {
        const FrameReport &r = reports[i];
        if (r.id == kReportIdTouchpad) {
            if (r.length != kWnTouchpadBytes || r.bytes[kWnTouchpadBytes - 1u] > 5u) {
                return FALSE;
            }
            continue;
        }
        INT32 attached = -1;
        if (decodeVendor(r, &attached, 0, 0) == VendorKind::Attach) {
            const UINT32 payloadLen = r.bytes[5];
            const UINT32 csumIndex = 6u + payloadLen;
            if (payloadLen < 4u || csumIndex >= r.length) {
                return FALSE;
            }
            if (sum8(r.bytes, csumIndex) != r.bytes[csumIndex]) {
                return FALSE;
            }
        }
    }
    return TRUE;
}

inline FrameStatus unpackPacket66(const UINT8 pkt[kPacketBytes], FrameReport *out,
                                   UINT32 capacity, UINT32 *outCount)
{
    if (outCount != 0) {
        *outCount = 0u;
    }
    if (pkt == 0 || (capacity != 0u && out == 0) || outCount == 0) {
        return FrameStatus::BadLength;
    }
    const UINT8 type = pkt[0];
    if (type == kFrameTypeEmpty) {
        return FrameStatus::Empty;
    }
    if (!validFrameType(type)) {
        return FrameStatus::BadType;
    }
    if (!verifyPacket66Checksum(pkt)) {
        return FrameStatus::BadChecksum;
    }
    const UINT32 end = kPacketBytes - 1u;
    UINT32 count = 0u;
    for (UINT32 at = 1u; at < end && pkt[at] != 0u;) {
        const UINT32 size = reportSizeForId(pkt[at], end - at);
        if (size == 0u) {
            return FrameStatus::UnknownId;
        }
        if (size > end - at) {
            return FrameStatus::Overrun;
        }
        if (count < capacity) {
            out[count].id = pkt[at];
            out[count].length = (UINT8)size;
            out[count].bytes = pkt + at;
            ++count;
        }
        at += size;
    }
    if (count == 0u) {
        return FrameStatus::Empty;
    }
    if (!validateFramePayloads(out, count)) {
        return FrameStatus::BadPayload;
    }
    *outCount = count;
    return FrameStatus::Reports;
}

inline FrameStatus unpackWireFrame68(const UINT8 wire[kRxWireFrameBytes], FrameReport *out,
                                      UINT32 capacity, UINT32 *outCount)
{
    if (outCount != 0) {
        *outCount = 0u;
    }
    if (wire == 0 || (capacity != 0u && out == 0) || outCount == 0) {
        return FrameStatus::BadLength;
    }
    if (wire[0] == 0x00u || wire[0] == 0xFFu) {
        return FrameStatus::Empty;
    }
    if ((wire[0] & kRxMagicMask) != kRxMagic) {
        return FrameStatus::BadMagic;
    }
    return unpackPacket66(wire + 2u, out, capacity, outCount);
}

inline FrameStatus unpackFrameAuto(const UINT8 *data, UINT32 length, FrameReport *out,
                                   UINT32 capacity, UINT32 *outCount)
{
    if (outCount != 0) {
        *outCount = 0u;
    }
    if (data == 0) {
        return FrameStatus::BadLength;
    }
    if (length == kRxWireFrameBytes) {
        return unpackWireFrame68(data, out, capacity, outCount);
    }
    if (length == kPacketBytes) {
        return unpackPacket66(data, out, capacity, outCount);
    }
    return FrameStatus::BadLength;
}

inline BOOL framesEqual68(const UINT8 a[kRxWireFrameBytes], const UINT8 b[kRxWireFrameBytes])
{
    for (UINT32 i = 0u; i < kRxWireFrameBytes; ++i) {
        if (a[i] != b[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

} /* namespace pianokeyboard */

#endif /* PIANO_KEYBOARD_WN8030_PROTOCOL_H */
