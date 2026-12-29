/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ButtonsDriver.h — L3 piano physical buttons C ABI (read-only SPMI0, stage ladder 0..3).
 *
 * C11-clean, types.h widths only, zero libc/STL, zero weak_import, zero write callbacks.
 * Hardware (Xiaomi Pad 8 Pro / piano, SM8750):
 *   - Power (KPDPWR): PMK8550 PON SID 0 base 0x1300 (PPID 0x013), INT_RT_STS 0x10 bit 7, active high
 *   - Vol-  (RESIN):  PMK8550 PON SID 0 base 0x1300 (PPID 0x013), INT_RT_STS 0x10 bit 6, active high
 *   - Vol+  (GPIO6):  PM8550 GPIO6 SID 1 base 0x8D00 (PPID 0x18D), INT_RT_STS 0x10 bit 0, active low
 *
 * Stage semantics (FeatureSwitches.def):
 *   0 INERT  : init returns TRUE immediately; zero SPMI/arbiter accesses; XNU probe() declines.
 *   1 SURVEY : read-only arbiter probe + PPID discovery + 8-register survey; polling refused.
 *   2 INIT   : read-only survey validated (arbiter v7, both PPIDs, both RT_STS); polling refused.
 *   3 ACTIVE : validated survey + runtime debounced polling and HID Consumer Control reports.
 */
#pragma once
#ifndef PIANO_BUTTONS_DRIVER_H
#define PIANO_BUTTONS_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* Reported button bitmask (matches HID Consumer Control byte 0 bits 0..2). */
#define PIANO_BTN_POWER        ((UINT8)0x01u)
#define PIANO_BTN_VOLUME_UP    ((UINT8)0x02u)
#define PIANO_BTN_VOLUME_DOWN  ((UINT8)0x04u)
#define PIANO_BTN_ALL_MASK     ((UINT8)0x07u)

/* HID Consumer Control descriptor and report sizes. */
#define PIANO_BUTTONS_HID_REPORT_BYTES  1u
#define PIANO_BUTTONS_HID_DESC_BYTES    27u

/* Survey register presence bits in ButtonsSurvey.readMask. */
#define PIANO_BTN_SURVEY_PON_TYPE      ((UINT8)0x01u)
#define PIANO_BTN_SURVEY_PON_SUBTYPE   ((UINT8)0x02u)
#define PIANO_BTN_SURVEY_PON_RT        ((UINT8)0x04u)
#define PIANO_BTN_SURVEY_GPIO_TYPE     ((UINT8)0x08u)
#define PIANO_BTN_SURVEY_GPIO_SUBTYPE  ((UINT8)0x10u)
#define PIANO_BTN_SURVEY_GPIO_RT       ((UINT8)0x20u)
#define PIANO_BTN_SURVEY_GPIO_MODE     ((UINT8)0x40u)
#define PIANO_BTN_SURVEY_GPIO_ENABLE   ((UINT8)0x80u)
#define PIANO_BTN_SURVEY_ALL_REGS      ((UINT8)0xFFu)

/* IORegistry property keys published by PianoButtonsService (xnu/ButtonsXnu.cpp). */
#define PIANO_PROP_BUTTONS_HID_DESC      "HIDDescriptor"
#define PIANO_PROP_BUTTONS_STAGE         "piano-buttons-stage"
#define PIANO_PROP_BUTTONS_IDLE_MS       "piano-buttons-idle-ms"
#define PIANO_PROP_BUTTONS_NEXT_POLL_MS  "piano-buttons-next-poll-ms"
#define PIANO_PROP_BUTTONS_KEY_MASK      "piano-buttons-key-mask"
#define PIANO_PROP_BUTTONS_REPORT        "piano-buttons-report"
#define PIANO_PROP_BUTTONS_SURVEY_VALID  "piano-buttons-survey-valid"
#define PIANO_PROP_BUTTONS_PON_APID      "piano-buttons-pon-apid"
#define PIANO_PROP_BUTTONS_GPIO_APID     "piano-buttons-gpio-apid"
#define PIANO_PROP_BUTTONS_PON_TYPE      "piano-buttons-pon-type"
#define PIANO_PROP_BUTTONS_PON_SUBTYPE   "piano-buttons-pon-subtype"
#define PIANO_PROP_BUTTONS_GPIO_TYPE     "piano-buttons-gpio-type"
#define PIANO_PROP_BUTTONS_GPIO_SUBTYPE  "piano-buttons-gpio-subtype"
#define PIANO_PROP_BUTTONS_GPIO_MODE     "piano-buttons-gpio-mode"
#define PIANO_PROP_BUTTONS_GPIO_ENABLE   "piano-buttons-gpio-enable"

