/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SmcBridgeContract.h — fail-closed AppleSMC bridge contract (L2.5).
 *
 * Red lines:
 *   - Never subclass AppleSMCFamily;
 *   - Refuse to publish if DT carries "usb-c-smc-pwr";
 *   - Default admits clientType 1 (powerd/IOKit) only; type 0 requires explicit opt-in;
 *   - 'MSHP' returns 0x84 (NotFound) when disabled so smcSupportsHPM never caches false-zero;
 *   - cmd 8 (GET_KEY_FROM_INDEX) returns 0xB8 immediately (stops PerfPowerServices spin). */
#pragma once
#ifndef CORE_CONTRACTS_SMC_BRIDGE_CONTRACT_H
#define CORE_CONTRACTS_SMC_BRIDGE_CONTRACT_H

#include "types.h"
#include "CallerPrivilegeContract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SMC_BRIDGE_FOURCC(a, b, c, d) \
    (((UINT32)(UINT8)(a) << 24) | ((UINT32)(UINT8)(b) << 16) | \
     ((UINT32)(UINT8)(c) << 8)  |  (UINT32)(UINT8)(d))

#define SMC_BRIDGE_KEY_MSHP  SMC_BRIDGE_FOURCC('M', 'S', 'H', 'P')
#define SMC_BRIDGE_KEY_CHLS  SMC_BRIDGE_FOURCC('C', 'H', 'L', 'S')
#define SMC_BRIDGE_KEY_BSCL  SMC_BRIDGE_FOURCC('B', 'S', 'C', 'L')
#define SMC_BRIDGE_KEY_BSEC  SMC_BRIDGE_FOURCC('B', 'S', 'E', 'C')
#define SMC_BRIDGE_KEY_BSEI  SMC_BRIDGE_FOURCC('B', 'S', 'E', 'I')

#define SMC_BRIDGE_CMD_READ_BYTES          ((UINT8)5u)
#define SMC_BRIDGE_CMD_WRITE_BYTES         ((UINT8)6u)
#define SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX  ((UINT8)8u)
#define SMC_BRIDGE_CMD_READ_KEYINFO        ((UINT8)9u)

#define SMC_BRIDGE_RES_OK                  ((UINT8)0x00u)
#define SMC_BRIDGE_RES_BAD_PARAM           ((UINT8)0x81u)
#define SMC_BRIDGE_RES_NOT_FOUND           ((UINT8)0x84u)
#define SMC_BRIDGE_RES_INDEX_OUT_OF_BOUNDS ((UINT8)0xB8u)

typedef struct SmcState {
    BOOL  hpmEnabled;
    UINT8 chargeLimit;     /* 0 = off, or 55..100 */
    UINT8 chargeFlags;
    UINT8 bsecEnabled;
    UINT8 bseiValue;
} SmcState;

static inline BOOL smcBridgeShouldPublish(BOOL dtHasUsbCSmcPwr)
{
    return dtHasUsbCSmcPwr ? (BOOL)0 : (BOOL)1;
}

static inline BOOL smcBridgeClientAllowed(UINT32 clientType, const CallerCreds *creds,
                                         BOOL allowType0)
{
    if (clientType == 1u) {
        return callerPrivAllowed(creds, CALLER_PRIV_PLATFORM_ENTITLED);
    }
    if (clientType == 0u && allowType0) {
        return callerPrivAllowed(creds, CALLER_PRIV_PLATFORM_ENTITLED);
    }
    return (BOOL)0;
}

static inline BOOL smcBridgeValidChargeLimit(UINT8 pct)
{
    return (pct == 0u || (pct >= 55u && pct <= 100u)) ? (BOOL)1 : (BOOL)0;
}

static inline UINT8 smcBridgeHandleCall(SmcState *state, UINT8 cmd, UINT32 key,
                                       const UINT8 *inBytes, UINT32 inLen,
                                       UINT8 *outBytes, UINT32 *outLen)
{
    if (state == 0 || outBytes == 0 || outLen == 0) {
        return SMC_BRIDGE_RES_BAD_PARAM;
    }
    *outLen = 0u;
    if (cmd == SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX) {
        return SMC_BRIDGE_RES_INDEX_OUT_OF_BOUNDS;
    }
    if (key == SMC_BRIDGE_KEY_MSHP) {
        if (!state->hpmEnabled) {
            return SMC_BRIDGE_RES_NOT_FOUND;
        }
        if (cmd == SMC_BRIDGE_CMD_READ_KEYINFO) {
            outBytes[0] = 1u;
            *outLen = 1u;
            return SMC_BRIDGE_RES_OK;
        }
        if (cmd == SMC_BRIDGE_CMD_READ_BYTES) {
            outBytes[0] = 1u;
            *outLen = 1u;
            return SMC_BRIDGE_RES_OK;
        }
        return SMC_BRIDGE_RES_NOT_FOUND;
    }
    if (key == SMC_BRIDGE_KEY_CHLS || key == SMC_BRIDGE_KEY_BSCL) {
        if (cmd == SMC_BRIDGE_CMD_READ_KEYINFO) {
            outBytes[0] = 2u;
            *outLen = 1u;
            return SMC_BRIDGE_RES_OK;
        }
        if (cmd == SMC_BRIDGE_CMD_READ_BYTES) {
            outBytes[0] = state->chargeLimit;
            outBytes[1] = state->chargeFlags;
            *outLen = 2u;
            return SMC_BRIDGE_RES_OK;
        }
        if (cmd == SMC_BRIDGE_CMD_WRITE_BYTES) {
            if (inBytes == 0 || inLen < 1u || !smcBridgeValidChargeLimit(inBytes[0])) {
                return SMC_BRIDGE_RES_BAD_PARAM;
            }
            state->chargeLimit = inBytes[0];
            if (inLen >= 2u) {
                state->chargeFlags = inBytes[1];
            }
            return SMC_BRIDGE_RES_OK;
        }
    }
    if (key == SMC_BRIDGE_KEY_BSEC && cmd == SMC_BRIDGE_CMD_READ_BYTES) {
        outBytes[0] = state->bsecEnabled;
        *outLen = 1u;
        return SMC_BRIDGE_RES_OK;
    }
    if (key == SMC_BRIDGE_KEY_BSEI && cmd == SMC_BRIDGE_CMD_READ_BYTES) {
        outBytes[0] = state->bseiValue;
        *outLen = 1u;
        return SMC_BRIDGE_RES_OK;
    }
    return SMC_BRIDGE_RES_NOT_FOUND;
}

#ifdef __cplusplus
}
#endif
#endif /* PIANO_SMC_BRIDGE_CONTRACT_H */
