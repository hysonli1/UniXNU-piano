/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AppleSmcService.h — L4 AppleSMC bridge C ABI (piano, macOS 27.3, stage ladder 0..3).
 *
 * C11-clean, types.h widths only, zero libc/STL, zero heap, zero static constructors.
 * The service never subclasses AppleSMCFamily; it is a plain IOService adapter (see
 * xnu/AppleSmcXnu.h) that stands in for AppleSMC.kext and delegates every policy
 * decision to the L2.5 SmcBridgeContract.h helpers:
 *   - smcBridgeShouldPublish()   DT "usb-c-smc-pwr" collision guard;
 *   - smcBridgeClientAllowed()    caller privilege gate (type 1 default, type 0 opt-in);
 *   - smcBridgeValidChargeLimit() 0 or 55..100 percent;
 *   - smcBridgeHandleCall()       CHLS/BSCL/MSHP/BSEC/BSEI + cmd 8 semantics.
 *
 * Stage ladder (FeatureSwitches.def, FEATURE_SW_SMC "piano-smc"):
 *   0 INERT  : init is a no-op (XNU probe() declines, start() returns false, zero maps);
 *   1 SURVEY : DT collision guard only; every client request is refused;
 *   2 INIT   : read-only SMC state; WRITE_BYTES refused with kIOReturnNotPermitted;
 *   3 ACTIVE : serves authorized 0x50/0xA8 calls and forwards CHLS/BSCL writes to the
 *              bound charge-limit sink (PowerBattery via runtime callPlatformFunction).
 *
 * No L3/L4 cross-layer dependency: the charge-limit write reaches PowerBattery only
 * through the injected AppleSmcChargeLimitSink callback. */
#pragma once
#ifndef SERVICES_APPLE_SMC_SERVICE_H
#define SERVICES_APPLE_SMC_SERVICE_H

#include "types.h"
#include "BootArgsContract.h"
#include "SmcBridgeContract.h"

/* IORegistry property keys published by AppleSmcService (OSNumber, 32 bits). */
#define APPLE_SMC_PROP_ACTIVE             "PianoSmcActive"
#define APPLE_SMC_PROP_COLLISION_REFUSED  "PianoSmcCollisionRefused"
#define APPLE_SMC_PROP_CHARGE_LIMIT_PCT   "PianoSmcChargeLimitPct"
#define APPLE_SMC_PROP_HPM_ENABLED        "PianoSmcHpmEnabled"

/* Device-tree property whose presence means a real usb-c-smc-pwr endpoint owns SMC. */
#define APPLE_SMC_DT_COLLISION_PROP       "usb-c-smc-pwr"

/* AppleSMC client types on macOS 27.3 (selector/open type). */
#define APPLE_SMC_CLIENT_TYPE_LIBSMC      ((UINT32)0u)
#define APPLE_SMC_CLIENT_TYPE_POWERD      ((UINT32)1u)

#ifdef __cplusplus
extern "C" {
#endif

/* Outcome of one key call (maps to an IOReturn in the XNU adapter). */
typedef enum AppleSmcCallStatus {
    APPLE_SMC_CALL_OK = 0,           /* success; inspect result byte (0x84/0xB8 allowed) */
    APPLE_SMC_CALL_BAD_ARGUMENT = 1, /* bad/unknown wire size or bad value (result 0x81) */
    APPLE_SMC_CALL_NOT_PRIVILEGED = 2, /* caller gate denied (kIOReturnNotPermitted) */
    APPLE_SMC_CALL_NOT_READY = 3,    /* stage 0/1 or service not started */
    APPLE_SMC_CALL_NOT_PERMITTED = 4, /* stage 2 read-only: WRITE_BYTES refused */
    APPLE_SMC_CALL_FAILED = 5,       /* sink missing/rejected; state left untouched */
} AppleSmcCallStatus;

/* Charge-limit sink: invoked only in stage 3 after smcBridgeHandleCall() accepted the
 * WRITE_BYTES value (0 or 55..100).  Return TRUE when the target applied the limit;
 * returning FALSE aborts the call and leaves the SMC state unchanged. */
typedef BOOL (*AppleSmcChargeLimitSink)(VOID *ctx, UINT8 pct);

/* Reset the feature-switch stage and the DT collision guard.
 * dtHasUsbCSmcPwr = TRUE means the DT / provider carries "usb-c-smc-pwr": publish is refused,
 * collision_refused() becomes TRUE, the stage stays INERT and FALSE is returned.
 * Otherwise the stage comes from featureGetStage(FEATURE_SW_SMC): INERT returns TRUE
 * (no-op), SURVEY/INIT/ACTIVE enter that stage and return TRUE.
 * Stage-dependent state is cleared; the allowType0 / hpm / sink configuration is kept. */
BOOL apple_smc_init(BOOL dtHasUsbCSmcPwr);
/* Clear every runtime field (stage INERT, SmcState zero, collision/allowType0/hpm/sink). */
VOID apple_smc_reset(VOID);
/* Stage entered by the last apple_smc_init(); INERT before init and after reset. */
DriverStage apple_smc_stage(VOID);
/* TRUE when the last init refused to publish because of the usb-c-smc-pwr collision. */
BOOL apple_smc_collision_refused(VOID);

/* Explicit clientType 0 opt-in (default FALSE: type 0 is denied). */
VOID apple_smc_set_allow_type0(BOOL allow);
BOOL apple_smc_allow_type0(VOID);
/* HPM (MSHP key) support; default FALSE makes MSHP return 0x84 (NotFound). */
VOID apple_smc_set_hpm_enabled(BOOL enabled);
BOOL apple_smc_hpm_enabled(VOID);

/* Caller gate: smcBridgeClientAllowed(clientType, creds, allowType0). NULL creds deny. */
BOOL apple_smc_client_allowed(UINT32 clientType, const CallerCreds *creds);

/* Bind/unbind the charge-limit sink (NULL clears both callback and context). */
VOID apple_smc_set_charge_limit_sink(AppleSmcChargeLimitSink sink, VOID *ctx);

/* Copy the current SmcState (chargeLimit/chargeFlags/bsecEnabled/bseiValue/hpmEnabled). */
BOOL apple_smc_get_state(SmcState *out);
/* Test/bring-up seam for the read-only BSEC/BSEI keys (stage-independent config). */
VOID apple_smc_set_battery_state(UINT8 bsecEnabled, UINT8 bseiValue);
/* Current charge limit in percent (0 or 55..100); 0 before init/reset. */
UINT8 apple_smc_charge_limit(VOID);

/* Serve one AppleSMC client call.
 * inBuf/outBuf are 0x50- or 0xA8-byte KeyData structs and must be the same size;
 * inBuf == outBuf (in-place) is supported.  Invalid sizes, NULL buffers or mismatched
 * sizes return APPLE_SMC_CALL_BAD_ARGUMENT and stamp result 0x81 (SMC_BRIDGE_RES_BAD_PARAM)
 * into outBuf whenever outBuf/outLen describe a valid KeyData buffer. */
AppleSmcCallStatus apple_smc_call(UINT32 clientType, const CallerCreds *creds,
                                  const UINT8 *inBuf, UINT32 inLen,
                                  UINT8 *outBuf, UINT32 outLen);

#ifdef __cplusplus
}
#endif
#endif /* SERVICES_APPLE_SMC_SERVICE_H */
