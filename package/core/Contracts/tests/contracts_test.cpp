/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* contracts_test.cpp — host unit tests covering all 9 L2.5 contract headers. */
#include "types.h"
#include "DmaContract.h"
#include "TimeContract.h"
#include "BootArgsContract.h"
#include "CallerPrivilegeContract.h"
#include "CrossDriverContract.h"
#include "ObserveSysctlContract.h"
#include "HidSensorContract.h"
#include "SmcBridgeContract.h"
#include "PowerTelemetryContract.h"

#include <cstdio>
#include <cstring>

extern "C" UINT32 piano_contracts_abi_version(VOID);

static int gChecks = 0;
static int gFailures = 0;

static VOID Check(BOOL ok, const CHAR8 *expr)
{
    ++gChecks;
    if (!ok) {
        ++gFailures;
        std::fprintf(stderr, "FAIL: %s\n", expr);
    }
}

#define CHECK(e) Check((e) ? (BOOL)1 : (BOOL)0, #e)

static void TestDma(void)
{
    CHECK(PIANO_CPU_PAGE_SIZE == 16384u);
    CHECK(PIANO_DEV_PAGE_SIZE == 4096u);
    CHECK(PIANO_DEV_PAGES_PER_CPU_PAGE == 4u);
    CHECK(pianoDmaCpuAlignUp(1u) == 16384u);
    CHECK(pianoDmaDevAlignUp(1u) == 4096u);
    CHECK(pianoDmaDevPageCount(4097u) == 2u);
    PianoDmaSpan sp = { 0x10000u, 0x20000u, 0x4000u, PIANO_DMA_COHERENT_SMMU };
    CHECK(pianoDmaSpanValid(&sp) != 0);
    sp.physAddr = 0x10001u;
    CHECK(pianoDmaSpanValid(&sp) == 0);
    CHECK(pianoDmaSpanValid(nullptr) == 0);
}

static void TestTimeAndContext(void)
{
    CHECK(pianoTimeIsFresh(100u, 150u, 60u) != 0);
    CHECK(pianoTimeIsFresh(100u, 170u, 60u) == 0);
    CHECK(pianoTimeIsFresh(200u, 100u, 60u) == 0);
    CHECK(pianoExecMayBlock(PIANO_CTX_NORMAL) != 0);
    CHECK(pianoExecMayBlock(PIANO_CTX_IRQ) == 0);
    CHECK(pianoExecMayBlock(PIANO_CTX_PANIC) == 0);
    CHECK(pianoExecMayAlloc(PIANO_CTX_PANIC) == 0);
}

static void TestBootArgs(void)
{
    CHAR8 buf[64];
    CHECK(PIANO_LEGACY_BOOTARGS_CAP == 896u);
    CHECK(PIANO_LEGACY_BOOTARGS_HARD_MAX == 1023u);
    CHECK(PIANO_EXTENDED_BOOTARGS_MAX == 4096u);
    CHECK(pianoBootArgsMerge("-v serial=3", "piano-ufs=2", buf, sizeof(buf)) != 0);
    CHECK(std::strcmp(buf, "-v serial=3 piano-ufs=2") == 0);
    CHECK(pianoBootArgsMerge("abcdef", "ghijkl", buf, 10u) == 0);
    CHECK(pianoBootArgsParseU32(buf, "piano-ufs", 99u) == 2u);
    CHECK(pianoBootArgsParseU32("xpiano-ufs=5 piano-ufs=3", "piano-ufs", 0u) == 3u);
    CHECK(pianoBootArgsParseU32("piano-ufs=abc", "piano-ufs", 7u) == 7u);
    CHECK(pianoDriverDefaultStage("Touch") == PIANO_DRV_STAGE_INERT);
}

