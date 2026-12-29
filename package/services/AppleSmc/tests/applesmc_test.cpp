/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* applesmc_test.cpp — host ASan/UBSan test for the portable L4 AppleSMC core.
 *
 * Covers:
 *   - the exact 0x50 (80-byte) / 0xA8 (168-byte) KeyData layout and offsets;
 *   - the little-endian wire codec round-trip (0x50, 0xA8, zero tail, bad sizes);
 *   - the SmcBridgeContract caller gate (type 1 entitled; type 0 opt-in only);
 *   - the FEATURE_SW_SMC stage ladder and the DT collision verdict;
 *   - MSHP, CHLS, BSCL, BSEC, BSEI key semantics, cmd 8 -> 0xB8, unknown -> 0x84;
 *   - stage-2 read-only writes, transactional charge-limit sink invocation;
 *   - 0x50/0xA8 mismatched lengths -> SMC_BRIDGE_RES_BAD_PARAM (0x81), in-place buffers.
 *
 * No heap, no static constructors; prints "PASS: <N> checks". */
#include "types.h"
#include "AppleSmcProtocol.h"
#include "AppleSmcService.h"
#include "BootArgsContract.h"

#include <stddef.h>
#include <initializer_list>
#include <stdio.h>
#include <string.h>

static int gChecks;
static int gFailures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        ++gChecks;                                                            \
        if (!(cond)) {                                                        \
            ++gFailures;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                     \
    } while (0)

namespace {

unsigned gSinkCalls;
unsigned gSinkLastPct;
BOOL gSinkResult;

BOOL TestSink(VOID *ctx, UINT8 pct)
{
    (void)ctx;
    ++gSinkCalls;
    gSinkLastPct = pct;
    return gSinkResult;
}

void FillCreds(CallerCreds *creds, BOOL platform, BOOL soc, BOOL smc)
{
    creds->isRoot = (BOOL)0;
    creds->isConsole = (BOOL)0;
    creds->isPlatformBinary = platform;
    creds->hasSocLimitEnt = soc;
    creds->hasSmcAccessEnt = smc;
}

void EntitledCreds(CallerCreds *creds)
{
    FillCreds(creds, (BOOL)1, (BOOL)1, (BOOL)1);
}

void PutLe32(UINT8 *p, UINT32 value)
{
    p[0] = (UINT8)(value & 0xFFu);
    p[1] = (UINT8)((value >> 8) & 0xFFu);
    p[2] = (UINT8)((value >> 16) & 0xFFu);
    p[3] = (UINT8)((value >> 24) & 0xFFu);
}

UINT32 GetLe32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) |
           ((UINT32)p[3] << 24);
}

void BuildRequest(UINT8 *buf, UINT32 len, UINT32 key, UINT8 cmd, UINT32 dataSize,
                  UINT8 b0, UINT8 b1, UINT32 data32)
{
    memset(buf, 0, len);
    PutLe32(buf + APPLE_SMC_WIRE_OFF_KEY, key);
    PutLe32(buf + APPLE_SMC_WIRE_OFF_DATASIZE, dataSize);
    buf[APPLE_SMC_WIRE_OFF_DATA8] = cmd;
    PutLe32(buf + APPLE_SMC_WIRE_OFF_DATA32, data32);
    buf[APPLE_SMC_WIRE_OFF_BYTES + 0u] = b0;
    buf[APPLE_SMC_WIRE_OFF_BYTES + 1u] = b1;
}

void SetupActive(const char *stageArgs)
{
    bootArgsStoreReset();
    apple_smc_reset();
    CHECK(bootArgsStoreInit(stageArgs, "") == (BOOL)1);
    CHECK(apple_smc_init((BOOL)0) == (BOOL)1);
    gSinkCalls = 0u;
    gSinkLastPct = 0u;
    gSinkResult = (BOOL)1;
    apple_smc_set_charge_limit_sink(&TestSink, nullptr);
}

AppleSmcCallStatus CallKey(UINT32 key, UINT8 cmd, UINT32 dataSize, UINT8 b0, UINT8 b1,
                           UINT32 data32, UINT32 len, UINT8 *out)
{
    UINT8 in[APPLE_SMC_WIRE_SIZE_A8];
    CallerCreds creds;

    EntitledCreds(&creds);
    BuildRequest(in, len, key, cmd, dataSize, b0, b1, data32);
    memset(out, 0xAA, len);
    return apple_smc_call(APPLE_SMC_CLIENT_TYPE_POWERD, &creds, in, len, out, len);
}

void CheckTailZero(const UINT8 *out, UINT32 from, UINT32 len)
{
    BOOL zero = (BOOL)1;
    for (UINT32 i = from; i < len; ++i) {
        if (out[i] != 0u) {
            zero = (BOOL)0;
        }
    }
    CHECK(zero != (BOOL)0);
}

