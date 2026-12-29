/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* KeyboardHid.h — HID descriptors, keyboard/consumer encoders, and 3-slot touchpad/clickpad
 * decoder for the Nanosic WN8030 cover (L3 Keyboard).
 *
 * Non-Apple HID identity: Vendor 0x1AF4, Product 0x504B, Location 0x504B4200.
 * All descriptors are compile-time constexpr arrays (zero static constructors, zero heap).
 * All touchpad/clickpad math is pure integer arithmetic (zero floating point).
 *
 * Zero IOKit/STL/libc headers.
 */
#pragma once
#ifndef PIANO_KEYBOARD_HID_H
#define PIANO_KEYBOARD_HID_H

#include "types.h"
#include "Wn8030Protocol.h"

namespace pianokeyboard {

/* ============================================================================================
 * 1. HID Identity, Report Geometry & Usage Constants
 * ============================================================================================ */

constexpr UINT32 kHidVendorId             = 0x1AF4u;
constexpr UINT32 kHidProductId            = 0x504Bu;
constexpr UINT32 kHidLocationId           = 0x504B4200u;

constexpr UINT32 kBootKeyboardReportBytes = 8u;  /* modifiers, reserved, 6 key usages */
constexpr UINT32 kKeyboardReportBytes     = 9u;  /* report ID 5 + 8-byte boot layout */
constexpr UINT32 kNkroBitmapBytes         = 32u; /* 256-bit bitmap covering usages 0x00..0xFF */
constexpr UINT32 kConsumerReportBytes     = 3u;  /* report ID 6 + LE16 usage */
constexpr UINT32 kPointerReportBytes      = 7u;  /* buttons, X LE16, Y LE16, wheel, AC Pan */

constexpr UINT8  kHidLedCapsLock          = (UINT8)(1u << 1);
constexpr UINT16 kUsageKbdBlUp            = 0x0079u;
constexpr UINT16 kUsageKbdBlDown          = 0x007Au;
constexpr UINT16 kUsageKbdBlToggle        = 0x007Cu;

/* 3-slot WN8030 touchpad geometry (94 mm x 42 mm active area). */
constexpr UINT32 kTouchpadSlots           = 3u;
constexpr UINT32 kTouchpadMaxContacts     = 5u;
constexpr UINT32 kTouchXMax               = 3199u;
constexpr UINT32 kTouchYMax               = 2135u;
constexpr INT32  kYNum                    = 2;
constexpr INT32  kYDen                    = 3;
constexpr INT32  kRestY                   = (INT32)((kTouchYMax * 4u) / 5u); /* 1708 */
constexpr INT32  kRestHysteresis          = 150;
constexpr UINT32 kTouchpadDpiDefault      = 400u;
constexpr UINT32 kTouchpadScrollResDefault = 90u;

/* ============================================================================================
 * 2. HID 1.11 Report Descriptors (Keyboard, Consumer, Touchpad/Clickpad)
 * ============================================================================================ */

constexpr UINT8 kKeyboardHidDescriptor[] = {
    0x05u, 0x01u,         /* Usage Page (Generic Desktop) */
    0x09u, 0x06u,         /* Usage (Keyboard) */
    0xA1u, 0x01u,         /* Collection (Application) */
    0x85u, 0x05u,         /*   Report ID (5) */
    0x05u, 0x07u,         /*   Usage Page (Keyboard/Keypad) */
    0x19u, 0xE0u,         /*   Usage Minimum (Left Control) */
    0x29u, 0xE7u,         /*   Usage Maximum (Right GUI) */
    0x15u, 0x00u,         /*   Logical Minimum (0) */
    0x25u, 0x01u,         /*   Logical Maximum (1) */
    0x75u, 0x01u,         /*   Report Size (1) */
    0x95u, 0x08u,         /*   Report Count (8) */
    0x81u, 0x02u,         /*   Input (Data, Variable, Absolute): modifiers */
    0x75u, 0x08u,         /*   Report Size (8) */
    0x95u, 0x01u,         /*   Report Count (1) */
    0x81u, 0x01u,         /*   Input (Constant): reserved */
    0x05u, 0x08u,         /*   Usage Page (LEDs) */
    0x19u, 0x01u,         /*   Usage Minimum (Num Lock) */
    0x29u, 0x05u,         /*   Usage Maximum (Kana) */
    0x75u, 0x01u,         /*   Report Size (1) */
    0x95u, 0x05u,         /*   Report Count (5) */
    0x91u, 0x02u,         /*   Output (Data, Variable, Absolute) */
    0x75u, 0x03u,         /*   Report Size (3) */
    0x95u, 0x01u,         /*   Report Count (1) */
    0x91u, 0x01u,         /*   Output (Constant): padding */
    0x05u, 0x07u,         /*   Usage Page (Keyboard/Keypad) */
    0x19u, 0x00u,         /*   Usage Minimum (0) */
    0x2Au, 0xFFu, 0x00u,  /*   Usage Maximum (255) */
    0x15u, 0x00u,         /*   Logical Minimum (0) */
    0x26u, 0xFFu, 0x00u,  /*   Logical Maximum (255) */
    0x75u, 0x08u,         /*   Report Size (8) */
    0x95u, 0x06u,         /*   Report Count (6) */
    0x81u, 0x00u,         /*   Input (Data, Array): key array */
    0xC0u,                /* End Collection */
};

constexpr UINT8 kConsumerHidDescriptor[] = {
    0x05u, 0x0Cu,         /* Usage Page (Consumer) */
    0x09u, 0x01u,         /* Usage (Consumer Control) */
    0xA1u, 0x01u,         /* Collection (Application) */
    0x85u, 0x06u,         /*   Report ID (6) */
    0x19u, 0x00u,         /*   Usage Minimum (0) */
    0x2Au, 0xFFu, 0x03u,  /*   Usage Maximum (0x03FF) */
    0x15u, 0x00u,         /*   Logical Minimum (0) */
    0x26u, 0xFFu, 0x03u,  /*   Logical Maximum (0x03FF) */
    0x75u, 0x10u,         /*   Report Size (16) */
    0x95u, 0x01u,         /*   Report Count (1) */
    0x81u, 0x00u,         /*   Input (Data, Array) */
    0xC0u,                /* End Collection */
};

constexpr UINT8 kKeyboardConsumerHidDescriptor[] = {
    0x05u, 0x01u, 0x09u, 0x06u, 0xA1u, 0x01u, 0x85u, 0x05u,
    0x05u, 0x07u, 0x19u, 0xE0u, 0x29u, 0xE7u, 0x15u, 0x00u,
    0x25u, 0x01u, 0x75u, 0x01u, 0x95u, 0x08u, 0x81u, 0x02u,
    0x75u, 0x08u, 0x95u, 0x01u, 0x81u, 0x01u, 0x05u, 0x08u,
    0x19u, 0x01u, 0x29u, 0x05u, 0x75u, 0x01u, 0x95u, 0x05u,
    0x91u, 0x02u, 0x75u, 0x03u, 0x95u, 0x01u, 0x91u, 0x01u,
    0x05u, 0x07u, 0x19u, 0x00u, 0x2Au, 0xFFu, 0x00u, 0x15u,
    0x00u, 0x26u, 0xFFu, 0x00u, 0x75u, 0x08u, 0x95u, 0x06u,
    0x81u, 0x00u, 0xC0u,
    0x05u, 0x0Cu, 0x09u, 0x01u, 0xA1u, 0x01u, 0x85u, 0x06u,
    0x19u, 0x00u, 0x2Au, 0xFFu, 0x03u, 0x15u, 0x00u, 0x26u,
    0xFFu, 0x03u, 0x75u, 0x10u, 0x95u, 0x01u, 0x81u, 0x00u,
    0xC0u,
};

struct TouchpadHidDescriptor {
    UINT8  bytes[112];
    UINT32 length;
};

constexpr UINT32 clampTouchpadDpi(UINT32 dpi)
{
    return (dpi < 120u) ? 120u : ((dpi > 4000u) ? 4000u : dpi);
}

constexpr UINT32 clampTouchpadScrollRes(UINT32 res)
{
    return (res == 0u) ? 0u : ((res < 10u) ? 10u : ((res > 900u) ? 900u : res));
}

constexpr TouchpadHidDescriptor makeTouchpadHidDescriptor(UINT32 dpi, UINT32 scrollRes)
{
    TouchpadHidDescriptor d = {};
    UINT32 n = 0u;
    auto item = [&](UINT8 tag, INT32 value, UINT32 size) {
        d.bytes[n++] = (UINT8)(tag | size);
        const UINT32 bits = (UINT32)value;
        for (UINT32 i = 0u; i < size; ++i) {
            d.bytes[n++] = (UINT8)(bits >> (8u * i));
        }
    };
    const UINT32 dClamped = clampTouchpadDpi(dpi);
    const UINT32 rClamped = clampTouchpadScrollRes(scrollRes);
    const INT32 xyPhys = (INT32)(6553400u / (2u * dClamped));
    const INT32 wheelPhys = (rClamped != 0u) ? (INT32)(254000u / (2u * rClamped)) : 127;

    item(0x04u, 0x01, 1u); /* Usage Page (Generic Desktop) */
    item(0x08u, 0x02, 1u); /* Usage (Mouse) */
    item(0xA0u, 0x01, 1u); /* Collection (Application) */
    item(0x08u, 0x01, 1u); /*   Usage (Pointer) */
    item(0xA0u, 0x00, 1u); /*   Collection (Physical) */
    item(0x04u, 0x09, 1u); /*     Usage Page (Button) */
    item(0x18u, 0x01, 1u); /*     Usage Minimum (1) */
    item(0x28u, 0x03, 1u); /*     Usage Maximum (3) */
    item(0x14u, 0x00, 1u); /*     Logical Minimum (0) */
    item(0x24u, 0x01, 1u); /*     Logical Maximum (1) */
    item(0x74u, 0x01, 1u); /*     Report Size (1) */
    item(0x94u, 0x03, 1u); /*     Report Count (3) */
    item(0x80u, 0x02, 1u); /*     Input (Data, Variable, Absolute) */
    item(0x74u, 0x05, 1u); /*     Report Size (5) */
    item(0x94u, 0x01, 1u); /*     Report Count (1) */
    item(0x80u, 0x01, 1u); /*     Input (Constant): padding */
    item(0x04u, 0x01, 1u); /*     Usage Page (Generic Desktop) */
    item(0x08u, 0x30, 1u); /*     Usage (X) */
    item(0x08u, 0x31, 1u); /*     Usage (Y) */
    item(0x14u, -32767, 2u);
    item(0x24u, 32767, 2u);
    item(0x34u, -xyPhys, 2u);
    item(0x44u, xyPhys, 2u);
    item(0x64u, 0x13, 1u); /*     Unit (English linear: inch) */
    item(0x54u, 0x0E, 1u); /*     Unit Exponent (-2) */
    item(0x74u, 0x10, 1u); /*     Report Size (16) */
    item(0x94u, 0x02, 1u); /*     Report Count (2) */
    item(0x80u, 0x06, 1u); /*     Input (Data, Variable, Relative) */
    item(0x08u, 0x38, 1u); /*     Usage (Wheel) */
    item(0x14u, -127, 1u);
    item(0x24u, 127, 1u);
    item(0x34u, -wheelPhys, 2u);
    item(0x44u, wheelPhys, 2u);
    item(0x54u, 0x0D, 1u); /*     Unit Exponent (-3) */
    item(0x74u, 0x08, 1u); /*     Report Size (8) */
    item(0x94u, 0x01, 1u); /*     Report Count (1) */
    item(0x80u, 0x06, 1u); /*     Input (Data, Variable, Relative) */
    item(0x04u, 0x0C, 1u); /*     Usage Page (Consumer) */
    d.bytes[n++] = 0x0Au;  /*     Usage (AC Pan, 0x0238) */
    d.bytes[n++] = 0x38u;
    d.bytes[n++] = 0x02u;
    item(0x74u, 0x08, 1u); /*     Report Size (8) */
    item(0x94u, 0x01, 1u); /*     Report Count (1) */
    item(0x80u, 0x06, 1u); /*     Input (Data, Variable, Relative) */
    d.bytes[n++] = 0xC0u;  /*   End Collection */
    d.bytes[n++] = 0xC0u;  /* End Collection */
    d.length = n;
    return d;
}

constexpr TouchpadHidDescriptor kTouchpadHidDescriptor =
    makeTouchpadHidDescriptor(kTouchpadDpiDefault, kTouchpadScrollResDefault);

static_assert(kTouchpadHidDescriptor.length > 0u &&
              kTouchpadHidDescriptor.length <= sizeof(kTouchpadHidDescriptor.bytes),
              "touchpad HID descriptor bounds");
static_assert(sizeof(kKeyboardHidDescriptor) == 67u, "keyboard descriptor length");
static_assert(sizeof(kConsumerHidDescriptor) == 25u, "consumer descriptor length");

/* ============================================================================================
 * 3. Keyboard & Consumer Encoders (8B Boot, 9B Report ID 5, 32B NKRO Bitmap, LED Output)
 * ============================================================================================ */

inline VOID encodeConsumerReport(const UINT8 wnConsumer[kWnConsumerBytes],
                                 UINT8 out3[kConsumerReportBytes], UINT16 *outUsage)
{
    const UINT16 usage = (wnConsumer != 0) ? (UINT16)(le16(wnConsumer + 1u) & 0x03FFu) : 0u;
    if (out3 != 0) {
        out3[0] = kReportIdConsumer;
        putLe16(out3 + 1u, usage);
    }
    if (outUsage != 0) {
        *outUsage = usage;
    }
}

inline VOID encodeConsumerRelease(UINT8 out3[kConsumerReportBytes])
{
    if (out3 != 0) {
        out3[0] = kReportIdConsumer;
        out3[1] = 0u;
        out3[2] = 0u;
    }
}

inline BOOL parseLedOutputReport(const UINT8 *data, UINT32 length, BOOL *outCapsOn)
{
    if (data == 0 || outCapsOn == 0) {
        return FALSE;
    }
    UINT8 leds = 0u;
    if (length == 2u && data[0] == kReportIdKeyboard) {
        leds = data[1];
    } else if (length == 1u) {
        leds = data[0];
    } else {
        return FALSE;
    }
    *outCapsOn = ((leds & kHidLedCapsLock) != 0u) ? TRUE : FALSE;
    return TRUE;
}

class KeyboardReportEncoder {
public:
    VOID reset()
    {
        modifiers_ = 0u;
        zeroBytes(keys_, 6u);
        zeroBytes(nkro_, kNkroBitmapBytes);
    }

