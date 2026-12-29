/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BacklightDriver.h — L3 piano backlight C ABI (dual KTZ8866, stage ladder 0..3).
 *
 * C11-clean, types.h widths only, zero libc/STL. The bus (QUPv3 GENI I2C + TLMM GPIO100)
 * is injected through BacklightBusOps; there are no weak_import declarations.
 *
 * Stage semantics (FeatureSwitches.def):
 *   0 INERT  : init does nothing at all (zero I2C reads/writes, zero GPIO reads);
 *   1 SURVEY : read-only survey of both ICs (+ GPIO100 panel strap), zero writes;
 *   2 INIT   : survey + dual-IC takeover check, caches found code/lit, zero writes;
 *   3 ACTIVE : takeover + runtime setters; piano-backlight-boot>0 applies that level once.
 * Setters return FALSE in stages 0..2, when either IC failed survey, and after the write
 * fault latch (8 consecutive failed write attempts).
 */
#pragma once
#ifndef PIANO_BACKLIGHT_DRIVER_H
#define PIANO_BACKLIGHT_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"

/* Runtime XNU service contract (xnu/BacklightXnu.cpp). callPlatformFunction takes
 * param1 = pointer to a UINT32 value (percent 0..100, 11-bit code, or power 0/1) and
 * returns kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNotReady (stage != ACTIVE) or
 * kIOReturnUnsupported (unknown function name). */
#define PIANO_PFN_BACKLIGHT_SET_PERCENT "piano-backlight-set-percent"
#define PIANO_PFN_BACKLIGHT_SET_CODE    "piano-backlight-set-code"
#define PIANO_PFN_BACKLIGHT_SET_POWER   "piano-backlight-set-power"

/* IORegistry property keys published by the XNU service (OSNumber, 32 bits):
 *   PIANO_PROP_DISPLAY_POWER   1 when both ICs are lit, 0 otherwise;
 *   PIANO_PROP_BACKLIGHT_CODE  current 11-bit code;
 *   PIANO_PROP_BACKLIGHT_PANEL PianoPanelVariant value. */
#define PIANO_PROP_BACKLIGHT_CODE       "piano-backlight-code"
#define PIANO_PROP_BACKLIGHT_PANEL      "piano-backlight-panel"

#ifdef __cplusplus
extern "C" {
#endif

/* Injected bus callbacks (all optional except readReg/writeReg; zero weak_import).
 * icIndex: 0 = primary KTZ8866 #0 (hub i2c3 @ 0x0098C000),
 *          1 = secondary KTZ8866 #1 (se8 i2c @ 0x00880000), both at 7-bit address 0x11.
 * readReg/writeReg return TRUE only when the I2C transaction was acknowledged.
 * done (optional) ends a burst and releases the bus pins.
 * readGpio100 (optional, read-only) returns the LCD_ID strap level: 1 = BOE, 0 = CSOT,
 * < 0 = unknown. It is never called in stage 0. */
typedef struct BacklightBusOps {
    VOID *ctx;
    BOOL (*readReg)(VOID *ctx, UINT32 icIndex, UINT8 reg, UINT8 *outVal);
    BOOL (*writeReg)(VOID *ctx, UINT32 icIndex, UINT8 reg, UINT8 val);
    VOID (*done)(VOID *ctx);
    INT32 (*readGpio100)(VOID *ctx);
} BacklightBusOps;

/* Init/reset/bind.
 * piano_backlight_init(): returns TRUE when the requested stage completed: always TRUE
 * in stage 0; TRUE after a stage-1 survey that ran (even if an IC did not answer);
 * stages 2/3 return TRUE only when both ICs passed survey and, for stage 3 with
 * piano-backlight-boot > 0, the initial brightness was applied. */
BOOL piano_backlight_init(VOID);
/* Clears all runtime state and returns to INERT. No bus/GPIO access; the bound ops stay. */
VOID piano_backlight_reset(VOID);
/* Binds the bus ops (may be NULL) and invalidates any previous survey/stage. */
VOID piano_backlight_bind_ops(const BacklightBusOps *ops);
/* Stage last entered by piano_backlight_init(); INERT before init and after reset. */
PianoDriverStage piano_backlight_stage(VOID);

/* Runtime brightness/power (stage 3 only; FALSE otherwise or when latched/not taken over).
 * set_percent: 0..100 % of the full 11-bit range, clamped to the floor, panel ends lit.
 * set_code   : 11-bit code (0..2047), clamped to the floor, panel ends lit.
 * set_power  : TRUE writes the code first and then BL_EN bit 6; FALSE clears bit 6 only. */
BOOL piano_backlight_set_percent(UINT32 percent);
BOOL piano_backlight_set_code(UINT16 code);
BOOL piano_backlight_set_power(BOOL on);

/* Last known 11-bit code (primary), lit state (both ICs) and GPIO100 panel variant. */
UINT16 piano_backlight_get_code(VOID);
BOOL piano_backlight_is_lit(VOID);
PianoPanelVariant piano_backlight_panel_variant(VOID);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_BACKLIGHT_DRIVER_H */