void TestLayout(void)
{
    CHECK(sizeof(AppleSmcKeyData) == 0x50u);
    CHECK(sizeof(AppleSmcKeyDataV2) == 0xA8u);
    CHECK(offsetof(AppleSmcKeyData, key) == 0x00u);
    CHECK(offsetof(AppleSmcKeyData, vers) == 0x04u);
    CHECK(offsetof(AppleSmcKeyData, reserved0) == 0x0Au);
    CHECK(offsetof(AppleSmcKeyData, pLimit) == 0x0Cu);
    CHECK(offsetof(AppleSmcKeyData, dataSize) == 0x1Cu);
    CHECK(offsetof(AppleSmcKeyData, dataType) == 0x20u);
    CHECK(offsetof(AppleSmcKeyData, dataAttributes) == 0x24u);
    CHECK(offsetof(AppleSmcKeyData, reserved1) == 0x25u);
    CHECK(offsetof(AppleSmcKeyData, result) == 0x28u);
    CHECK(offsetof(AppleSmcKeyData, status) == 0x29u);
    CHECK(offsetof(AppleSmcKeyData, data8) == 0x2Au);
    CHECK(offsetof(AppleSmcKeyData, reserved2) == 0x2Bu);
    CHECK(offsetof(AppleSmcKeyData, data32) == 0x2Cu);
    CHECK(offsetof(AppleSmcKeyData, bytes) == 0x30u);
    CHECK(offsetof(AppleSmcKeyData, bytes) + 120u == 0xA8u);
    CHECK(sizeof(((AppleSmcKeyData *)0)->bytes) == 32u);
    CHECK(sizeof(((AppleSmcKeyDataV2 *)0)->bytes) == 120u);
    CHECK(offsetof(AppleSmcKeyDataV2, bytes) == 0x30u);
    CHECK(offsetof(AppleSmcKeyDataV2, dataSize) == 0x1Cu);
    CHECK(offsetof(AppleSmcKeyDataV2, dataType) == 0x20u);
    CHECK(offsetof(AppleSmcKeyDataV2, result) == 0x28u);
    CHECK(offsetof(AppleSmcKeyDataV2, data8) == 0x2Au);
    CHECK(offsetof(AppleSmcKeyDataV2, data32) == 0x2Cu);
    CHECK(APPLE_SMC_WIRE_SIZE_50 == 0x50u);
    CHECK(APPLE_SMC_WIRE_SIZE_A8 == 0xA8u);
    CHECK(APPLE_SMC_WIRE_HEADER_SIZE == 0x30u);
    CHECK(APPLE_SMC_WIRE_PAYLOAD_32 == 32u);
    CHECK(APPLE_SMC_WIRE_PAYLOAD_120 == 120u);
    CHECK(APPLE_SMC_WIRE_OFF_KEY == 0x00u);
    CHECK(APPLE_SMC_WIRE_OFF_RESULT == 0x28u);
    CHECK(APPLE_SMC_WIRE_OFF_DATA8 == 0x2Au);
    CHECK(APPLE_SMC_WIRE_OFF_DATA32 == 0x2Cu);
    CHECK(APPLE_SMC_WIRE_OFF_BYTES == 0x30u);
    CHECK(SMC_BRIDGE_KEY_CHLS == SMC_BRIDGE_FOURCC('C', 'H', 'L', 'S'));
    CHECK(SMC_BRIDGE_KEY_BSCL == SMC_BRIDGE_FOURCC('B', 'S', 'C', 'L'));
    CHECK(SMC_BRIDGE_KEY_MSHP == SMC_BRIDGE_FOURCC('M', 'S', 'H', 'P'));
    CHECK(SMC_BRIDGE_KEY_BSEC == SMC_BRIDGE_FOURCC('B', 'S', 'E', 'C'));
    CHECK(SMC_BRIDGE_KEY_BSEI == SMC_BRIDGE_FOURCC('B', 'S', 'E', 'I'));
}