    /* Processes a 9-byte WN8030 keyboard report {0x05, mods, rsvd, k0..k5}.
     * Preserves previous key slots on ErrorRollOver / POSTFail / Undefined (1..3).
     * Writes both 9-byte Report-ID-5 output and 8-byte boot report (optional). */
    VOID processReport(const UINT8 wnKey[kWnKeyboardBytes],
                       UINT8 out9[kKeyboardReportBytes],
                       UINT8 out8[kBootKeyboardReportBytes],
                       BOOL *outHasNewKeyPress)
    {
        BOOL rollover = FALSE;
        for (UINT32 i = 3u; i < kWnKeyboardBytes; ++i) {
            const UINT8 u = wnKey[i];
            if (u >= 1u && u <= 3u) {
                rollover = TRUE;
                break;
            }
        }

        const UINT8 nextMods = wnKey[1];
        BOOL newPress = FALSE;
        if (!rollover) {
            for (UINT32 i = 0u; i < 6u; ++i) {
                const UINT8 u = wnKey[3u + i];
                if (u != 0u && !hasKey(u)) {
                    newPress = TRUE;
                }
            }
            for (UINT32 i = 0u; i < 6u; ++i) {
                keys_[i] = wnKey[3u + i];
            }
        }
        modifiers_ = nextMods;
        rebuildNkro();
        emit(out9, out8);
        if (outHasNewKeyPress != 0) {
            *outHasNewKeyPress = newPress;
        }
    }

