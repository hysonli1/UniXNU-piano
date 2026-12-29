/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* KeyboardDriver.h — L3 Nanosic WN8030 keyboard cover C ABI (C11-clean, C++20-compatible).
 *
 * Stage ladder (FEATURE_SW_KEYBOARD / "piano-kb", default 0 = DRV_STAGE_INERT):
 *   0 INERT  : init() declines immediately (zero GPIO, I2C, or RPMh access).
 *   1 SURVEY : strictly read-only survey (TLMM CFG/IO, Hall levels, cmd-db, RSC probe).
 *   2 INIT   : survey + assert RST/SLEEP + enable ldob11/ldob14 + release + WN8030 probe.
 *   3 ACTIVE : full 66B/68B frame handling, attach/detach SM, 12 s keep-alive, Caps LED,
 *              backlight level + idle timeout (FEATURE_PARAM_KB_BL_TIMEOUT_S), sleep/detach
 *              power-down, and Hall suppression (lid_hall closed OR table_hall folded).
 *
 * Platform I/O is injected via KeyboardPlatformOps (zero weak_import, zero heap).
 */
#pragma once
#ifndef PIANO_KEYBOARD_DRIVER_H
#define PIANO_KEYBOARD_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"

/* IORegistry property keys published by PianoKeyboardService. */
#define PIANO_PROP_KEYBOARD_TABLE_HALL        "piano-keyboard-table-hall"
#define PIANO_PROP_KEYBOARD_SUPPRESSED        "piano-keyboard-suppressed"
#define PIANO_PROP_KEYBOARD_SLEEPING          "piano-keyboard-sleeping"
#define PIANO_PROP_KEYBOARD_STAGE             "piano-keyboard-stage"
#define PIANO_PROP_KEYBOARD_BACKLIGHT         "piano-keyboard-backlight"
#define PIANO_PROP_KEYBOARD_CAPS_LED          "piano-keyboard-caps-led"
#define PIANO_PROP_KEYBOARD_HID_DESC_KB       "HIDDescriptor-Keyboard"
#define PIANO_PROP_KEYBOARD_HID_DESC_CONSUMER "HIDDescriptor-Consumer"
#define PIANO_PROP_KEYBOARD_HID_DESC_TOUCHPAD "HIDDescriptor-Touchpad"

/* IOService::callPlatformFunction names (param1 = pointer to UINT32). */
#define PIANO_PFN_KEYBOARD_SET_SLEEP          "piano-keyboard-set-sleep"
#define PIANO_PFN_KEYBOARD_SET_BACKLIGHT      "piano-keyboard-set-backlight"
#define PIANO_PFN_KEYBOARD_SET_CAPS_LED       "piano-keyboard-set-caps-led"

#define PIANO_KEYBOARD_SURVEY_PIN_COUNT       ((UINT32)8u)

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KeyboardHallState {
    BOOL lidValid;     /* GPIO 80 sampled successfully */
    BOOL lidClosed;    /* active-low: GPIO 80 low = closed */
    BOOL tableValid;   /* GPIO 11 sampled successfully */
    BOOL tableFolded;  /* active-low: GPIO 11 low = folded back / tablet mode */
    BOOL suppressed;   /* TRUE iff lidClosed or tableFolded */
} KeyboardHallState;

typedef struct KeyboardPinSurvey {
    UINT32 gpio;
    UINT32 cfg;
    UINT32 io;
    BOOL   valid;
} KeyboardPinSurvey;

typedef struct KeyboardSurveySnapshot {
    KeyboardPinSurvey pins[PIANO_KEYBOARD_SURVEY_PIN_COUNT];
    KeyboardHallState hall;
    BOOL              cmdDbPresent;
    UINT32            ldob11Addr;
    UINT32            ldob14Addr;
    BOOL              rscPresent;
    UINT32            rscHwVersion;
    UINT32            rscNtcs;
    UINT32            rscNcmd;
} KeyboardSurveySnapshot;

