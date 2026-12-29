/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* applesmc_xnu_test.cpp — host ASan/UBSan test for xnu/AppleSmcXnu.cpp against the
 * scripts/piano/mock_xnu IOKit shim.
 *
 * Covered:
 *   - stage 0: probe() returns nullptr (score untouched), start() returns false and
 *     registerService() is never called; zero mapDeviceMemoryWithIndex() calls;
 *   - stage 1: start() succeeds, publishes PianoSmcActive=1 / collision 0 and refuses
 *     every client request with kIOReturnNotReady;
 *   - DT collision guard on /chosen and on the provider ("usb-c-smc-pwr"): start()
 *     returns false, never registers, publishes PianoSmcCollisionRefused=1;
 *   - stage 2: read-only service; CHLS WRITE_BYTES is kIOReturnNotPermitted without a
 *     state change or a PowerBattery call; cmd 8 -> 0xB8; MSHP 0x84 until enabled;
 *   - stage 3: authorized 0x50/0xA8 reads/writes, transactional forwarding through
 *     callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, &pctU32, ...) with the
 *     exact UINT32 argument layout, rejection rollback, property refresh, caller gate
 *     (type 1 entitled, type 0 opt-in), in-place 0xA8 buffer;
 *   - stop() resets the core and handleKeyCall() then reports kIOReturnNotReady.
 *
 * The class under test subclasses IOService only; it never matches AppleSMCFamily. */
#include "types.h"
#include "AppleSmcProtocol.h"
#include "AppleSmcService.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "xnu/AppleSmcXnu.h"

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSContainers.h>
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

bool StrEq(const char *a, const char *b)
{
    if (a == nullptr || b == nullptr) {
        return false;
    }
    while (*a != 0 && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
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
    PutLe32(buf + PIANO_SMC_WIRE_OFF_KEY, key);
    PutLe32(buf + PIANO_SMC_WIRE_OFF_DATASIZE, dataSize);
    buf[PIANO_SMC_WIRE_OFF_DATA8] = cmd;
    PutLe32(buf + PIANO_SMC_WIRE_OFF_DATA32, data32);
    buf[PIANO_SMC_WIRE_OFF_BYTES + 0u] = b0;
    buf[PIANO_SMC_WIRE_OFF_BYTES + 1u] = b1;
}

void EntitledCreds(CallerCreds *creds)
{
    creds->isRoot = (BOOL)0;
    creds->isConsole = (BOOL)0;
    creds->isPlatformBinary = (BOOL)1;
    creds->hasSocLimitEnt = (BOOL)1;
    creds->hasSmcAccessEnt = (BOOL)1;
}

UINT32 PropU32(IORegistryEntry *entry, const char *key, BOOL *found)
{
    OSObject *object;
    OSNumber *number;

    if (found != nullptr) {
        *found = (BOOL)0;
    }
    if (entry == nullptr) {
        return 0u;
    }
    object = entry->getProperty(key);
    if (object == nullptr) {
        return 0u;
    }
    number = OSDynamicCast(OSNumber, object);
    if (number == nullptr) {
        return 0u;
    }
    if (found != nullptr) {
        *found = (BOOL)1;
    }
    return (UINT32)number->unsigned32BitValue();
}

void CheckProp(IORegistryEntry *entry, const char *key, UINT32 expected)
{
    BOOL found = (BOOL)0;
    UINT32 value = PropU32(entry, key, &found);

    CHECK(found != (BOOL)0);
    CHECK(value == expected);
}

class FakeChargeTarget : public IOService {
    OSDeclareDefaultStructors(FakeChargeTarget)

public:
    IOReturn callPlatformFunction(const char *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3,
                                  void *param4) override
    {
        (void)waitForFunction;
        (void)param2;
        (void)param3;
        (void)param4;
        if (StrEq(functionName, CROSS_PFN_POWER_CHARGE_LIMIT)) {
            ++calls;
            sawExpectedName = true;
            sawArgument = (param1 != nullptr);
            lastPct = (param1 != nullptr) ? *(const UINT32 *)param1 : 0xFFFFFFFFu;
            return nextResult;
        }
        ++otherCalls;
        return kIOReturnUnsupported;
    }

    unsigned calls = 0;
    unsigned otherCalls = 0;
    bool sawExpectedName = false;
    bool sawArgument = false;
    UINT32 lastPct = 0;
    IOReturn nextResult = kIOReturnSuccess;
};

} /* namespace */