    VOID encodeRelease(UINT8 out9[kKeyboardReportBytes],
                       UINT8 out8[kBootKeyboardReportBytes])
    {
        reset();
        emit(out9, out8);
    }

    const UINT8 *nkroBitmap() const { return nkro_; }
    UINT8 modifiers() const { return modifiers_; }
    BOOL anyPressed() const
    {
        if (modifiers_ != 0u) {
            return TRUE;
        }
        for (UINT32 i = 0u; i < 6u; ++i) {
            if (keys_[i] != 0u) {
                return TRUE;
            }
        }
        return FALSE;
    }

private:
    BOOL hasKey(UINT8 usage) const
    {
        for (UINT32 i = 0u; i < 6u; ++i) {
            if (keys_[i] == usage) {
                return TRUE;
            }
        }
        return FALSE;
    }

    VOID rebuildNkro()
    {
        zeroBytes(nkro_, kNkroBitmapBytes);
        for (UINT32 bit = 0u; bit < 8u; ++bit) {
            if ((modifiers_ & (UINT8)(1u << bit)) != 0u) {
                const UINT32 u = 0xE0u + bit;
                nkro_[u >> 3] = (UINT8)(nkro_[u >> 3] | (UINT8)(1u << (u & 7u)));
            }
        }
        for (UINT32 i = 0u; i < 6u; ++i) {
            const UINT8 u = keys_[i];
            if (u != 0u) {
                nkro_[u >> 3] = (UINT8)(nkro_[u >> 3] | (UINT8)(1u << (u & 7u)));
            }
        }
    }

