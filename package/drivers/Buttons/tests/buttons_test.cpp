/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* buttons_test.cpp — host ASan/UBSan tests for ButtonsProtocol.h, ButtonsDriver.cpp,
 * and ButtonsHwAdapter.cpp (with real QcomSpmiV7 + QcomBusArbiter).
 *
 * Zero heap leaks, zero static constructors, zero IOKit.
 */
#include "types.h"
#include "ButtonsDriver.h"
#include "ButtonsProtocol.h"
#include "ButtonsHwAdapter.h"
#include "BootArgsContract.h"

#include <cstdio>
#include <cstring>

using namespace piano_buttons;

static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++gChecks;                                                             \
        if (!(cond)) {                                                         \
            ++gFailures;                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                      \
    } while (0)

/* ---- static .bss MMIO windows (avoid large stack frames) ------------------------------- */
static UINT32 gCoreMem[QCOM_SPMI_CORE_BYTES / 4u];
static UINT32 gCnfgMem[QCOM_SPMI_CNFG_BYTES / 4u];
static UINT32 gObsrvrMem[QCOM_SPMI_OBS_BYTES / 4u];
static UINT32 gIntrMem[QCOM_SPMI_INTR_BYTES / 4u];

/* ---- fake SPMI0 arbiter v7 model ------------------------------------------------------- */
struct FakeSpmiArb {
    static constexpr UINT32 kMaxApids = 256u;
    static constexpr UINT32 kPonApidOther = 4u;
    static constexpr UINT32 kPonApidEe0 = 9u;
    static constexpr UINT32 kGpioApidEe0 = 200u;

    UINT32 core[QCOM_SPMI_CORE_BYTES / 4u];
    UINT32 cnfg[QCOM_SPMI_CNFG_BYTES / 4u];
    UINT32 obsv[kMaxApids * (QCOM_SPMI_OBS_STRIDE / 4u)];
    UINT16 apidPpid[kMaxApids];
    UINT8  regs[512u * 256u]; /* indexed by (ppid << 8) | reg */

    UINT32 failStatus;
    UINT32 glitchCount;
    UINT8  glitchValue;
    UINT32 readAttempt;
    BOOL   alternating;
    BOOL   hang;
    UINT32 commands;
    UINT32 nonReadCommands;
    UINT32 badWindowWrites;
    UINT32 badBusCalls;
    UINT32 delays;
    UINT64 fakeTicks;

    VOID reset()
    {
        std::memset(this, 0, sizeof(*this));
        core[0] = 0x70010000u;
        core[1] = 0x80000000u | 256u;
        place(kPonApidOther, kPonPpid, 3u);
        place(kPonApidEe0, kPonPpid, 0u);
        place(kGpioApidEe0, kVolUpGpioPpid, 0u);

        setReg(kPonPpid, kRegType, kPonTypeExpected);
        setReg(kPonPpid, kRegSubtype, kPonSubtypeGen3Hlos);
        setReg(kPonPpid, kRegIntRtSts, 0x00u);

        setReg(kVolUpGpioPpid, kRegType, kGpioTypeExpected);
        setReg(kVolUpGpioPpid, kRegSubtype, 0x10u);
        setReg(kVolUpGpioPpid, kRegIntRtSts, kGpioBitLevel); /* idle high */
        setReg(kVolUpGpioPpid, kRegGpioModeCtl, 0x00u);
        setReg(kVolUpGpioPpid, kRegGpioEnCtl, kGpioEnMasterBit);
    }

    VOID place(UINT32 apid, UINT16 ppid, UINT32 owner)
    {
        core[(QCOM_SPMI_APID_MAP_OFF / 4u) + apid] = (1u << 31) | ((UINT32)ppid << 8);
        cnfg[apid] = owner;
        apidPpid[apid] = ppid;
    }

    VOID setReg(UINT16 ppid, UINT8 reg, UINT8 value)
    {
        regs[((UINT32)ppid << 8) | reg] = value;
    }