#ifdef __cplusplus
extern "C" {
#endif

/* Strictly read-only SPMI0 callback interface (zero write callbacks).
 * probeArbiter and findPpid are optional (when NULL, readReg is invoked directly with
 * assumed discovery); readReg is required for stages 1..3. */
typedef struct ButtonsBusOps {
    VOID *ctx;
    BOOL (*probeArbiter)(VOID *ctx, UINT32 *outVersion, UINT32 *outCount, BOOL *outV7);
    BOOL (*findPpid)(VOID *ctx, UINT16 ppid, UINT32 *outApid, UINT32 *outOwner);
    BOOL (*readReg)(VOID *ctx, UINT16 ppid, UINT8 reg, UINT8 *outVal);
} ButtonsBusOps;

/* Snapshot of the read-only startup survey across PMK8550 PON and PM8550 GPIO6. */
typedef struct ButtonsSurvey {
    UINT32 arbiterVersion;
    UINT32 arbiterApidCount;
    BOOL   arbiterV7;
    BOOL   ponFound;
    UINT32 ponApid;
    UINT32 ponOwner;
    BOOL   gpioFound;
    UINT32 gpioApid;
    UINT32 gpioOwner;
    UINT8  ponType;
    UINT8  ponSubtype;
    UINT8  ponRtSts;
    UINT8  gpioType;
    UINT8  gpioSubtype;
    UINT8  gpioRtSts;
    UINT8  gpioMode;
    UINT8  gpioEnable;
    UINT8  readMask;
    UINT8  initialRawKeys;
    BOOL   valid;
} ButtonsSurvey;

/* Result of one debounced poll cycle at a caller-supplied monotonic timestamp (ms). */
typedef struct ButtonsPollResult {
    UINT8  rawPonRtSts;
    UINT8  rawGpioRtSts;
    UINT8  rawKeyMask;
    UINT8  reportedKeyMask;
    UINT8  hidReport[PIANO_BUTTONS_HID_REPORT_BYTES];
    UINT32 nextPollMs;
    BOOL   busValid;
    BOOL   reportChanged;
    BOOL   busy;
} ButtonsPollResult;

/* Init / reset / bind.
 * piano_buttons_init():
 *   - Stage 0 (INERT): returns TRUE with zero bus calls.
 *   - Stage 1 (SURVEY): runs read-only survey and returns TRUE if ops->readReg is bound.
 *   - Stage 2/3 (INIT/ACTIVE): returns TRUE only when the survey is valid. On failure,
 *     stage reverts to DRV_STAGE_INERT while leaving the failed survey queryable. */
BOOL piano_buttons_init(VOID);
/* Clears runtime state and returns to INERT (leaves bound ops intact). No bus access. */
VOID piano_buttons_reset(VOID);
/* Binds read-only bus ops (may be NULL) and resets runtime state to INERT. */
VOID piano_buttons_bind_ops(const ButtonsBusOps *ops);

/* Current stage, configured idle interval (10..200 ms, default 40 ms), and survey access. */
DriverStage piano_buttons_stage(VOID);
UINT32 piano_buttons_idle_ms(VOID);
BOOL piano_buttons_survey_valid(VOID);
BOOL piano_buttons_get_survey(ButtonsSurvey *outSurvey);

/* Runtime polling (stage 3 ACTIVE only; FALSE otherwise). */
BOOL piano_buttons_poll(UINT64 nowMs, ButtonsPollResult *outResult);
UINT8 piano_buttons_key_mask(VOID);
UINT32 piano_buttons_next_poll_ms(VOID);

/* HID Consumer Control descriptor (27 bytes) and latest 1-byte report. */
const UINT8 *piano_buttons_hid_descriptor(UINT32 *outLen);
BOOL piano_buttons_latest_hid_report(UINT8 outReport[PIANO_BUTTONS_HID_REPORT_BYTES],
                                     UINT32 *outLen);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_BUTTONS_DRIVER_H */