    VOID emit(UINT8 out9[kKeyboardReportBytes], UINT8 out8[kBootKeyboardReportBytes]) const
    {
        if (out9 != 0) {
            out9[0] = kReportIdKeyboard;
            out9[1] = modifiers_;
            out9[2] = 0u;
            for (UINT32 i = 0u; i < 6u; ++i) {
                out9[3u + i] = keys_[i];
            }
        }
        if (out8 != 0) {
            out8[0] = modifiers_;
            out8[1] = 0u;
            for (UINT32 i = 0u; i < 6u; ++i) {
                out8[2u + i] = keys_[i];
            }
        }
    }

    UINT8 modifiers_;
    UINT8 keys_[6];
    UINT8 nkro_[kNkroBitmapBytes];
};

/* ============================================================================================
 * 4. 3-Slot Touchpad / Clickpad Decoder (Pure Integer, Zero Float)
 * ============================================================================================ */

struct TouchpadConfig {
    INT32  divide;        /* touchpad X counts per pointer count (default 1) */
    INT32  scrollCounts;  /* X counts per wheel / AC Pan count (default 5) */
    BOOL   tapEnabled;    /* tap-to-click (default TRUE) */
    BOOL   invertX;       /* invert X axis (default FALSE) */
    BOOL   invertY;       /* invert Y axis (default FALSE) */
    BOOL   scrollInvert;  /* invert natural scroll direction (default FALSE) */
    BOOL   axisLock;      /* 2:1 scroll axis lock (default TRUE) */
    BOOL   restingThumb;  /* ignore resting thumb in bottom fifth (default TRUE) */
    UINT32 typingMs;      /* disable-while-typing window (default 250 ms) */
    UINT32 pressSettleMs; /* post-click motion settle window (default 50 ms) */
    UINT32 tapMs;         /* max tap duration (default 220 ms) */
    UINT32 tapTravel;     /* max tap travel in X counts (default 150) */
    UINT32 secondaryMm;   /* max two-finger click separation for right click (default 45 mm) */
    UINT32 pauseGapMs;    /* gap after which scroll lock resets (default 60 ms) */
};

inline TouchpadConfig defaultTouchpadConfig()
{
    TouchpadConfig c = {};
    c.divide = 1;
    c.scrollCounts = 5;
    c.tapEnabled = TRUE;
    c.invertX = FALSE;
    c.invertY = FALSE;
    c.scrollInvert = FALSE;
    c.axisLock = TRUE;
    c.restingThumb = TRUE;
    c.typingMs = 250u;
    c.pressSettleMs = 50u;
    c.tapMs = 220u;
    c.tapTravel = 150u;
    c.secondaryMm = 45u;
    c.pauseGapMs = 60u;
    return c;
}

class TouchpadDecoder {
public:
    VOID reset()
    {
        UINT8 *raw = reinterpret_cast<UINT8 *>(this);
        for (UINTN i = 0u; i < sizeof(TouchpadDecoder); ++i) {
            raw[i] = 0u;
        }
        cfg_ = defaultTouchpadConfig();
        pressButton_ = 1u;
    }