    static UINT32 rd32(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
    {
        FakeSpmiArb *self = static_cast<FakeSpmiArb *>(ctx);
        if (bus != 0u) {
            self->badBusCalls++;
            return 0u;
        }
        if ((offset & 3u) != 0u) {
            return 0u;
        }
        if (window == QCOM_SPMI_WIN_CORE && offset < sizeof(self->core)) {
            return self->core[offset >> 2];
        }
        if (window == QCOM_SPMI_WIN_CNFG && offset < sizeof(self->cnfg)) {
            return self->cnfg[offset >> 2];
        }
        if (window == QCOM_SPMI_WIN_OBSRVR && offset < sizeof(self->obsv)) {
            return self->obsv[offset >> 2];
        }
        return 0u;
    }

    static VOID wr32(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset, UINT32 value)
    {
        FakeSpmiArb *self = static_cast<FakeSpmiArb *>(ctx);
        if (bus != 0u) {
            self->badBusCalls++;
            return;
        }
        if (window != QCOM_SPMI_WIN_OBSRVR ||
            (offset % QCOM_SPMI_OBS_STRIDE) != QCOM_SPMI_OBS_CMD ||
            offset >= sizeof(self->obsv)) {
            self->badWindowWrites++;
            return;
        }
        const UINT32 opcode = value >> QCOM_SPMI_CMD_OPCODE_SHIFT;
        if (opcode != QCOM_SPMI_OP_EXT_READL) {
            self->nonReadCommands++;
            return;
        }
        self->commands++;
        const UINT32 apid = offset / QCOM_SPMI_OBS_STRIDE;
        const UINT8 reg = (UINT8)((value >> QCOM_SPMI_CMD_ADDR_SHIFT) & 0xFFu);
        const UINT32 idx = offset >> 2;
        if (self->hang != FALSE) {
            self->obsv[idx + (QCOM_SPMI_OBS_STATUS >> 2)] = 0u;
            return;
        }
        UINT8 byteVal = self->regs[((UINT32)self->apidPpid[apid] << 8) | reg];
        if (self->alternating != FALSE) {
            byteVal = ((self->readAttempt & 1u) == 0u) ? 0x00u : 0x80u;
        } else if (self->readAttempt < self->glitchCount) {
            byteVal = self->glitchValue;
        }
        self->readAttempt++;
        self->obsv[idx + (QCOM_SPMI_OBS_STATUS >> 2)] =
            QCOM_SPMI_STATUS_DONE | self->failStatus;
        self->obsv[idx + (QCOM_SPMI_OBS_RDATA0 >> 2)] = byteVal;
    }

    static VOID delayUs(VOID *ctx, UINT32 us)
    {
        FakeSpmiArb *self = static_cast<FakeSpmiArb *>(ctx);
        self->delays++;
        self->fakeTicks += archTimerUsToTicks((UINT64)us, ARCH_TIMER_CNTFRQ_HZ);
    }

    static UINT64 nowTicks(VOID *ctx)
    {
        FakeSpmiArb *self = static_cast<FakeSpmiArb *>(ctx);
        return self->fakeTicks;
    }

    QcomSpmiIo io()
    {
        QcomSpmiIo out = {};
        out.ctx = this;
        out.rd32 = &FakeSpmiArb::rd32;
        out.wr32 = &FakeSpmiArb::wr32;
        out.udelay = &FakeSpmiArb::delayUs;
        return out;
    }
};

/* ---- simple mock ButtonsBusOps for pure controller / stage tests ----------------------- */
struct MockButtonsBus {
    UINT32 probeCalls;
    UINT32 findCalls;
    UINT32 readCalls;
    UINT32 arbiterVersion;
    UINT32 arbiterCount;
    BOOL   arbiterOk;
    BOOL   arbiterV7;
    BOOL   ponFound;
    BOOL   gpioFound;
    UINT8  ponType;
    UINT8  ponSubtype;
    UINT8  ponRt;
    UINT8  gpioType;
    UINT8  gpioSubtype;
    UINT8  gpioRt;
    UINT8  gpioMode;
    UINT8  gpioEnable;
    BOOL   failPonRt;
    BOOL   failGpioRt;

    VOID reset()
    {
        std::memset(this, 0, sizeof(*this));
        arbiterVersion = 0x70010000u;
        arbiterCount = 300u;
        arbiterOk = TRUE;
        arbiterV7 = TRUE;
        ponFound = TRUE;
        gpioFound = TRUE;
        ponType = kPonTypeExpected;
        ponSubtype = kPonSubtypeGen3Hlos;
        ponRt = 0x00u;
        gpioType = kGpioTypeExpected;
        gpioSubtype = 0x10u;
        gpioRt = kGpioBitLevel;
        gpioMode = 0x00u;
        gpioEnable = kGpioEnMasterBit;
    }

    static BOOL probeArbiter(VOID *ctx, UINT32 *outVersion, UINT32 *outCount, BOOL *outV7)
    {
        MockButtonsBus *self = static_cast<MockButtonsBus *>(ctx);
        self->probeCalls++;
        if (outVersion != 0) {
            *outVersion = self->arbiterVersion;
        }
        if (outCount != 0) {
            *outCount = self->arbiterCount;
        }
        if (outV7 != 0) {
            *outV7 = self->arbiterV7;
        }
        return self->arbiterOk;
    }

    static BOOL findPpid(VOID *ctx, UINT16 ppid, UINT32 *outApid, UINT32 *outOwner)
    {
        MockButtonsBus *self = static_cast<MockButtonsBus *>(ctx);
        self->findCalls++;
        if (ppid == kPonPpid) {
            if (self->ponFound == FALSE) {
                return FALSE;
            }
            if (outApid != 0) {
                *outApid = 9u;
            }
            if (outOwner != 0) {
                *outOwner = 0u;
            }
            return TRUE;
        }
        if (ppid == kVolUpGpioPpid) {
            if (self->gpioFound == FALSE) {
                return FALSE;
            }
            if (outApid != 0) {
                *outApid = 200u;
            }
            if (outOwner != 0) {
                *outOwner = 0u;
            }
            return TRUE;
        }
        return FALSE;
    }

    static BOOL readReg(VOID *ctx, UINT16 ppid, UINT8 reg, UINT8 *outVal)
    {
        MockButtonsBus *self = static_cast<MockButtonsBus *>(ctx);
        self->readCalls++;
        if (ppid == kPonPpid) {
            switch (reg) {
            case kRegType:     *outVal = self->ponType; return TRUE;
            case kRegSubtype:  *outVal = self->ponSubtype; return TRUE;
            case kRegIntRtSts:
                if (self->failPonRt != FALSE) {
                    return FALSE;
                }
                *outVal = self->ponRt;
                return TRUE;
            default: return FALSE;
            }
        }
        if (ppid == kVolUpGpioPpid) {
            switch (reg) {
            case kRegType:        *outVal = self->gpioType; return TRUE;
            case kRegSubtype:     *outVal = self->gpioSubtype; return TRUE;
            case kRegIntRtSts:
                if (self->failGpioRt != FALSE) {
                    return FALSE;
                }
                *outVal = self->gpioRt;
                return TRUE;
            case kRegGpioModeCtl: *outVal = self->gpioMode; return TRUE;
            case kRegGpioEnCtl:   *outVal = self->gpioEnable; return TRUE;
            default: return FALSE;
            }
        }
        return FALSE;
    }

