// common_test.cpp — host unit tests for package/core/Common (L0).
// Build with -std=c++20 -Wall -Wextra -Werror -DDEBUGUTIL_HOSTED.
#include "types.h"
#include "PianoCoreBootArgs.h"
#include "mmio/PianoMmio.h"
#include "time/PianoTime.h"
#include "debug/DebugUtil.h"
#include "debug/DebugTrace.h"
#include "debug/DebugConsole.h"
#include "debug/PianoCmdRegistry.h"
#include "init/PianoInitTable.h"
#include "fs/PianoFatFs.h"
#include "fs/PianoFirmware.h"
#include "fs/PianoSha256.h"
#include "bootlog/BootLog.h"
#include "hwmonitor/HwMonitor.h"
#include "hwmonitor/PrevLog.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>

static int gChecks = 0;
static int gFailures = 0;

static VOID Check(BOOL condition, const CHAR8 *name)
{
    ++gChecks;
    if (condition == FALSE) {
        ++gFailures;
        std::fprintf(stderr, "FAIL: %s\n", name);
    }
}

#define CHECK(expr) Check((expr) ? TRUE : FALSE, #expr)

struct Capture {
    std::string text;
};

static VOID CaptureOut(VOID *ctx, const CHAR8 *str)
{
    static_cast<Capture *>(ctx)->text += str;
}

/* ==========================================================================================
 * PianoMmio
 * ========================================================================================== */
alignas(8) static UINT8 gFakeRegs[64];
static int gUnmapCalls = 0;

extern "C" BOOL TestMapper(PianoMmioWindow *win, UINT64 phys, UINT32 bytes, UINT32 cacheMode)
{
    (VOID)phys;
    (VOID)cacheMode;
    if (bytes > sizeof(gFakeRegs)) {
        return FALSE;
    }
    win->va = gFakeRegs;
    win->desc = reinterpret_cast<VOID *>(static_cast<UINTPTR>(0x1u));
    win->map = reinterpret_cast<VOID *>(static_cast<UINTPTR>(0x2u));
    return TRUE;
}

extern "C" VOID TestUnmapper(VOID *desc, VOID *map)
{
    (VOID)desc;
    (VOID)map;
    ++gUnmapCalls;
}

static int gDelayCalls = 0;
static PianoMmioWindow *gPollWindow = nullptr;
static VOID TestUdelaySetReady(UINT32 us)
{
    (VOID)us;
    ++gDelayCalls;
    if (gPollWindow != nullptr) {
        pianoMmioWr32Raw(gPollWindow, 8u, 0x1Au);
    }
}

static void TestMmio(void)
{
    alignas(8) UINT8 regs[32] = {};
    PianoMmioWindow win = PIANO_MMIO_WINDOW_INIT;

    CHECK(pianoMmioAccessOk(&win, 0u, 4u) == FALSE); /* unmapped */
    CHECK(pianoMmioBindHostWindow(&win, 0x1000u, regs, static_cast<UINT32>(sizeof(regs))) != FALSE);
    CHECK(pianoMmioIsReady(&win) != FALSE);
    CHECK(pianoMmioBindHostWindow(&win, 0x1000u, regs, static_cast<UINT32>(sizeof(regs))) == FALSE);
    CHECK(pianoMmioAccessOk(&win, 0u, 4u) != FALSE);
    CHECK(pianoMmioAccessOk(&win, 1u, 4u) == FALSE);        /* misaligned */
    CHECK(pianoMmioAccessOk(&win, 30u, 4u) == FALSE);       /* past end */
    CHECK(pianoMmioAccessOk(&win, 24u, 8u) != FALSE);
    CHECK(pianoMmioRd32(&win, 0u) == 0u);

    pianoMmioWr32(&win, 0u, 0x11223344u);
    CHECK(pianoMmioRd32(&win, 0u) == 0x11223344u);
    CHECK(pianoMmioRd32(&win, 0xFFFFFFFFu) == 0u); /* rejected */
    pianoMmioWr32(&win, 0xFFFFFFFFu, 0xDEADBEEFu); /* dropped, must not fault */

    pianoMmioWr64(&win, 8u, 0x0102030405060708ull);
    CHECK(pianoMmioRd64(&win, 8u) == 0x0102030405060708ull);
    CHECK(pianoMmioRd64(&win, 12u) == 0u); /* misaligned */

    pianoMmioWr32(&win, 0u, 0x0000000Fu);
    CHECK(pianoMmioSetBits32(&win, 0u, 0x000000F0u, nullptr) == 0x000000FFu);
    CHECK(pianoMmioClearBits32(&win, 0u, 0x0000000Fu, nullptr) == 0x000000F0u);
    CHECK(pianoMmioUpdateField32(&win, 0u, 0x0000FF00u, 0x0000AB00u, nullptr) == 0x0000ABF0u);
    CHECK(pianoMmioRd32(&win, 0u) == 0x0000ABF0u);

    PianoMmioLock lock = PIANO_MMIO_LOCK_INIT;
    CHECK(pianoMmioLockTryAcquire(&lock) != FALSE);
    CHECK(pianoMmioLockHeld(&lock) != FALSE);
    CHECK(pianoMmioLockTryAcquire(&lock) == FALSE);
    CHECK(pianoMmioSetBits32(&win, 0u, 0x80000000u, nullptr) == 0x8000ABF0u);
    pianoMmioLockRelease(&lock);
    CHECK(pianoMmioLockHeld(&lock) == FALSE);
    CHECK(pianoMmioUpdateField32(&win, 0u, 0xFF000000u, 0x12000000u, &lock) == 0x1200ABF0u);
    CHECK(pianoMmioLockHeld(&lock) == FALSE);

    /* Polling: (read & 0x1F) == 0x1A, succeeds after the delay makes it ready. */
    pianoMmioWr32Raw(&win, 8u, 0u);
    UINT32 last = 0u;
    gDelayCalls = 0;
    gPollWindow = &win;
    CHECK(pianoMmioPoll32(&win, 8u, 0x1Fu, 0x1Au, 3u, 5u, TestUdelaySetReady, &last) != FALSE);
    CHECK(last == 0x1Au);
    CHECK(gDelayCalls == 1);
    gPollWindow = nullptr;

    CHECK(pianoMmioPoll32(&win, 8u, 0x1Fu, 0x05u, 2u, 0u, nullptr, &last) == FALSE);
    CHECK(last == 0x1Au);
    CHECK(pianoMmioPoll32(&win, 8u, 0x1Fu, 0x1Au, 0u, 0u, nullptr, &last) == FALSE);
    CHECK(last == 0u);
    CHECK(pianoMmioPoll32(&win, 0x100u, 0xFu, 0xFu, 3u, 0u, nullptr, nullptr) == FALSE);

    pianoMmioUnmap(&win);
    CHECK(pianoMmioIsReady(&win) == FALSE);
    CHECK(pianoMmioAccessOk(&win, 0u, 4u) == FALSE);
    pianoMmioUnmap(&win); /* idempotent */

    /* Callback mapper + unmapper state machine. */
    gUnmapCalls = 0;
    pianoMmioSetMapper(&TestMapper);
    pianoMmioSetUnmapper(&TestUnmapper);
    PianoMmioWindow mapped = PIANO_MMIO_WINDOW_INIT;
    CHECK(pianoMmioMapOnce(&mapped, 0x2000u, 16u, PIANO_MMIO_CACHE_WC) != FALSE);
    CHECK(pianoMmioIsReady(&mapped) != FALSE);
    CHECK(mapped.flags == PIANO_MMIO_CACHE_WC);
    CHECK(pianoMmioMapOnce(&mapped, 0x2000u, 16u, PIANO_MMIO_CACHE_WC) != FALSE); /* idempotent */
    CHECK(pianoMmioMapOnce(&mapped, 0x3000u, 16u, PIANO_MMIO_CACHE_WC) == FALSE);  /* other range */
    pianoMmioUnmap(&mapped);
    CHECK(gUnmapCalls == 1);
    CHECK(pianoMmioMapOnce(&mapped, 0x3000u, 16u, PIANO_MMIO_CACHE_INHIBIT) != FALSE); /* retry */
    pianoMmioUnmap(&mapped);
    CHECK(pianoMmioMapOnce(&mapped, 0x4000u, 128u, PIANO_MMIO_CACHE_INHIBIT) == FALSE); /* rejected by mapper */
    CHECK(mapped.state == PIANO_MMIO_STATE_UNMAPPED);
    pianoMmioSetMapper(nullptr);
    pianoMmioSetUnmapper(nullptr);
}

/* ==========================================================================================
 * PianoTime
 * ========================================================================================== */
