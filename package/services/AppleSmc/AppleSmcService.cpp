/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AppleSmcService.cpp — portable freestanding C++20 core of the L4 AppleSMC bridge.
 *
 * One zero-initialised .bss state (no heap, no static constructors, no floating point).
 * Every policy decision is delegated to the L2.5 SmcBridgeContract.h helpers; this file
 * only adds:
 *   - the FEATURE_SW_SMC stage ladder and the DT collision verdict;
 *   - the 0x50 / 0xA8 wire framing (AppleSmcProtocol.h);
 *   - transactional CHLS/BSCL writes: the sink (PowerBattery at runtime) must accept the
 *     new percentage before the SmcState is committed, so a rejected write never leaves
 *     a false charge-limit state behind.
 *
 * Error ordering in piano_smc_call():
 *   caller gate -> stage (0/1 refused) -> wire size -> stage 2 read-only -> value/semantics.
 * A size mismatch stamps SMC_BRIDGE_RES_BAD_PARAM (0x81) into a valid output buffer and
 * returns PIANO_SMC_CALL_BAD_ARGUMENT (kIOReturnBadArgument in the XNU adapter). */
#include "types.h"
#include "AppleSmcService.h"
#include "AppleSmcProtocol.h"

namespace {

/* Zero-initialised .bss state. gStage == DRV_STAGE_INERT until piano_smc_init(). */
DriverStage gStage;
SmcState gState;
BOOL gCollisionRefused;
BOOL gAllowType0;
BOOL gHpmEnabled;
PianoSmcChargeLimitSink gSink;
VOID *gSinkCtx;

VOID ClearSmcState(VOID)
{
    gState.hpmEnabled = (gHpmEnabled != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    gState.chargeLimit = 0u;
    gState.chargeFlags = 0u;
    gState.bsecEnabled = 0u;
    gState.bseiValue = 0u;
}

/* Stamp a failed call: zero output, echo key/dataSize/command, result = 0x81.
 * Does nothing when outBuf/outLen is not a valid KeyData buffer. */
VOID EncodeBadParam(UINT8 *outBuf, UINT32 outLen, UINT32 key, UINT32 dataSize, UINT8 cmd)
{
    PianoSmcKeyData response;

    if (outBuf == 0 || pianoSmcWireSizeValid(outLen) == (BOOL)0) {
        return;
    }
    pianoSmcKeyDataClear(&response);
    response.key = key;
    response.dataSize = dataSize;
    response.data8 = cmd;
    response.result = SMC_BRIDGE_RES_BAD_PARAM;
    (VOID)pianoSmcWireEncode(outBuf, outLen, &response);
}

} /* namespace */

extern "C" BOOL piano_smc_init(BOOL dtHasUsbCSmcPwr)
{
    DriverStage stage;

    gStage = DRV_STAGE_INERT;
    gCollisionRefused = (BOOL)0;
    ClearSmcState();

    if (smcBridgeShouldPublish(dtHasUsbCSmcPwr) == (BOOL)0) {
        gCollisionRefused = (BOOL)1;
        return (BOOL)0;
    }
    stage = featureGetStage(FEATURE_SW_SMC);
    if (stage == DRV_STAGE_INERT) {
        return (BOOL)1; /* inert: no state is served, nothing else to do */
    }
    if (stage != DRV_STAGE_SURVEY && stage != DRV_STAGE_INIT &&
        stage != DRV_STAGE_ACTIVE) {
        return (BOOL)0;
    }
    gStage = stage;
    return (BOOL)1;
}

extern "C" VOID piano_smc_reset(VOID)
{
    gStage = DRV_STAGE_INERT;
    gCollisionRefused = (BOOL)0;
    gAllowType0 = (BOOL)0;
    gHpmEnabled = (BOOL)0;
    gSink = 0;
    gSinkCtx = 0;
    ClearSmcState();
}

extern "C" DriverStage piano_smc_stage(VOID)
{
    return gStage;
}

extern "C" BOOL piano_smc_collision_refused(VOID)
{
    return gCollisionRefused;
}

extern "C" VOID piano_smc_set_allow_type0(BOOL allow)
{
    gAllowType0 = (allow != (BOOL)0) ? (BOOL)1 : (BOOL)0;
}

extern "C" BOOL piano_smc_allow_type0(VOID)
{
    return gAllowType0;
}

extern "C" VOID piano_smc_set_hpm_enabled(BOOL enabled)
{
    gHpmEnabled = (enabled != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    gState.hpmEnabled = gHpmEnabled;
}

extern "C" BOOL piano_smc_hpm_enabled(VOID)
{
    return gHpmEnabled;
}

extern "C" BOOL piano_smc_client_allowed(UINT32 clientType, const CallerCreds *creds)
{
    return smcBridgeClientAllowed(clientType, creds, gAllowType0);
}

extern "C" VOID piano_smc_set_charge_limit_sink(PianoSmcChargeLimitSink sink, VOID *ctx)
{
    gSink = sink;
    gSinkCtx = (sink != 0) ? ctx : 0;
}

extern "C" BOOL piano_smc_get_state(SmcState *out)
{
    if (out == 0) {
        return (BOOL)0;
    }
    *out = gState;
    return (BOOL)1;
}

extern "C" VOID piano_smc_set_battery_state(UINT8 bsecEnabled, UINT8 bseiValue)
{
    gState.bsecEnabled = bsecEnabled;
    gState.bseiValue = bseiValue;
}

extern "C" UINT8 piano_smc_charge_limit(VOID)
{
    return gState.chargeLimit;
}

extern "C" PianoSmcCallStatus piano_smc_call(UINT32 clientType, const CallerCreds *creds,
                                             const UINT8 *inBuf, UINT32 inLen,
                                             UINT8 *outBuf, UINT32 outLen)
{
    PianoSmcKeyData request;
    PianoSmcKeyData response;
    SmcState next;
    UINT8 outBytes[32];
    UINT32 outCount = 0u;
    UINT8 result;
    BOOL isChargeWrite;
    UINT32 i;

    if (smcBridgeClientAllowed(clientType, creds, gAllowType0) == (BOOL)0) {
        return PIANO_SMC_CALL_NOT_PRIVILEGED;
    }
    if (gStage != DRV_STAGE_INIT && gStage != DRV_STAGE_ACTIVE) {
        return PIANO_SMC_CALL_NOT_READY;
    }

    /* Wire framing: both directions must be one of the two macOS 27.3 KeyData sizes. */
    if (inBuf == 0 || outBuf == 0 ||
        pianoSmcWireSizeMatches(inLen, outLen) == (BOOL)0) {
        UINT8 data8 = 0u;

        if (outBuf != 0 && pianoSmcWireSizeValid(outLen) != (BOOL)0) {
            if (inBuf != 0 && pianoSmcWireSizeValid(inLen) != (BOOL)0) {
                data8 = inBuf[PIANO_SMC_WIRE_OFF_DATA8];
            }
            EncodeBadParam(outBuf, outLen, 0u, 0u, data8);
        }
        return PIANO_SMC_CALL_BAD_ARGUMENT;
    }
    if (pianoSmcWireDecode(inBuf, inLen, &request) == (BOOL)0) {
        return PIANO_SMC_CALL_BAD_ARGUMENT;
    }

    /* Stage 2 is read-only: any WRITE_BYTES is refused before it can touch state/sink. */
    if (gStage == DRV_STAGE_INIT &&
        request.data8 == SMC_BRIDGE_CMD_WRITE_BYTES) {
        EncodeBadParam(outBuf, outLen, request.key, request.dataSize, request.data8);
        return PIANO_SMC_CALL_NOT_PERMITTED;
    }

    /* CHLS/BSCL WRITE_BYTES always carry exactly two payload bytes (limit, flags). */
    isChargeWrite = (request.data8 == SMC_BRIDGE_CMD_WRITE_BYTES &&
                     (request.key == SMC_BRIDGE_KEY_CHLS ||
                      request.key == SMC_BRIDGE_KEY_BSCL))
                        ? (BOOL)1
                        : (BOOL)0;
    if (isChargeWrite && request.dataSize != 2u) {
        EncodeBadParam(outBuf, outLen, request.key, request.dataSize, request.data8);
        return PIANO_SMC_CALL_BAD_ARGUMENT;
    }

    for (i = 0u; i < 32u; ++i) {
        outBytes[i] = 0u;
    }
    next = gState;
    next.hpmEnabled = gHpmEnabled;

    result = smcBridgeHandleCall(&next, request.data8, request.key, request.bytes,
                                 request.dataSize, outBytes, &outCount);

    if (isChargeWrite != (BOOL)0 && result == SMC_BRIDGE_RES_OK) {
        /* Charge-limit writes are transactional: the target must accept the limit
         * before the SMC state is committed.  No sink means no accepted write. */
        if (gSink == 0 || gSink(gSinkCtx, next.chargeLimit) == (BOOL)0) {
            EncodeBadParam(outBuf, outLen, request.key, request.dataSize, request.data8);
            return PIANO_SMC_CALL_FAILED;
        }
        gState = next;
    } else if (result == SMC_BRIDGE_RES_OK) {
        gState = next;
    }

    pianoSmcKeyDataClear(&response);
    response.data8 = request.data8;
    if (request.data8 == SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX) {
        /* cmd 8: zero keys enumerated -> 0xB8 immediately (stops the PPS spin). */
        response.result = SMC_BRIDGE_RES_INDEX_OUT_OF_BOUNDS;
    } else {
        response.key = request.key;
        response.dataSize = request.dataSize;
        response.result = result;
        if (result == SMC_BRIDGE_RES_OK) {
            if (request.data8 == SMC_BRIDGE_CMD_READ_KEYINFO) {
                response.dataSize = (outCount >= 1u) ? (UINT32)outBytes[0] : 0u;
            } else if (request.data8 == SMC_BRIDGE_CMD_READ_BYTES) {
                response.dataSize = outCount;
                for (i = 0u; i < outCount && i < 32u; ++i) {
                    response.bytes[i] = outBytes[i];
                }
            }
        }
    }
    if (pianoSmcWireEncode(outBuf, outLen, &response) == (BOOL)0) {
        return PIANO_SMC_CALL_BAD_ARGUMENT;
    }
    if (result == SMC_BRIDGE_RES_BAD_PARAM) {
        return PIANO_SMC_CALL_BAD_ARGUMENT;
    }
    return PIANO_SMC_CALL_OK;
}