    VOID configure(const TouchpadConfig &cfg)
    {
        cfg_ = cfg;
        if (cfg_.divide < 1) {
            cfg_.divide = 1;
        }
        if (cfg_.scrollCounts < 1) {
            cfg_.scrollCounts = 1;
        }
    }

    const TouchpadConfig &config() const { return cfg_; }

    VOID notifyKeyTyped(UINT64 nowMs)
    {
        lastKeyMs_ = nowMs;
        typed_ = TRUE;
    }

    /* Processes a 27-byte WN8030 touchpad report (ID 0x19).
     * Emits 0, 1, or 2 7-byte pointer reports into out[][7]. */
    UINT32 processTouchpad(const UINT8 tp[kWnTouchpadBytes], UINT64 nowMs,
                           UINT8 out[2][kPointerReportBytes])
    {
        if (tp == 0 || out == 0) {
            return 0u;
        }
        const UINT8 count = tp[kWnTouchpadBytes - 1u];
        if (count > kTouchpadMaxContacts) {
            return 0u;
        }

        const BOOL paused = (cfg_.pauseGapMs != 0u && fingers_ != 0u &&
                             nowMs >= atMs_ && (nowMs - atMs_) > cfg_.pauseGapMs) ? TRUE : FALSE;
        atMs_ = nowMs;

        /* Continuation packet (count 0 immediately after count > 3): keep contacts alive. */
        if (count == 0u && continuation_) {
            continuation_ = FALSE;
            ++continuations_;
            return 0u;
        }
        continuation_ = (count > kTouchpadSlots) ? TRUE : FALSE;
        if (count != 0u) {
            countSeen_ = TRUE;
        }
        const UINT32 slots = (count != 0u)
                                 ? ((count < kTouchpadSlots) ? count : kTouchpadSlots)
                                 : (countSeen_ ? 0u : kTouchpadSlots);

        /* Collect touching confident contacts, sorted by contact ID. */
        UINT32 seen = 0u;
        UINT8 ids[kTouchpadSlots] = {};
        INT32 xs[kTouchpadSlots] = {};
        INT32 ys[kTouchpadSlots] = {};
        BOOL palmFollowed = FALSE;
        for (UINT32 f = 0u; f < slots; ++f) {
            const UINT8 *p = tp + 2u + 8u * f;
            const UINT8 flags = p[0];
            const UINT8 cid = p[1];
            if ((flags & 0x01u) == 0u) {
                continue; /* lifted */
            }
            if ((flags & 0x04u) == 0u) {
                /* Palm (tip without confidence): disqualify tap if previously a finger. */
                for (UINT32 i = 0u; i < fingers_; ++i) {
                    if (contacts_[i] == cid) {
                        palmFollowed = TRUE;
                    }
                }
                continue;
            }
            INT32 rx = (INT32)le16(p + 4u);
            INT32 ry = (INT32)le16(p + 6u);
            if (rx < 0) {
                rx = 0;
            } else if (rx > (INT32)kTouchXMax) {
                rx = (INT32)kTouchXMax;
            }
            if (ry < 0) {
                ry = 0;
            } else if (ry > (INT32)kTouchYMax) {
                ry = (INT32)kTouchYMax;
            }
            rx = cfg_.invertX ? ((INT32)kTouchXMax - rx) : rx;
            ry = cfg_.invertY ? ((INT32)kTouchYMax - ry) : ry;

            UINT32 at = seen;
            while (at > 0u && ids[at - 1u] > cid) {
                ids[at] = ids[at - 1u];
                xs[at] = xs[at - 1u];
                ys[at] = ys[at - 1u];
                --at;
            }
            ids[at] = cid;
            xs[at] = rx;
            ys[at] = ry;
            ++seen;
        }

        /* Resting-thumb rejection with exit hysteresis (150 counts above kRestY). */
        BOOL keep[kTouchpadSlots] = { TRUE, TRUE, TRUE };
        BOOL restoredThumb = FALSE;
        if (cfg_.restingThumb) {
            UINT8 nextRested[kTouchpadSlots] = {};
            UINT32 nextRestedCount = 0u;
            for (UINT32 f = 0u; f < seen; ++f) {
                if (wasRested(ids[f]) && ys[f] >= (kRestY - kRestHysteresis)) {
                    keep[f] = FALSE;
                    if (nextRestedCount < kTouchpadSlots) {
                        nextRested[nextRestedCount++] = ids[f];
                    }
                }
            }
            BOOL above = FALSE;
            for (UINT32 f = 0u; f < seen; ++f) {
                if (keep[f] && ys[f] < kRestY) {
                    above = TRUE;
                }
            }
            if (above) {
                for (UINT32 f = 0u; f < seen; ++f) {
                    if (keep[f] && ys[f] >= kRestY) {
                        keep[f] = FALSE;
                        if (nextRestedCount < kTouchpadSlots) {
                            nextRested[nextRestedCount++] = ids[f];
                        }
                    }
                }
            }
            for (UINT32 f = 0u; f < seen; ++f) {
                if (keep[f] && wasRested(ids[f])) {
                    restoredThumb = TRUE;
                }
            }
            restedCount_ = (UINT8)nextRestedCount;
            for (UINT32 i = 0u; i < kTouchpadSlots; ++i) {
                restedIds_[i] = nextRested[i];
            }
        } else {
            restedCount_ = 0u;
        }

        UINT32 fingers = 0u;
        INT32 cx = 0;
        INT32 cy = 0;
        INT32 fx[2] = {};
        INT32 fy[2] = {};
        for (UINT32 f = 0u; f < seen; ++f) {
            if (!keep[f]) {
                continue;
            }
            ids[fingers] = ids[f];
            if (fingers < 2u) {
                fx[fingers] = xs[f];
                fy[fingers] = ys[f];
            }
            cx += xs[f];
            cy += ys[f];
            ++fingers;
        }
        if (fingers != 0u) {
            cx /= (INT32)fingers;
            cy /= (INT32)fingers;
        }

        /* Start of a new touch gesture. */
        if (fingers != 0u && fingers_ == 0u && !touching_) {
            touching_ = TRUE;
            downMs_ = nowMs;
            travel_ = 0u;
            most_ = 0u;
            pressed_ = FALSE;
            palm_ = restoredThumb;
            scrolled_ = FALSE;
            ignored_ = (cfg_.typingMs != 0u && typed_ && nowMs >= lastKeyMs_ &&
                        (nowMs - lastKeyMs_) < cfg_.typingMs) ? TRUE : FALSE;
        } else if (restoredThumb) {
            palm_ = TRUE;
        }
        if (palmFollowed) {
            palm_ = TRUE;
        }
        if (fingers > most_) {
            most_ = (UINT8)fingers;
        }

        /* Physical clickpad button (byte 1: bit 0 primary switch, bit 1 secondary switch). */
        const UINT8 rawBtns = tp[1];
        if ((rawBtns & 0x03u) != 0u) {
            pressed_ = TRUE;
        }
        const BOOL press = ((rawBtns & 0x01u) != 0u) ? TRUE : FALSE;
        const BOOL second = ((rawBtns & 0x02u) != 0u) ? TRUE : FALSE;
        if (press && !pressing_) {
            const INT64 dx = (INT64)(fx[1] - fx[0]);
            const INT64 dy = ((INT64)(fy[1] - fy[0]) * (INT64)kYNum) / (INT64)kYDen;
            const INT64 farCounts = (INT64)cfg_.secondaryMm * 34;
            const BOOL apart = (fingers == 2u && (dx * dx + dy * dy) > (farCounts * farCounts))
                                   ? TRUE : FALSE;
            pressButton_ = (fingers >= 2u && !apart) ? 2u : 1u;
        }
        if (press != pressing_ || second != second_) {
            settleUntil_ = nowMs + cfg_.pressSettleMs;
        }
        pressing_ = press;
        second_ = second;

        UINT8 buttons = press ? pressButton_ : 0u;
        if (second) {
            buttons = (UINT8)(buttons | 0x02u);
        }

        BOOL sameSet = (fingers == fingers_) ? TRUE : FALSE;
        for (UINT32 f = 0u; sameSet && f < fingers; ++f) {
            if (ids[f] != contacts_[f]) {
                sameSet = FALSE;
            }
        }

        if (fingers != fingers_ || !sameSet) {
            /* Membership or ID set changed: rebase without cursor jump. */
            moveX_ = 0;
            moveY_ = 0;
            scrollX_ = 0;
            scrollY_ = 0;
            lockX_ = 0u;
            lockY_ = 0u;
            lock_ = 0u;
        } else if (paused) {
            /* Pause gap: clear scroll lock, preserve small continuous 1-finger steps. */
            scrollX_ = 0;
            scrollY_ = 0;
            lockX_ = 0u;
            lockY_ = 0u;
            lock_ = 0u;
            const INT32 dx = cx - x_;
            const INT32 dy = cy - y_;
            const INT32 ax = (dx < 0) ? -dx : dx;
            const INT32 ay = (dy < 0) ? -dy : dy;
            if (fingers == 1u && ax <= 150 && ay <= 150) {
                travel_ += (UINT32)(ax + (ay * kYNum + kYDen / 2) / kYDen);
                if (!ignored_ && nowMs >= settleUntil_) {
                    moveX_ += dx;
                    moveY_ += kYNum * dy;
                }
            } else {
                moveX_ = 0;
                moveY_ = 0;
            }
        } else if (fingers != 0u) {
            const INT32 dx = cx - x_;
            const INT32 dy = cy - y_;
            const INT32 ax = (dx < 0) ? -dx : dx;
            const INT32 ay = (dy < 0) ? -dy : dy;
            travel_ += (UINT32)(ax + (ay * kYNum + kYDen / 2) / kYDen);
            if (!ignored_ && nowMs >= settleUntil_) {
                if (fingers == 1u) {
                    moveX_ += dx;
                    moveY_ += kYNum * dy;
                } else {
                    const INT32 sign = cfg_.scrollInvert ? -1 : 1;
                    scrollX_ += sign * dx;
                    scrollY_ -= sign * kYNum * dy;
                    updateAxisLock(dx, dy);
                }
            }
        }

        const UINT64 elapsed = (nowMs >= downMs_) ? (nowMs - downMs_) : (cfg_.tapMs + 1u);
        const BOOL tapped = (fingers == 0u && touching_ && cfg_.tapEnabled && !pressed_ &&
                             !ignored_ && !palm_ && !scrolled_ &&
                             elapsed <= cfg_.tapMs && travel_ <= cfg_.tapTravel) ? TRUE : FALSE;
        const UINT8 tapBtn = (most_ >= 3u) ? 4u : ((most_ == 2u) ? 2u : 1u);
        if (fingers == 0u && touching_) {
            touching_ = FALSE;
        }

        fingers_ = (UINT8)fingers;
        for (UINT32 f = 0u; f < fingers; ++f) {
            contacts_[f] = ids[f];
        }
        x_ = cx;
        y_ = cy;

        if (lock_ == 1u) {
            scrollX_ = 0;
        } else if (lock_ == 2u) {
            scrollY_ = 0;
        }

        UINT32 emitted = 0u;
        const INT32 mx = takeScaled(&moveX_, cfg_.divide, 32767);
        const INT32 my = takeScaled(&moveY_, kYDen * cfg_.divide, 32767);
        const BOOL scrolling = (!cfg_.axisLock || lock_ != 0u) ? TRUE : FALSE;
        const INT32 sy = scrolling ? takeScaled(&scrollY_, kYDen * cfg_.scrollCounts, 127) : 0;
        const INT32 sx = scrolling ? takeScaled(&scrollX_, cfg_.scrollCounts, 127) : 0;

        if (mx != 0 || my != 0 || sy != 0 || sx != 0 || buttons != buttons_) {
            buttons_ = buttons;
            putPointer(out[emitted++], buttons, mx, my, sy, sx);
            if (sx != 0 || sy != 0) {
                scrolled_ = TRUE;
            }
        }
        if (tapped && buttons == 0u) {
            emitted = 0u;
            putPointer(out[emitted++], tapBtn, 0, 0, 0, 0);
            putPointer(out[emitted++], 0u, 0, 0, 0, 0);
            ++taps_;
        }
        return emitted;
    }