void TestCodec(void)
{
    UINT8 raw50[APPLE_SMC_WIRE_SIZE_50];
    UINT8 rawA8[APPLE_SMC_WIRE_SIZE_A8];
    AppleSmcKeyData in;
    AppleSmcKeyData out;
    AppleSmcKeyDataV2 v2;
    const UINT32 key = SMC_BRIDGE_KEY_CHLS;

    appleSmcKeyDataClear(&in);
    in.key = key;
    for (UINT32 i = 0u; i < 6u; ++i) {
        in.vers[i] = (UINT8)(0x10u + i);
    }
    in.reserved0[0] = 0x21u;
    in.reserved0[1] = 0x22u;
    for (UINT32 i = 0u; i < 16u; ++i) {
        in.pLimit[i] = (UINT8)(0x30u + i);
    }
    in.dataSize = 2u;
    in.dataType = 0x736C696Du;
    in.dataAttributes = 0x44u;
    in.reserved1[0] = 0x51u;
    in.reserved1[1] = 0x52u;
    in.reserved1[2] = 0x53u;
    in.result = 0x66u;
    in.status = 0x77u;
    in.data8 = 5u;
    in.reserved2 = 0x88u;
    in.data32 = 0x89ABCDEFu;
    for (UINT32 i = 0u; i < 32u; ++i) {
        in.bytes[i] = (UINT8)(i + 1u);
    }

    memset(raw50, 0xAA, sizeof(raw50));
    CHECK(appleSmcWireEncode(raw50, sizeof(raw50), &in) == (BOOL)1);
    /* Little-endian host-order fields: CHLS = 0x43484C53 -> 53 4C 48 43. */
    CHECK(raw50[0x00] == 0x53u && raw50[0x01] == 0x4Cu && raw50[0x02] == 0x48u &&
          raw50[0x03] == 0x43u);
    CHECK(raw50[0x1C] == 2u && raw50[0x1D] == 0u && raw50[0x1E] == 0u && raw50[0x1F] == 0u);
    CHECK(GetLe32(raw50 + 0x20) == 0x736C696Du);
    CHECK(raw50[0x24] == 0x44u && raw50[0x25] == 0x51u && raw50[0x26] == 0x52u &&
          raw50[0x27] == 0x53u);
    CHECK(raw50[0x28] == 0x66u && raw50[0x29] == 0x77u && raw50[0x2A] == 5u &&
          raw50[0x2B] == 0x88u);
    CHECK(GetLe32(raw50 + 0x2C) == 0x89ABCDEFu);
    for (UINT32 i = 0u; i < 32u; ++i) {
        CHECK(raw50[0x30u + i] == (UINT8)(i + 1u));
    }

    appleSmcKeyDataClear(&out);
    CHECK(appleSmcWireDecode(raw50, sizeof(raw50), &out) == (BOOL)1);
    CHECK(out.key == in.key);
    CHECK(out.dataSize == 2u && out.dataType == 0x736C696Du);
    CHECK(out.result == 0x66u && out.status == 0x77u && out.data8 == 5u &&
          out.data32 == 0x89ABCDEFu);
    CHECK(out.dataAttributes == 0x44u);
    CHECK(out.vers[0] == 0x10u && out.vers[5] == 0x15u);
    CHECK(out.pLimit[0] == 0x30u && out.pLimit[15] == 0x3Fu);
    for (UINT32 i = 0u; i < 32u; ++i) {
        CHECK(out.bytes[i] == (UINT8)(i + 1u));
    }

    memset(rawA8, 0xAA, sizeof(rawA8));
    CHECK(appleSmcWireEncode(rawA8, sizeof(rawA8), &in) == (BOOL)1);
    CHECK(rawA8[0] == 0x53u && rawA8[0x2A] == 5u);
    for (UINT32 i = 0u; i < 32u; ++i) {
        CHECK(rawA8[0x30u + i] == (UINT8)(i + 1u));
    }
    CheckTailZero(rawA8, 0x50u, sizeof(rawA8));
    appleSmcKeyDataClear(&out);
    CHECK(appleSmcWireDecode(rawA8, sizeof(rawA8), &out) == (BOOL)1);
    CHECK(out.key == key && out.dataSize == 2u && out.data8 == 5u);
    for (UINT32 i = 0u; i < 32u; ++i) {
        CHECK(out.bytes[i] == (UINT8)(i + 1u));
    }

    memset(&v2, 0, sizeof(v2));
    v2.key = key;
    v2.dataSize = 2u;
    v2.result = 0u;
    v2.data8 = 9u;
    v2.bytes[119] = 0xEEu;
    CHECK(v2.bytes[119] == 0xEEu);
    CHECK(offsetof(AppleSmcKeyDataV2, bytes) + 120u == sizeof(v2));

    /* Size validation. */
    CHECK(appleSmcWireSizeValid(0x50u) == (BOOL)1);
    CHECK(appleSmcWireSizeValid(0xA8u) == (BOOL)1);
    for (UINT32 bad : {0u, 1u, 0x4Fu, 0x51u, 0x78u, 0xA7u, 0xA9u, 0x100u, 0xFFFFFFFFu}) {
        CHECK(appleSmcWireSizeValid(bad) == (BOOL)0);
        CHECK(appleSmcWireDecode(raw50, bad, &out) == (BOOL)0);
        CHECK(appleSmcWireEncode(raw50, bad, &in) == (BOOL)0);
    }
    CHECK(appleSmcWireSizeMatches(0x50u, 0x50u) == (BOOL)1);
    CHECK(appleSmcWireSizeMatches(0xA8u, 0xA8u) == (BOOL)1);
    CHECK(appleSmcWireSizeMatches(0x50u, 0xA8u) == (BOOL)0);
    CHECK(appleSmcWireSizeMatches(0xA8u, 0x50u) == (BOOL)0);
    CHECK(appleSmcWireSizeMatches(0x4Fu, 0x4Fu) == (BOOL)0);
    CHECK(appleSmcWireDecode(nullptr, 0x50u, &out) == (BOOL)0);
    CHECK(appleSmcWireDecode(raw50, 0x50u, nullptr) == (BOOL)0);
    CHECK(appleSmcWireEncode(nullptr, 0x50u, &in) == (BOOL)0);
    CHECK(appleSmcWireEncode(raw50, 0x50u, nullptr) == (BOOL)0);

    CHECK(appleSmcLoadLe32(raw50 + 0x20) == 0x736C696Du);
    UINT8 le[4];
    appleSmcStoreLe32(le, 0x11223344u);
    CHECK(le[0] == 0x44u && le[1] == 0x33u && le[2] == 0x22u && le[3] == 0x11u);
}