static void TestTime(void)
{
    pianoTimeHostSetFreq(PIANO_TIME_CNTFRQ_HZ);
    pianoTimeHostSetTicks(0u);
    CHECK(pianoTimeFreq() == 19200000ull);
    CHECK(pianoTimeNowTicks() == 0u);
    CHECK(pianoTimeNowNs() == 0u);
    CHECK(pianoTimeTicksToNs(1u, PIANO_TIME_CNTFRQ_HZ) == 52ull);
    CHECK(pianoTimeTicksToUs(19200u, PIANO_TIME_CNTFRQ_HZ) == 1000ull);
    CHECK(pianoTimeTicksToMs(19200000u, PIANO_TIME_CNTFRQ_HZ) == 1000ull);
    CHECK(pianoTimeTicksToNs(19200000u, PIANO_TIME_CNTFRQ_HZ) == 1000000000ull);
    CHECK(pianoTimeNsToTicks(1000000000ull, PIANO_TIME_CNTFRQ_HZ) == 19200000ull);
    CHECK(pianoTimeNsToTicks(1000000ull, PIANO_TIME_CNTFRQ_HZ) == 19200ull);
    CHECK(pianoTimeUsToTicks(2500ull, PIANO_TIME_CNTFRQ_HZ) == 48000ull);
    CHECK(pianoTimeMsToTicks(500ull, PIANO_TIME_CNTFRQ_HZ) == 9600000ull);
    CHECK(pianoTimeTicksToNs(100u, 0u) == 0u);
    CHECK(pianoTimeNsToTicks(100u, 0u) == 0u);

    pianoTimeHostSetTicks(19200000ull * 3u);
    CHECK(pianoTimeNowMs() == 3000ull);
    CHECK(pianoTimeNowUs() == 3000000ull);
    CHECK(pianoTimeNowNs() == 3000000000ull);
    CHECK(pianoTimeNowMs32() == 3000u);
    pianoTimeHostAdvance(9600u);
    CHECK(pianoTimeNowUs() == 3000500ull);
    CHECK(pianoTimeHostGetTicks() == 19200000ull * 3u + 9600u);

    pianoTimeHostSetFreq(1000000ull);
    CHECK(pianoTimeNowMs() == 57609ull); /* 57609600 ticks at 1 MHz */
    CHECK(pianoTimeHostGetFreq() == 1000000ull);
    pianoTimeHostSetFreq(0u);
    CHECK(pianoTimeNowNs() == 0u);
    pianoTimeHostSetFreq(PIANO_TIME_CNTFRQ_HZ);
    pianoTimeHostSetTicks(0u);
}

/* ==========================================================================================
 * DebugUtil
 * ========================================================================================== */
static BOOL FakeBootArgLookup(const CHAR8 *key, UINT64 *out)
{
    if (key != nullptr && out != nullptr && std::strcmp(key, "piano-log-core-v") == 0) {
        *out = 0x5ull;
        return TRUE;
    }
    return FALSE;
}

static void TestDebugUtil(void)
{
    Capture cap;

    DebugUtil::Init();
    DebugUtil::Enable(true);
    DebugUtil::SetMask(TAG_CORE, LVL_I, 0u);
    DebugUtil::SetMask(TAG_CORE, LVL_V, 0u);
    DebugUtil::SetMask(TAG_CORE, LVL_D, 0u);
    DebugUtil::SetMask(TAG_CORE, LVL_W, 0u);
    DebugUtil::SetMask(TAG_CORE, LVL_E, 0u);
    DebugUtil::SetOutput(CaptureOut, &cap);

    CHECK(DebugUtil::ModuleName(TAG_CORE) != nullptr);
    CHECK(std::strcmp(DebugUtil::ModuleName(TAG_CORE), "CORE") == 0);
    CHECK(std::strcmp(DebugUtil::SubName(TAG_CORE, CORE_INIT), "init") == 0);
    CHECK(std::strcmp(DebugUtil::SubName(TAG_CORE, 63u), "?") == 0);
    CHECK(DebugUtil::GetModuleMeta(TAG_CORE) != nullptr);
    CHECK(DebugUtil::GetModuleMeta(TAG_CORE)->subCount == 10u);

    DebugUtil::SetMasks(TAG_CORE, MASK_I | MASK_W | MASK_E,
                        DEBUGUTIL_SUB_BIT(CORE_INIT) | DEBUGUTIL_SUB_BIT(CORE_LOG));
    CHECK(DebugUtil::ShouldLog(TAG_CORE, LVL_I, CORE_INIT) == true);
    CHECK(DebugUtil::ShouldLog<TAG_CORE>(LVL_I, CORE_INIT) == true);
    CHECK(DebugUtil::ShouldLog(TAG_CORE, LVL_I, CORE_PROBE) == false);
    CHECK(DebugUtil::ShouldLog(TAG_CORE, LVL_V, CORE_INIT) == false);

    LOG_INFO(TAG_CORE, CORE_INIT, "hello %d\n", 42);
    LOG_INFO(TAG_CORE, CORE_PROBE, "hidden\n");
    LOG_DEBUG(TAG_CORE, CORE_INIT, "debug-hidden\n");
    LOG_ALWAYS(TAG_CORE, CORE_PROBE, "always %s\n", "shown");
    CHECK(cap.text.find("hello 42") != std::string::npos);
    CHECK(cap.text.find("hidden") == std::string::npos);
    CHECK(cap.text.find("always") != std::string::npos);
    CHECK(cap.text.find("CORE::init") != std::string::npos);

    DebugUtil::SetBootArgLookup(&FakeBootArgLookup);
    DebugUtil::ApplyBootArgs(TAG_CORE, MASK_V);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_V) == 0x5ull);
    CHECK(DebugUtil::ShouldLog(TAG_CORE, LVL_V, CORE_INIT) == true);
    DebugUtil::ApplyBootArgs(TAG_CORE, MASK_D);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_D) == 0u);
    DebugUtil::SetBootArgLookup(nullptr);

    DebugUtil::Enable(false);
    CHECK(DebugUtil::ShouldLog(TAG_CORE, LVL_V, CORE_INIT) == false);
    CHECK(DebugUtil::ShouldLog(TAG_CORE, LVL_I, CORE_INIT) == false);
    cap.text.clear();
    LOG_INFO(TAG_CORE, CORE_INIT, "silenced\n");
    CHECK(cap.text.empty());
    LOG_ALWAYS(TAG_CORE, CORE_INIT, "still-always\n");
    CHECK(cap.text.find("still-always") != std::string::npos);
    DebugUtil::Enable(true);
    CHECK(DebugUtil::ShouldLog(TAG_CORE, LVL_V, CORE_INIT) == true);
    CHECK(DebugUtil::ShouldLog(TAG_CORE, LVL_I, CORE_INIT) == true);

    DebugUtil::SetVideoConsole(true);
    CHECK(DebugUtil::IsVideoConsoleActive() == true);
    DebugUtil::SetVideoConsole(false);
    CHECK(DebugUtil::IsVideoConsoleActive() == false);

    cap.text.clear();
    CHECK(DebugUtil::HandleCommand("log.level core i 0x3", CaptureOut, &cap) == true);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_I) == 0x3ull);
    CHECK(cap.text.find("0x3") != std::string::npos);
    CHECK(DebugUtil::HandleCommand("log.level nosuch i 0x1", CaptureOut, &cap) == true);
    CHECK(DebugUtil::HandleCommand("log.enable 0", CaptureOut, &cap) == true);
    CHECK(DebugUtil::IsEnabled() == false);
    CHECK(DebugUtil::HandleCommand("log.enable 1", CaptureOut, &cap) == true);
    CHECK(DebugUtil::IsEnabled() == true);
    cap.text.clear();
    CHECK(DebugUtil::HandleCommand("log.status", CaptureOut, &cap) == true);
    CHECK(cap.text.find("log.enable=1") != std::string::npos);
    cap.text.clear();
    CHECK(DebugUtil::HandleCommand("log.list", CaptureOut, &cap) == true);
    CHECK(cap.text.find("CORE (core)") != std::string::npos);
    CHECK(DebugUtil::HandleCommand("log.help", CaptureOut, &cap) == true);
    CHECK(DebugUtil::HandleCommand("not-a-log-cmd", CaptureOut, &cap) == false);
    CHECK(DebugUtil::HandleCommand(nullptr, CaptureOut, &cap) == false);

    DebugUtil::SetOutput(nullptr, nullptr);
    DebugUtil::SetMasks(TAG_CORE, MASK_ALL, 0u);
}

/* ==========================================================================================
 * Switch foundation: appended L3/L4 module tags and ApplyAllBootArgs
 * ========================================================================================== */
struct TestBootArg {
    const CHAR8 *key;
    UINT64       value;
};

static const TestBootArg kAllBootArgTable[] = {
    { "piano-log-kb-i",      0x3ull  },
    { "piano-log-thermal-d", 0x5ull  },
    { "piano-log-policy-w",  0x9ull  },
    { "piano-log-smc-v",     0x11ull },
    { "piano-log-core-v",    0x7ull  },
};

static BOOL TableBootArgLookup(const CHAR8 *key, UINT64 *out)
{
    if (key == nullptr || out == nullptr) {
        return FALSE;
    }
    for (UINTN i = 0u; i < ARRAY_SIZE(kAllBootArgTable); ++i) {
        if (std::strcmp(key, kAllBootArgTable[i].key) == 0) {
            *out = kAllBootArgTable[i].value;
            return TRUE;
        }
    }
    return FALSE;
}

