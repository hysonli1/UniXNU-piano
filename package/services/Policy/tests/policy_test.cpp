/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* policy_test.cpp — host ASan/UBSan test for PolicyEngine, BootMailbox, PolicyHwAdapter,
 * PolicyService, and root-only machdep.piano.observe formatting. */
#include "types.h"
#include "PolicyService.h"
#include "PolicyEngine.h"
#include "BootMailbox.h"
#include "PolicyHwAdapter.h"
#include "BootArgsContract.h"
#include "CallerPrivilegeContract.h"
#include "CrossDriverContract.h"
#include "PowerTelemetryContract.h"
#include "time/ArchTimer.h"

#include <stdio.h>
#include <string.h>

using namespace pianopolicy;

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

/* ---- Fake SPMI0 v7 arbiter + PMK8550 SDAM2 (PPID 0x071) -------------------------------- */

struct WriteEvent {
    UINT8 reg;
    UINT8 val;
};

struct FakeSpmi {
    QcomBusArbiter *arb;
    UINT32          version;
    UINT32          apidCount;
    BOOL            present;
    UINT32          sdamApid;
    UINT32          sdamOwner;
    UINT8           sdam[256];

    UINT32          obsCmds;
    UINT32          chnlCmds;
    UINT32          chnlReads;
    UINT32          chnlWdata;
    UINT32          coreWrites;
    UINT32          cnfgWrites;
    UINT32          intrWrites;
    UINT32          lockOwnerDuringWrite;
    UINT32          lockOwnerDuringRead;
    UINT32          wdata0;
    UINT32          wdata1;
    UINT32          obsRdata0;
    UINT32          obsRdata1;
    UINT32          obsStatus;
    UINT32          chnlStatus;
    BOOL            corruptReadback;
    UINT8           corruptReg;
    UINT8           corruptVal;
    UINT32          writeLogCount;
    WriteEvent      writeLog[32];
};

static FakeSpmi gFake;

static void fakeReset(QcomBusArbiter *arb, BOOL present, UINT32 owner)
{
    memset(&gFake, 0, sizeof(gFake));
    gFake.arb = arb;
    gFake.version = 0x70010000u;
    gFake.apidCount = 4u;
    gFake.present = present;
    gFake.sdamApid = 2u;
    gFake.sdamOwner = owner;
    gFake.sdam[0x48] = 0x0Au; /* restart_reason sentinel */
    gFake.sdam[0x58] = 0x55u; /* wr_thermal_flag sentinel */
    gFake.sdam[0x59] = 0xAAu; /* xo_calib_data sentinel */
    gFake.sdam[0x76] = 0x11u; /* alarm_log sentinel */
    gFake.obsStatus = QCOM_SPMI_STATUS_DONE;
    gFake.chnlStatus = QCOM_SPMI_STATUS_DONE;
    if (arb != 0) {
        qcomBusArbiterReset(arb);
    }
}

static UINT32 fakeRd32(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    FakeSpmi *f = static_cast<FakeSpmi *>(ctx);
    (void)bus;
    switch (window) {
    case QCOM_SPMI_WIN_CORE:
        if (offset == QCOM_SPMI_CORE_VERSION_OFF) {
            return f->version;
        }
        if (offset == QCOM_SPMI_CORE_COUNT_OFF) {
            return f->apidCount;
        }
        if (offset >= QCOM_SPMI_APID_MAP_OFF) {
            const UINT32 apid = (offset - QCOM_SPMI_APID_MAP_OFF) / 4u;
            if (f->present && apid == f->sdamApid) {
                return ((UINT32)kSdam2Ppid << QCOM_SPMI_PPID_SHIFT) | 1u;
            }
            if (apid == 1u) {
                return (0x061u << QCOM_SPMI_PPID_SHIFT) | 1u;
            }
        }
        return 0u;
    case QCOM_SPMI_WIN_CNFG: {
        const UINT32 apid = offset / 4u;
        if (f->present && apid == f->sdamApid) {
            return f->sdamOwner & QCOM_SPMI_OWNER_MASK;
        }
        return 1u;
    }
    case QCOM_SPMI_WIN_OBSRVR: {
        const UINT32 chOff = offset % QCOM_SPMI_OBS_STRIDE;
        if (chOff == QCOM_SPMI_OBS_STATUS) {
            return f->obsStatus;
        }
        if (chOff == QCOM_SPMI_OBS_RDATA0) {
            return f->obsRdata0;
        }
        if (chOff == QCOM_SPMI_OBS_RDATA1) {
            return f->obsRdata1;
        }
        return 0u;
    }
    case QCOM_SPMI_WIN_CHNLS: {
        f->chnlReads++;
        const UINT32 chOff = offset % QCOM_SPMI_CHNL_STRIDE;
        if (chOff == QCOM_SPMI_CH_STATUS) {
            return f->chnlStatus;
        }
        return 0u;
    }
    default:
        return 0u;
    }
}