typedef struct KeyboardStats {
    UINT32 framesAccepted;
    UINT32 framesEmpty;
    UINT32 framesRejected;
    UINT32 attachEvents;
    UINT32 detachEvents;
    UINT32 keepAlivesSent;
    UINT32 commandsSent;
    UINT32 commandErrors;
    UINT32 keyboardReports;
    UINT32 consumerReports;
    UINT32 pointerReports;
    UINT32 suppressedReports;
    UINT32 hallSuppressEvents;
    UINT32 sleepTransitions;
    UINT32 wakeTransitions;
    UINT32 backlightTimeouts;
} KeyboardStats;

typedef struct KeyboardPlatformOps {
    VOID *ctx;
    /* Stage 1 strictly read-only survey. */
    BOOL  (*surveyReadOnly)(VOID *ctx, KeyboardSurveySnapshot *out);
    /* Stage 2 power-on (assert RST/SLEEP, enable ldob11/ldob14, release, probe WN8030). */
    BOOL  (*powerUpAndProbe)(VOID *ctx);
    /* Power-down (assert SLEEP/RST, float SDA/SCL with PULL_NONE, disable ldob14/ldob11). */
    VOID  (*powerDown)(VOID *ctx);
    /* Read both active-low Hall switches (GPIO 80 lid, GPIO 11 table). */
    BOOL  (*readHall)(VOID *ctx, KeyboardHallState *out);
    /* Optional: read GPIO 97 IRQ level (1 = high/ready, 0 = low, <0 = unknown). */
    INT32 (*readIrqLevel)(VOID *ctx);
    /* Optional: drive GPIO 3 sleep line (TRUE = asserted LOW, FALSE = released HIGH). */
    BOOL  (*setSleepLine)(VOID *ctx, BOOL assertSleep);
    /* Write one 66-byte runtime command payload (adapter prepends 0x4C register byte). */
    BOOL  (*i2cWriteCommand)(VOID *ctx, const UINT8 cmd66[66]);
    /* Read one 68-byte wire frame from register 0x4C. */
    BOOL  (*i2cReadFrame)(VOID *ctx, UINT8 outFrame68[68]);
    /* Optional timing helpers. */
    VOID   (*sleepMs)(VOID *ctx, UINT32 ms);
    UINT64 (*nowMs)(VOID *ctx);
    /* Optional HID report delivery sinks. */
    VOID (*onKeyboardReport)(VOID *ctx, const UINT8 report9[9], const UINT8 boot8[8]);
    VOID (*onConsumerReport)(VOID *ctx, const UINT8 report3[3]);
    VOID (*onPointerReport)(VOID *ctx, const UINT8 report7[7]);
} KeyboardPlatformOps;

/* Lifecycle and state queries. */
BOOL        piano_keyboard_init(VOID);
VOID        piano_keyboard_reset(VOID);
VOID        piano_keyboard_bind_ops(const KeyboardPlatformOps *ops);
DriverStage piano_keyboard_stage(VOID);
BOOL        piano_keyboard_attached(VOID);
VOID        piano_keyboard_hall_state(KeyboardHallState *out);
BOOL        piano_keyboard_is_suppressed(VOID);
BOOL        piano_keyboard_is_sleeping(VOID);
UINT8       piano_keyboard_backlight_level(VOID);
BOOL        piano_keyboard_backlight_active(VOID);
BOOL        piano_keyboard_caps_led(VOID);

/* Runtime controls (Stage 3 ACTIVE only). */
BOOL piano_keyboard_set_backlight(UINT8 level);
BOOL piano_keyboard_set_caps_led(BOOL on);
BOOL piano_keyboard_set_sleep(BOOL sleeping, UINT64 nowMs);
BOOL piano_keyboard_handle_frame(const UINT8 *frame, UINT32 len, UINT64 nowMs);
BOOL piano_keyboard_poll_once(UINT64 nowMs);
VOID piano_keyboard_shutdown(VOID);

/* Latest encoded HID reports and telemetry counters. */
BOOL piano_keyboard_latest_keyboard_report(UINT8 out9[9], UINT8 out8[8]);
BOOL piano_keyboard_latest_consumer_report(UINT8 out3[3]);
BOOL piano_keyboard_latest_pointer_report(UINT8 out7[7]);
VOID piano_keyboard_stats(KeyboardStats *out);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_KEYBOARD_DRIVER_H */