void TestCallerGate(void)
{
    CallerCreds full;
    CallerCreds partial;

    SetupActive("piano-smc=3");
    EntitledCreds(&full);
    CHECK(apple_smc_client_allowed(APPLE_SMC_CLIENT_TYPE_POWERD, &full) == (BOOL)1);
    CHECK(apple_smc_client_allowed(APPLE_SMC_CLIENT_TYPE_LIBSMC, &full) == (BOOL)0);
    CHECK(apple_smc_client_allowed(2u, &full) == (BOOL)0);
    CHECK(apple_smc_client_allowed(3u, &full) == (BOOL)0);
    CHECK(apple_smc_client_allowed(0xFFFFFFFFu, &full) == (BOOL)0);
    CHECK(apple_smc_client_allowed(APPLE_SMC_CLIENT_TYPE_POWERD, nullptr) == (BOOL)0);

    FillCreds(&partial, (BOOL)0, (BOOL)1, (BOOL)1);
    CHECK(apple_smc_client_allowed(1u, &partial) == (BOOL)0);
    FillCreds(&partial, (BOOL)1, (BOOL)0, (BOOL)1);
    CHECK(apple_smc_client_allowed(1u, &partial) == (BOOL)0);
    FillCreds(&partial, (BOOL)1, (BOOL)1, (BOOL)0);
    CHECK(apple_smc_client_allowed(1u, &partial) == (BOOL)0);
    FillCreds(&partial, (BOOL)0, (BOOL)0, (BOOL)0);
    CHECK(apple_smc_client_allowed(1u, &partial) == (BOOL)0);

    /* Root/console alone do not satisfy CALLER_PRIV_PLATFORM_ENTITLED. */
    partial.isRoot = (BOOL)1;
    partial.isConsole = (BOOL)1;
    CHECK(apple_smc_client_allowed(1u, &partial) == (BOOL)0);

    apple_smc_set_allow_type0((BOOL)1);
    CHECK(apple_smc_allow_type0() == (BOOL)1);
    CHECK(apple_smc_client_allowed(APPLE_SMC_CLIENT_TYPE_LIBSMC, &full) == (BOOL)1);
    CHECK(apple_smc_client_allowed(2u, &full) == (BOOL)0);
    CHECK(apple_smc_client_allowed(APPLE_SMC_CLIENT_TYPE_LIBSMC, &partial) == (BOOL)0);
    apple_smc_set_allow_type0((BOOL)0);
    CHECK(apple_smc_client_allowed(APPLE_SMC_CLIENT_TYPE_LIBSMC, &full) == (BOOL)0);

    /* An unauthorized call is rejected before the wire buffer is touched. */
    UINT8 in[APPLE_SMC_WIRE_SIZE_50];
    UINT8 out[APPLE_SMC_WIRE_SIZE_50];
    EntitledCreds(&full);
    BuildRequest(in, sizeof(in), SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 2u, 0u,
                 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(apple_smc_call(APPLE_SMC_CLIENT_TYPE_LIBSMC, &full, in, sizeof(in), out,
                         sizeof(out)) == APPLE_SMC_CALL_NOT_PRIVILEGED);
    CHECK(out[0] == 0xAAu && out[0x28] == 0xAAu);
    CHECK(apple_smc_call(9u, &full, in, sizeof(in), out, sizeof(out)) ==
          APPLE_SMC_CALL_NOT_PRIVILEGED);
    CHECK(apple_smc_call(1u, nullptr, in, sizeof(in), out, sizeof(out)) ==
          APPLE_SMC_CALL_NOT_PRIVILEGED);
}

void TestStageLadder(void)
{
    UINT8 out[APPLE_SMC_WIRE_SIZE_50];
    UINT8 in[APPLE_SMC_WIRE_SIZE_50];
    CallerCreds creds;
    SmcState state;

    EntitledCreds(&creds);

    /* Stage 0 (default): init succeeds as a no-op and refuses every call. */
    bootArgsStoreReset();
    apple_smc_reset();
    CHECK(apple_smc_init((BOOL)0) == (BOOL)1);
    CHECK(apple_smc_stage() == DRV_STAGE_INERT);
    CHECK(apple_smc_collision_refused() == (BOOL)0);
    BuildRequest(in, sizeof(in), SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 2u, 0u,
                 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(apple_smc_call(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          APPLE_SMC_CALL_NOT_READY);
    CHECK(out[0x28] == 0xAAu);

    /* Stage 1: survey only; collision guard is checked, all requests refused. */
    bootArgsStoreReset();
    apple_smc_reset();
    CHECK(bootArgsStoreInit("piano-smc=1", "") == (BOOL)1);
    CHECK(apple_smc_init((BOOL)0) == (BOOL)1);
    CHECK(apple_smc_stage() == DRV_STAGE_SURVEY);
    CHECK(apple_smc_collision_refused() == (BOOL)0);
    CHECK(apple_smc_call(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          APPLE_SMC_CALL_NOT_READY);
    CHECK(apple_smc_init((BOOL)1) == (BOOL)0);
    CHECK(apple_smc_collision_refused() == (BOOL)1);
    CHECK(apple_smc_stage() == DRV_STAGE_INERT);

    /* Stage 2: read-only binding; WRITE_BYTES is refused without state/sink effects. */
    bootArgsStoreReset();
    apple_smc_reset();
    CHECK(bootArgsStoreInit("piano-smc=2", "") == (BOOL)1);
    CHECK(apple_smc_init((BOOL)0) == (BOOL)1);
    CHECK(apple_smc_stage() == DRV_STAGE_INIT);
    gSinkCalls = 0u;
    gSinkResult = (BOOL)1;
    apple_smc_set_charge_limit_sink(&TestSink, nullptr);
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_KEYINFO, 0u, 0u, 0u, 0u,
                  sizeof(out), out) == APPLE_SMC_CALL_OK);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(GetLe32(out + 0x1C) == 2u);
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u,
                  sizeof(out), out) == APPLE_SMC_CALL_OK);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK && out[0x30] == 0u && out[0x31] == 0u);

    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 80u, 2u, 0u,
                  sizeof(out), out) == APPLE_SMC_CALL_NOT_PERMITTED);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(out[0x30] == 0u && out[0x31] == 0u);
    CHECK(gSinkCalls == 0u);
    CHECK(apple_smc_get_state(&state) == (BOOL)1);
    CHECK(state.chargeLimit == 0u && state.chargeFlags == 0u);

    /* An unknown key's WRITE_BYTES is also refused at stage 2 (strictly read-only). */
    CHECK(CallKey(SMC_BRIDGE_FOURCC('T', 'C', '0', 'D'), SMC_BRIDGE_CMD_WRITE_BYTES, 2u,
                  80u, 2u, 0u, sizeof(out), out) == APPLE_SMC_CALL_NOT_PERMITTED);
    CHECK(gSinkCalls == 0u);

    /* Stage 2 still answers cmd 8 with 0xB8. */
    CHECK(CallKey(0u, SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX, 2u, 0u, 0u, 0u, sizeof(out),
                  out) == APPLE_SMC_CALL_OK);
    CHECK(out[0x28] == SMC_BRIDGE_RES_INDEX_OUT_OF_BOUNDS);

    /* Stage 3: active runtime service. */
    bootArgsStoreReset();
    apple_smc_reset();
    CHECK(bootArgsStoreInit("piano-smc=3", "") == (BOOL)1);
    CHECK(apple_smc_init((BOOL)0) == (BOOL)1);
    CHECK(apple_smc_stage() == DRV_STAGE_ACTIVE);
    gSinkCalls = 0u;
    gSinkLastPct = 0u;
    gSinkResult = (BOOL)1;
    apple_smc_set_charge_limit_sink(&TestSink, nullptr);
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 80u, 2u, 0u,
                  sizeof(out), out) == APPLE_SMC_CALL_OK);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(gSinkCalls == 1u && gSinkLastPct == 80u);
    CHECK(apple_smc_charge_limit() == 80u);
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u,
                  sizeof(out), out) == APPLE_SMC_CALL_OK);
    CHECK(out[0x30] == 80u && out[0x31] == 2u);

    /* Collision guard at stage 3 clears the stage and refuses publish. */
    CHECK(apple_smc_init((BOOL)1) == (BOOL)0);
    CHECK(apple_smc_collision_refused() == (BOOL)1);
    CHECK(apple_smc_stage() == DRV_STAGE_INERT);
    CHECK(apple_smc_call(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          APPLE_SMC_CALL_NOT_READY);

    /* An invalid stage value is rejected (defensive; featureGetStage clamps). */
    bootArgsStoreReset();
    apple_smc_reset();
    CHECK(bootArgsStoreInit("piano-smc=9", "") == (BOOL)1);
    CHECK(apple_smc_init((BOOL)0) == (BOOL)1); /* out of range -> default INERT */
    CHECK(apple_smc_stage() == DRV_STAGE_INERT);
}