static void TestPrivilegeAndCrossDriver(void)
{
    PianoCallerCreds c = { (BOOL)0, (BOOL)1, (BOOL)1, (BOOL)1, (BOOL)0 };
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_ANY) != 0);
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_CONSOLE) != 0);
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_ROOT) == 0);
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_PLATFORM_ENTITLED) == 0);
    c.hasSmcAccessEnt = (BOOL)1;
    CHECK(pianoCallerAllowed(&c, PIANO_PRIV_PLATFORM_ENTITLED) != 0);

    CHECK(piano_contracts_abi_version() == PIANO_CONTRACTS_ABI_VERSION);
    PianoCeilingArbiter arb;
    pianoCeilingInit(&arb, 1100000u);
    CHECK(pianoCeilingEffective(&arb) == 1100000u);
    CHECK(pianoCeilingSet(&arb, PIANO_CEILING_SLOT_THERMAL, 600000u) != 0);
    CHECK(pianoCeilingSet(&arb, PIANO_CEILING_SLOT_POLICY_LPM, 342000u) != 0);
    CHECK(pianoCeilingEffective(&arb) == 342000u);
    CHECK(pianoCeilingSet(&arb, PIANO_CEILING_SLOT_POLICY_LPM, 0u) != 0);
    CHECK(pianoCeilingEffective(&arb) == 600000u);
    CHECK(pianoCeilingSet(&arb, PIANO_CEILING_SLOTS, 1u) == 0);

    CHECK(pianoPanelFromGpio100(1) == PIANO_PANEL_BOE_NT36532E);
    CHECK(pianoPanelFromGpio100(0) == PIANO_PANEL_CSOT);
    CHECK(pianoPanelFromGpio100(-1) == PIANO_PANEL_UNKNOWN);
    CHECK(PIANO_STORAGE_SINGLE_APFS_CONTAINER == 2);
}

static void TestObserve(void)
{
    CHECK(pianoObserveAccessAllowed((BOOL)1, (BOOL)0) != 0);
    CHECK(pianoObserveAccessAllowed((BOOL)0, (BOOL)0) == 0);
    CHECK(pianoObserveAccessAllowed((BOOL)1, (BOOL)1) == 0);
    CHAR8 small[16];
    PianoObserveText t;
    pianoObserveInit(&t, small, sizeof(small));
    pianoObserveAppendKv(&t, "temp", -12);
    CHECK(std::strcmp(small, "temp=-12\n") == 0 && !pianoObserveOverflowed(&t));
    pianoObserveAppendStr(&t, "overflow-text");
    CHECK(pianoObserveOverflowed(&t) != 0);
}

static void TestHidAndSmc(void)
{
    CHECK(pianoTsensRawValid(0xFFFFFFFFu) == 0);
    CHECK(pianoTsensRawValid(BIT(21) | 450u) != 0);
    CHECK(pianoTsensRawValid(450u) == 0);
    PianoHidReading r;
    pianoHidReadFresh((BOOL)1, 455, 10, 100u, 110u, 50u, &r);
    CHECK(r.valid && r.fixed16_16 == 2981888); /* round(45.5 * 65536) */
    pianoHidReadFresh((BOOL)1, 455, 10, 100u, 200u, 50u, &r);
    CHECK(!r.valid);

    CHECK(pianoSmcShouldPublish((BOOL)1) == 0);
    CHECK(pianoSmcShouldPublish((BOOL)0) != 0);
    PianoCallerCreds ent = { (BOOL)1, (BOOL)0, (BOOL)1, (BOOL)1, (BOOL)1 };
    CHECK(pianoSmcClientAllowed(1u, &ent, (BOOL)0) != 0);
    CHECK(pianoSmcClientAllowed(0u, &ent, (BOOL)0) == 0);
    CHECK(pianoSmcClientAllowed(0u, &ent, (BOOL)1) != 0);

    PianoSmcState st = { (BOOL)0, 80u, 0u, 1u, 0u };
    UINT8 out[8] = { 0 };
    UINT32 outLen = 0u;
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_GET_KEY_FROM_INDEX, 0u, nullptr, 0u, out, &outLen)
          == PIANO_SMC_RES_INDEX_OUT_OF_BOUNDS);
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_READ_BYTES, PIANO_SMC_KEY_MSHP, nullptr, 0u, out, &outLen)
          == PIANO_SMC_RES_NOT_FOUND);
    st.hpmEnabled = (BOOL)1;
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_READ_BYTES, PIANO_SMC_KEY_MSHP, nullptr, 0u, out, &outLen)
          == PIANO_SMC_RES_OK && out[0] == 1u);
    UINT8 badPct = 40u;
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_WRITE_BYTES, PIANO_SMC_KEY_CHLS, &badPct, 1u, out, &outLen)
          == PIANO_SMC_RES_BAD_PARAM);
    UINT8 goodPct[2] = { 85u, 3u };
    CHECK(pianoSmcHandleCall(&st, PIANO_SMC_CMD_WRITE_BYTES, PIANO_SMC_KEY_BSCL, goodPct, 2u, out, &outLen)
          == PIANO_SMC_RES_OK);
    CHECK(st.chargeLimit == 85u && st.chargeFlags == 3u);
}