static void TestSwitchFoundationTags(void)
{
    const DebugUtil::ModuleMeta *meta;

    /* The four new modules are appended after TAG_TOOL; existing order is ABI. */
    CHECK(static_cast<UINT32>(TAG_TOOL) < static_cast<UINT32>(TAG_KEYBOARD));
    CHECK(static_cast<UINT32>(TAG_KEYBOARD) < static_cast<UINT32>(TAG_THERMAL));
    CHECK(static_cast<UINT32>(TAG_THERMAL) < static_cast<UINT32>(TAG_POLICY));
    CHECK(static_cast<UINT32>(TAG_POLICY) < static_cast<UINT32>(TAG_SMC));
    CHECK(static_cast<UINT32>(TAG_SMC) + 1u == static_cast<UINT32>(MODULE_MAX));

    meta = DebugUtil::GetModuleMeta(TAG_KEYBOARD);
    CHECK(meta != nullptr);
    if (meta != nullptr) {
        CHECK(std::strcmp(meta->name, "Keyboard") == 0);
        CHECK(std::strcmp(meta->argName, "kb") == 0);
        CHECK(meta->subCount == 4u);
        CHECK(meta->subs[0].bit == 0u && std::strcmp(meta->subs[0].name, "core") == 0);
        CHECK(meta->subs[1].bit == 1u && std::strcmp(meta->subs[1].name, "mcu") == 0);
        CHECK(meta->subs[2].bit == 2u && std::strcmp(meta->subs[2].name, "hid") == 0);
        CHECK(meta->subs[3].bit == 3u && std::strcmp(meta->subs[3].name, "hall") == 0);
    }
    CHECK(std::strcmp(DebugUtil::ModuleName(TAG_KEYBOARD), "Keyboard") == 0);
    CHECK(std::strcmp(DebugUtil::SubName(TAG_KEYBOARD, KB_MCU), "mcu") == 0);
    CHECK(std::strcmp(DebugUtil::SubName(TAG_KEYBOARD, KB_HALL), "hall") == 0);

    meta = DebugUtil::GetModuleMeta(TAG_THERMAL);
    CHECK(meta != nullptr);
    if (meta != nullptr) {
        CHECK(std::strcmp(meta->name, "Thermal") == 0);
        CHECK(std::strcmp(meta->argName, "thermal") == 0);
        CHECK(meta->subCount == 3u);
        CHECK(meta->subs[0].bit == 0u && std::strcmp(meta->subs[0].name, "core") == 0);
        CHECK(meta->subs[1].bit == 1u && std::strcmp(meta->subs[1].name, "tsens") == 0);
        CHECK(meta->subs[2].bit == 2u && std::strcmp(meta->subs[2].name, "adc") == 0);
    }
    CHECK(std::strcmp(DebugUtil::ModuleName(TAG_THERMAL), "Thermal") == 0);
    CHECK(std::strcmp(DebugUtil::SubName(TAG_THERMAL, THERMAL_TSENS), "tsens") == 0);

    meta = DebugUtil::GetModuleMeta(TAG_POLICY);
    CHECK(meta != nullptr);
    if (meta != nullptr) {
        CHECK(std::strcmp(meta->name, "Policy") == 0);
        CHECK(std::strcmp(meta->argName, "policy") == 0);
        CHECK(meta->subCount == 3u);
        CHECK(meta->subs[0].bit == 0u && std::strcmp(meta->subs[0].name, "core") == 0);
        CHECK(meta->subs[1].bit == 1u && std::strcmp(meta->subs[1].name, "power") == 0);
        CHECK(meta->subs[2].bit == 2u && std::strcmp(meta->subs[2].name, "therm") == 0);
    }
    CHECK(std::strcmp(DebugUtil::ModuleName(TAG_POLICY), "Policy") == 0);
    CHECK(std::strcmp(DebugUtil::SubName(TAG_POLICY, POLICY_POWER), "power") == 0);

    meta = DebugUtil::GetModuleMeta(TAG_SMC);
    CHECK(meta != nullptr);
    if (meta != nullptr) {
        CHECK(std::strcmp(meta->name, "SMC") == 0);
        CHECK(std::strcmp(meta->argName, "smc") == 0);
        CHECK(meta->subCount == 3u);
        CHECK(meta->subs[0].bit == 0u && std::strcmp(meta->subs[0].name, "core") == 0);
        CHECK(meta->subs[1].bit == 1u && std::strcmp(meta->subs[1].name, "keys") == 0);
        CHECK(meta->subs[2].bit == 2u && std::strcmp(meta->subs[2].name, "batt") == 0);
    }
    CHECK(std::strcmp(DebugUtil::ModuleName(TAG_SMC), "SMC") == 0);
    CHECK(std::strcmp(DebugUtil::SubName(TAG_SMC, SMC_BATT), "batt") == 0);

    /* ApplyAllBootArgs walks every module and applies precise per-level masks. */
    for (UINT32 m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
        DebugUtil::SetMasks(static_cast<ModuleTag>(m), MASK_ALL, 0u);
    }
    DebugUtil::SetBootArgLookup(&TableBootArgLookup);
    DebugUtil::ApplyAllBootArgs();
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_V) == 0x7ull);
    CHECK(DebugUtil::GetMask(TAG_KEYBOARD, LVL_I) == 0x3ull);
    CHECK(DebugUtil::GetMask(TAG_THERMAL, LVL_D) == 0x5ull);
    CHECK(DebugUtil::GetMask(TAG_POLICY, LVL_W) == 0x9ull);
    CHECK(DebugUtil::GetMask(TAG_SMC, LVL_V) == 0x11ull);
    /* Precise masks must not leak into sibling levels or modules. */
    CHECK(DebugUtil::GetMask(TAG_KEYBOARD, LVL_D) == 0u);
    CHECK(DebugUtil::GetMask(TAG_THERMAL, LVL_I) == 0u);
    CHECK(DebugUtil::GetMask(TAG_POLICY, LVL_V) == 0u);
    CHECK(DebugUtil::GetMask(TAG_SMC, LVL_D) == 0u);
    CHECK(DebugUtil::GetMask(TAG_CORE, LVL_I) == 0u);

    /* A restricted levelMask only reads the requested levels. */
    for (UINT32 m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
        DebugUtil::SetMasks(static_cast<ModuleTag>(m), MASK_ALL, 0u);
    }
    DebugUtil::ApplyAllBootArgs(MASK_D);
    CHECK(DebugUtil::GetMask(TAG_THERMAL, LVL_D) == 0x5ull);
    CHECK(DebugUtil::GetMask(TAG_KEYBOARD, LVL_I) == 0u);

    DebugUtil::SetBootArgLookup(nullptr);
    for (UINT32 m = 0u; m < static_cast<UINT32>(MODULE_MAX); ++m) {
        DebugUtil::SetMasks(static_cast<ModuleTag>(m), MASK_ALL, 0u);
    }
}

/* ==========================================================================================
 * DebugTrace
 * ========================================================================================== */