    ButtonsBusOps ops()
    {
        ButtonsBusOps out = {};
        out.ctx = this;
        out.probeArbiter = &MockButtonsBus::probeArbiter;
        out.findPpid = &MockButtonsBus::findPpid;
        out.readReg = &MockButtonsBus::readReg;
        return out;
    }
};

static FakeSpmiArb gFakeArb;
static MockButtonsBus gMockBus;
static QcomBusArbiter gTestArbiter;

/* ---- 1. Key decoder -------------------------------------------------------------------- */
static VOID testDecodeKeys(VOID)
{
    CHECK(decodeKeys(0x00u, 0x01u) == 0u);
    CHECK(decodeKeys(0x80u, 0x01u) == PIANO_BTN_POWER);
    CHECK(decodeKeys(0x40u, 0x01u) == PIANO_BTN_VOLUME_DOWN); /* RESIN is Vol- on piano */
    CHECK(decodeKeys(0x00u, 0x00u) == PIANO_BTN_VOLUME_UP);   /* GPIO6 active low */
    CHECK(decodeKeys(0xC0u, 0x01u) == (PIANO_BTN_POWER | PIANO_BTN_VOLUME_DOWN));
    CHECK(decodeKeys(0x80u, 0x00u) == (PIANO_BTN_POWER | PIANO_BTN_VOLUME_UP));
    CHECK(decodeKeys(0x40u, 0x00u) == (PIANO_BTN_VOLUME_DOWN | PIANO_BTN_VOLUME_UP));
    CHECK(decodeKeys(0xFFu, 0xFEu) == PIANO_BTN_ALL_MASK);
    CHECK(decodeKeys(0x3Fu, 0xFFu) == 0u);
    CHECK(std::strcmp(keyName(PIANO_BTN_POWER), "power") == 0);
    CHECK(std::strcmp(keyName(PIANO_BTN_VOLUME_UP), "vol+") == 0);
    CHECK(std::strcmp(keyName(PIANO_BTN_VOLUME_DOWN), "vol-") == 0);
    CHECK(std::strcmp(keyName(0x80u), "?") == 0);
}

/* ---- 2. HID 1.11 Consumer Control descriptor walk & codec ------------------------------ */
static VOID testHidDescriptorAndCodec(VOID)
{
    struct BitField {
        UINT32 page;
        UINT32 usage;
        BOOL   constant;
    };
    BitField bits[16] = {};
    UINT32 bitCount = 0u;
    UINT32 usages[8] = {};
    UINT32 usageCount = 0u;
    UINT32 page = 0u;
    UINT32 reportSize = 0u;
    UINT32 reportCount = 0u;
    UINT32 depth = 0u;
    UINT32 appPage = 0u;
    UINT32 appUsage = 0u;
    UINT32 descLen = 0u;
    const UINT8 *desc = piano_buttons_hid_descriptor(&descLen);

    CHECK(desc == kButtonsHidDescriptor);
    CHECK(descLen == PIANO_BUTTONS_HID_DESC_BYTES);
    CHECK(descLen == 27u);

    UINT32 pos = 0u;
    while (pos < descLen) {
        const UINT8 prefix = desc[pos++];
        const UINT32 n = ((prefix & 3u) == 3u) ? 4u : (UINT32)(prefix & 3u);
        CHECK(pos + n <= descLen);
        UINT32 val = 0u;
        for (UINT32 i = 0u; i < n; ++i) {
            val |= (UINT32)desc[pos + i] << (8u * i);
        }
        pos += n;
        switch (prefix & 0xFCu) {
        case 0x04u: page = val; break;
        case 0x74u: reportSize = val; break;
        case 0x94u: reportCount = val; break;
        case 0x08u:
            CHECK(usageCount < 8u);
            usages[usageCount++] = val;
            break;
        case 0xA0u:
            if (depth == 0u) {
                appPage = page;
                appUsage = (usageCount > 0u) ? usages[0] : 0u;
                CHECK(val == 1u); /* Application collection */
            }
            depth++;
            usageCount = 0u;
            break;
        case 0xC0u:
            CHECK(depth > 0u);
            depth--;
            break;
        case 0x80u:
            for (UINT32 i = 0u; i < reportSize * reportCount; ++i) {
                CHECK(bitCount < 16u);
                const BOOL isConst = ((val & 1u) != 0u) ? TRUE : FALSE;
                const UINT32 u =
                    (isConst != FALSE || usageCount == 0u)
                        ? 0u
                        : usages[(i < usageCount) ? i : (usageCount - 1u)];
                bits[bitCount].page = page;
                bits[bitCount].usage = u;
                bits[bitCount].constant = isConst;
                bitCount++;
            }
            usageCount = 0u;
            break;
        case 0x14u:
            CHECK(val == 0u); /* Logical Min 0 */
            break;
        case 0x24u:
            CHECK(val == 1u); /* Logical Max 1 */
            break;
        default:
            CHECK(false);
            break;
        }
    }

    CHECK(depth == 0u);
    CHECK(appPage == 0x0Cu && appUsage == 0x01u);
    CHECK(bitCount == 8u * PIANO_BUTTONS_HID_REPORT_BYTES);
    CHECK(bits[0].constant == FALSE && bits[0].page == 0x0Cu && bits[0].usage == 0x30u);
    CHECK(bits[1].constant == FALSE && bits[1].page == 0x0Cu && bits[1].usage == 0xE9u);
    CHECK(bits[2].constant == FALSE && bits[2].page == 0x0Cu && bits[2].usage == 0xEAu);
    for (UINT32 i = 3u; i < 8u; ++i) {
        CHECK(bits[i].constant == TRUE);
    }

    UINT8 rep[PIANO_BUTTONS_HID_REPORT_BYTES] = { 0xFFu };
    encodeHidReport(0xFFu, rep);
    CHECK(rep[0] == PIANO_BTN_ALL_MASK);
    CHECK(decodeHidReport(rep) == PIANO_BTN_ALL_MASK);
    encodeHidReport(PIANO_BTN_POWER | PIANO_BTN_VOLUME_DOWN, rep);
    CHECK(rep[0] == 0x05u);
    CHECK(decodeHidReport(rep) == (PIANO_BTN_POWER | PIANO_BTN_VOLUME_DOWN));
    encodeHidReport(0x00u, 0);
    CHECK(decodeHidReport(0) == 0u);
}

/* ---- 3. Debounce, first-release arming, chording, bus-fault release -------------------- */
static VOID testDebounce(VOID)
{
    /* Bounce rejection and exact 32 ms press/release threshold. */
    {
        Debounce d = {};
        CHECK(d.update(TRUE, 0u, 0u) == 0u);
        CHECK(d.busy() == TRUE); /* not settled yet */
        CHECK(d.update(TRUE, 0u, 31u) == 0u);
        CHECK(d.busy() == TRUE);
        CHECK(d.update(TRUE, 0u, 32u) == 0u);
        CHECK(d.busy() == FALSE);
        CHECK(d.armedMask() == PIANO_BTN_ALL_MASK);

        /* 20 ms bounce does not register. */
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 100u) == 0u);
        CHECK(d.busy() == TRUE);
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 120u) == 0u);
        CHECK(d.update(TRUE, 0u, 121u) == 0u);
        CHECK(d.update(TRUE, 0u, 160u) == 0u);
        CHECK(d.busy() == FALSE);

        /* Real press registers at exactly +32 ms. */
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_DOWN, 200u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_DOWN, 231u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_DOWN, 232u) == PIANO_BTN_VOLUME_DOWN);
        CHECK(d.stableMask() == PIANO_BTN_VOLUME_DOWN);
        CHECK(d.busy() == TRUE);

        /* Release registers at exactly +32 ms. */
        CHECK(d.update(TRUE, 0u, 300u) == PIANO_BTN_VOLUME_DOWN);
        CHECK(d.update(TRUE, 0u, 331u) == PIANO_BTN_VOLUME_DOWN);
        CHECK(d.update(TRUE, 0u, 332u) == 0u);
        CHECK(d.busy() == FALSE);
    }

    /* First-release arming: held at boot suppressed until released once. */
    {
        Debounce d = {};
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 0u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 32u) == 0u);
        CHECK(d.stableMask() == PIANO_BTN_POWER);
        CHECK((d.armedMask() & PIANO_BTN_POWER) == 0u);
        CHECK((d.armedMask() & PIANO_BTN_VOLUME_UP) != 0u);
        CHECK((d.armedMask() & PIANO_BTN_VOLUME_DOWN) != 0u);
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 500u) == 0u);

        /* Release arms Power; next press reports it. */
        CHECK(d.update(TRUE, 0u, 600u) == 0u);
        CHECK(d.update(TRUE, 0u, 632u) == 0u);
        CHECK(d.armedMask() == PIANO_BTN_ALL_MASK);
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 700u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 732u) == PIANO_BTN_POWER);
    }

    /* Independent chording: Vol+ held at boot does not block Power press/release. */
    {
        Debounce d = {};
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP, 0u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP, 32u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP | PIANO_BTN_POWER, 50u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP | PIANO_BTN_POWER, 82u) == PIANO_BTN_POWER);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP, 100u) == PIANO_BTN_POWER);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP, 132u) == 0u);
    }

    /* Bus-fault release: < 32 ms keeps key held; >= 32 ms releases stuck key. */
    {
        Debounce d = {};
        CHECK(d.update(TRUE, 0u, 0u) == 0u);
        CHECK(d.update(TRUE, 0u, 32u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 100u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 132u) == PIANO_BTN_POWER);

        /* Transient fault of 20 ms does not drop Power. */
        CHECK(d.update(FALSE, PIANO_BTN_POWER, 200u) == PIANO_BTN_POWER);
        CHECK(d.update(FALSE, PIANO_BTN_POWER, 220u) == PIANO_BTN_POWER);
        CHECK(d.update(TRUE, PIANO_BTN_POWER, 225u) == PIANO_BTN_POWER);

        /* Sustained fault of 32 ms releases Power cleanly. */
        CHECK(d.update(FALSE, PIANO_BTN_POWER, 300u) == PIANO_BTN_POWER);
        CHECK(d.update(FALSE, PIANO_BTN_POWER, 331u) == PIANO_BTN_POWER);
        CHECK(d.update(FALSE, PIANO_BTN_POWER, 332u) == 0u);
    }

    /* Backwards timestamp restarts candidate timer without underflow. */
    {
        Debounce d = {};
        CHECK(d.update(TRUE, 0u, 100u) == 0u);
        CHECK(d.update(TRUE, 0u, 132u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP, 500u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP, 400u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP, 431u) == 0u);
        CHECK(d.update(TRUE, PIANO_BTN_VOLUME_UP, 432u) == PIANO_BTN_VOLUME_UP);
    }
}