static VOID fakeWr32(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset, UINT32 value)
{
    FakeSpmi *f = static_cast<FakeSpmi *>(ctx);
    (void)bus;
    if (window == QCOM_SPMI_WIN_CORE) {
        f->coreWrites++;
        return;
    }
    if (window == QCOM_SPMI_WIN_CNFG) {
        f->cnfgWrites++;
        return;
    }
    if (window == QCOM_SPMI_WIN_INTR) {
        f->intrWrites++;
        return;
    }
    if (window == QCOM_SPMI_WIN_OBSRVR) {
        const UINT32 chOff = offset % QCOM_SPMI_OBS_STRIDE;
        const UINT32 apid = offset / QCOM_SPMI_OBS_STRIDE;
        if (chOff == QCOM_SPMI_OBS_CMD) {
            f->obsCmds++;
            if (f->arb != 0) {
                f->lockOwnerDuringRead = f->arb->spmiLock.ownerTag;
            }
            const UINT32 reg = (value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK;
            const UINT32 len = (value & QCOM_SPMI_CMD_BC_MASK) + 1u;
            UINT32 w0 = 0u;
            UINT32 w1 = 0u;
            if (apid == f->sdamApid) {
                for (UINT32 i = 0u; i < len && (reg + i) < 256u; ++i) {
                    UINT8 b = f->sdam[reg + i];
                    if (f->corruptReadback && (UINT8)(reg + i) == f->corruptReg) {
                        b = f->corruptVal;
                    }
                    if (i < 4u) {
                        w0 |= (UINT32)b << (8u * i);
                    } else {
                        w1 |= (UINT32)b << (8u * (i - 4u));
                    }
                }
            }
            f->obsRdata0 = w0;
            f->obsRdata1 = w1;
        }
        return;
    }
    if (window == QCOM_SPMI_WIN_CHNLS) {
        const UINT32 chOff = offset % QCOM_SPMI_CHNL_STRIDE;
        if (chOff == QCOM_SPMI_CH_WDATA0) {
            f->wdata0 = value;
            f->chnlWdata++;
        } else if (chOff == QCOM_SPMI_CH_WDATA1) {
            f->wdata1 = value;
            f->chnlWdata++;
        } else if (chOff == QCOM_SPMI_CH_CMD) {
            f->chnlCmds++;
            if (f->arb != 0) {
                f->lockOwnerDuringWrite = f->arb->spmiLock.ownerTag;
            }
            const UINT8 reg =
                (UINT8)((value >> QCOM_SPMI_CMD_ADDR_SHIFT) & QCOM_SPMI_CMD_ADDR_MASK);
            const UINT8 val = (UINT8)(f->wdata0 & 0xFFu);
            f->sdam[reg] = val;
            if (f->writeLogCount < 32u) {
                f->writeLog[f->writeLogCount].reg = reg;
                f->writeLog[f->writeLogCount].val = val;
                f->writeLogCount++;
            }
        }
    }
}

static UINT64 fakeNowUs(VOID *ctx)
{
    (void)ctx;
    return archTimerNowUs();
}

static UINT64 fakeNowTicks(VOID *ctx)
{
    (void)ctx;
    return archTimerNowTicks();
}

static VOID fakeDelayUs(VOID *ctx, UINT32 us)
{
    (void)ctx;
    archTimerHostAdvance(archTimerUsToTicks((UINT64)us, ARCH_TIMER_CNTFRQ_HZ));
}

static void bindFakeAdapter(HwAdapter *adapter, QcomBusArbiter *arb, BOOL hasChnls,
                            BOOL allowWrites)
{
    HwAdapterIo io = {};
    io.spmi.ctx = &gFake;
    io.spmi.rd32 = &fakeRd32;
    io.spmi.wr32 = &fakeWr32;
    io.spmi.udelay = &fakeDelayUs;
    io.hasChnls = hasChnls;
    io.allowWrites = allowWrites;
    io.arbiter = arb;
    io.nowTicks = &fakeNowTicks;
    io.nowUs = &fakeNowUs;
    io.delayUs = &fakeDelayUs;
    CHECK(adapter->bindIo(io) == TRUE);
    piano_policy_bind_ops(adapter->platformOps());
}

/* ---- 1. BootMailbox pure codec & offset checks ----------------------------------------- */

static void testMailboxCodecAndOffsets(void)
{
    /* Valid & colliding SDAM2 offsets (pmk8550.dtsi sdam@7100). */
    CHECK(isSdam2OffsetValid(0x3Fu) == FALSE);
    CHECK(isSdam2OffsetValid(0x40u) == TRUE);
    CHECK(isSdam2OffsetValid(0x46u) == TRUE);
    CHECK(isSdam2OffsetValid(0x47u) == FALSE); /* overlaps restart_reason @ 0x48 */
    CHECK(isSdam2OffsetValid(0x48u) == FALSE); /* restart_reason @ 0x48 */
    CHECK(isSdam2OffsetValid(0x49u) == TRUE);
    CHECK(isSdam2OffsetValid(0x50u) == TRUE);  /* default collision-free offset */
    CHECK(isSdam2OffsetValid(0x57u) == FALSE); /* overlaps wr_thermal_flag @ 0x58 */
    CHECK(isSdam2OffsetValid(0x58u) == FALSE);
    CHECK(isSdam2OffsetValid(0x59u) == FALSE); /* xo_calib_data @ 0x59 */
    CHECK(isSdam2OffsetValid(0x5Au) == TRUE);
    CHECK(isSdam2OffsetValid(0x75u) == FALSE); /* overlaps alarm_log @ 0x76 */
    CHECK(isSdam2OffsetValid(0x76u) == FALSE);
    CHECK(isSdam2OffsetValid(0x7Bu) == FALSE);
    CHECK(isSdam2OffsetValid(0x7Cu) == TRUE);
    CHECK(isSdam2OffsetValid(0x7Eu) == TRUE);
    CHECK(isSdam2OffsetValid(0x7Fu) == FALSE); /* 2-byte end 0x80 out of bounds */

    /* Installed-OS mask decoding strips unsupported OS bits (only Android/macOS kept). */
    UINT32 mask = 0u;
    const UINT8 allBits[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    CHECK(decodeInstalledOsMask(allBits, 4u, &mask) == TRUE);
    CHECK(mask == PIANO_BOOT_OS_DUAL_MASK);
    CHECK(decodeInstalledOsMask(allBits, 3u, &mask) == FALSE);
    CHECK(decodeInstalledOsMask(nullptr, 4u, &mask) == FALSE);

    /* Dual-boot target validation & string parsing. */
    PianoBootTarget target = PIANO_BOOT_TARGET_NONE;
    CHECK(isTargetValidForPiano(0u) == FALSE);
    CHECK(isTargetValidForPiano(1u) == TRUE);
    CHECK(isTargetValidForPiano(2u) == TRUE);
    CHECK(isTargetValidForPiano(3u) == FALSE); /* third OS rejected */
    CHECK(isTargetValidForPiano(4u) == TRUE);
    CHECK(isTargetValidForPiano(5u) == TRUE);
    CHECK(isTargetValidForPiano(6u) == FALSE); /* unsupported OS rejected */

    CHECK(parseTargetName("none", &target) == TRUE && target == PIANO_BOOT_TARGET_NONE);
    CHECK(parseTargetName("android", &target) == TRUE && target == PIANO_BOOT_TARGET_ANDROID);
    CHECK(parseTargetName("ANDROID", &target) == TRUE && target == PIANO_BOOT_TARGET_ANDROID);
    CHECK(parseTargetName("macos", &target) == TRUE && target == PIANO_BOOT_TARGET_MACOS);
    CHECK(parseTargetName("MacOS", &target) == TRUE && target == PIANO_BOOT_TARGET_MACOS);
    CHECK(parseTargetName("menu", &target) == TRUE && target == PIANO_BOOT_TARGET_MENU);
    CHECK(parseTargetName("fastboot", &target) == TRUE && target == PIANO_BOOT_TARGET_FASTBOOT);
    CHECK(parseTargetName("linux", &target) == FALSE);
    CHECK(parseTargetName("ubuntu", &target) == FALSE);
    CHECK(parseTargetName("windows", &target) == FALSE);
    CHECK(parseTargetName("win", &target) == FALSE);
    CHECK(parseTargetName("", &target) == FALSE);
    CHECK(parseTargetName(nullptr, &target) == FALSE);

    /* Paired [target, ~target] codec & corruption detection. */
    UINT8 pair[2] = { 0xFFu, 0xFFu };
    BOOL corrupted = FALSE;
    CHECK(encodePair(PIANO_BOOT_TARGET_NONE, pair) == TRUE && pair[0] == 0u && pair[1] == 0u);
    CHECK(decodePair(0u, 0u, &target, &corrupted) == TRUE &&
          target == PIANO_BOOT_TARGET_NONE && corrupted == FALSE);
    CHECK(encodePair(PIANO_BOOT_TARGET_MACOS, pair) == TRUE &&
          pair[0] == 2u && pair[1] == (UINT8)~2u);
    CHECK(decodePair(pair[0], pair[1], &target, &corrupted) == TRUE &&
          target == PIANO_BOOT_TARGET_MACOS && corrupted == FALSE);
    CHECK(encodePair(static_cast<PianoBootTarget>(3), pair) == FALSE);
    CHECK(decodePair(3u, (UINT8)~3u, &target, &corrupted) == FALSE &&
          target == PIANO_BOOT_TARGET_NONE && corrupted == TRUE);
    CHECK(decodePair(6u, (UINT8)~6u, &target, &corrupted) == FALSE &&
          target == PIANO_BOOT_TARGET_NONE && corrupted == TRUE);
    CHECK(decodePair(1u, 0x00u, &target, &corrupted) == FALSE &&
          target == PIANO_BOOT_TARGET_NONE && corrupted == TRUE);
}

/* ---- 2. Dual feature switches, EE0 ownership, arbiter tag, write ordering & gates ----- */

static void testMailboxDualSwitchesAndHardwareGates(void)
{
    QcomBusArbiter arb;
    HwAdapter adapter;
    BootMailboxState st = {};
    PianoBootTarget pending = PIANO_BOOT_TARGET_NONE;
    BOOL corrupted = FALSE;
    const CallerCreds consoleCreds = { FALSE, TRUE, FALSE, FALSE, FALSE };
    const CallerCreds rootCreds    = { TRUE,  FALSE, FALSE, FALSE, FALSE };
    const CallerCreds unprivCreds  = { FALSE, FALSE, FALSE, FALSE, FALSE };

    /* Stage 0 policy with Stage 3 mailbox -> zero SPMI activity. */
    fakeReset(&arb, TRUE, QCOM_SPMI_EE_AP);
    gFake.sdam[0x50] = (UINT8)PIANO_BOOT_TARGET_FASTBOOT;
    gFake.sdam[0x51] = (UINT8)~PIANO_BOOT_TARGET_FASTBOOT;
    CHECK(bootArgsStoreInit("piano-policy=0 piano-mailbox=3", "") == TRUE);
    bindFakeAdapter(&adapter, &arb, TRUE, TRUE);
    CHECK(piano_policy_init() == TRUE);
    CHECK(piano_policy_stage() == DRV_STAGE_INERT);
    CHECK(gFake.obsCmds == 0u && gFake.chnlCmds == 0u && gFake.chnlReads == 0u);
    CHECK(piano_mailbox_request_next(&consoleCreds, PIANO_BOOT_TARGET_ANDROID) ==
          PIANO_MAILBOX_ERR_NOT_READY);
    CHECK(piano_mailbox_handle_power_off() == TRUE);
    CHECK(gFake.chnlCmds == 0u);

    /* Stage 1 policy with Stage 3 mailbox -> survey read-only, zero CHNLS access. */
    fakeReset(&arb, TRUE, QCOM_SPMI_EE_AP);
    gFake.sdam[0x50] = (UINT8)PIANO_BOOT_TARGET_FASTBOOT;
    gFake.sdam[0x51] = (UINT8)~PIANO_BOOT_TARGET_FASTBOOT;
    CHECK(bootArgsStoreInit("piano-policy=1 piano-mailbox=3", "") == TRUE);
    bindFakeAdapter(&adapter, &arb, TRUE, TRUE);
    CHECK(piano_policy_init() == TRUE);
    CHECK(piano_policy_get_snapshot(nullptr) == FALSE);
    CHECK(piano_mailbox_get_state(&st) == TRUE);
    CHECK(st.ppidFound == TRUE && st.ee0Owned == TRUE && st.writable == FALSE);
    CHECK(st.pendingTarget == PIANO_BOOT_TARGET_FASTBOOT && st.corrupted == FALSE);
    CHECK(gFake.lockOwnerDuringRead == kMailboxArbiterTag);
    CHECK(arb.spmiLock.ownerTag == 0u);
    CHECK(gFake.chnlCmds == 0u && gFake.chnlReads == 0u);
    CHECK(piano_mailbox_request_next(&rootCreds, PIANO_BOOT_TARGET_MACOS) ==
          PIANO_MAILBOX_ERR_READ_ONLY);
    CHECK(piano_mailbox_handle_power_off() == FALSE);
    CHECK(gFake.chnlCmds == 0u);

    /* Stage 2 policy with Stage 3 mailbox -> strictly read-only. */
    fakeReset(&arb, TRUE, QCOM_SPMI_EE_AP);
    CHECK(bootArgsStoreInit("piano-policy=2 piano-mailbox=3", "") == TRUE);
    bindFakeAdapter(&adapter, &arb, TRUE, TRUE);
    CHECK(piano_policy_init() == TRUE);
    CHECK(piano_mailbox_get_state(&st) == TRUE && st.writable == FALSE);
    CHECK(piano_mailbox_request_next(&consoleCreds, PIANO_BOOT_TARGET_MACOS) ==
          PIANO_MAILBOX_ERR_READ_ONLY);
    CHECK(gFake.chnlCmds == 0u && gFake.chnlReads == 0u);

    /* Stage 3 policy with Stage 2 mailbox -> strictly read-only. */
    fakeReset(&arb, TRUE, QCOM_SPMI_EE_AP);
    CHECK(bootArgsStoreInit("piano-policy=3 piano-mailbox=2", "") == TRUE);
    bindFakeAdapter(&adapter, &arb, TRUE, TRUE);
    CHECK(piano_policy_init() == TRUE);
    CHECK(piano_mailbox_get_state(&st) == TRUE && st.writable == FALSE);
    CHECK(piano_mailbox_request_next(&consoleCreds, PIANO_BOOT_TARGET_ANDROID) ==
          PIANO_MAILBOX_ERR_READ_ONLY);
    CHECK(gFake.chnlCmds == 0u && gFake.chnlReads == 0u);

    /* Stage 3 + Stage 3, EE1 owner -> strictly read-only, zero CHNLS writes. */
    fakeReset(&arb, TRUE, 1u /* EE1 */);
    CHECK(bootArgsStoreInit("piano-policy=3 piano-mailbox=3", "") == TRUE);
    bindFakeAdapter(&adapter, &arb, TRUE, TRUE);
    CHECK(piano_policy_init() == TRUE);
    CHECK(piano_mailbox_get_state(&st) == TRUE);
    CHECK(st.ppidFound == TRUE && st.ee0Owned == FALSE && st.writable == FALSE);
    CHECK(piano_mailbox_request_next(&rootCreds, PIANO_BOOT_TARGET_MACOS) ==
          PIANO_MAILBOX_ERR_READ_ONLY);
    CHECK(gFake.chnlCmds == 0u && gFake.chnlReads == 0u);

    /* Stage 3 + Stage 3, missing PPID 0x071 -> read-only fallback. */
    fakeReset(&arb, FALSE, QCOM_SPMI_EE_AP);
    CHECK(bootArgsStoreInit("piano-policy=3 piano-mailbox=3", "") == TRUE);
    bindFakeAdapter(&adapter, &arb, TRUE, TRUE);
    CHECK(piano_policy_init() == TRUE);
    CHECK(piano_mailbox_get_state(&st) == TRUE);
    CHECK(st.ppidFound == FALSE && st.writable == FALSE);
    CHECK(piano_mailbox_request_next(&rootCreds, PIANO_BOOT_TARGET_MACOS) ==
          PIANO_MAILBOX_ERR_READ_ONLY);
    CHECK(gFake.chnlCmds == 0u);

    /* Stage 3 + Stage 3, EE0 owner -> full privilege/OS/order/power-off contract. */
    fakeReset(&arb, TRUE, QCOM_SPMI_EE_AP);
    CHECK(bootArgsStoreInit("piano-policy=3 piano-mailbox=3", "") == TRUE);
    bindFakeAdapter(&adapter, &arb, TRUE, TRUE);
    CHECK(piano_policy_init() == TRUE);
    CHECK(piano_mailbox_get_state(&st) == TRUE && st.writable == TRUE);

    /* Privilege & dual-boot target rejections. */
    CHECK(piano_mailbox_request_next(nullptr, PIANO_BOOT_TARGET_MACOS) ==
          PIANO_MAILBOX_ERR_PERM);
    CHECK(piano_mailbox_request_next(&unprivCreds, PIANO_BOOT_TARGET_MACOS) ==
          PIANO_MAILBOX_ERR_PERM);
    CHECK(piano_mailbox_clear_pending(&unprivCreds) == PIANO_MAILBOX_ERR_PERM);
    CHECK(piano_mailbox_request_next(&consoleCreds, static_cast<PianoBootTarget>(3)) ==
          PIANO_MAILBOX_ERR_INVALID_TARGET);
    CHECK(piano_mailbox_request_next(&consoleCreds, static_cast<PianoBootTarget>(6)) ==
          PIANO_MAILBOX_ERR_INVALID_TARGET);

    /* Installed-OS mask gate (Android-only rejects macOS, allows Android/MENU/FASTBOOT). */
    CHECK(piano_mailbox_configure(0x47u, PIANO_BOOT_OS_DUAL_MASK) ==
          PIANO_MAILBOX_ERR_INVALID_TARGET);
    CHECK(piano_mailbox_configure(0x48u, PIANO_BOOT_OS_DUAL_MASK) ==
          PIANO_MAILBOX_ERR_INVALID_TARGET);
    CHECK(piano_mailbox_configure(0x58u, PIANO_BOOT_OS_DUAL_MASK) ==
          PIANO_MAILBOX_ERR_INVALID_TARGET);
    CHECK(piano_mailbox_configure(0x76u, PIANO_BOOT_OS_DUAL_MASK) ==
          PIANO_MAILBOX_ERR_INVALID_TARGET);
    CHECK(piano_mailbox_configure(0x52u, PIANO_BOOT_OS_ANDROID) == PIANO_MAILBOX_OK);
    CHECK(piano_mailbox_request_next(&consoleCreds, PIANO_BOOT_TARGET_MACOS) ==
          PIANO_MAILBOX_ERR_NOT_INSTALLED);

    /* Write order: complement byte (0x53) FIRST, value byte (0x52) SECOND. */
    gFake.writeLogCount = 0u;
    CHECK(piano_mailbox_request_next(&consoleCreds, PIANO_BOOT_TARGET_ANDROID) ==
          PIANO_MAILBOX_OK);
    CHECK(gFake.writeLogCount == 2u);
    CHECK(gFake.writeLog[0].reg == 0x53u && gFake.writeLog[0].val == (UINT8)~1u);
    CHECK(gFake.writeLog[1].reg == 0x52u && gFake.writeLog[1].val == 1u);
    CHECK(gFake.lockOwnerDuringWrite == kMailboxArbiterTag);
    CHECK(arb.spmiLock.ownerTag == 0u);
    CHECK(gFake.sdam[0x48] == 0x0Au); /* restart_reason untouched */
    CHECK(gFake.sdam[0x50] == 0x00u && gFake.sdam[0x51] == 0x00u);

    /* Power-off with ANDROID pending leaves it untouched (0 new writes). */
    gFake.writeLogCount = 0u;
    CHECK(piano_mailbox_handle_power_off() == TRUE);
    CHECK(gFake.writeLogCount == 0u);
    CHECK(piano_mailbox_read_pending(&pending, &corrupted) == PIANO_MAILBOX_OK);
    CHECK(pending == PIANO_BOOT_TARGET_ANDROID && corrupted == FALSE);

    /* Power-off with FASTBOOT pending clears value byte (0x52) FIRST, then 0x53. */
    CHECK(piano_mailbox_request_next(&rootCreds, PIANO_BOOT_TARGET_FASTBOOT) ==
          PIANO_MAILBOX_OK);
    gFake.writeLogCount = 0u;
    CHECK(piano_mailbox_handle_power_off() == TRUE);
    CHECK(gFake.writeLogCount == 2u);
    CHECK(gFake.writeLog[0].reg == 0x52u && gFake.writeLog[0].val == 0u);
    CHECK(gFake.writeLog[1].reg == 0x53u && gFake.writeLog[1].val == 0u);
    CHECK(piano_mailbox_read_pending(&pending, &corrupted) == PIANO_MAILBOX_OK);
    CHECK(pending == PIANO_BOOT_TARGET_NONE && corrupted == FALSE);

    /* Readback mismatch reports I/O error truthfully. */
    gFake.corruptReadback = TRUE;
    gFake.corruptReg = 0x52u;
    gFake.corruptVal = 0xEEu;
    CHECK(piano_mailbox_request_next(&consoleCreds, PIANO_BOOT_TARGET_MENU) ==
          PIANO_MAILBOX_ERR_IO);
    CHECK(piano_mailbox_get_state(&st) == TRUE && st.corrupted == TRUE &&
          st.pendingTarget == PIANO_BOOT_TARGET_NONE);
    gFake.corruptReadback = FALSE;

    /* Direct write-gate attack via HwAdapter: disallowed offset 0x48 is blocked. */
    const UINT32 blockedBefore = adapter.blockedWrites();
    CHECK(adapter.platformOps()->writeSdam8(adapter.platformOps()->ctx, 0x48u, 0x99u) == FALSE);
    CHECK(adapter.platformOps()->writeSdam8(adapter.platformOps()->ctx, 0x50u, 0x99u) == FALSE);
    CHECK(adapter.blockedWrites() == blockedBefore + 2u);
    CHECK(gFake.sdam[0x48] == 0x0Au && gFake.sdam[0x50] == 0x00u);

    piano_policy_reset();
    piano_policy_bind_ops(nullptr);
    adapter.reset();
}

/* ---- 3. PolicyEngine state machine, CeilingArbiter, dark-idle & PFNs ------------------ */

static void testPolicyEngine(void)
{
    PolicyInputs in = {};
    PolicyOutputs out = {};
    TelemetrySnapshot tsnap = {};
    PowerSample ps = {};

    telemetryReset();
    archTimerHostSetTicks(0u);
    CHECK(bootArgsStoreInit("piano-policy=3 piano-mailbox=0", "") == TRUE);
    piano_policy_bind_ops(nullptr);
    CHECK(piano_policy_init() == TRUE);

    /* Closed before ever seen open -> clamshell sleep denied. */
    in.lidKnown = TRUE;
    in.lidClosed = TRUE;
    in.displayKnown = TRUE;
    in.displayOn = TRUE;
    in.sleepCapable = TRUE;
    in.wakeMask = PIANO_WAKE_LID | PIANO_WAKE_POWER_KEY;
    ps.sourceKnown = TRUE;
    ps.online = FALSE;
    telemetryPublishPower(&ps, 1000u);
    CHECK(piano_policy_evaluate(&in, 100u, &out) == TRUE);
    CHECK(out.clamshellSleepAllowed == FALSE && out.requestSleepNow == FALSE);

    /* Open lid arms seenLidOpen, then closing lid on battery requests sleep. */
    in.lidClosed = FALSE;
    CHECK(piano_policy_evaluate(&in, 200u, &out) == TRUE);
    CHECK(out.clamshellSleepAllowed == TRUE && out.requestDisplayWake == TRUE);
    in.lidClosed = TRUE;
    CHECK(piano_policy_evaluate(&in, 300u, &out) == TRUE);
    CHECK(out.clamshellSleepAllowed == TRUE && out.requestSleepNow == TRUE);

    /* Sleep cancel clears requestSleepNow and latches sleepCancelled until lid reopens. */
    piano_policy_sleep_cancel();
    PolicySnapshot psnap = {};
    CHECK(piano_policy_get_snapshot(&psnap) == TRUE);
    CHECK(psnap.outputs.requestSleepNow == FALSE && psnap.outputs.sleepCancelled == TRUE);
    CHECK(psnap.sleepCancelCount == 1u);

    /* Reopen lid clears sleepCancelled and requests display wake. */
    in.lidClosed = FALSE;
    CHECK(piano_policy_evaluate(&in, 400u, &out) == TRUE);
    CHECK(out.requestDisplayWake == TRUE && out.sleepCancelled == FALSE);

    /* Docked (AC online from telemetryReadSnapshot + externalDisplay) disables clamshell. */
    ps.online = TRUE;
    telemetryPublishPower(&ps, 2000u);
    in.externalDisplay = TRUE;
    in.lidClosed = TRUE;
    CHECK(piano_policy_evaluate(&in, 500u, &out) == TRUE);
    CHECK(out.clamshellSleepAllowed == FALSE && out.requestSleepNow == FALSE);
    in.externalDisplay = FALSE;
    in.lidClosed = FALSE;

    /* Power key short vs long press. */
    in.displayOn = TRUE;
    in.sleeping = FALSE;
    CHECK(piano_policy_evaluate(&in, 600u, &out) == TRUE);
    CHECK(piano_policy_handle_power_key(200u, 650u, &out) == TRUE);
    CHECK(out.requestSleepNow == TRUE && out.requestDisplayWake == FALSE);
    CHECK(piano_policy_handle_power_key(1500u, 700u, &out) == TRUE);
    CHECK(out.requestSleepNow == FALSE && out.requestDisplayWake == FALSE);
    in.displayOn = FALSE;
    CHECK(piano_policy_evaluate(&in, 1000u, &out) == TRUE);
    CHECK(out.darkIdleMask == (DARK_IDLE_DPU | DARK_IDLE_GPU | DARK_IDLE_POLLERS));
    CHECK(telemetryReadSnapshot(&tsnap) == TRUE && tsnap.darkIdleMask == out.darkIdleMask);
    CHECK(piano_policy_handle_power_key(150u, 1100u, &out) == TRUE);
    CHECK(out.requestDisplayWake == TRUE);

    /* Keyboard attach wake gated by 1000 ms display-off hold-off. */
    in.keyboardAttached = TRUE;
    CHECK(piano_policy_evaluate(&in, 1500u, &out) == TRUE); /* only 500 ms off */
    CHECK(out.requestDisplayWake == FALSE);
    in.keyboardAttached = FALSE;
    CHECK(piano_policy_evaluate(&in, 1900u, &out) == TRUE);
    in.keyboardAttached = TRUE;
    CHECK(piano_policy_evaluate(&in, 2100u, &out) == TRUE); /* 1100 ms off */
    CHECK(out.requestDisplayWake == TRUE);

    /* Sleeping dark-idle mask + LPM / CeilingArbiter / perf-input priority. */
    in.sleeping = TRUE;
    in.thermalKnown = TRUE;
    in.thermalPressure = 0u;
    in.thermalGpuCeilingKhz = 734000u;
    in.batteryGuardGpuCeilingKhz = 0u;
    in.lpmEnabled = FALSE;
    CHECK(piano_policy_perf_input(500u, 2200u) == TRUE);
    CHECK(piano_policy_evaluate(&in, 2300u, &out) == TRUE);
    CHECK(out.darkIdleMask ==
          (DARK_IDLE_DPU | DARK_IDLE_GPU | DARK_IDLE_THERMAL | DARK_IDLE_POLLERS));
    CHECK(telemetryReadSnapshot(&tsnap) == TRUE && tsnap.darkIdleMask == out.darkIdleMask);
    CHECK(out.thermalProfile == PIANO_POLICY_PROFILE_PERFORMANCE);
    CHECK(out.gpuCeilingKhz == 734000u);

    /* Perf boost expires cleanly at 2700 ms. */
    CHECK(piano_policy_evaluate(&in, 2800u, &out) == TRUE);
    CHECK(out.perfBoostActive == FALSE && out.thermalProfile == PIANO_POLICY_PROFILE_BALANCED);

    /* LPM sets CEILING_SLOT_POLICY_LPM = 650000 and forces POWER_SAVER. */
    in.lpmEnabled = TRUE;
    CHECK(piano_policy_evaluate(&in, 2900u, &out) == TRUE);
    CHECK(out.thermalProfile == PIANO_POLICY_PROFILE_POWER_SAVER);
    CHECK(out.gpuLpmSlotKhz == kGpuLpmCeilingKhz && out.gpuCeilingKhz == kGpuLpmCeilingKhz);

    /* Battery guard or thermal ceiling lower than LPM wins via min-wins arbiter. */
    in.batteryGuardGpuCeilingKhz = 500000u;
    CHECK(piano_policy_evaluate(&in, 3000u, &out) == TRUE);
    CHECK(out.gpuCeilingKhz == 500000u);
    in.thermalGpuCeilingKhz = 450000u;
    CHECK(piano_policy_evaluate(&in, 3100u, &out) == TRUE);
    CHECK(out.gpuCeilingKhz == 450000u);

    /* Stage 2 evaluate works without mutating telemetry darkIdleMask. */
    telemetryPublishDarkIdle(0xAAu, 5000u);
    CHECK(bootArgsStoreInit("piano-policy=2 piano-mailbox=0", "") == TRUE);
    CHECK(piano_policy_init() == TRUE);
    in.sleeping = FALSE;
    in.displayOn = TRUE;
    CHECK(piano_policy_evaluate(&in, 3200u, &out) == TRUE);
    CHECK(out.darkIdleMask == 0u);
    CHECK(telemetryReadSnapshot(&tsnap) == TRUE && tsnap.darkIdleMask == 0xAAu);

    piano_policy_reset();
}

/* ---- 4. Root-only read-only observe formatter vs piano-top.c 19-key schema ------------ */

static void testObserveSchemaAndAccess(void)
{
    CHAR8 buf[1024];
    UINT32 len = 0u;
    PowerSample ps = {};

    telemetryReset();
    CHECK(bootArgsStoreInit("piano-policy=2", "") == TRUE);
    CHECK(piano_policy_init() == TRUE);
    CHECK(piano_observe_read(TRUE, FALSE, buf, (UINT32)sizeof(buf), &len) ==
          PIANO_OBSERVE_ERR_NOT_READY);

    CHECK(bootArgsStoreInit("piano-policy=3", "") == TRUE);
    CHECK(piano_policy_init() == TRUE);
    CHECK(piano_observe_read(FALSE, FALSE, buf, (UINT32)sizeof(buf), &len) ==
          PIANO_OBSERVE_ERR_PERM);
    CHECK(piano_observe_read(TRUE, TRUE, buf, (UINT32)sizeof(buf), &len) ==
          PIANO_OBSERVE_ERR_RO);
    CHECK(piano_observe_read(FALSE, TRUE, buf, (UINT32)sizeof(buf), &len) ==
          PIANO_OBSERVE_ERR_RO);

    /* Populate all 19 keys consumed by userland/piano-top/piano-top.c. */
    telemetryInitIdentity("piano", "SM8750", 8u);
    telemetryPublishThermal(41000, TRUE, 44500, TRUE, 39000, TRUE, 31200, TRUE, 100u);
    telemetryPublishGpuFreq(600000u, TRUE, 200u);
    telemetryPublishDarkIdle(0x5u, 300u);
    ps.sourceKnown = TRUE;
    ps.online = TRUE;
    ps.pack0Valid = TRUE; ps.pack0Mv = 4000; ps.pack0Ma = 1000;
    ps.pack1Valid = TRUE; ps.pack1Mv = 4000; ps.pack1Ma = 1000;
    ps.inputMeasured = TRUE; ps.inputMv = 9000u; ps.inputMa = 2000u;
    ps.contractMv = 9000u; ps.contractMa = 3000u;
    telemetryPublishPower(&ps, 400u);

    static const CHAR8 kExpected[] =
        "board=piano\n"
        "soc=SM8750\n"
        "temp.eacc_mc=41000\n"
        "temp.pacc_mc=44500\n"
        "temp.gpu_mc=39000\n"
        "temp.batt_mc=31200\n"
        "freq.gpu_khz=600000\n"
        "dark_idle.mask=5\n"
        "batt.source_known=1\n"
        "batt.online=1\n"
        "batt.pack0_mv=4000\n"
        "batt.pack0_ma=1000\n"
        "batt.pack1_mv=4000\n"
        "batt.pack1_ma=1000\n"
        "power.input_measured=1\n"
        "power.input_mv=9000\n"
        "power.input_ma=2000\n"
        "power.contract_mv=9000\n"
        "power.contract_ma=3000\n";
    const UINT32 expectNeed = (UINT32)strlen(kExpected) + 1u;

    /* Size query mode (buf == nullptr). */
    CHECK(piano_observe_read(TRUE, FALSE, nullptr, 0u, &len) == PIANO_OBSERVE_OK);
    CHECK(len == expectNeed);

    /* Short buffer fails cleanly with overflow. */
    CHECK(piano_observe_read(TRUE, FALSE, buf, expectNeed - 1u, &len) ==
          PIANO_OBSERVE_ERR_OVERFLOW);

    /* Exact buffer matches piano-top.c schema byte-for-byte. */
    memset(buf, 0x5Au, sizeof(buf));
    CHECK(piano_observe_read(TRUE, FALSE, buf, expectNeed, &len) == PIANO_OBSERVE_OK);
    CHECK(len == expectNeed);
    CHECK(strcmp(buf, kExpected) == 0);

    piano_policy_reset();
}

/* ---- 5. Production MMIO bind() + direct SpmiGateWrite defense-in-depth checks --------- */

static void testMmioBindAndGate(void)
{
    static UINT32 core[kMinSpmiCoreSize / 4u];
    static UINT32 cnfg[kMinSpmiCnfgSize / 4u];
    static UINT32 obsrvr[kMinSpmiObsrvrSize / 4u];
    static UINT32 chnls[0x4000u / 4u];
    QcomBusArbiter arb;
    HwAdapter adapter;

    memset(core, 0, sizeof(core));
    memset(cnfg, 0, sizeof(cnfg));
    memset(obsrvr, 0, sizeof(obsrvr));
    memset(chnls, 0, sizeof(chnls));
    qcomBusArbiterReset(&arb);

    core[QCOM_SPMI_CORE_VERSION_OFF >> 2] = 0x70010000u;
    core[QCOM_SPMI_CORE_COUNT_OFF >> 2] = 2u;
    core[(QCOM_SPMI_APID_MAP_OFF + 4u) >> 2] =
        ((UINT32)kSdam2Ppid << QCOM_SPMI_PPID_SHIFT) | 1u;
    cnfg[1] = QCOM_SPMI_EE_AP;
    obsrvr[(1u * QCOM_SPMI_OBS_STRIDE + QCOM_SPMI_OBS_STATUS) >> 2] = QCOM_SPMI_STATUS_DONE;
    chnls[(1u * QCOM_SPMI_CHNL_STRIDE + QCOM_SPMI_CH_STATUS) >> 2] = QCOM_SPMI_STATUS_DONE;

    HwAdapterConfig cfg = {};
    /* Reject undersized mandatory windows. */
    cfg.coreBase = core;
    cfg.coreSize = 0x100u;
    cfg.cnfgBase = cnfg;
    cfg.cnfgSize = sizeof(cnfg);
    cfg.obsrvrBase = obsrvr;
    cfg.obsrvrSize = sizeof(obsrvr);
    CHECK(adapter.bind(cfg) == FALSE);

    /* Valid read-only bind (no CHNLS). */
    cfg.coreSize = sizeof(core);
    cfg.allowWrites = FALSE;
    cfg.arbiter = &arb;
    cfg.nowTicks = &fakeNowTicks;
    cfg.nowUs = &fakeNowUs;
    cfg.delayUs = &fakeDelayUs;
    CHECK(adapter.bind(cfg) == TRUE);
    CHECK(adapter.bound() == TRUE && adapter.chnlsBound() == FALSE &&
          adapter.writesEnabled() == FALSE);
    BOOL found = FALSE;
    UINT32 apid = 0u, owner = 0u;
    CHECK(adapter.platformOps()->probeSdam2(adapter.platformOps()->ctx, &found, &apid,
                                            &owner) == TRUE);
    CHECK(found == TRUE && apid == 1u && owner == QCOM_SPMI_EE_AP);
    CHECK(adapter.platformOps()->writeSdam8(adapter.platformOps()->ctx, 0x50u, 2u) == FALSE);
    CHECK(adapter.chnlWrites() == 0u && adapter.blockedWrites() == 1u);
    adapter.reset();
}

int main(void)
{
    testMailboxCodecAndOffsets();
    testMailboxDualSwitchesAndHardwareGates();
    testPolicyEngine();
    testObserveSchemaAndAccess();
    testMmioBindAndGate();

    if (gFailures != 0) {
        fprintf(stderr, "policy_test: %d of %d checks failed\n", gFailures, gChecks);
        return 1;
    }
    printf("policy_test: PASS: %d checks\n", gChecks);
    return 0;
}