static void TestDebugTrace(void)
{
    Capture cap;

    CHECK(kTraceCapacity == 4096u);
    CHECK(sizeof(TraceEvent) == 40u);
    DebugTrace::Enable(false);
    DebugTrace::Clear();
    pianoTimeHostSetFreq(PIANO_TIME_CNTFRQ_HZ);
    pianoTimeHostSetTicks(1000u);

    TraceRecord rec = {};
    rec.mod = TAG_CORE;
    rec.sub = static_cast<UINT8>(CORE_INIT);
    rec.eventId = TraceEv_CORE_INIT_BootStart;
    rec.arg0 = 0x11u;
    rec.phase = kTracePhaseInstant;
    DebugTrace::Record(rec);
    CHECK(DebugTrace::GetTotalCount() == 0u);

    DebugTrace::Enable(true);
    DebugTrace::Record(rec);
    CHECK(pianoTimeNowTicks() == 1000u);
    pianoTimeHostAdvance(19200u);
    TRACE_MARK(TAG_CORE, CORE_INIT, TraceEv_CORE_INIT_BootDone, 0x99u);
    DebugTrace::Record(TAG_CORE, CORE_LOG, TraceEv_CORE_INIT_BootDone, 7u, 8u);
    TRACE_COUNTER(TAG_CORE, CORE_BOOTLOG, TraceEv_CORE_BOOTLOG_Overflow, 5u);

    TraceEvent events[8] = {};
    UINT32 n = DebugTrace::Snapshot(events, 8u);
    CHECK(n == 4u);
    CHECK(events[0].seq == 1u);
    CHECK(events[0].arg0 == 0x11u);
    CHECK(events[0].ticks == 1000u);
    CHECK(events[0].phase == kTracePhaseInstant);
    CHECK(events[0].mod == static_cast<UINT8>(TAG_CORE));
    CHECK(events[0].sub == static_cast<UINT8>(CORE_INIT));
    CHECK((events[0].flags & kTraceFlagPublished) != 0u);
    CHECK(events[1].arg0 == 0x99u);
    CHECK(events[1].seq == 2u);
    CHECK(events[1].ticks == 20200u);
    CHECK(events[2].durUs == 7u);
    CHECK(events[2].arg0 == 8u);
    CHECK(events[3].phase == kTracePhaseCounter);
    CHECK(events[3].arg0 == 5u);
    CHECK(DebugTrace::GetTotalCount() == 4u);
    CHECK(DebugTrace::GetTotalRecorded() == 4u);
    CHECK(DebugTrace::GetLostCount() == 0u);
    CHECK(DebugTrace::GetDroppedCount() == 0u);

    cap.text.clear();
    DebugTrace::Dump(2u, CaptureOut, &cap);
    CHECK(cap.text.find("#3") != std::string::npos);
    CHECK(cap.text.find("#4") != std::string::npos);
    CHECK(cap.text.find("#1") == std::string::npos);

    DebugTrace::Clear();
    pianoTimeHostSetTicks(100u);
    TRACE_SPAN_BEGIN(t0);
    pianoTimeHostAdvance(19200u);
    TRACE_SPAN_END(t0, TAG_CORE, CORE_MMIO, TraceEv_CORE_MMIO_MapDone, 123u);
    n = DebugTrace::Snapshot(events, 8u);
    CHECK(n == 1u);
    CHECK(events[0].phase == kTracePhaseSpan);
    CHECK(events[0].ticks == 100u);
    CHECK(events[0].durUs == 1000u);
    CHECK(events[0].arg0 == 123u);
    CHECK(events[0].seq == 1u);

    /* Overflow: the ring retains the newest kTraceCapacity records. */
    DebugTrace::Clear();
    for (UINT32 i = 0u; i < kTraceCapacity + 5u; ++i) {
        DebugTrace::Record(TAG_CORE, CORE_INIT, TraceEv_CORE_INIT_BootStart, 0u,
                           static_cast<UINT64>(i));
    }
    CHECK(DebugTrace::GetTotalCount() == kTraceCapacity);
    CHECK(DebugTrace::GetTotalRecorded() == kTraceCapacity + 5u);
    CHECK(DebugTrace::GetLostCount() == 5u);
    n = DebugTrace::Snapshot(events, 2u);
    CHECK(n == 2u);
    CHECK(events[0].seq == 6u);
    CHECK(events[0].arg0 == 5u);
    CHECK(events[1].seq == 7u);
    CHECK(events[1].arg0 == 6u);
    CHECK(DebugTrace::Snapshot(nullptr, 2u) == 0u);
    CHECK(DebugTrace::Snapshot(events, 0u) == 0u);

    DebugTrace::Enable(false);
    DebugTrace::Clear();
    CHECK(DebugTrace::GetTotalCount() == 0u);
    CHECK(DebugTrace::GetTotalRecorded() == 0u);
    CHECK(DebugTrace::GetLostCount() == 0u);
    pianoTimeHostSetTicks(0u);
}

/* ==========================================================================================
 * PianoCmdRegistry / DebugConsole
 * ========================================================================================== */
static std::string gSeenCmd;

static BOOL HandlerAlpha(const CHAR8 *cmd, PianoCmdEmitFn emit, VOID *ctx)
{
    gSeenCmd = (cmd != nullptr) ? cmd : "";
    emit(ctx, "A");
    return TRUE;
}

static BOOL HandlerBeta(const CHAR8 *cmd, PianoCmdEmitFn emit, VOID *ctx)
{
    gSeenCmd = (cmd != nullptr) ? cmd : "";
    emit(ctx, "B");
    return TRUE;
}

static BOOL HandlerDecline(const CHAR8 *cmd, PianoCmdEmitFn emit, VOID *ctx)
{
    (VOID)cmd;
    emit(ctx, "D");
    return FALSE;
}

static void TestCmdRegistry(void)
{
    Capture cap;

    piano_cmd_reset_for_test();
    CHECK(piano_cmd_count() == 0u);
    CHECK(piano_cmd_register(nullptr, nullptr, nullptr, nullptr, HandlerAlpha) == FALSE);
    CHECK(piano_cmd_register("alpha", "alpha.", "alpha help", "featA featB", HandlerAlpha) != FALSE);
    CHECK(piano_cmd_register("alpha", "alpha.", "alpha help", "featA featB", HandlerAlpha) != FALSE);
    CHECK(piano_cmd_register("alpha", "alpha.", "alpha help", "featA featB", HandlerBeta) == FALSE);
    CHECK(piano_cmd_register("usb", "usb.", "usb help", "usbFeat", HandlerAlpha) != FALSE);
    CHECK(piano_cmd_register("usbcdc", "usb.cdc.", "cdc help", nullptr, HandlerDecline) != FALSE);
    CHECK(piano_cmd_register("fallback", nullptr, "fallback help", "fbFeat", HandlerBeta) != FALSE);
    CHECK(piano_cmd_register("wild", "", "wild help", nullptr, HandlerBeta) != FALSE);
    CHECK(piano_cmd_count() == 5u);

    cap.text.clear();
    CHECK(piano_cmd_dispatch("alpha.x", CaptureOut, &cap) != FALSE);
    CHECK(cap.text == "A");
    cap.text.clear();
    CHECK(piano_cmd_dispatch("  usb.cdc.init", CaptureOut, &cap) != FALSE);
    CHECK(gSeenCmd == "  usb.cdc.init"); /* original pointer preserved */
    CHECK(cap.text == "DA");             /* cdc declines, then usb claims */

    cap.text.clear();
    CHECK(piano_cmd_dispatch("other.x", CaptureOut, &cap) != FALSE);
    CHECK(cap.text == "B");

    cap.text.clear();
    CHECK(piano_cmd_dispatch("log", CaptureOut, &cap) != FALSE);
    CHECK(cap.text == "B");

    cap.text.clear();
    piano_cmd_emit_help(CaptureOut, &cap);
    CHECK(cap.text.find("alpha help\n") != std::string::npos);
    CHECK(cap.text.find("fallback help\n") != std::string::npos);
    cap.text.clear();
    piano_cmd_emit_features(CaptureOut, &cap);
    CHECK(cap.text.find("featA") != std::string::npos);
    CHECK(cap.text.find("featB") != std::string::npos);
    CHECK(cap.text.find("usbFeat") != std::string::npos);

    CHECK(piano_cmd_unregister("usbcdc") != FALSE);
    CHECK(piano_cmd_unregister("usbcdc") == FALSE);
    CHECK(piano_cmd_count() == 4u);
    cap.text.clear();
    CHECK(piano_cmd_dispatch("usb.cdc.init", CaptureOut, &cap) != FALSE);
    CHECK(cap.text == "A");

    piano_cmd_reset_for_test();
    CHECK(piano_cmd_count() == 0u);
    CHECK(piano_cmd_dispatch("alpha.x", CaptureOut, &cap) == FALSE);

    /* DebugConsole routing: log.* -> DebugUtil, trace.* -> DebugTrace, else registry. */
    CHECK(piano_cmd_register("con", "con.", nullptr, nullptr, HandlerAlpha) != FALSE);
    cap.text.clear();
    CHECK(piano_console_handle_command("con.run", CaptureOut, &cap) != FALSE);
    CHECK(cap.text == "A");
    cap.text.clear();
    CHECK(piano_console_handle_command("log.status", CaptureOut, &cap) != FALSE);
    CHECK(cap.text.find("log.enable") != std::string::npos);
    cap.text.clear();
    CHECK(piano_console_handle_command("trace.status", CaptureOut, &cap) != FALSE);
    CHECK(cap.text.find("trace.enabled") != std::string::npos);
    CHECK(piano_console_handle_command("unknown.cmd", CaptureOut, &cap) == FALSE);
    cap.text.clear();
    CHECK(piano_console_handle_command("trace.on", CaptureOut, &cap) != FALSE);
    CHECK(DebugTrace::IsEnabled() == true);
    CHECK(piano_console_handle_command("trace.off", CaptureOut, &cap) != FALSE);
    CHECK(DebugTrace::IsEnabled() == false);
    CHECK(piano_console_handle_command("trace.clear", CaptureOut, &cap) != FALSE);
    piano_cmd_reset_for_test();
}

/* ==========================================================================================
 * PianoInitTable
 * ========================================================================================== */
static char gOrder[32];
static int gOrderCount = 0;
static int gRegHookRan = 0;

static VOID HookA(VOID) { if (gOrderCount < 32) gOrder[gOrderCount++] = 'A'; }
static VOID HookB(VOID) { if (gOrderCount < 32) gOrder[gOrderCount++] = 'B'; }
static VOID HookC(VOID) { if (gOrderCount < 32) gOrder[gOrderCount++] = 'C'; }
static VOID HookD(VOID) { if (gOrderCount < 32) gOrder[gOrderCount++] = 'D'; gRegHookRan = 1; }
static VOID HookReg(VOID)
{
    ++gRegHookRan;
    /* Must not deadlock: the table lock is released around hooks. */
    (VOID)piano_init_register("late", PIANO_INIT_L1_SOC, 0, HookD, 0);
}