    static VOID processMouse(const UINT8 m[kWnMouseBytes], UINT8 out[kPointerReportBytes])
    {
        if (m == 0 || out == 0) {
            return;
        }
        INT32 wheel = (INT16)le16(m + 6u);
        if (wheel > 127) {
            wheel = 127;
        } else if (wheel < -127) {
            wheel = -127;
        }
        putPointer(out, (UINT8)(m[1] & 0x07u), (INT16)le16(m + 2u),
                   (INT16)le16(m + 4u), wheel, 0);
    }

    VOID releaseAndReset(UINT8 outRelease[kPointerReportBytes], BOOL *outEmitRelease)
    {
        const BOOL hadButtons = (buttons_ != 0u || pressing_ || second_) ? TRUE : FALSE;
        if (outRelease != 0) {
            putPointer(outRelease, 0u, 0, 0, 0, 0);
        }
        if (outEmitRelease != 0) {
            *outEmitRelease = hadButtons;
        }
        const TouchpadConfig savedCfg = cfg_;
        const BOOL savedCountSeen = countSeen_;
        const UINT32 savedTaps = taps_;
        const UINT32 savedCont = continuations_;
        reset();
        cfg_ = savedCfg;
        countSeen_ = savedCountSeen;
        taps_ = savedTaps;
        continuations_ = savedCont;
    }