/* ---- 4. Adaptive poll scheduler -------------------------------------------------------- */
static VOID testPollScheduler(VOID)
{
    PollScheduler s = {};

    CHECK(s.idleMs() == 40u);
    CHECK(PollScheduler::clampIdleMs(0u) == 10u);
    CHECK(PollScheduler::clampIdleMs(9u) == 10u);
    CHECK(PollScheduler::clampIdleMs(10u) == 10u);
    CHECK(PollScheduler::clampIdleMs(40u) == 40u);
    CHECK(PollScheduler::clampIdleMs(200u) == 200u);
    CHECK(PollScheduler::clampIdleMs(999u) == 200u);

    s.configure(80u);
    CHECK(s.idleMs() == 80u);
    CHECK(s.adaptive() == TRUE);
    CHECK(s.isFast(0u) == FALSE);
    CHECK(s.nextPollMs(FALSE, 0u) == 80u);
    CHECK(s.nextPollMs(TRUE, 100u) == 10u);
    CHECK(s.isFast(100u) == TRUE);
    CHECK(s.nextPollMs(FALSE, 1099u) == 10u);  /* elapsed 999 < 1000 */
    CHECK(s.nextPollMs(FALSE, 1100u) == 80u);  /* elapsed 1000 -> idle */
    CHECK(s.isFast(1100u) == FALSE);

    /* Non-adaptive idle = 10 ms stays 10 ms always. */
    s.configure(10u);
    CHECK(s.adaptive() == FALSE);
    CHECK(s.nextPollMs(FALSE, 0u) == 10u);
    CHECK(s.nextPollMs(TRUE, 50u) == 10u);
    CHECK(s.nextPollMs(FALSE, 5000u) == 10u);
}

