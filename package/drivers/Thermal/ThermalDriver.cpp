/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ThermalDriver.cpp — L3 piano thermal driver: C ABI over pianothermal::Controller.
 *
 * Stage ladder and polling period come from Contracts (BootArgsContract.h /
 * FeatureSwitches.def):
 *   piano-thermal       stage 0..3 (default 0 = INERT)
 *   piano-thermal-poll  period in ms, 250..5000 (default 1000)
 *
 * Stage 0 performs zero hardware callbacks. All runtime state lives in static
 * zero-initialised .bss: zero heap, zero static constructors, zero weak_import.
 */
#include "types.h"
#include "ThermalDriver.h"
#include "ThermalPolicy.h"

namespace {

/* Zero-initialised .bss state (gStage == 0 is DRV_STAGE_INERT). */
const ThermalOps *gOps;
DriverStage gStage;
pianothermal::Controller gController;

} /* namespace */

extern "C" BOOL piano_thermal_init(VOID)
{
    const DriverStage stage = featureGetStage(FEATURE_SW_THERMAL);
    const UINT32 pollMs = featureGetParam(FEATURE_PARAM_THERMAL_POLL_MS);

    gController.reset();
    gStage = DRV_STAGE_INERT;

    if (stage == DRV_STAGE_INERT) {
        return TRUE; /* zero TSENS/SPMI/SCMI callbacks */
    }
    if (gController.init(gOps, stage, pollMs) == FALSE) {
        gController.reset();
        return FALSE;
    }
    gStage = stage;
    return TRUE;
}

extern "C" VOID piano_thermal_reset(VOID)
{
    if (gStage != DRV_STAGE_INERT) {
        telemetryPublishThermal(0, FALSE, 0, FALSE, 0, FALSE, 0, FALSE, 0u);
    }
    gController.reset();
    gStage = DRV_STAGE_INERT;
}

extern "C" VOID piano_thermal_bind_ops(const ThermalOps *ops)
{
    gOps = ops;
    piano_thermal_reset();
}

extern "C" DriverStage piano_thermal_stage(VOID)
{
    return gStage;
}

extern "C" BOOL piano_thermal_poll(UINT64 nowContinuousUs)
{
    if (gStage == DRV_STAGE_INERT) {
        return FALSE;
    }
    return gController.poll(nowContinuousUs);
}

extern "C" ThermalPressure piano_thermal_pressure(VOID)
{
    return gController.pressure();
}

extern "C" ThermalProfile piano_thermal_profile(VOID)
{
    return gController.profile();
}

extern "C" BOOL piano_thermal_set_profile(ThermalProfile profile)
{
    if (gStage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    return gController.setProfile(profile);
}

extern "C" UINT32 piano_thermal_gpu_ceiling_khz(VOID)
{
    return gController.gpuCeilingKhz();
}

extern "C" UINT32 piano_thermal_poll_period_ms(VOID)
{
    return gController.pollPeriodMs();
}

extern "C" BOOL piano_thermal_snapshot(ThermalSnapshot *out)
{
    if (out == 0) {
        return FALSE;
    }
    gController.snapshot(out);
    return TRUE;
}