OSDefineMetaClassAndStructors(FakeChargeTarget, IOService)

namespace {

/* Prepare a fresh core: boot-args stage, reset, init, sink bound to a recording stub. */
void PrepareCore(const char *stageArgs)
{
    bootArgsStoreReset();
    piano_smc_reset();
    CHECK(bootArgsStoreInit(stageArgs, "") == (BOOL)1);
    CHECK(piano_smc_init((BOOL)0) == (BOOL)1);
}

void TestStage0(void)
{
    IOService provider;
    PianoAppleSmcService *svc;
    SInt32 score = 1234;
    UINT8 in[PIANO_SMC_WIRE_SIZE_50];
    UINT8 out[PIANO_SMC_WIRE_SIZE_50];
    CallerCreds creds;

    bootArgsStoreReset();
    piano_smc_reset();
    svc = new PianoAppleSmcService();
    CHECK(svc != nullptr);
    CHECK(svc->init() == true);
    CHECK(StrEq(svc->getClassName(), "PianoAppleSmcService"));
    CHECK(svc->mockIsA("IOService") == true);
    CHECK(svc->mockIsA("AppleSMCFamily") == false);

    provider.mockResetMapCount();
    CHECK(svc->probe(&provider, &score) == nullptr);
    CHECK(score == 1234);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(svc->stage() == DRV_STAGE_INERT);

    EntitledCreds(&creds);
    BuildRequest(in, sizeof(in), SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u,
                 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotReady);
    CHECK(out[0] == 0xAAu && out[0x28] == 0xAAu);

    svc->stop(&provider);
    svc->release();
    provider.free();
}

void TestStage1(void)
{
    IOService provider;
    PianoAppleSmcService *svc;
    SInt32 score = 1234;
    UINT8 in[PIANO_SMC_WIRE_SIZE_50];
    UINT8 out[PIANO_SMC_WIRE_SIZE_50];
    CallerCreds creds;

    PrepareCore("piano-smc=1");
    EntitledCreds(&creds);
    provider.mockResetMapCount();
    svc = new PianoAppleSmcService();
    CHECK(svc->init() == true);
    CHECK(svc->probe(&provider, &score) == svc);
    CHECK(score == 1000);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->start(&provider) == true);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == true);
    CHECK(svc->stage() == DRV_STAGE_SURVEY);
    CheckProp(svc, PIANO_SMC_PROP_ACTIVE, 1u);
    CheckProp(svc, PIANO_SMC_PROP_COLLISION_REFUSED, 0u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 0u);
    CheckProp(svc, PIANO_SMC_PROP_HPM_ENABLED, 0u);

    BuildRequest(in, sizeof(in), SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u,
                 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotReady);
    CHECK(out[0] == 0xAAu && out[0x28] == 0xAAu);
    CHECK(svc->handleKeyCall(0u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotPermitted);

    svc->stop(&provider);
    CHECK(svc->stage() == DRV_STAGE_INERT);
    CHECK(piano_smc_stage() == DRV_STAGE_INERT);
    CHECK(svc->handleKeyCall(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotReady);
    svc->release();
    provider.free();
}

void TestCollisionOnChosen(void)
{
    IOService provider;
    IOService chosen;
    PianoAppleSmcService *svc;
    UINT8 in[PIANO_SMC_WIRE_SIZE_50];
    UINT8 out[PIANO_SMC_WIRE_SIZE_50];
    CallerCreds creds;

    PrepareCore("piano-smc=3");
    EntitledCreds(&creds);
    CHECK(chosen.setProperty(PIANO_SMC_DT_COLLISION_PROP, "present") == true);
    IORegistryEntry::mockSetPathEntry("/chosen", &chosen, gIODTPlane);

    provider.mockResetMapCount();
    svc = new PianoAppleSmcService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == false);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->mockRegistered() == false);
    CHECK(svc->stage() == DRV_STAGE_INERT);
    CHECK(piano_smc_collision_refused() == (BOOL)1);
    CheckProp(svc, PIANO_SMC_PROP_ACTIVE, 0u);
    CheckProp(svc, PIANO_SMC_PROP_COLLISION_REFUSED, 1u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 0u);
    CheckProp(svc, PIANO_SMC_PROP_HPM_ENABLED, 0u);
    BuildRequest(in, sizeof(in), SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u,
                 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotReady);
    svc->release();
    provider.free();
    IORegistryEntry::mockClearPaths();
}