static void TestPowerTelemetry(void)
{
    PianoPowerDisplay d;
    PianoPowerSample s = {};
    /* Completely unknown: never fabricates 0 W. */
    pianoPowerCompute(&s, &d);
    CHECK(!d.batteryKnown && d.primarySource == PIANO_POWER_SRC_UNKNOWN && !d.showSystemLoad);

    /* Online without measured IBUS: shows contract separately, hides load. */
    s.sourceKnown = (BOOL)1;
    s.online = (BOOL)1;
    s.pack0Valid = (BOOL)1; s.pack0Mv = 4000; s.pack0Ma = -1000;
    s.pack1Valid = (BOOL)1; s.pack1Mv = 4000; s.pack1Ma = -500;
    s.contractMv = 9000u; s.contractMa = 3000u;
    pianoPowerCompute(&s, &d);
    CHECK(d.batteryKnown && d.batteryPowerMw == -6000);
    CHECK(d.systemPowerInMw == 0u && !d.showSystemLoad && d.showContract);
    CHECK(d.primarySource == PIANO_POWER_SRC_NET && d.primaryMw == -6000);

    /* Online with measured IBUS: computes true load = input - battery. */
    s.inputMeasured = (BOOL)1; s.inputMv = 9000u; s.inputMa = 2000u;
    s.pack0Ma = 1000; s.pack1Ma = 1000;
    pianoPowerCompute(&s, &d);
    CHECK(d.systemPowerInMw == 18000u && d.batteryPowerMw == 8000);
    CHECK(d.showSystemLoad && d.systemLoadMw == 10000u && !d.showContract);
    CHECK(d.primarySource == PIANO_POWER_SRC_INPUT && d.primaryMw == 18000);

    /* Offline battery discharge: computes load directly from pack discharge. */
    PianoPowerSample off = {};
    off.sourceKnown = (BOOL)1;
    off.online = (BOOL)0;
    off.inputMeasured = (BOOL)0;
    off.pack0Valid = (BOOL)1; off.pack0Mv = 4000; off.pack0Ma = -1500;
    off.pack1Valid = (BOOL)1; off.pack1Mv = 4000; off.pack1Ma = -500;
    pianoPowerCompute(&off, &d);
    CHECK(d.batteryKnown && d.batteryPowerMw == -8000);
    CHECK(d.showSystemLoad && d.systemLoadMw == 8000u && !d.showContract);
    CHECK(d.primarySource == PIANO_POWER_SRC_LOAD && d.primaryMw == 8000);
    CHECK(pianoPowerSnapshotConsistent(5u, 5u, (BOOL)1, 200u, 250u, 100u, 100u) != 0);
    CHECK(pianoPowerSnapshotConsistent(5u, 6u, (BOOL)1, 200u, 250u, 100u, 100u) == 0);
    CHECK(pianoPowerSnapshotConsistent(5u, 5u, (BOOL)1, 90u, 250u, 100u, 500u) == 0);
}

int main(void)
{
    TestDma();
    TestTimeAndContext();
    TestBootArgs();
    TestPrivilegeAndCrossDriver();
    TestObserve();
    TestHidAndSmc();
    TestPowerTelemetry();

    if (gFailures != 0) {
        std::fprintf(stderr, "contracts_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    std::printf("contracts_test: PASS: %d checks\n", gChecks);
    return 0;
}
