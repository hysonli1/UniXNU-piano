/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ButtonsDriver.cpp — L3 piano physical buttons C ABI over piano_buttons::Controller.
 *
 * Stage ladder and idle poll parameter come from Contracts (BootArgsContract.h /
 * FeatureSwitches.def):
 *   piano-buttons       stage 0..3 (default 0 = INERT)
 *   piano-buttons-idle  idle poll interval in ms, 10..200 (default 40)
 *
 * Stage 0 performs zero bus/SPMI accesses. All runtime state lives in zero-initialized
 * .bss: zero heap, zero static constructors, zero weak_import.
 */
#include "types.h"
#include "ButtonsDriver.h"
#include "ButtonsProtocol.h"

namespace {

/* Zero-initialized .bss state. gStage == 0 is DRV_STAGE_INERT. */
const ButtonsBusOps *gOps;
DriverStage gStage;
piano_buttons::Controller gController;

} /* namespace */

extern "C" BOOL piano_buttons_init(VOID)
{
    DriverStage stage;
    UINT32 idleMs;
    BOOL surveyOk;

    gController.reset();
    gStage = DRV_STAGE_INERT;

    stage = featureGetStage(FEATURE_SW_BUTTONS);
    if (stage == DRV_STAGE_INERT) {
        return TRUE; /* zero SPMI/arbiter accesses */
    }
    if (stage != DRV_STAGE_SURVEY && stage != DRV_STAGE_INIT &&
        stage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }

    idleMs = featureGetParam(FEATURE_PARAM_BUTTONS_IDLE_MS);
    gController.configure(gOps, idleMs);

    if (gOps == 0 || gOps->readReg == 0) {
        return FALSE;
    }

    surveyOk = gController.survey();
    if (stage == DRV_STAGE_SURVEY) {
        gStage = DRV_STAGE_SURVEY;
        gController.setStage(DRV_STAGE_SURVEY);
        return TRUE; /* read-only survey ran; query validity via piano_buttons_survey_valid() */
    }
    if (surveyOk == FALSE) {
        gStage = DRV_STAGE_INERT;
        gController.setStage(DRV_STAGE_INERT);
        return FALSE;
    }

    gStage = stage;
    gController.setStage(stage);
    return TRUE;
}

extern "C" VOID piano_buttons_reset(VOID)
{
    gController.reset();
    gStage = DRV_STAGE_INERT;
}

extern "C" VOID piano_buttons_bind_ops(const ButtonsBusOps *ops)
{
    gOps = ops;
    gController.reset();
    gStage = DRV_STAGE_INERT;
}

extern "C" DriverStage piano_buttons_stage(VOID)
{
    return gStage;
}

extern "C" UINT32 piano_buttons_idle_ms(VOID)
{
    return gController.idleMs();
}

extern "C" BOOL piano_buttons_survey_valid(VOID)
{
    return gController.surveyValid();
}

extern "C" BOOL piano_buttons_get_survey(ButtonsSurvey *outSurvey)
{
    if (outSurvey == 0) {
        return FALSE;
    }
    if (gStage == DRV_STAGE_INERT && gController.surveyAttempted() == FALSE) {
        return FALSE;
    }
    *outSurvey = gController.surveyData();
    return TRUE;
}

extern "C" BOOL piano_buttons_poll(UINT64 nowMs, ButtonsPollResult *outResult)
{
    if (gStage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    return gController.poll(nowMs, outResult);
}

extern "C" UINT8 piano_buttons_key_mask(VOID)
{
    return gController.reportedKeyMask();
}

extern "C" UINT32 piano_buttons_next_poll_ms(VOID)
{
    return gController.nextPollMs();
}

extern "C" const UINT8 *piano_buttons_hid_descriptor(UINT32 *outLen)
{
    if (outLen != 0) {
        *outLen = PIANO_BUTTONS_HID_DESC_BYTES;
    }
    return piano_buttons::kButtonsHidDescriptor;
}

extern "C" BOOL piano_buttons_latest_hid_report(UINT8 outReport[PIANO_BUTTONS_HID_REPORT_BYTES],
                                                UINT32 *outLen)
{
    if (gStage != DRV_STAGE_ACTIVE || outReport == 0) {
        if (outLen != 0) {
            *outLen = 0u;
        }
        return FALSE;
    }
    outReport[0] = gController.latestReportByte();
    if (outLen != 0) {
        *outLen = PIANO_BUTTONS_HID_REPORT_BYTES;
    }
    return TRUE;
}