/* ---- 5. Stage ladder 0..3 & C ABI ------------------------------------------------------ */
static VOID testStageLadder(VOID)
{
    ButtonsSurvey survey = {};
    ButtonsPollResult res = {};
    UINT8 rep[PIANO_BUTTONS_HID_REPORT_BYTES] = { 0xAAu };
    UINT32 repLen = 99u;

    /* Stage 0: INERT, zero bus calls. */
    gMockBus.reset();
    const ButtonsBusOps ops = gMockBus.ops();
    bootArgsStoreReset();
    piano_buttons_bind_ops(&ops);
    CHECK(piano_buttons_init() == TRUE);
    CHECK(piano_buttons_stage() == DRV_STAGE_INERT);
    CHECK(piano_buttons_idle_ms() == 40u);
    CHECK(gMockBus.probeCalls == 0u && gMockBus.findCalls == 0u && gMockBus.readCalls == 0u);
    CHECK(piano_buttons_get_survey(&survey) == FALSE);
    CHECK(piano_buttons_poll(0u, &res) == FALSE);
    CHECK(piano_buttons_latest_hid_report(rep, &repLen) == FALSE && repLen == 0u);

    /* Stage 1: SURVEY reads all 8 registers, refuses polling. */
    gMockBus.reset();
    gMockBus.ponRt = 0x80u;
    gMockBus.gpioRt = 0x00u;
    CHECK(bootArgsStoreInit("piano-buttons=1", "") == TRUE);
    CHECK(piano_buttons_init() == TRUE);
    CHECK(piano_buttons_stage() == DRV_STAGE_SURVEY);
    CHECK(gMockBus.probeCalls == 1u && gMockBus.findCalls == 2u && gMockBus.readCalls == 8u);
    CHECK(piano_buttons_survey_valid() == TRUE);
    CHECK(piano_buttons_get_survey(&survey) == TRUE);
    CHECK(survey.readMask == PIANO_BTN_SURVEY_ALL_REGS);
    CHECK(survey.ponType == kPonTypeExpected && survey.ponSubtype == kPonSubtypeGen3Hlos);
    CHECK(survey.gpioType == kGpioTypeExpected && survey.gpioMode == 0x00u);
    CHECK(survey.gpioEnable == kGpioEnMasterBit);
    CHECK(survey.ponApid == 9u && survey.gpioApid == 200u);
    CHECK(survey.initialRawKeys == (PIANO_BTN_POWER | PIANO_BTN_VOLUME_UP));
    CHECK(piano_buttons_poll(0u, &res) == FALSE);

    /* Stage 1 with missing PPID still returns TRUE, survey_valid is FALSE. */
    gMockBus.reset();
    gMockBus.gpioFound = FALSE;
    CHECK(piano_buttons_init() == TRUE);
    CHECK(piano_buttons_stage() == DRV_STAGE_SURVEY);
    CHECK(piano_buttons_survey_valid() == FALSE);

    /* Stage 2: INIT validates survey, refuses polling; rejects bad arbiter / missing PPID / bad RT_STS. */
    gMockBus.reset();
    CHECK(bootArgsStoreInit("piano-buttons=2", "") == TRUE);
    CHECK(piano_buttons_init() == TRUE);
    CHECK(piano_buttons_stage() == DRV_STAGE_INIT);
    CHECK(piano_buttons_survey_valid() == TRUE);
    CHECK(piano_buttons_poll(0u, &res) == FALSE);

    gMockBus.reset();
    gMockBus.arbiterV7 = FALSE;
    CHECK(piano_buttons_init() == FALSE);
    CHECK(piano_buttons_stage() == DRV_STAGE_INERT);
    CHECK(piano_buttons_get_survey(&survey) == TRUE && survey.valid == FALSE);
    CHECK(gMockBus.readCalls == 0u);

    gMockBus.reset();
    gMockBus.failPonRt = TRUE;
    CHECK(piano_buttons_init() == FALSE);
    CHECK(piano_buttons_stage() == DRV_STAGE_INERT);
    CHECK(piano_buttons_survey_valid() == FALSE);

    gMockBus.reset();
    gMockBus.failGpioRt = TRUE;
    CHECK(piano_buttons_init() == FALSE);
    CHECK(piano_buttons_stage() == DRV_STAGE_INERT);

    /* Stage 3: boot-arg idle validation (10..200, invalid -> 40 default). */
    gMockBus.reset();
    CHECK(bootArgsStoreInit("piano-buttons=3 piano-buttons-idle=9", "") == TRUE);
    CHECK(piano_buttons_init() == TRUE && piano_buttons_idle_ms() == 40u);
    CHECK(bootArgsStoreInit("piano-buttons=3 piano-buttons-idle=201", "") == TRUE);
    CHECK(piano_buttons_init() == TRUE && piano_buttons_idle_ms() == 40u);
    CHECK(bootArgsStoreInit("piano-buttons=3 piano-buttons-idle=10", "") == TRUE);
    CHECK(piano_buttons_init() == TRUE && piano_buttons_idle_ms() == 10u);
    CHECK(bootArgsStoreInit("piano-buttons=3 piano-buttons-idle=200", "") == TRUE);
    CHECK(piano_buttons_init() == TRUE && piano_buttons_idle_ms() == 200u);

    /* Stage 3: ACTIVE full polling + report + reset. */
    gMockBus.reset();
    CHECK(bootArgsStoreInit("piano-buttons=3 piano-buttons-idle=80", "") == TRUE);
    CHECK(piano_buttons_init() == TRUE);
    CHECK(piano_buttons_stage() == DRV_STAGE_ACTIVE);
    CHECK(piano_buttons_idle_ms() == 80u);
    CHECK(piano_buttons_poll(0u, &res) == TRUE && res.busValid == TRUE && res.reportedKeyMask == 0u);
    CHECK(piano_buttons_poll(32u, &res) == TRUE && res.reportedKeyMask == 0u && res.busy == FALSE);
    gMockBus.ponRt = 0x80u;
    CHECK(piano_buttons_poll(100u, &res) == TRUE && res.reportedKeyMask == 0u && res.busy == TRUE);
    CHECK(res.nextPollMs == 10u);
    CHECK(piano_buttons_poll(132u, &res) == TRUE && res.reportedKeyMask == PIANO_BTN_POWER);
    CHECK(res.reportChanged == TRUE && res.hidReport[0] == PIANO_BTN_POWER);
    CHECK(piano_buttons_key_mask() == PIANO_BTN_POWER);
    CHECK(piano_buttons_latest_hid_report(rep, &repLen) == TRUE);
    CHECK(repLen == 1u && rep[0] == PIANO_BTN_POWER);

    /* Reset returns to INERT while keeping ops bound. */
    piano_buttons_reset();
    CHECK(piano_buttons_stage() == DRV_STAGE_INERT);
    CHECK(piano_buttons_key_mask() == 0u);
    CHECK(piano_buttons_poll(200u, &res) == FALSE);
    CHECK(piano_buttons_init() == TRUE && piano_buttons_stage() == DRV_STAGE_ACTIVE);

    /* Null ops and readReg-only ops (optional probeArbiter/findPpid omitted). */
    piano_buttons_bind_ops(0);
    CHECK(piano_buttons_init() == FALSE);
    ButtonsBusOps minimalOps = {};
    minimalOps.ctx = &gMockBus;
    minimalOps.readReg = &MockButtonsBus::readReg;
    gMockBus.reset();
    piano_buttons_bind_ops(&minimalOps);
    CHECK(piano_buttons_init() == TRUE);
    CHECK(piano_buttons_survey_valid() == TRUE);
    CHECK(piano_buttons_poll(0u, &res) == TRUE && res.busValid == TRUE);

    piano_buttons_reset();
    piano_buttons_bind_ops(0);
}