static void TestInitTable(void)
{
    piano_init_reset_for_test();
    gOrderCount = 0;
    gRegHookRan = 0;
    CHECK(piano_init_entry_count() == 0u);

    CHECK(piano_init_register(nullptr, PIANO_INIT_L0_CORE, 0, HookA, 0) == FALSE);
    CHECK(piano_init_register("", PIANO_INIT_L0_CORE, 0, HookA, 0) == FALSE);
    CHECK(piano_init_register("badlevel", PIANO_INIT_LEVEL_COUNT, 0, HookA, 0) == FALSE);
    CHECK(piano_init_register("nofn", PIANO_INIT_L0_CORE, 0, nullptr, 0) == FALSE);
    CHECK(piano_init_register("opt", PIANO_INIT_L0_CORE, 0, nullptr,
                              PIANO_INIT_FLAG_OPTIONAL) != FALSE);
    CHECK(piano_init_entry_count() == 0u);

    CHECK(piano_init_register("a", PIANO_INIT_L0_CORE, 5, HookA, 0) != FALSE);
    CHECK(piano_init_register("a", PIANO_INIT_L0_CORE, 5, HookA, 0) != FALSE); /* idempotent */
    CHECK(piano_init_register("a", PIANO_INIT_L0_CORE, 6, HookA, 0) == FALSE); /* conflict */
    CHECK(piano_init_register("b", PIANO_INIT_L0_CORE, 1, HookB, 0) != FALSE);
    CHECK(piano_init_register("c", PIANO_INIT_L0_CORE, 1, HookC, 0) != FALSE);
    CHECK(piano_init_register("soc", PIANO_INIT_L1_SOC, 0, HookA, 0) != FALSE);
    CHECK(piano_init_entry_count() == 4u);

    CHECK(piano_init_run_level(PIANO_INIT_L0_CORE) == 3u);
    CHECK(gOrderCount == 3);
    CHECK(gOrder[0] == 'B');
    CHECK(gOrder[1] == 'C'); /* same priority as B: registration order */
    CHECK(gOrder[2] == 'A');
    CHECK(piano_init_run_level(PIANO_INIT_L0_CORE) == 0u); /* each entry runs once */
    CHECK(piano_init_has_run("a") != FALSE);
    CHECK(piano_init_has_run("soc") == FALSE);
    CHECK(piano_init_has_run("nosuch") == FALSE);

    PianoInitRecord record = {};
    CHECK(piano_init_get_record(0u, &record) != FALSE);
    CHECK(record.level == PIANO_INIT_L0_CORE);
    CHECK(record.priority == 5u);
    CHECK(record.ran != FALSE);
    CHECK(record.run_seq == 3u);
    CHECK(piano_init_get_record(100u, &record) == FALSE);
    CHECK(piano_init_get_record(0u, nullptr) == FALSE);

    CHECK(piano_init_run_all() == 1u); /* only the L1 entry was pending */
    CHECK(gOrder[3] == 'A');
    CHECK(piano_init_run_range(PIANO_INIT_L1_SOC, PIANO_INIT_L0_CORE) == 0u);
    CHECK(piano_init_run_range(PIANO_INIT_LEVEL_COUNT, PIANO_INIT_L0_CORE) == 0u);

    CHECK(std::strcmp(piano_init_level_name(PIANO_INIT_L0_CORE), "L0_CORE") == 0);
    CHECK(std::strcmp(piano_init_level_name(PIANO_INIT_L6_LATE_GPU), "L6_LATE_GPU") == 0);
    CHECK(std::strcmp(piano_init_level_name(PIANO_INIT_LEVEL_COUNT), "UNKNOWN") == 0);

    piano_init_reset_for_test();
    gOrderCount = 0;
    gRegHookRan = 0;
    CHECK(piano_init_register("reg", PIANO_INIT_L0_CORE, 0, HookReg, 0) != FALSE);
    CHECK(piano_init_run_level(PIANO_INIT_L0_CORE) == 1u);
    CHECK(gRegHookRan == 1);
    CHECK(piano_init_has_run("reg") != FALSE);
    CHECK(piano_init_has_run("late") == FALSE); /* registered while L0 ran */
    CHECK(piano_init_run_level(PIANO_INIT_L1_SOC) == 1u);
    CHECK(piano_init_has_run("late") != FALSE);
    gRegHookRan = 0;

    piano_init_reset_for_test();
    gOrderCount = 0;
    const PianoInitEntry table[] = {
        {"t1", PIANO_INIT_L2_STORAGE, 0, HookA, 0},
        {"t2", PIANO_INIT_L2_STORAGE, 0, nullptr, PIANO_INIT_FLAG_OPTIONAL},
        {"t3", PIANO_INIT_L3_EARLY_SERVICES, 0, HookB, 0},
    };
    CHECK(piano_init_register_table(nullptr, 0u) != FALSE);
    CHECK(piano_init_register_table(nullptr, 1u) == FALSE);
    CHECK(piano_init_register_table(table, static_cast<UINT32>(ARRAY_SIZE(table))) != FALSE);
    CHECK(piano_init_entry_count() == 2u);
    CHECK(piano_init_run_all() == 2u);
    CHECK(gOrderCount == 2);
    CHECK(gOrder[0] == 'A');
    CHECK(gOrder[1] == 'B');
    piano_init_reset_for_test();
    CHECK(piano_init_entry_count() == 0u);
}

/* ==========================================================================================
 * PianoFatFs / PianoFirmware
 * ========================================================================================== */
static std::vector<UINT8> gFatImage;
static UINT32 gFatReadCalls = 0;

static VOID Put16(std::vector<UINT8> &image, BYTES offset, UINT32 value)
{
    image[offset + 0u] = static_cast<UINT8>(value & 0xFFu);
    image[offset + 1u] = static_cast<UINT8>((value >> 8) & 0xFFu);
}

static VOID Put32(std::vector<UINT8> &image, BYTES offset, UINT32 value)
{
    image[offset + 0u] = static_cast<UINT8>(value & 0xFFu);
    image[offset + 1u] = static_cast<UINT8>((value >> 8) & 0xFFu);
    image[offset + 2u] = static_cast<UINT8>((value >> 16) & 0xFFu);
    image[offset + 3u] = static_cast<UINT8>((value >> 24) & 0xFFu);
}

static UINTN BoundedLen(const CHAR8 *text, UINTN max)
{
    UINTN n = 0u;
    while (n < max && text[n] != '\0') {
        ++n;
    }
    return n;
}

static VOID PutName(std::vector<UINT8> &image, BYTES offset, const CHAR8 *name)
{
    const UINTN len = BoundedLen(name, 8u);
    for (UINTN i = 0u; i < 8u; ++i) {
        image[offset + i] = static_cast<UINT8>((i < len) ? name[i] : ' ');
    }
}

static VOID PutDirEntry(std::vector<UINT8> &image, BYTES offset, const CHAR8 *name,
                        const CHAR8 *ext, UINT8 attr, UINT32 cluster, UINT32 size)
{
    memset(image.data() + offset, 0, 32u);
    PutName(image, offset, name);
    {
        const UINTN extLen = BoundedLen(ext, 3u);
        for (UINTN i = 0u; i < 3u; ++i) {
            image[offset + 8u + i] = static_cast<UINT8>((i < extLen) ? ext[i] : ' ');
        }
    }
    image[offset + 11u] = attr;
    Put16(image, offset + 20u, (attr & 0x10u) ? 0u : (cluster >> 16));
    Put16(image, offset + 26u, cluster & 0xFFFFu);
    Put32(image, offset + 28u, size);
}

static INT32 FatReadBlocks(VOID *context, UINT64 lba4k, UINT32 count4k, UINT8 *dst)
{
    (VOID)context;
    ++gFatReadCalls;
    UINT64 offset = lba4k * PIANO_FAT_BLOCK_BYTES;
    UINT64 length = static_cast<UINT64>(count4k) * PIANO_FAT_BLOCK_BYTES;
    if (offset + length > gFatImage.size()) {
        return PianoFatIoError;
    }
    memcpy(dst, gFatImage.data() + offset, static_cast<BYTES>(length));
    return PianoFatOk;
}

static std::vector<std::string> gListNames;

static INT32 ListVisitor(VOID *context, const CHAR8 *name, const PianoFatFile *file)
{
    (VOID)context;
    (VOID)file;
    gListNames.push_back(name);
    return 0;
}

