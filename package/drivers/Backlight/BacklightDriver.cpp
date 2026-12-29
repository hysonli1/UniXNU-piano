/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BacklightDriver.cpp — L3 piano backlight driver: C ABI over the portable dual-KTZ8866
 * controller (Ktz8866.h).
 *
 * Stage ladder and parameters come from Contracts (BootArgsContract.h /
 * PianoFeatureSwitches.def):
 *   piano-backlight        stage 0..3 (default 0 = INERT)
 *   piano-backlight-min    floor code 1..2047 (default 32)
 *   piano-backlight-boot   initial percentage 0..100 (default 0 = preserve found level)
 *   piano-backlight-flags  1 = read FLAG (0x0F) during survey (clears latched faults)
 *
 * Stage 0 performs zero bus and GPIO accesses. All runtime state is static
 * zero-initialised .bss: no heap, no static constructors, no weak_import.
 */
#include "types.h"
#include "BacklightDriver.h"
#include "Ktz8866.h"

namespace {

/* Zero-initialised .bss state. gStage == 0 is PIANO_DRV_STAGE_INERT. */
const BacklightBusOps *gOps;
PianoDriverStage gStage;
pianobacklight::Controller gController;

} /* namespace */

extern "C" BOOL piano_backlight_init(VOID)
{
    PianoDriverStage stage;
    UINT32 floor;
    UINT32 bootPercent;
    UINT32 flags;
    pianobacklight::Config config;
    BOOL bothIcs;

    gController.reset();
    gStage = PIANO_DRV_STAGE_INERT;

    stage = pianoFeatureGetStage(PIANO_SW_BACKLIGHT);
    if (stage == PIANO_DRV_STAGE_INERT) {
        return TRUE; /* zero I2C reads/writes, zero GPIO reads */
    }
    if (stage != PIANO_DRV_STAGE_SURVEY && stage != PIANO_DRV_STAGE_INIT &&
        stage != PIANO_DRV_STAGE_ACTIVE) {
        return FALSE;
    }

    floor = pianoFeatureGetParam(PIANO_PARAM_BL_MIN_CODE);
    bootPercent = pianoFeatureGetParam(PIANO_PARAM_BL_BOOT_PCT);
    flags = pianoFeatureGetParam(PIANO_PARAM_BL_FLAGS);
    if (floor < 1u) {
        floor = 1u;
    }
    if (floor > 2047u) {
        floor = 2047u;
    }
    if (bootPercent > 100u) {
        bootPercent = 100u;
    }

    config.floor = (UINT16)floor;
    config.bootPercent = bootPercent;
    config.readFlags = (flags != 0u) ? TRUE : FALSE;
    config.errorLimit = pianobacklight::kErrorLimit;

    gController.configure(gOps, config);
    gStage = stage;

    if (gOps == 0 || gOps->readReg == 0) {
        return FALSE;
    }
    bothIcs = gController.survey();
    if (stage == PIANO_DRV_STAGE_SURVEY) {
        return TRUE; /* the read-only survey ran; zero writes */
    }
    if (bothIcs == FALSE) {
        return FALSE; /* takeover refused: strictly read-only from here on */
    }
    if (stage == PIANO_DRV_STAGE_INIT) {
        return gController.start(); /* zero writes */
    }
    if (gOps->writeReg == 0) {
        return FALSE;
    }
    return gController.activate();
}

extern "C" VOID piano_backlight_reset(VOID)
{
    gController.reset();
    gStage = PIANO_DRV_STAGE_INERT;
}

extern "C" VOID piano_backlight_bind_ops(const BacklightBusOps *ops)
{
    gOps = ops;
    gController.reset();
    gStage = PIANO_DRV_STAGE_INERT;
}

extern "C" PianoDriverStage piano_backlight_stage(VOID)
{
    return gStage;
}

extern "C" BOOL piano_backlight_set_percent(UINT32 percent)
{
    if (gStage != PIANO_DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    return gController.setPercent(percent);
}

extern "C" BOOL piano_backlight_set_code(UINT16 code)
{
    if (gStage != PIANO_DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    return gController.setCode(code);
}

extern "C" BOOL piano_backlight_set_power(BOOL on)
{
    if (gStage != PIANO_DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    return gController.setPower(on);
}

extern "C" UINT16 piano_backlight_get_code(VOID)
{
    return gController.code();
}

extern "C" BOOL piano_backlight_is_lit(VOID)
{
    return gController.isLit();
}

extern "C" PianoPanelVariant piano_backlight_panel_variant(VOID)
{
    return gController.panel();
}