void TestCollisionOnProvider(void)
{
    IOService provider;
    PianoAppleSmcService *svc;

    PrepareCore("piano-smc=2");
    IORegistryEntry::mockClearPaths();
    CHECK(provider.setProperty(PIANO_SMC_DT_COLLISION_PROP, "present") == true);
    svc = new PianoAppleSmcService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == false);
    CHECK(svc->mockRegistered() == false);
    CHECK(provider.mockMapCount() == 0u);
    CheckProp(svc, PIANO_SMC_PROP_ACTIVE, 0u);
    CheckProp(svc, PIANO_SMC_PROP_COLLISION_REFUSED, 1u);
    svc->release();
    provider.free();
}

void TestNoCollisionWhenChosenHasOtherProperty(void)
{
    IOService provider;
    IOService chosen;
    PianoAppleSmcService *svc;

    PrepareCore("piano-smc=1");
    CHECK(chosen.setProperty("other-property", "1") == true);
    IORegistryEntry::mockSetPathEntry("/chosen", &chosen, gIODTPlane);
    svc = new PianoAppleSmcService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == true);
    CHECK(svc->mockRegistered() == true);
    CheckProp(svc, PIANO_SMC_PROP_ACTIVE, 1u);
    CheckProp(svc, PIANO_SMC_PROP_COLLISION_REFUSED, 0u);
    svc->stop(&provider);
    svc->release();
    provider.free();
    IORegistryEntry::mockClearPaths();
}

void TestStage2ReadOnly(void)
{
    IOService provider;
    PianoAppleSmcService *svc;
    FakeChargeTarget target;
    CallerCreds creds;
    UINT8 in[PIANO_SMC_WIRE_SIZE_A8];
    UINT8 out[PIANO_SMC_WIRE_SIZE_A8];

    EntitledCreds(&creds);
    PrepareCore("piano-smc=2");
    svc = new PianoAppleSmcService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == true);
    CHECK(svc->mockRegistered() == true);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->stage() == DRV_STAGE_INIT);
    svc->setChargeLimitTarget(&target);
    CheckProp(svc, PIANO_SMC_PROP_ACTIVE, 1u);
    CheckProp(svc, PIANO_SMC_PROP_COLLISION_REFUSED, 0u);

    BuildRequest(in, sizeof(in), SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u,
                 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(GetLe32(out + 0x1C) == 2u);
    CHECK(out[0x30] == 0u && out[0x31] == 0u);
    CHECK(GetLe32(out + 0x00) == SMC_BRIDGE_KEY_CHLS);

    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 80u, 2u,
                 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0x50u) ==
          kIOReturnNotPermitted);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(target.calls == 0u && target.otherCalls == 0u);
    CHECK(svc->chargeLimitPct() == 0u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 0u);

    BuildRequest(in, sizeof(in), 0u, SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX, 2u, 0u, 0u,
                 0xFFFFFFFFu);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_INDEX_OUT_OF_BOUNDS);
    CHECK(GetLe32(out + 0x00) == 0u && GetLe32(out + 0x1C) == 0u);
    CHECK(out[0x2A] == SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX);

    /* MSHP: 0x84 (NotFound) by default, 1 once HPM is enabled. */
    BuildRequest(in, sizeof(in), SMC_BRIDGE_KEY_MSHP, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u,
                 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_NOT_FOUND);
    CheckProp(svc, PIANO_SMC_PROP_HPM_ENABLED, 0u);
    svc->setHpmEnabled(true);
    CheckProp(svc, PIANO_SMC_PROP_HPM_ENABLED, 1u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK && GetLe32(out + 0x1C) == 1u);
    CHECK(out[0x30] == 1u);

    /* Caller gate: type 0 denied unless explicitly opted in; partial creds denied. */
    BuildRequest(in, sizeof(in), SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u,
                 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(0u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotPermitted);
    CHECK(out[0] == 0xAAu && out[0x28] == 0xAAu);
    svc->setAllowType0(true);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(0u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK);
    svc->setAllowType0(false);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(0u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotPermitted);

    CallerCreds partial;
    partial = creds;
    partial.hasSmcAccessEnt = (BOOL)0;
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &partial, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotPermitted);
    CHECK(svc->handleKeyCall(1u, nullptr, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotPermitted);

    svc->stop(&provider);
    CHECK(svc->stage() == DRV_STAGE_INERT);
    CHECK(svc->handleKeyCall(1u, &creds, in, sizeof(in), out, sizeof(out)) ==
          kIOReturnNotReady);
    svc->release();
    provider.free();
}