    UINT32 taps() const { return taps_; }
    UINT32 continuations() const { return continuations_; }
    UINT8  buttons() const { return buttons_; }
    UINT8  activeFingers() const { return fingers_; }
    UINT8  scrollLockAxis() const { return lock_; }

private:
    BOOL wasRested(UINT8 cid) const
    {
        for (UINT32 i = 0u; i < restedCount_; ++i) {
            if (restedIds_[i] == cid) {
                return TRUE;
            }
        }
        return FALSE;
    }

    VOID updateAxisLock(INT32 dx, INT32 dy)
    {
        if (!cfg_.axisLock || lock_ != 0u) {
            return;
        }
        const UINT32 ax = (UINT32)((dx < 0) ? -dx : dx);
        const UINT32 ay = (UINT32)((dy < 0) ? -dy : dy);
        lockX_ += ax * (UINT32)kYDen;
        lockY_ += ay * (UINT32)kYNum;
        if (lockX_ + lockY_ < 40u * (UINT32)kYDen) {
            return;
        }
        if (lockY_ >= 2u * lockX_) {
            lock_ = 1u; /* vertical */
        } else if (lockX_ >= 2u * lockY_) {
            lock_ = 2u; /* horizontal */
        } else {
            lock_ = 3u; /* free */
        }
    }