void TestKeySemantics(void)
{
    UINT8 out[APPLE_SMC_WIRE_SIZE_A8];
    UINT8 out50[APPLE_SMC_WIRE_SIZE_50];
    UINT8 outA8[APPLE_SMC_WIRE_SIZE_A8];
    CallerCreds creds;
    SmcState state;

    EntitledCreds(&creds);
    SetupActive("piano-smc=3");

    for (UINT32 len : {APPLE_SMC_WIRE_SIZE_50, APPLE_SMC_WIRE_SIZE_A8}) {
        for (UINT32 key : {0u, SMC_BRIDGE_KEY_CHLS}) {
            for (UINT32 idx : {0u, 1u, 0xFFFFFFFFu}) {
                CHECK(CallKey(key, SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX, 2u, 0u, 0u, idx, len,
                              out) == APPLE_SMC_CALL_OK);
                CHECK(GetLe32(out + 0x00) == 0u);
                CHECK(GetLe32(out + 0x1C) == 0u);
                CHECK(out[0x28] == SMC_BRIDGE_RES_INDEX_OUT_OF_BOUNDS);
                CHECK(out[0x2A] == SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX);
                CheckTailZero(out, 0x2Bu, len);
            }
        }
    }

    /* MSHP: 0x84 while HPM is disabled, value 1 once enabled. */
    CHECK(CallKey(SMC_BRIDGE_KEY_MSHP, SMC_BRIDGE_CMD_READ_KEYINFO, 0u, 0u, 0u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_NOT_FOUND);
    CHECK(GetLe32(out50 + 0x00) == SMC_BRIDGE_KEY_MSHP);
    CHECK(CallKey(SMC_BRIDGE_KEY_MSHP, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u,
                  0xA8u, outA8) == APPLE_SMC_CALL_OK);
    CHECK(outA8[0x28] == SMC_BRIDGE_RES_NOT_FOUND);
    CheckTailZero(outA8, 0x30u, 0xA8u);
    CHECK(apple_smc_hpm_enabled() == (BOOL)0);

    apple_smc_set_hpm_enabled((BOOL)1);
    CHECK(apple_smc_hpm_enabled() == (BOOL)1);
    CHECK(CallKey(SMC_BRIDGE_KEY_MSHP, SMC_BRIDGE_CMD_READ_KEYINFO, 0u, 0u, 0u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(GetLe32(out50 + 0x1C) == 1u);
    CHECK(out50[0x30] == 0u);
    CHECK(CallKey(SMC_BRIDGE_KEY_MSHP, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u,
                  0xA8u, outA8) == APPLE_SMC_CALL_OK);
    CHECK(outA8[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(GetLe32(outA8 + 0x1C) == 1u);
    CHECK(outA8[0x30] == 1u);
    CheckTailZero(outA8, 0x31u, 0xA8u);
    CHECK(CallKey(SMC_BRIDGE_KEY_MSHP, SMC_BRIDGE_CMD_WRITE_BYTES, 1u, 1u, 0u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_NOT_FOUND);

    /* CHLS and BSCL share the chargeLimit/chargeFlags state. */
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_KEYINFO, 0u, 0u, 0u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_OK && GetLe32(out50 + 0x1C) == 2u);
    CheckTailZero(out50, 0x30u, 0x50u);
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_OK && GetLe32(out50 + 0x1C) == 2u);
    CHECK(out50[0x30] == 0u && out50[0x31] == 0u);
    CheckTailZero(out50, 0x32u, 0x50u);

    gSinkCalls = 0u;
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 80u, 0x02u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(gSinkCalls == 1u && gSinkLastPct == 80u);
    CHECK(apple_smc_charge_limit() == 80u);
    CHECK(apple_smc_get_state(&state) == (BOOL)1);
    CHECK(state.chargeLimit == 80u && state.chargeFlags == 0x02u);

    CHECK(CallKey(SMC_BRIDGE_KEY_BSCL, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 75u, 0x04u, 0u,
                  0xA8u, outA8) == APPLE_SMC_CALL_OK);
    CHECK(outA8[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(outA8[0x30] == 0u);
    CheckTailZero(outA8, 0x30u, 0xA8u);
    CHECK(gSinkCalls == 2u && gSinkLastPct == 75u);
    CHECK(apple_smc_get_state(&state) == (BOOL)1);
    CHECK(state.chargeLimit == 75u && state.chargeFlags == 0x04u);

    CHECK(CallKey(SMC_BRIDGE_KEY_BSCL, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u,
                  0xA8u, outA8) == APPLE_SMC_CALL_OK);
    CHECK(outA8[0x28] == SMC_BRIDGE_RES_OK && GetLe32(outA8 + 0x1C) == 2u);
    CHECK(outA8[0x30] == 75u && outA8[0x31] == 0x04u);
    CheckTailZero(outA8, 0x32u, 0xA8u);

    /* Valid limits: 0 and 55..100. */
    for (UINT32 pct : {0u, 55u, 100u}) {
        CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, (UINT8)pct,
                      0x01u, 0u, 0x50u, out50) == APPLE_SMC_CALL_OK);
        CHECK(apple_smc_charge_limit() == (UINT8)pct);
        CHECK(gSinkLastPct == pct);
    }

    /* Invalid limits: 54, 101, 255 -> 0x81 without state/sink effects. */
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 96u, 0x08u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(gSinkLastPct == 96u);
    UINT32 callsBefore = gSinkCalls;
    for (UINT8 bad : {(UINT8)1u, (UINT8)54u, (UINT8)101u, (UINT8)255u}) {
        CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, bad, 0x07u, 0u,
                      0x50u, out50) == APPLE_SMC_CALL_BAD_ARGUMENT);
        CHECK(out50[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
        CHECK(gSinkCalls == callsBefore);
        CHECK(apple_smc_get_state(&state) == (BOOL)1);
        CHECK(state.chargeLimit == 96u && state.chargeFlags == 0x08u);
    }

    /* WRITE_BYTES requires exactly dataSize == 2 (0/1/3/32 refused). */
    for (UINT32 size : {0u, 1u, 3u, 4u, 32u}) {
        CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, size, 80u, 0x02u,
                      0u, 0x50u, out50) == APPLE_SMC_CALL_BAD_ARGUMENT);
        CHECK(out50[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
        CHECK(gSinkCalls == callsBefore);
        CHECK(apple_smc_charge_limit() == 96u);
    }

    /* Sink rejection aborts the call and leaves the state untouched. */
    gSinkResult = (BOOL)0;
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 85u, 0x02u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_FAILED);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(gSinkCalls == callsBefore + 1u);
    CHECK(apple_smc_charge_limit() == 96u);
    gSinkResult = (BOOL)1;
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 85u, 0x02u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(apple_smc_charge_limit() == 85u);

    /* No bound sink at stage 3 means no accepted write. */
    apple_smc_set_charge_limit_sink(nullptr, nullptr);
    callsBefore = gSinkCalls;
    CHECK(CallKey(SMC_BRIDGE_KEY_BSCL, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 90u, 0x02u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_FAILED);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(gSinkCalls == callsBefore);
    CHECK(apple_smc_charge_limit() == 85u);
    apple_smc_set_charge_limit_sink(&TestSink, nullptr);

    /* Unknown command on CHLS falls through smcBridgeHandleCall -> 0x84. */
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, 7u, 0u, 0u, 0u, 0u, 0x50u, out50) ==
          APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_NOT_FOUND);

    /* BSEC / BSEI are read-only one-byte sensors. */
    apple_smc_set_battery_state(1u, 0x2Au);
    CHECK(CallKey(SMC_BRIDGE_KEY_BSEC, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_OK && GetLe32(out50 + 0x1C) == 1u);
    CHECK(out50[0x30] == 1u);
    CheckTailZero(out50, 0x31u, 0x50u);
    CHECK(CallKey(SMC_BRIDGE_KEY_BSEI, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u,
                  0xA8u, outA8) == APPLE_SMC_CALL_OK);
    CHECK(outA8[0x28] == SMC_BRIDGE_RES_OK && GetLe32(outA8 + 0x1C) == 1u);
    CHECK(outA8[0x30] == 0x2Au);
    CheckTailZero(outA8, 0x31u, 0xA8u);
    callsBefore = gSinkCalls;
    CHECK(CallKey(SMC_BRIDGE_KEY_BSEC, SMC_BRIDGE_CMD_READ_KEYINFO, 0u, 0u, 0u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_NOT_FOUND);
    CHECK(CallKey(SMC_BRIDGE_KEY_BSEI, SMC_BRIDGE_CMD_WRITE_BYTES, 1u, 0x55u, 0u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x28] == SMC_BRIDGE_RES_NOT_FOUND);
    CHECK(gSinkCalls == callsBefore);
    CHECK(apple_smc_get_state(&state) == (BOOL)1);
    CHECK(state.bsecEnabled == 1u && state.bseiValue == 0x2Au);

    /* Unknown sensor keys (SAQz, RPlt, TCOD) report 0x84 with zeroed payload. */
    for (UINT32 key : {SMC_BRIDGE_FOURCC('S', 'A', 'Q', 'z'),
                       SMC_BRIDGE_FOURCC('R', 'P', 'l', 't'),
                       SMC_BRIDGE_FOURCC('T', 'C', '0', 'D')}) {
        for (UINT8 cmd : {SMC_BRIDGE_CMD_READ_KEYINFO, SMC_BRIDGE_CMD_READ_BYTES}) {
            CHECK(CallKey(key, cmd, 0u, 0u, 0u, 0u, 0xA8u, outA8) == APPLE_SMC_CALL_OK);
            CHECK(outA8[0x28] == SMC_BRIDGE_RES_NOT_FOUND);
            CHECK(GetLe32(outA8 + 0x00) == key);
            CHECK(outA8[0x2A] == cmd);
            CheckTailZero(outA8, 0x30u, 0xA8u);
        }
    }

    /* Valid 0x50 write and 0x50 read-back. */
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 60u, 0x03u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u,
                  0x50u, out50) == APPLE_SMC_CALL_OK);
    CHECK(out50[0x30] == 60u && out50[0x31] == 0x03u);
}

void TestWireFraming(void)
{
    UINT8 in[APPLE_SMC_WIRE_SIZE_A8];
    UINT8 out[APPLE_SMC_WIRE_SIZE_A8];
    CallerCreds creds;
    AppleSmcCallStatus status;

    SetupActive("piano-smc=3");
    EntitledCreds(&creds);

    /* Invalid input size with a valid output buffer -> stamped 0x81. */
    memset(out, 0xAA, sizeof(out));
    status = apple_smc_call(1u, &creds, in, 0x4Fu, out, 0x4Fu);
    CHECK(status == APPLE_SMC_CALL_BAD_ARGUMENT);
    CHECK(out[0] == 0xAAu && out[0x28] == 0xAAu);

    /* Mismatched 0x50 / 0xA8 sizes -> 0x81 in the valid output, data8 echoed. */
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    status = apple_smc_call(1u, &creds, in, 0x50u, out, 0xA8u);
    CHECK(status == APPLE_SMC_CALL_BAD_ARGUMENT);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(out[0x2A] == SMC_BRIDGE_CMD_READ_BYTES);
    CHECK(out[0] == 0u);
    CheckTailZero(out, 0x30u, 0xA8u);

    BuildRequest(in, 0xA8u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 80u, 2u, 0u);
    memset(out, 0xAA, sizeof(out));
    status = apple_smc_call(1u, &creds, in, 0xA8u, out, 0x50u);
    CHECK(status == APPLE_SMC_CALL_BAD_ARGUMENT);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(out[0x2A] == SMC_BRIDGE_CMD_WRITE_BYTES);
    CHECK(out[0x30] == 0u);
    CHECK(gSinkCalls == 0u);

    /* Invalid output size with a valid input -> bad argument, output untouched. */
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    status = apple_smc_call(1u, &creds, in, 0x50u, out, 0x4Fu);
    CHECK(status == APPLE_SMC_CALL_BAD_ARGUMENT);
    CHECK(out[0] == 0xAAu && out[0x28] == 0xAAu);

    for (UINT32 bad : {0x4Fu, 0x51u, 0x78u, 0xA7u, 0xA9u, 0x100u}) {
        BuildRequest(in, 0xA8u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u,
                     0u);
        memset(out, 0xAA, sizeof(out));
        status = apple_smc_call(1u, &creds, in, bad, out, bad);
        CHECK(status == APPLE_SMC_CALL_BAD_ARGUMENT);
        CHECK(out[0] == 0xAAu && out[0x28] == 0xAAu);
    }

    /* NULL buffers. */
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(apple_smc_call(1u, &creds, nullptr, 0x50u, out, 0x50u) ==
          APPLE_SMC_CALL_BAD_ARGUMENT);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(apple_smc_call(1u, &creds, in, 0x50u, nullptr, 0x50u) ==
          APPLE_SMC_CALL_BAD_ARGUMENT);

    /* A zero-length request with a valid output buffer is a bad argument. */
    memset(out, 0xAA, sizeof(out));
    CHECK(apple_smc_call(1u, &creds, in, 0u, out, 0x50u) == APPLE_SMC_CALL_BAD_ARGUMENT);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);

    /* Valid 0xA8 and 0x50 responses zero everything not part of the response. */
    BuildRequest(in, 0xA8u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(apple_smc_call(1u, &creds, in, 0xA8u, out, 0xA8u) == APPLE_SMC_CALL_OK);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(GetLe32(out + 0x1C) == 2u);
    CheckTailZero(out, 0x32u, 0xA8u);

    /* In-place alias (input == output) for the 0x50 and 0xA8 formats. */
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 77u, 0x01u, 0u,
                  0x50u, out) == APPLE_SMC_CALL_OK);
    for (UINT32 len : {APPLE_SMC_WIRE_SIZE_50, APPLE_SMC_WIRE_SIZE_A8}) {
        BuildRequest(out, len, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u,
                     0u);
        CHECK(apple_smc_call(1u, &creds, out, len, out, len) == APPLE_SMC_CALL_OK);
        CHECK(out[0x28] == SMC_BRIDGE_RES_OK);
        CHECK(GetLe32(out + 0x1C) == 2u);
        CHECK(out[0x30] == 77u && out[0x31] == 0x01u);
        CheckTailZero(out, 0x32u, len);
    }

    /* In-place bad size. */
    BuildRequest(out, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u, 0u);
    memset(out + 0x50u, 0xAA, 0x58u);
    CHECK(apple_smc_call(1u, &creds, out, 0x4Fu, out, 0x4Fu) ==
          APPLE_SMC_CALL_BAD_ARGUMENT);
    CHECK(out[0] == 0x53u && out[0x28] == 0u &&
          out[0x2A] == SMC_BRIDGE_CMD_READ_BYTES);
    CHECK(out[0x50] == 0xAAu);
}