void TestStage3Active(void)
{
    IOService provider;
    PianoAppleSmcService *svc;
    FakeChargeTarget target;
    CallerCreds creds;
    UINT8 in[PIANO_SMC_WIRE_SIZE_A8];
    UINT8 out[PIANO_SMC_WIRE_SIZE_A8];
    SmcState state;

    EntitledCreds(&creds);
    PrepareCore("piano-smc=3");
    svc = new PianoAppleSmcService();
    CHECK(svc->init() == true);
    CHECK(svc->start(&provider) == true);
    CHECK(svc->mockRegistered() == true);
    CHECK(provider.mockMapCount() == 0u);
    CHECK(svc->stage() == DRV_STAGE_ACTIVE);
    svc->setChargeLimitTarget(&target);
    CheckProp(svc, PIANO_SMC_PROP_ACTIVE, 1u);
    CheckProp(svc, PIANO_SMC_PROP_COLLISION_REFUSED, 0u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 0u);

    /* Default client gate denies type 0 and partial credentials without touching state. */
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 80u, 2u,
                 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(0u, &creds, in, 0x50u, out, 0x50u) == kIOReturnNotPermitted);
    CHECK(out[0] == 0xAAu && out[0x28] == 0xAAu);
    CHECK(target.calls == 0u);
    CHECK(svc->chargeLimitPct() == 0u);

    /* Type 0 opt-in succeeds end to end through the runtime platform function. */
    svc->setAllowType0(true);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(0u, &creds, in, 0x50u, out, 0x50u) == kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(target.calls == 1u && target.otherCalls == 0u);
    CHECK(target.sawExpectedName == true && target.sawArgument == true);
    CHECK(target.lastPct == 80u);
    CHECK(svc->chargeLimitPct() == 80u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 80u);
    CHECK(piano_smc_get_state(&state) == (BOOL)1);
    CHECK(state.chargeLimit == 80u && state.chargeFlags == 2u);
    svc->setAllowType0(false);

    /* READ_BYTES reports the accepted limit/flags for 0x50 and 0xA8. */
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u,
                 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0x50u) == kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK && GetLe32(out + 0x1C) == 2u);
    CHECK(out[0x30] == 80u && out[0x31] == 2u);

    /* BSCL via the 168-byte wire format. */
    BuildRequest(in, 0xA8u, SMC_BRIDGE_KEY_BSCL, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 75u, 4u,
                 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0xA8u, out, 0xA8u) == kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK);
    CHECK(target.calls == 2u && target.lastPct == 75u);
    CHECK(svc->chargeLimitPct() == 75u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 75u);
    BuildRequest(in, 0xA8u, SMC_BRIDGE_KEY_BSCL, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u,
                 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0xA8u, out, 0xA8u) == kIOReturnSuccess);
    CHECK(out[0x30] == 75u && out[0x31] == 4u);
    CHECK(out[0x32] == 0u && out[0xA7] == 0u);

    /* Invalid limit -> kIOReturnBadArgument, 0x81, no target call, state untouched. */
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 54u,
                 0x02u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0x50u) ==
          kIOReturnBadArgument);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(target.calls == 2u);
    CHECK(svc->chargeLimitPct() == 75u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 75u);

    /* WRITE_BYTES with dataSize != 2 -> kIOReturnBadArgument, no target call. */
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 1u, 80u,
                 0x02u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0x50u) ==
          kIOReturnBadArgument);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(target.calls == 2u);
    CHECK(svc->chargeLimitPct() == 75u);

    /* Target rejection -> kIOReturnError, state/property rollback, one attempt. */
    target.nextResult = kIOReturnBadArgument;
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 90u,
                 0x02u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0x50u) == kIOReturnError);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(target.calls == 3u && target.lastPct == 90u);
    CHECK(svc->chargeLimitPct() == 75u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 75u);
    CHECK(piano_smc_get_state(&state) == (BOOL)1);
    CHECK(state.chargeLimit == 75u && state.chargeFlags == 4u);
    target.nextResult = kIOReturnSuccess;
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0x50u) == kIOReturnSuccess);
    CHECK(target.calls == 4u);
    CHECK(svc->chargeLimitPct() == 90u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 90u);

    /* No bound target -> kIOReturnError without state mutation. */
    svc->setChargeLimitTarget(nullptr);
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 85u,
                 0x02u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0x50u) == kIOReturnError);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(target.calls == 4u);
    CHECK(svc->chargeLimitPct() == 90u);
    CheckProp(svc, PIANO_SMC_PROP_CHARGE_LIMIT_PCT, 90u);
    svc->setChargeLimitTarget(&target);

    /* Mismatched wire sizes -> kIOReturnBadArgument with 0x81 stamped, no target call. */
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 60u,
                 0x02u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0xA8u) ==
          kIOReturnBadArgument);
    CHECK(out[0x28] == SMC_BRIDGE_RES_BAD_PARAM);
    CHECK(target.calls == 4u);
    CHECK(svc->chargeLimitPct() == 90u);

    /* cmd 8 -> 0xB8 (stopping the PerfPowerServices index spin). */
    BuildRequest(in, 0xA8u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX, 2u,
                 0u, 0u, 3u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0xA8u, out, 0xA8u) == kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_INDEX_OUT_OF_BOUNDS);
    CHECK(out[0x2A] == SMC_BRIDGE_CMD_GET_KEY_FROM_INDEX);

    /* Unknown key -> 0x84 as a successful SMC transaction. */
    BuildRequest(in, 0xA8u, SMC_BRIDGE_FOURCC('S', 'A', 'Q', 'z'), SMC_BRIDGE_CMD_READ_BYTES,
                 0u, 0u, 0u, 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0xA8u, out, 0xA8u) == kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_NOT_FOUND);

    /* In-place 0xA8 read after a fresh write, and HPM property refresh. */
    BuildRequest(in, 0xA8u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_WRITE_BYTES, 2u, 60u, 1u,
                 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0xA8u, out, 0xA8u) == kIOReturnSuccess);
    CHECK(target.calls == 5u && target.lastPct == 60u);
    BuildRequest(out, 0xA8u, SMC_BRIDGE_KEY_CHLS, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u,
                 0u);
    CHECK(svc->handleKeyCall(1u, &creds, out, 0xA8u, out, 0xA8u) == kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK && out[0x30] == 60u && out[0x31] == 1u);
    CHECK(out[0x32] == 0u && out[0xA7] == 0u);
    svc->setHpmEnabled(true);
    CheckProp(svc, PIANO_SMC_PROP_HPM_ENABLED, 1u);
    BuildRequest(in, 0x50u, SMC_BRIDGE_KEY_MSHP, SMC_BRIDGE_CMD_READ_BYTES, 0u, 0u, 0u,
                 0u);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0x50u) == kIOReturnSuccess);
    CHECK(out[0x28] == SMC_BRIDGE_RES_OK && out[0x30] == 1u);

    /* A rejected target call must not have changed the property before the failure. */
    svc->stop(&provider);
    CHECK(svc->stage() == DRV_STAGE_INERT);
    memset(out, 0xAA, sizeof(out));
    CHECK(svc->handleKeyCall(1u, &creds, in, 0x50u, out, 0x50u) == kIOReturnNotReady);
    svc->release();
    provider.free();
}

} /* namespace */

int main(void)
{
    TestStage0();
    TestStage1();
    TestCollisionOnChosen();
    TestCollisionOnProvider();
    TestNoCollisionWhenChosenHasOtherProperty();
    TestStage2ReadOnly();
    TestStage3Active();

    if (gFailures != 0) {
        printf("FAILED: %d of %d checks\n", gFailures, gChecks);
        return 1;
    }
    printf("PASS: %d checks\n", gChecks);
    return 0;
}