/* ---- 6. HwAdapter + QcomSpmiV7 + QcomBusArbiter ---------------------------------------- */
static VOID testHwAdapterAndArbiter(VOID)
{
    HwAdapter adapter = {};
    ButtonsSurvey survey = {};
    ButtonsPollResult res = {};

    gFakeArb.reset();
    qcomBusArbiterReset(&gTestArbiter);

    HwAdapterIo io = {};
    io.spmi = gFakeArb.io();
    io.arbiter = &gTestArbiter;
    io.nowTicks = &FakeSpmiArb::nowTicks;
    io.clockCtx = &gFakeArb;
    io.delayUs = &FakeSpmiArb::delayUs;
    io.delayCtx = &gFakeArb;
    CHECK(adapter.bindIo(io) == TRUE);
    CHECK(adapter.bound() == TRUE);
    CHECK(adapter.arbiter() == &gTestArbiter);

    CHECK(bootArgsStoreInit("piano-buttons=3 piano-buttons-idle=60", "") == TRUE);
    piano_buttons_bind_ops(adapter.busOps());
    CHECK(piano_buttons_init() == TRUE);
    CHECK(piano_buttons_get_survey(&survey) == TRUE);
    CHECK(survey.valid == TRUE);
    CHECK(survey.ponApid == FakeSpmiArb::kPonApidEe0); /* EE0 preferred over EE3 */
    CHECK(survey.ponOwner == 0u);
    CHECK(survey.gpioApid == FakeSpmiArb::kGpioApidEe0);
    CHECK(survey.gpioOwner == 0u);
    CHECK(survey.ponType == kPonTypeExpected && survey.ponSubtype == kPonSubtypeGen3Hlos);
    CHECK(survey.gpioType == kGpioTypeExpected && survey.gpioEnable == kGpioEnMasterBit);
    CHECK(gFakeArb.nonReadCommands == 0u && gFakeArb.badWindowWrites == 0u &&
          gFakeArb.badBusCalls == 0u);
    CHECK(gTestArbiter.spmiLock.ownerTag == 0u);
    CHECK(gTestArbiter.spmiLock.acquires > 0u);

    /* ReadStable retry on transient glitch: 1st read glitches 0x80, next 2 agree on 0x00. */
    gFakeArb.glitchCount = 1u;
    gFakeArb.glitchValue = 0x80u;
    gFakeArb.readAttempt = 0u;
    CHECK(piano_buttons_poll(0u, &res) == TRUE);
    CHECK(res.busValid == TRUE && res.rawPonRtSts == 0x00u);
    gFakeArb.glitchCount = 0u;

    /* ReadStable disagree: alternating 0x00 / 0x80 never agrees -> bus fault. */
    gFakeArb.alternating = TRUE;
    gFakeArb.readAttempt = 0u;
    CHECK(piano_buttons_poll(10u, &res) == TRUE && res.busValid == FALSE);
    CHECK(adapter.lastSpmiRc() == QCOM_ERR_IO);
    gFakeArb.alternating = FALSE;

    /* Denied status -> QCOM_ERR_PERM. */
    gFakeArb.failStatus = QCOM_SPMI_STATUS_DENIED;
    CHECK(piano_buttons_poll(20u, &res) == TRUE && res.busValid == FALSE);
    CHECK(adapter.lastSpmiRc() == QCOM_ERR_PERM);
    CHECK((adapter.lastSpmiStatus() & QCOM_SPMI_STATUS_DENIED) != 0u);
    gFakeArb.failStatus = 0u;

    /* Hang -> QCOM_ERR_TIMEOUT. */
    gFakeArb.hang = TRUE;
    CHECK(piano_buttons_poll(30u, &res) == TRUE && res.busValid == FALSE);
    CHECK(adapter.lastSpmiRc() == QCOM_ERR_TIMEOUT);
    gFakeArb.hang = FALSE;

    /* Lock contention timeout (foreign lock held, timeout < takeover). */
    {
        HwAdapter cAdapter = {};
        QcomBusArbiter cArb = {};
        qcomBusArbiterReset(&cArb);
        FakeSpmiArb cFake = {};
        cFake.reset();
        HwAdapterIo cio = {};
        cio.spmi = cFake.io();
        cio.arbiter = &cArb;
        cio.nowTicks = &FakeSpmiArb::nowTicks;
        cio.clockCtx = &cFake;
        cio.delayUs = &FakeSpmiArb::delayUs;
        cio.delayCtx = &cFake;
        cio.lockTimeoutTicks = 1000u;
        cio.lockTakeoverTicks = 100000u;
        CHECK(cAdapter.bindIo(cio) == TRUE);
        CHECK(qcomArbiterTryLock(&cArb.spmiLock, QCOM_ARBITER_TAG('T', 'E', 'S', 'T'),
                                 0u) == TRUE);
        UINT8 val = 0u;
        CHECK(cAdapter.busOps()->readReg(cAdapter.busOps()->ctx, kPonPpid, kRegIntRtSts,
                                         &val) == FALSE);
        CHECK(cAdapter.lastSpmiRc() == QCOM_ERR_TIMEOUT);
        CHECK(cArb.spmiLock.contentions > 0u);
        CHECK(cArb.spmiLock.takeovers == 0u);
        CHECK(qcomArbiterLockRelease(&cArb.spmiLock,
                                     QCOM_ARBITER_TAG('T', 'E', 'S', 'T')) == TRUE);
    }

    /* Bounded 20 ms stale-owner takeover succeeds and releases cleanly. */
    {
        HwAdapter tAdapter = {};
        QcomBusArbiter tArb = {};
        qcomBusArbiterReset(&tArb);
        FakeSpmiArb tFake = {};
        tFake.reset();
        tFake.fakeTicks = QCOM_ARBITER_SPMI_TAKEOVER_TICKS;
        HwAdapterIo tio = {};
        tio.spmi = tFake.io();
        tio.arbiter = &tArb;
        tio.nowTicks = &FakeSpmiArb::nowTicks;
        tio.clockCtx = &tFake;
        tio.delayUs = &FakeSpmiArb::delayUs;
        tio.delayCtx = &tFake;
        CHECK(tAdapter.bindIo(tio) == TRUE);
        CHECK(qcomArbiterTryLock(&tArb.spmiLock, QCOM_ARBITER_TAG('S', 'T', 'A', 'L'),
                                 0u) == TRUE);
        UINT8 val = 0u;
        CHECK(tAdapter.busOps()->readReg(tAdapter.busOps()->ctx, kPonPpid, kRegIntRtSts,
                                         &val) == TRUE);
        CHECK(tArb.spmiLock.takeovers == 1u);
        CHECK(tArb.spmiLock.ownerTag == 0u);
    }

    /* Strictly read-only write blocking: every non-EXT_READL / non-OBSRVR-CMD store blocked. */
    {
        const UINT32 beforeCmds = gFakeArb.commands;
        const UINT32 beforeBlocked = adapter.blockedWrites();
        const QcomSpmiIo *s = adapter.spmiIo();
        s->wr32(s->ctx, 0u, QCOM_SPMI_WIN_CORE, 0u, 0x12345678u);
        s->wr32(s->ctx, 0u, QCOM_SPMI_WIN_CNFG, 0u, 0x12345678u);
        s->wr32(s->ctx, 0u, QCOM_SPMI_WIN_CHNLS, 0u, 0x12345678u);
        s->wr32(s->ctx, 0u, QCOM_SPMI_WIN_INTR, 0u, 0x12345678u);
        s->wr32(s->ctx, 0u, QCOM_SPMI_WIN_OBSRVR, 0x08u, 0x12345678u);
        s->wr32(s->ctx, 0u, QCOM_SPMI_WIN_OBSRVR, 0x00u,
                (QCOM_SPMI_OP_EXT_WRITEL << QCOM_SPMI_CMD_OPCODE_SHIFT) | 0x100u);
        s->wr32(s->ctx, 1u, QCOM_SPMI_WIN_OBSRVR, 0x00u,
                (QCOM_SPMI_OP_EXT_READL << QCOM_SPMI_CMD_OPCODE_SHIFT) | 0x100u);
        CHECK(adapter.blockedWrites() == beforeBlocked + 7u);
        CHECK(gFakeArb.commands == beforeCmds);
        CHECK(gFakeArb.nonReadCommands == 0u && gFakeArb.badWindowWrites == 0u &&
              gFakeArb.badBusCalls == 0u);
        CHECK(s->rd32(s->ctx, 0u, QCOM_SPMI_WIN_CHNLS, 0u) == 0u);
        CHECK(s->rd32(s->ctx, 1u, QCOM_SPMI_WIN_CORE, 0u) == 0u);
    }

    /* Production MMIO bind(): window validation, optional INTR, bounds checks, global arbiter. */
    {
        HwAdapter mAdapter = {};
        HwAdapterConfig cfg = {};
        std::memset(gCoreMem, 0, sizeof(gCoreMem));
        std::memset(gCnfgMem, 0, sizeof(gCnfgMem));
        std::memset(gObsrvrMem, 0, sizeof(gObsrvrMem));
        std::memset(gIntrMem, 0, sizeof(gIntrMem));

        CHECK(mAdapter.bind(cfg) == FALSE);
        cfg.coreBase = gCoreMem;
        cfg.coreSize = QCOM_SPMI_CORE_BYTES - 4u;
        cfg.cnfgBase = gCnfgMem;
        cfg.cnfgSize = QCOM_SPMI_CNFG_BYTES;
        cfg.obsrvrBase = gObsrvrMem;
        cfg.obsrvrSize = QCOM_SPMI_OBS_BYTES;
        CHECK(mAdapter.bind(cfg) == FALSE);

        cfg.coreSize = QCOM_SPMI_CORE_BYTES;
        cfg.intrBase = gIntrMem;
        cfg.intrSize = 0x100u; /* too small -> optional INTR ignored */
        qcomBusArbiterReset(qcomBusArbiterGlobal());
        CHECK(mAdapter.bind(cfg) == TRUE);
        CHECK(mAdapter.intrWindowBound() == FALSE);
        CHECK(mAdapter.arbiter() == qcomBusArbiterGlobal());

        cfg.intrSize = QCOM_SPMI_INTR_BYTES;
        CHECK(mAdapter.bind(cfg) == TRUE);
        CHECK(mAdapter.intrWindowBound() == TRUE);

        const QcomSpmiIo *ms = mAdapter.spmiIo();
        CHECK(ms->rd32(ms->ctx, 0u, QCOM_SPMI_WIN_CORE, 2u) == 0u); /* unaligned */
        CHECK(ms->rd32(ms->ctx, 0u, QCOM_SPMI_WIN_CORE, QCOM_SPMI_CORE_BYTES) == 0u);
        ms->wr32(ms->ctx, 0u, QCOM_SPMI_WIN_OBSRVR, QCOM_SPMI_OBS_BYTES,
                 QCOM_SPMI_OP_EXT_READL << QCOM_SPMI_CMD_OPCODE_SHIFT);
        CHECK(mAdapter.outOfRangeReads() == 2u);
        CHECK(mAdapter.outOfRangeWrites() == 1u);

        mAdapter.reset();
        CHECK(mAdapter.bound() == FALSE);
        qcomBusArbiterReset(qcomBusArbiterGlobal());
    }

    piano_buttons_reset();
    piano_buttons_bind_ops(0);
}

int main(void)
{
    testDecodeKeys();
    testHidDescriptorAndCodec();
    testDebounce();
    testPollScheduler();
    testStageLadder();
    testHwAdapterAndArbiter();

    if (gFailures != 0) {
        std::printf("buttons_test: FAIL (%d/%d failed)\n", gFailures, gChecks);
        return 1;
    }
    std::printf("buttons_test: PASS: %d checks\n", gChecks);
    return 0;
}