void TestReset(void)
{
    UINT8 out[APPLE_SMC_WIRE_SIZE_50];
    SmcState state;

    SetupActive("piano-smc=3");
    apple_smc_set_allow_type0((BOOL)1);
    apple_smc_set_hpm_enabled((BOOL)1);
    apple_smc_set_battery_state(1u, 0x11u);
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 80u, 2u, 0u,
                  0x50u, out) == APPLE_SMC_CALL_OK);
    CHECK(apple_smc_charge_limit() == 80u);

    apple_smc_reset();
    CHECK(apple_smc_stage() == DRV_STAGE_INERT);
    CHECK(apple_smc_collision_refused() == (BOOL)0);
    CHECK(apple_smc_allow_type0() == (BOOL)0);
    CHECK(apple_smc_hpm_enabled() == (BOOL)0);
    CHECK(apple_smc_charge_limit() == 0u);
    CHECK(apple_smc_get_state(&state) == (BOOL)1);
    CHECK(state.chargeLimit == 0u && state.chargeFlags == 0u);
    CHECK(state.bsecEnabled == 0u && state.bseiValue == 0u);
    CHECK(state.hpmEnabled == (BOOL)0);
    CHECK(apple_smc_get_state(nullptr) == (BOOL)0);

    /* After reset, stage 3 with an unbound sink (reset cleared it) refuses writes. */
    bootArgsStoreReset();
    CHECK(bootArgsStoreInit("piano-smc=3", "") == (BOOL)1);
    CHECK(apple_smc_init((BOOL)0) == (BOOL)1);
    CHECK(apple_smc_stage() == DRV_STAGE_ACTIVE);
    CHECK(CallKey(SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 80u, 2u, 0u,
                  0x50u, out) == APPLE_SMC_CALL_FAILED);
    CHECK(apple_smc_charge_limit() == 0u);
}

} /* namespace */

int main(void)
{
    TestLayout();
    TestCodec();
    TestCallerGate();
    TestStageLadder();
    TestKeySemantics();
    TestWireFraming();
    TestReset();

    if (gFailures != 0) {
        printf("FAILED: %d of %d checks\n", gFailures, gChecks);
        return 1;
    }
    printf("PASS: %d checks\n", gChecks);
    return 0;
}