static std::vector<UINT8> BuildFat32Image(void)
{
    const UINT32 blocks = 64u;
    std::vector<UINT8> image(blocks * PIANO_FAT_BLOCK_BYTES, 0u);
    /* BPB: 512-byte sectors, 1 sector/cluster, 1 reserved sector, 1 FAT of 1 sector,
     * 256 total sectors, root cluster 2. */
    Put16(image, 11u, 512u);
    image[13] = 1u;
    Put16(image, 14u, 1u);
    image[16] = 1u;
    Put16(image, 17u, 0u);
    Put16(image, 19u, 0u);
    image[21] = 0xF8u;
    Put16(image, 22u, 0u);
    Put32(image, 32u, 256u);
    Put32(image, 36u, 1u);
    Put16(image, 40u, 0u);
    Put16(image, 42u, 0u);
    Put32(image, 44u, 2u);
    Put16(image, 48u, 1u);
    Put16(image, 50u, 6u);
    image[510] = 0x55u;
    image[511] = 0xAAu;
    /* FAT at sector 1 (offset 512). */
    Put32(image, 512u + 0u * 4u, 0x0FFFFFF8u);
    Put32(image, 512u + 1u * 4u, 0x0FFFFFFFu);
    Put32(image, 512u + 2u * 4u, 0x0FFFFFFFu);
    Put32(image, 512u + 3u * 4u, 0x0FFFFFFFu);
    Put32(image, 512u + 4u * 4u, 0x0FFFFFFFu);
    Put32(image, 512u + 5u * 4u, 0x0FFFFFFFu);
    /* Data starts at sector 2 (offset 1024); cluster c is at 1024 + (c - 2) * 512. */
    const BYTES root = 1024u;
    PutDirEntry(image, root, "HELLO", "TXT", 0x20u, 3u, 10u);
    PutDirEntry(image, root + 32u, "SUB", "", 0x10u, 4u, 0u);
    const BYTES hello = 1536u;
    memcpy(image.data() + hello, "0123456789", 10u);
    const BYTES sub = 2048u;
    PutDirEntry(image, sub, "DATA", "BIN", 0x20u, 5u, 4u);
    const BYTES data = 2560u;
    memcpy(image.data() + data, "ABCD", 4u);
    return image;
}