    static INT32 takeScaled(INT32 *pending, INT32 unit, INT32 limit)
    {
        INT32 steps = *pending / unit;
        if (steps > limit) {
            steps = limit;
        } else if (steps < -limit) {
            steps = -limit;
        }
        *pending -= steps * unit;
        return steps;
    }

    static VOID putPointer(UINT8 o[kPointerReportBytes], UINT8 buttons,
                           INT32 x, INT32 y, INT32 wheel, INT32 pan)
    {
        o[0] = buttons;
        putLe16(o + 1u, (UINT16)(INT16)x);
        putLe16(o + 3u, (UINT16)(INT16)y);
        o[5] = (UINT8)(INT8)wheel;
        o[6] = (UINT8)(INT8)pan;
    }

    TouchpadConfig cfg_;
    UINT8  contacts_[kTouchpadSlots];
    UINT8  restedIds_[kTouchpadSlots];
    UINT8  restedCount_;
    UINT8  fingers_;
    UINT8  buttons_;
    UINT8  most_;
    UINT8  pressButton_;
    UINT8  lock_;
    BOOL   touching_;
    BOOL   pressed_;
    BOOL   pressing_;
    BOOL   second_;
    BOOL   continuation_;
    BOOL   countSeen_;
    BOOL   ignored_;
    BOOL   typed_;
    BOOL   palm_;
    BOOL   scrolled_;
    INT32  x_;
    INT32  y_;
    INT32  moveX_;
    INT32  moveY_;
    INT32  scrollX_;
    INT32  scrollY_;
    UINT32 travel_;
    UINT32 lockX_;
    UINT32 lockY_;
    UINT64 downMs_;
    UINT64 lastKeyMs_;
    UINT64 settleUntil_;
    UINT64 atMs_;
    UINT32 taps_;
    UINT32 continuations_;
};

} /* namespace pianokeyboard */

#endif /* PIANO_KEYBOARD_HID_H */
