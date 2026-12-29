/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchScreenHid.h — HID 1.11 standard Touch Screen report descriptor and 49-byte report.
 *
 * Native touch screen published by the driver (piano-touch-native=1|2): a standard HID
 * multi-touch Touch Screen on the Digitizer page, so macOS takes the panel as a direct
 * touch screen.  Written from the HID 1.11 specification and the HID Usage Tables
 * (pages 0x01 and 0x0D); no Apple descriptor or payload.
 *
 * Report (ID 1, 49 bytes): eight Finger slots of 6 bytes.  A slot: byte 0 bit 0 Tip
 * Switch, bit 1 In Range, bit 2 Touch Valid (confidence), bit 3 Untouch (with the tip:
 * the touch is cancelled), bits 4-7 zero; byte 1 Contact Identifier (1..8, 0 = empty);
 * bytes 2-3 X, bytes 4-5 Y, LE16 in 0..32767.  Physical extents: the panel's
 * 236.8 x 158.1 mm in 0.1 mm.
 *
 * Identity: vendor 0x1af4 (never Apple's 0x05ac), product 0x5453 ('TS'), location
 * 'PTS\0'.  Freestanding: types.h only, no libc/STL, no heap, no FP, no static ctors.
 */
#pragma once
#ifndef PIANO_TOUCH_SCREEN_HID_H
#define PIANO_TOUCH_SCREEN_HID_H

#include "types.h"

namespace piano_touch {

constexpr UINT32 kScreenVendorId = 0x1AF4u;
constexpr UINT32 kScreenProductId = 0x5453u;
constexpr UINT32 kScreenLocationId = 0x50545300u; /* 'P','T','S',0 */
constexpr UINT32 kScreenSlots = 8u;
constexpr UINT32 kScreenSlotBytes = 6u;
constexpr UINT32 kScreenReportBytes = 1u + kScreenSlots * kScreenSlotBytes; /* 49 */
constexpr UINT8 kScreenReportId = 1u;
constexpr INT32 kScreenMax = 32767;
constexpr INT32 kScreenPhysW = 2368; /* 0.1 mm: 3200 pixels of 74 um */
constexpr INT32 kScreenPhysH = 1581; /* 0.1 mm: 2136 pixels of 74 um */

/* Usage pages and usages (HID Usage Tables 1.x). */
constexpr UINT8 kPageGenericDesktop = 0x01u;
constexpr UINT8 kPageDigitizer = 0x0Du;
constexpr UINT8 kUsageX = 0x30u;
constexpr UINT8 kUsageY = 0x31u;
constexpr UINT8 kUsageTouchScreen = 0x04u;
constexpr UINT8 kUsageFinger = 0x22u;
constexpr UINT8 kUsageInRange = 0x32u;
constexpr UINT8 kUsageUntouch = 0x34u;
constexpr UINT8 kUsageTipSwitch = 0x42u;
constexpr UINT8 kUsageTouchValid = 0x47u;
constexpr UINT8 kUsageContactId = 0x51u;
constexpr UINT8 kSlotTip = 0x01u;
constexpr UINT8 kSlotInRange = 0x02u;
constexpr UINT8 kSlotValid = 0x04u;
constexpr UINT8 kSlotUntouch = 0x08u;

struct TouchScreenDescriptor {
    UINT8 bytes[768];
    UINT32 length;
};

constexpr TouchScreenDescriptor touchMakeScreenDescriptor()
{
    TouchScreenDescriptor d = {};
    UINT32 n = 0u;
    /* a short item with 1 or 2 data bytes */
    auto item = [&](UINT8 tag, INT32 value, UINT32 size) {
        d.bytes[n++] = (UINT8)(tag | size);
        for (UINT32 i = 0u; i < size; ++i) {
            d.bytes[n++] = (UINT8)((UINT32)value >> (8u * i));
        }
    };
    item(0x04u, kPageDigitizer, 1u);          /* Usage Page (Digitizer) */
    item(0x08u, kUsageTouchScreen, 1u);       /* Usage (Touch Screen) */
    item(0xA0u, 0x01, 1u);                    /* Collection (Application) */
    item(0x84u, kScreenReportId, 1u);         /*   Report ID (1) */
    for (UINT32 s = 0u; s < kScreenSlots; ++s) {
        item(0x04u, kPageDigitizer, 1u);      /*   Usage Page (Digitizer) */
        item(0x08u, kUsageFinger, 1u);        /*   Usage (Finger) */
        item(0xA0u, 0x02, 1u);                /*   Collection (Logical) */
        item(0x64u, 0, 1u);                   /*     Unit (none) */
        item(0x54u, 0, 1u);                   /*     Unit Exponent (0) */
        item(0x34u, 0, 1u);                   /*     Physical Minimum 0 */
        item(0x44u, 0, 1u);                   /*     Physical Maximum 0 (= logical) */
        item(0x08u, kUsageTipSwitch, 1u);     /*     Usage (Tip Switch) */
        item(0x08u, kUsageInRange, 1u);       /*     Usage (In Range) */
        item(0x08u, kUsageTouchValid, 1u);    /*     Usage (Touch Valid) */
        item(0x08u, kUsageUntouch, 1u);       /*     Usage (Untouch) */
        item(0x14u, 0, 1u);                   /*     Logical Minimum 0 */
        item(0x24u, 1, 1u);                   /*     Logical Maximum 1 */
        item(0x74u, 1, 1u);                   /*     Report Size 1 */
        item(0x94u, 4, 1u);                   /*     Report Count 4 */
        item(0x80u, 0x02, 1u);                /*     Input (Data, Variable, Absolute) */
        item(0x94u, 4, 1u);                   /*     Report Count 4 */
        item(0x80u, 0x03, 1u);                /*     Input (Constant, Variable): padding */
        item(0x08u, kUsageContactId, 1u);     /*     Usage (Contact Identifier) */
        item(0x24u, 255, 2u);                 /*     Logical Maximum 255 */
        item(0x74u, 8, 1u);                   /*     Report Size 8 */
        item(0x94u, 1, 1u);                   /*     Report Count 1 */
        item(0x80u, 0x02, 1u);                /*     Input (Data, Variable, Absolute) */
        item(0x04u, kPageGenericDesktop, 1u); /*     Usage Page (Generic Desktop) */
        item(0x24u, kScreenMax, 2u);          /*     Logical Maximum 32767 */
        item(0x64u, 0x11, 1u);                /*     Unit (SI linear: cm) */
        item(0x54u, 0x0E, 1u);                /*     Unit Exponent (-2): 0.1 mm */
        item(0x74u, 16, 1u);                  /*     Report Size 16 */
        item(0x94u, 1, 1u);                   /*     Report Count 1 */
        item(0x44u, kScreenPhysW, 2u);        /*     Physical Maximum 2368 */
        item(0x08u, kUsageX, 1u);             /*     Usage (X) */
        item(0x80u, 0x02, 1u);                /*     Input (Data, Variable, Absolute) */
        item(0x44u, kScreenPhysH, 2u);        /*     Physical Maximum 1581 */
        item(0x08u, kUsageY, 1u);             /*     Usage (Y) */
        item(0x80u, 0x02, 1u);                /*     Input (Data, Variable, Absolute) */
        d.bytes[n++] = 0xC0u;                 /*   End Collection */
    }
    d.bytes[n++] = 0xC0u;                     /* End Collection */
    d.length = n;
    return d;
}

constexpr TouchScreenDescriptor kTouchScreenDescriptor = touchMakeScreenDescriptor();
static_assert(kTouchScreenDescriptor.length < (UINT32)sizeof(kTouchScreenDescriptor.bytes),
              "touch HID descriptor buffer");
static_assert(kScreenReportBytes == 49u, "49-byte touch report");

/* One slot of a report. */
struct TouchScreenSlot {
    UINT8 flags;     /* kSlotTip | kSlotInRange | kSlotValid | kSlotUntouch */
    UINT8 contact;   /* 1..8; 0: empty */
    UINT16 x;        /* 0..32767 */
    UINT16 y;
};

/* Pixels (0..size-1) to 0..32767, clamped. */
inline UINT16 screenScale(INT32 v, INT32 size)
{
    if (size < 2) {
        return 0u;
    }
    if (v < 0) {
        v = 0;
    }
    if (v > size - 1) {
        v = size - 1;
    }
    return (UINT16)(((INT64)v * (INT64)kScreenMax) / (INT64)(size - 1));
}

/* A display UUID as WindowServer writes and parses one (NSUUID's string form,
 * 8-4-4-4-12 hex digits, either case). */
inline BOOL screenUuidValid(const CHAR8 *u)
{
    if (u == 0) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < 36u; ++i) {
        const CHAR8 c = u[i];
        if (i == 8u || i == 13u || i == 18u || i == 23u) {
            if (c != '-') {
                return FALSE;
            }
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                     (c >= 'A' && c <= 'F'))) {
            return FALSE;
        }
    }
    return (u[36] == 0) ? TRUE : FALSE;
}

/* The report of eight slots: 49 bytes, the report ID first.  Returns its length. */
inline UINT32 screenReport(const TouchScreenSlot slots[kScreenSlots],
                           UINT8 out[kScreenReportBytes])
{
    out[0] = kScreenReportId;
    for (UINT32 s = 0u; s < kScreenSlots; ++s) {
        UINT8 *p = out + 1u + s * kScreenSlotBytes;
        p[0] = (UINT8)(slots[s].flags & 0x0Fu);
        p[1] = slots[s].contact;
        p[2] = (UINT8)slots[s].x;
        p[3] = (UINT8)(slots[s].x >> 8);
        p[4] = (UINT8)slots[s].y;
        p[5] = (UINT8)(slots[s].y >> 8);
    }
    return kScreenReportBytes;
}

} /* namespace piano_touch */

#endif /* PIANO_TOUCH_SCREEN_HID_H */