static void TestFatFs(void)
{
    gFatImage = BuildFat32Image();
    gFatReadCalls = 0;
    PianoFatVolume vol;
    CHECK(piano_fat_mount(nullptr, FatReadBlocks, nullptr, 0u, 64u) == PianoFatBadArg);
    CHECK(piano_fat_mount(&vol, nullptr, nullptr, 0u, 64u) == PianoFatBadArg);
    CHECK(piano_fat_mount(&vol, FatReadBlocks, nullptr, 0u, 0u) == PianoFatBadArg);
    CHECK(piano_fat_mount(&vol, FatReadBlocks, nullptr, 0u, 64u) == PianoFatOk);
    CHECK(vol.fat_type == 32u);
    CHECK(vol.bytes_per_sector == 512u);
    CHECK(vol.cluster_bytes == 512u);
    CHECK(vol.root_cluster == 2u);
    CHECK(vol.cluster_limit == 128u);
    CHECK(gFatReadCalls > 0u);

    PianoFatFile file = {};
    CHECK(piano_fat_find_path(&vol, "hello.txt", &file) == PianoFatOk);
    CHECK(file.size == 10u);
    CHECK(file.first_cluster == 3u);
    CHECK((file.attr & 0x10u) == 0u);
    CHECK(piano_fat_find_path(&vol, "/HELLO.TXT", &file) == PianoFatOk);

    CHAR8 buffer[16] = {};
    CHECK(piano_fat_read_file(&vol, &file, 0u, buffer, 10u) == PianoFatOk);
    CHECK(memcmp(buffer, "0123456789", 10u) == 0);
    CHECK(piano_fat_read_file(&vol, &file, 3u, buffer, 4u) == PianoFatOk);
    CHECK(memcmp(buffer, "3456", 4u) == 0);
    CHECK(piano_fat_read_file(&vol, &file, 8u, buffer, 5u) == PianoFatRange);
    CHECK(piano_fat_read_file(&vol, &file, 0u, nullptr, 4u) == PianoFatBadArg);
    CHECK(piano_fat_read_file(&vol, nullptr, 0u, buffer, 4u) == PianoFatBadArg);

    PianoFatFile sub = {};
    CHECK(piano_fat_find_path(&vol, "/sub", &sub) == PianoFatOk);
    CHECK((sub.attr & 0x10u) != 0u);
    CHECK(piano_fat_find_path(&vol, "sub/data.bin", &file) == PianoFatOk);
    CHECK(file.size == 4u);
    CHECK(file.first_cluster == 5u);
    CHECK(piano_fat_read_file(&vol, &file, 0u, buffer, 4u) == PianoFatOk);
    CHECK(memcmp(buffer, "ABCD", 4u) == 0);

    CHECK(piano_fat_find_path(&vol, "missing.txt", &file) == PianoFatNotFound);
    CHECK(piano_fat_find_path(&vol, "hello.txt/sub", &file) == PianoFatNotFound);
    CHECK(piano_fat_find_path(&vol, nullptr, &file) == PianoFatBadArg);
    CHECK(piano_fat_find_path(&vol, "", &file) == PianoFatBadArg);

    gListNames.clear();
    CHECK(piano_fat_list_dir(&vol, "/", ListVisitor, nullptr) == PianoFatOk);
    CHECK(gListNames.size() == 2u);
    CHECK(std::find(gListNames.begin(), gListNames.end(), "HELLO.TXT") != gListNames.end());
    CHECK(std::find(gListNames.begin(), gListNames.end(), "SUB") != gListNames.end());
    gListNames.clear();
    CHECK(piano_fat_list_dir(&vol, "sub", ListVisitor, nullptr) == PianoFatOk);
    CHECK(gListNames.size() == 1u);
    CHECK(gListNames[0] == "DATA.BIN");
    CHECK(piano_fat_list_dir(&vol, "hello.txt", ListVisitor, nullptr) == PianoFatNotFound);
    CHECK(piano_fat_list_dir(&vol, "/", nullptr, nullptr) == PianoFatBadArg);

    /* Firmware adapter contract: FAT-backed and in-memory readers. */
    PianoFirmwareReader reader = {};
    PianoFirmwareFatCtx fctx = {};
    pianoFirmwareFatInit(&reader, &fctx, &vol, nullptr);
    UINT32 size = 0u;
    UINT32 outLen = 0u;
    CHAR8 fw[16] = {};
    CHECK(pianoFirmwareSize(&reader, "hello.txt", &size) == PIANO_FW_OK);
    CHECK(size == 10u);
    CHECK(pianoFirmwareRead(&reader, "hello.txt", 2u, fw, 4u, &outLen) == PIANO_FW_OK);
    CHECK(outLen == 4u);
    CHECK(memcmp(fw, "2345", 4u) == 0);
    CHECK(pianoFirmwareRead(&reader, "hello.txt", 10u, fw, 4u, &outLen) == PIANO_FW_OK);
    CHECK(outLen == 0u);
    CHECK(pianoFirmwareRead(&reader, "hello.txt", 11u, fw, 4u, &outLen) == PIANO_FW_ERR_RANGE);
    CHECK(pianoFirmwareSize(&reader, "sub", &size) == PIANO_FW_ERR_ARG);
    CHECK(pianoFirmwareSize(&reader, "missing", &size) == PIANO_FW_ERR_NOT_FOUND);

    static const UINT8 blobA[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
    static const UINT8 blobB[4] = {9u, 8u, 7u, 6u};
    const PianoFirmwareMemEntry entries[] = {
        {"app.mdt", blobA, 8u},
        {"modem.b00", blobB, 4u},
    };
    PianoFirmwareMemCtx mctx = {};
    PianoFirmwareReader mreader = {};
    pianoFirmwareMemInit(&mreader, &mctx, entries, static_cast<UINT32>(ARRAY_SIZE(entries)));
    CHECK(pianoFirmwareSize(&mreader, "APP.MDT", &size) == PIANO_FW_OK);
    CHECK(size == 8u);
    CHECK(pianoFirmwareRead(&mreader, "app.mdt", 5u, fw, 8u, &outLen) == PIANO_FW_OK);
    CHECK(outLen == 3u);
    CHECK(fw[0] == 6 && fw[1] == 7 && fw[2] == 8);
    CHECK(pianoFirmwareRead(&mreader, "app.mdt", 9u, fw, 8u, &outLen) == PIANO_FW_ERR_RANGE);
    CHECK(pianoFirmwareRead(&mreader, "app.mdt", 0u, nullptr, 8u, &outLen) == PIANO_FW_ERR_ARG);
    CHECK(pianoFirmwareSize(&mreader, "missing", &size) == PIANO_FW_ERR_NOT_FOUND);

    CHAR8 seg[32] = {};
    CHECK(pianoFirmwareFormatSegmentPath("modem", 7u, seg, static_cast<UINT32>(sizeof(seg))) != FALSE);
    CHECK(std::strcmp(seg, "modem.b07") == 0);
    CHECK(pianoFirmwareFormatSegmentPath("modem", 100u, seg, static_cast<UINT32>(sizeof(seg))) == FALSE);
    CHECK(pianoFirmwareFormatSegmentPath("modem", 0u, seg, 4u) == FALSE);
    CHECK(pianoFirmwareFormatSegmentPath(nullptr, 0u, seg, static_cast<UINT32>(sizeof(seg))) == FALSE);
}

/* ==========================================================================================
 * BootLog
 * ========================================================================================== */
static void TestBootLog(void)
{
    static BootLog log;
    boot_log_init(&log, 0x123456789ABCDEF0ull);
    CHECK(log.bootId == 0x123456789ABCDEF0ull);
    CHECK(boot_log_capacity() == BOOTLOG_CAPACITY);
    CHECK(boot_log_used(&log) == 0u);
    CHECK(boot_log_total(&log) == 0u);
    CHECK(boot_log_peek(&log, 0u, nullptr, 4u) == 0u);

    CHECK(boot_log_append_str(&log, "hello") == 5u);
    CHECK(boot_log_used(&log) == 5u);
    CHAR8 text[8] = {};
    CHECK(boot_log_peek(&log, 1u, text, 4u) == 4u);
    CHECK(memcmp(text, "ello", 4u) == 0);
    CHECK(boot_log_peek(&log, 4u, text, 4u) == 1u);
    CHECK(text[0] == 'o');
    CHECK(boot_log_peek(&log, 5u, text, 4u) == 0u);
    CHECK(boot_log_append_str(&log, nullptr) == 0u);
    CHECK(boot_log_append(nullptr, text, 1u) == 0u);
    CHECK(boot_log_append(&log, nullptr, 0u) == 0u);

    pianoTimeHostSetFreq(PIANO_TIME_CNTFRQ_HZ);
    pianoTimeHostSetTicks(19200000ull);
    UINT32 seq = boot_log_checkpoint(&log, 0x10u, 42u);
    CHECK(seq == 1u);
    BootLogCheckpoint cp = {};
    CHECK(boot_log_get_checkpoint(&log, 0u, &cp) != FALSE);
    CHECK(cp.seq == 1u);
    CHECK(cp.tag == 0x10u);
    CHECK(cp.value == 42u);
    CHECK(cp.totalAppend == 5u);
    CHECK(cp.ringPos == 5u);
    CHECK(cp.tick == 19200000ull);
    CHECK(boot_log_get_checkpoint(&log, 1u, &cp) != FALSE);
    CHECK(boot_log_get_checkpoint(&log, 2u, &cp) == FALSE);
    CHECK(boot_log_get_checkpoint(&log, 1u, nullptr) == FALSE);
    CHECK(boot_log_get_checkpoint(nullptr, 1u, &cp) == FALSE);

    /* Overflow the ring: the newest BOOTLOG_CAPACITY bytes remain, oldest-first. */
    std::vector<UINT8> big(BOOTLOG_CAPACITY + 100u);
    for (BYTES i = 0u; i < big.size(); ++i) {
        big[i] = static_cast<UINT8>((i * 7u + 3u) & 0xFFu);
    }
    CHECK(boot_log_append(&log, big.data(), static_cast<UINT32>(big.size())) ==
          static_cast<UINT32>(big.size()));
    CHECK(boot_log_used(&log) == BOOTLOG_CAPACITY);
    CHECK(boot_log_total(&log) == 5u + big.size());
    CHECK(boot_log_dropped(&log) == 5u + big.size() - BOOTLOG_CAPACITY);
    std::vector<UINT8> peeked(32u);
    CHECK(boot_log_peek(&log, 0u, peeked.data(), 32u) == 32u);
    const BYTES firstRetained = 100u; /* 5 hello bytes + 100 big bytes were overwritten */
    for (BYTES i = 0u; i < 32u; ++i) {
        if (peeked[i] != big[firstRetained + i]) {
            CHECK(false);
            break;
        }
    }
    /* Cross the physical ring boundary in one peek (logical offset 3987 starts at physical 4092). */
    CHECK(boot_log_peek(&log, 3987u, peeked.data(), 8u) == 8u);
    for (BYTES i = 0u; i < 8u; ++i) {
        if (peeked[i] != big[firstRetained + 3987u + i]) {
            CHECK(false);
            break;
        }
    }

    /* 20 checkpoints in a 16-entry ring: the newest 16 remain. */
    for (UINT32 i = 0u; i < 20u; ++i) {
        (VOID)boot_log_checkpoint(&log, 0x100u + i, i);
    }
    CHECK(log.nextCheckpointSeq == 21u);
    CHECK(boot_log_get_checkpoint(&log, 0u, &cp) != FALSE);
    CHECK(cp.seq == 21u);
    CHECK(cp.tag == 0x100u + 19u);
    CHECK(cp.value == 19u);
    CHECK(boot_log_get_checkpoint(&log, 21u, &cp) != FALSE);
    CHECK(boot_log_get_checkpoint(&log, 6u, &cp) != FALSE);
    CHECK(cp.seq == 6u);
    CHECK(boot_log_get_checkpoint(&log, 5u, &cp) == FALSE);
    CHECK(boot_log_get_checkpoint(&log, 4u, &cp) == FALSE);
    CHECK(boot_log_get_checkpoint(&log, 22u, &cp) == FALSE);

    boot_log_reset(&log);
    CHECK(boot_log_used(&log) == 0u);
    CHECK(boot_log_total(&log) == 0u);
    CHECK(boot_log_dropped(&log) == 0u);
    CHECK(log.bootId == 0x123456789ABCDEF0ull);
    CHECK(boot_log_get_checkpoint(&log, 0u, &cp) == FALSE);
    CHECK(boot_log_checkpoint(nullptr, 0u, 0u) == 0u);
}
/* ==========================================================================================
 * SHA-256 & Firmware verification
 * ========================================================================================== */
static UINT8 HexNibble(CHAR8 c)
{
    if (c >= '0' && c <= '9') {
        return static_cast<UINT8>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<UINT8>(c - 'a' + 10);
    }
    return 0u;
}

static VOID DecodeHex32(const CHAR8 *hex, UINT8 out[PIANO_SHA256_BYTES])
{
    for (UINT32 i = 0u; i < PIANO_SHA256_BYTES; ++i) {
        out[i] = static_cast<UINT8>((HexNibble(hex[i * 2u]) << 4) | HexNibble(hex[i * 2u + 1u]));
    }
}

static void TestSha256AndFirmwareVerify(void)
{
    struct Vector {
        const CHAR8 *msg;
        const CHAR8 *hex;
    };
    static const Vector kVectors[] = {
        { "", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" },
        { "abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
        { "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1" },
    };

    for (UINTN i = 0u; i < ARRAY_SIZE(kVectors); ++i) {
        UINT8 expected[PIANO_SHA256_BYTES] = {};
        UINT8 actual[PIANO_SHA256_BYTES] = {};
        DecodeHex32(kVectors[i].hex, expected);
        const BYTES len = std::strlen(kVectors[i].msg);
        piano_sha256_buffer(kVectors[i].msg, len, actual);
        CHECK(piano_sha256_equals(actual, expected) != FALSE);

        /* Streaming in 7-byte chunks must match one-shot digest. */
        PianoSha256Ctx ctx;
        UINT8 streamDigest[PIANO_SHA256_BYTES] = {};
        piano_sha256_init(&ctx);
        for (BYTES off = 0u; off < len; off += 7u) {
            const BYTES take = (len - off < 7u) ? (len - off) : 7u;
            piano_sha256_update(&ctx, kVectors[i].msg + off, take);
        }
        piano_sha256_final(&ctx, streamDigest);
        CHECK(piano_sha256_equals(streamDigest, expected) != FALSE);

        UINT8 flipped[PIANO_SHA256_BYTES];
        std::memcpy(flipped, expected, sizeof(flipped));
        flipped[31] ^= 0x01u;
        CHECK(piano_sha256_equals(actual, flipped) == FALSE);
    }

    CHECK(piano_sha256_equals(nullptr, nullptr) == FALSE);

    static const CHAR8 kPayload[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const UINT32 payloadLen = static_cast<UINT32>(sizeof(kPayload) - 1u);
    static const PianoFirmwareMemEntry kBlobs[] = {
        { "gen80000_zap.mbn", reinterpret_cast<const UINT8 *>(kPayload), payloadLen },
    };
    PianoFirmwareMemCtx memCtx = {};
    PianoFirmwareReader reader = {};
    pianoFirmwareMemInit(&reader, &memCtx, kBlobs, static_cast<UINT32>(ARRAY_SIZE(kBlobs)));
    UINT8 good[PIANO_SHA256_BYTES] = {};
    UINT8 bad[PIANO_SHA256_BYTES] = {};
    UINT8 chunk[13] = {};
    DecodeHex32(kVectors[2].hex, good);
    std::memcpy(bad, good, sizeof(bad));
    bad[0] ^= 0x80u;

    CHECK(pianoFirmwareVerifySha256(&reader, "gen80000_zap.mbn", good, chunk, sizeof(chunk)) == PIANO_FW_OK);
    CHECK(pianoFirmwareVerifySha256(&reader, "gen80000_zap.mbn", bad, chunk, sizeof(chunk)) == PIANO_FW_ERR_HASH);
    CHECK(pianoFirmwareVerifySha256(&reader, "missing.mbn", good, chunk, sizeof(chunk)) == PIANO_FW_ERR_NOT_FOUND);
    CHECK(pianoFirmwareVerifySha256(nullptr, "gen80000_zap.mbn", good, chunk, sizeof(chunk)) == PIANO_FW_ERR_ARG);
    CHECK(pianoFirmwareVerifySha256(&reader, "gen80000_zap.mbn", good, nullptr, 13u) == PIANO_FW_ERR_ARG);
    CHECK(pianoFirmwareVerifySha256(&reader, "gen80000_zap.mbn", good, chunk, 0u) == PIANO_FW_ERR_ARG);
}

/* ==========================================================================================
 * Plan C+ HwMonitor
 * ========================================================================================== */
static void TestHwMonitor(void)
{
    hw_mon_reset_for_test();
    hw_mon_set_platform_identity("piano", "SM8750", "Oryon 6E+2P", 8u);
    const HwMonIdentity *id = hw_mon_get_identity();
    CHECK(id != nullptr);
    CHECK(std::strcmp(id->board, "piano") == 0);
    CHECK(std::strcmp(id->soc, "SM8750") == 0);
    CHECK(std::strcmp(id->cpuModel, "Oryon 6E+2P") == 0);
    CHECK(id->cpuCount == 8u);

    HwMonSlot slot = {};
    CHECK(hw_mon_read("temp.gpu_mc", &slot) == FALSE);
    CHECK(hw_mon_publish("temp.gpu_mc", 45200, HWMON_UNIT_MILLI_C, 12345u) != FALSE);
    CHECK(hw_mon_read("temp.gpu_mc", &slot) != FALSE);
    CHECK(slot.valid != FALSE);
    CHECK(slot.value == 45200);
    CHECK(slot.unit == HWMON_UNIT_MILLI_C);
    CHECK(slot.updatedContinuousUs == 12345u);

    CHECK(hw_mon_publish("temp.gpu_mc", -1250, HWMON_UNIT_MILLI_C, 20000u) != FALSE);
    CHECK(hw_mon_read("temp.gpu_mc", &slot) != FALSE);
    CHECK(slot.value == -1250);
    CHECK(slot.updatedContinuousUs == 20000u);

    CHECK(hw_mon_withdraw("temp.gpu_mc") != FALSE);
    CHECK(hw_mon_read("temp.gpu_mc", &slot) == FALSE);
    CHECK(hw_mon_publish("temp.gpu_mc", 50000, HWMON_UNIT_MILLI_C, 30000u) != FALSE);
    CHECK(hw_mon_read("temp.gpu_mc", &slot) != FALSE);
    CHECK(slot.value == 50000);

    /* Format full output and small-buffer overflow detection. */
    CHAR8 buf[256];
    BOOL ovf = FALSE;
    CHECK(hw_mon_format_kv(buf, sizeof(buf), &ovf) > 0u);
    CHECK(ovf == FALSE);
    CHECK(std::strstr(buf, "temp.gpu_mc=50000\n") != nullptr);
    CHAR8 tiny[8];
    (VOID)hw_mon_format_kv(tiny, sizeof(tiny), &ovf);
    CHECK(ovf != FALSE);

    /* Direct hw_mon_handle_command + DebugConsole routing. */
    Capture cap;
    CHECK(hw_mon_handle_command("hwmon.help", CaptureOut, &cap) != FALSE);
    CHECK(cap.text.find("hwmon.status") != std::string::npos);
    cap.text.clear();
    CHECK(hw_mon_handle_command("hwmon.status", CaptureOut, &cap) != FALSE);
    CHECK(cap.text.find("board=piano") != std::string::npos);
    CHECK(cap.text.find("soc=SM8750") != std::string::npos);
    CHECK(cap.text.find("active=1") != std::string::npos);
    cap.text.clear();
    CHECK(hw_mon_handle_command("hwmon.dump", CaptureOut, &cap) != FALSE);
    CHECK(cap.text.find("temp.gpu_mc=50000\n") != std::string::npos);
    CHECK(hw_mon_handle_command("hwmon.unknown", CaptureOut, &cap) == FALSE);

    cap.text.clear();
    CHECK(DebugConsole::HandleCommand("hwmon.help", CaptureOut, &cap));
    CHECK(cap.text.find("hwmon.dump") != std::string::npos);
    cap.text.clear();
    CHECK(DebugConsole::HandleCommand("hwmon.status", CaptureOut, &cap));
    CHECK(cap.text.find("active=1") != std::string::npos);
    cap.text.clear();
    CHECK(DebugConsole::HandleCommand("hwmon.dump", CaptureOut, &cap));
    CHECK(cap.text.find("temp.gpu_mc=50000\n") != std::string::npos);

    /* Fill all 32 slots: 33rd unique key fails, updating an existing key succeeds. */
    hw_mon_reset_for_test();
    for (UINT32 i = 0u; i < HWMON_MAX_SLOTS; ++i) {
        CHAR8 key[16];
        std::snprintf(key, sizeof(key), "k%u", static_cast<unsigned>(i));
        CHECK(hw_mon_publish(key, static_cast<INT64>(i), HWMON_UNIT_RAW, i) != FALSE);
    }
    CHECK(hw_mon_publish("overflow_key", 999, HWMON_UNIT_RAW, 99u) == FALSE);
    CHECK(hw_mon_publish("k0", 777, HWMON_UNIT_RAW, 100u) != FALSE);
    CHECK(hw_mon_read("k0", &slot) != FALSE && slot.value == 777);
}

/* ==========================================================================================
 * PrevLog (SHPREV01)
 * ========================================================================================== */
static void TestPrevLog(void)
{
    CHECK(piano_prev_log_crc32("123456789", 9u) == 0xCBF43926u);

    static BootLog log;
    boot_log_init(&log, 0xCAFEBABE12345678ull);
    CHECK(boot_log_append_str(&log, "piano-boot-ok\n") == 14u);
    CHECK(boot_log_checkpoint(&log, 0x10u, 11u) == 1u);
    CHECK(boot_log_checkpoint(&log, 0x20u, 22u) == 2u);

    static UINT8 packed[BOOTLOG_CAPACITY + 1024u];
    UINT32 packedLen = 0u;
    CHECK(piano_prev_log_pack(&log, packed, 16u, &packedLen) == FALSE);
    CHECK(piano_prev_log_pack(&log, packed, static_cast<UINT32>(sizeof(packed)), &packedLen) != FALSE);
    CHECK(packedLen > sizeof(PianoPrevLogHeader));

    PianoPrevLogHeader hdr = {};
    CHECK(piano_prev_log_validate(packed, packedLen, &hdr) != FALSE);
    CHECK(std::memcmp(hdr.magic, "SHPREV01", PIANO_PREV_LOG_MAGIC_LEN) == 0);
    CHECK(hdr.version == PIANO_PREV_LOG_VERSION);
    CHECK(hdr.bootId == 0xCAFEBABE12345678ull);
    CHECK(hdr.checkpointCount == 2u);
    CHECK(hdr.logBytes == 14u);
    CHECK(hdr.dropped == 0u);

    /* Reject truncated length, bad magic, bad version, and CRC mismatch. */
    CHECK(piano_prev_log_validate(packed, packedLen - 1u, &hdr) == FALSE);

    UINT8 badMagic[sizeof(packed)];
    std::memcpy(badMagic, packed, packedLen);
    badMagic[0] = 'X';
    CHECK(piano_prev_log_validate(badMagic, packedLen, &hdr) == FALSE);

    UINT8 badVer[sizeof(packed)];
    std::memcpy(badVer, packed, packedLen);
    PianoPrevLogHeader verHdr;
    std::memcpy(&verHdr, badVer, sizeof(verHdr));
    verHdr.version = 99u;
    std::memcpy(badVer, &verHdr, sizeof(verHdr));
    CHECK(piano_prev_log_validate(badVer, packedLen, &hdr) == FALSE);

    UINT8 badPayload[sizeof(packed)];
    std::memcpy(badPayload, packed, packedLen);
    badPayload[packedLen - 1u] ^= 0x01u;
    CHECK(piano_prev_log_validate(badPayload, packedLen, &hdr) == FALSE);
}

int main(void)
{
    TestMmio();
    TestTime();
    TestDebugUtil();
    TestSwitchFoundationTags();
    TestDebugTrace();
    TestCmdRegistry();
    TestInitTable();
    TestFatFs();
    TestBootLog();
    TestSha256AndFirmwareVerify();
    TestHwMonitor();
    TestPrevLog();

    if (gFailures != 0) {
        std::fprintf(stderr, "common_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    std::printf("common_test: PASS: %d checks\n", gChecks);
    return 0;
}
