/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BtDriver.cpp — L3 WCN7860 Bluetooth bring-up over QUP2 SE6 / UART14.
 *
 * Reuses L1 QcomGeniUart (FIFO-mode configure / putc / flush, 4-byte FIFO-word RX
 * unpacking), QcomSpmiV7 (observer reads + gated EE0-owned writes), QcomBusArbiter
 * (QCOM_WCN_CLIENT_BT rail refcount, SPMI/GCC/RPMh locks), QcomClk, QcomRpmh and
 * QcomSun clock facts. Zero IOKit, zero heap, zero static constructors. BD_ADDR bytes
 * are never logged, formatted or stored in any status snapshot.
 */
#include "types.h"
#include "BtDriver.h"
#include "BtProtocol.h"
#include "BtHardware.h"
#include "geni/QcomGeniUart.h"
#include "geni/QcomGeniSe.h"
#include "spmi/QcomSpmiV7.h"
#include "arbiter/QcomBusArbiter.h"
#include "rpmh/QcomRpmh.h"
#include "clk/QcomClk.h"

namespace {

using namespace bt;

/* Arbiter owner tags. */
constexpr UINT32 kTagSpmi = QCOM_ARBITER_TAG('B', 'T', 'S', 'P');
constexpr UINT32 kTagGcc = QCOM_ARBITER_TAG('B', 'T', 'G', 'C');
constexpr UINT32 kTagRpmh = QCOM_ARBITER_TAG('B', 'T', 'R', 'H');

/* UART manual RFR bits (SE_UART_MANUAL_RFR): software-forced not-ready. */
constexpr UINT32 kRfrManual = 1u << 31;
constexpr UINT32 kRfrNotReady = 1u << 1;
constexpr UINT32 kLoopbackRxTx = 1u << 0;
constexpr UINT32 kLoopbackCtsRts = 1u << 1;

/* A fixed, non-secret seed for the stable locally administered fallback address.
 * It is a domain string, not a unit identifier and not a BD_ADDR. */
constexpr UINT8 kFallbackSeed[16] = {
    'u', 'n', 'i', 'x', 'n', 'u', '-', 'b', 't', '-', 'l', 'o', 'c', 'a', 'l', 0x01u
};

struct BtState {
    BtOps        ops;
    BOOL         opsBound;
    DriverStage  stage;
    QcomBusArbiter *arb;
    BtSurvey     survey;
    BOOL         surveyValid;
    BOOL         sleeping;
    BOOL         railHeld;
    BOOL         railsVoted;
    BOOL         btEnHigh;
    BOOL         clocksOn;
    BOOL         uartReady;
    BOOL         loopbackOk;
    BOOL         controllerReady;
    BOOL         firmwareReady;
    UINT32       serClkHz;
    UINT32       baud;
    UINT32       gccVoteReadback;
    UINT32       railPowerOns;
    UINT32       railPowerOffs;
    UINT32       btEnWrites;
    UINT32       blockedWrites;
    UINT32       hciEvents;
    UINT32       hciTimeouts;
    INT32        qcaStep;
    INT32        qcaError;
    UINT32       rampatchBytes;
    UINT32       nvmBytes;
    UINT16       boardId;
    BOOL         boardIdValid;
    UINT8        addressKind;
    BOOL         addressWritten;
    BOOL         addressVerified;
    UINT32       sleeps;
    UINT32       wakes;
    UINT32       txBytes;
    UINT32       rxBytes;
    QcomGeniUart uart;
    H4Decoder    decoder;
    UINT8        ev[kHciEventMax];
    UINT32       evLen;
    BOOL         evReady;
    UINT8        rxPending[4];
    UINT32       rxPos;
    UINT32       rxLen;
    UINT8        nvmBuffer[kFirmwareMaxBytes];
    QcaState     qca;
};

/* Zero-initialized .bss singleton: zero static constructors. */
BtState gBt;

VOID BtZeroBytes(VOID *ptr, UINTN bytes)
{
    UINT8 *p = static_cast<UINT8 *>(ptr);
    for (UINTN i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

VOID BtLog(UINT32 level, const CHAR8 *text)
{
    if (gBt.opsBound != FALSE && gBt.ops.log != 0 && text != 0) {
        gBt.ops.log(gBt.ops.ctx, level, text);
    }
}

VOID BtDelayUs(UINT32 microseconds)
{
    if (gBt.opsBound != FALSE && gBt.ops.udelay != 0 && microseconds != 0u) {
        gBt.ops.udelay(gBt.ops.ctx, microseconds);
    }
}

VOID BtSleepMs(UINT32 milliseconds)
{
    if (milliseconds == 0u) {
        return;
    }
    if (gBt.opsBound != FALSE && gBt.ops.sleepMs != 0) {
        gBt.ops.sleepMs(gBt.ops.ctx, milliseconds);
        return;
    }
    for (UINT32 i = 0u; i < milliseconds; ++i) {
        BtDelayUs(1000u);
    }
}

VOID BtArbDelay(VOID *ctx, UINT32 microseconds)
{
    (VOID)ctx;
    BtDelayUs(microseconds);
}

VOID BtGeniDelay(VOID *ctx, UINT32 microseconds)
{
    (VOID)ctx;
    BtDelayUs(microseconds);
}

/* ------------------------------------------------------------------------------------------
 * Window access + Qcom adapter callbacks
 * ---------------------------------------------------------------------------------------- */
UINT32 BtWinRd(UINT32 window, UINT32 offset)
{
    if (gBt.opsBound == FALSE || gBt.ops.rd32 == 0 || window >= (UINT32)kWindowCount) {
        return 0u;
    }
    return gBt.ops.rd32(gBt.ops.ctx, window, offset);
}

VOID BtWinWr(UINT32 window, UINT32 offset, UINT32 value)
{
    if (gBt.opsBound == FALSE || gBt.ops.wr32 == 0 || window >= (UINT32)kWindowCount) {
        return;
    }
    gBt.ops.wr32(gBt.ops.ctx, window, offset, value);
}

UINT32 SeRd(VOID *ctx, UINT32 offset)
{
    (VOID)ctx;
    return BtWinRd(kWinSe14Uart, offset);
}
VOID SeWr(VOID *ctx, UINT32 offset, UINT32 value)
{
    (VOID)ctx;
    BtWinWr(kWinSe14Uart, offset, value);
}
UINT32 GccRd(VOID *ctx, UINT32 offset)
{
    (VOID)ctx;
    return BtWinRd(kWinGcc, offset);
}
VOID GccWr(VOID *ctx, UINT32 offset, UINT32 value)
{
    (VOID)ctx;
    BtWinWr(kWinGcc, offset, value);
}
UINT32 RpmhRd(VOID *ctx, UINT32 offset)
{
    (VOID)ctx;
    return BtWinRd(kWinRscDrv2, offset);
}
VOID RpmhWr(VOID *ctx, UINT32 offset, UINT32 value)
{
    (VOID)ctx;
    BtWinWr(kWinRscDrv2, offset, value);
}

/* SPMI v7 window mapping. Only the observer channel (reads) and the per-APID write
 * channel are reachable; CORE/CNFG are read-only through this adapter. */
BOOL BtSpmiMap(UINT32 window, UINT32 *outWin)
{
    switch (window) {
    case QCOM_SPMI_WIN_CORE:   *outWin = kWinSpmiCore; return TRUE;
    case QCOM_SPMI_WIN_CNFG:   *outWin = kWinSpmiCnfg; return TRUE;
    case QCOM_SPMI_WIN_CHNLS:  *outWin = kWinSpmiChnls; return TRUE;
    case QCOM_SPMI_WIN_OBSRVR: *outWin = kWinSpmiObsrvr; return TRUE;
    default: return FALSE;
    }
}

UINT32 SpmiRd(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset)
{
    UINT32 win = 0u;
    (VOID)ctx;
    if (bus != kSpmiBus || BtSpmiMap(window, &win) == FALSE) {
        return 0u;
    }
    return BtWinRd(win, offset);
}

VOID SpmiWr(VOID *ctx, UINT32 bus, UINT32 window, UINT32 offset, UINT32 value)
{
    UINT32 win = 0u;
    (VOID)ctx;
    if (bus != kSpmiBus || BtSpmiMap(window, &win) == FALSE) {
        return;
    }
    /* Defense in depth: no store ever reaches the SPMI ownership table or core. */
    if (window != QCOM_SPMI_WIN_CHNLS && window != QCOM_SPMI_WIN_OBSRVR) {
        ++gBt.blockedWrites;
        return;
    }
    BtWinWr(win, offset, value);
}

QcomGeniIo BtSeIo(VOID)
{
    QcomGeniIo io;
    io.ctx = 0;
    io.rd = SeRd;
    io.wr = SeWr;
    return io;
}

QcomRegIo BtGccIo(VOID)
{
    QcomRegIo io;
    io.ctx = 0;
    io.rd32 = GccRd;
    io.wr32 = GccWr;
    io.udelay = BtArbDelay;
    return io;
}

QcomRegIo BtRpmhIo(VOID)
{
    QcomRegIo io;
    io.ctx = 0;
    io.rd32 = RpmhRd;
    io.wr32 = RpmhWr;
    io.udelay = BtArbDelay;
    return io;
}

QcomSpmiIo BtSpmiIo(VOID)
{
    QcomSpmiIo io;
    io.ctx = 0;
    io.rd32 = SpmiRd;
    io.wr32 = SpmiWr;
    io.udelay = BtArbDelay;
    return io;
}

BOOL BtSpmiLock(VOID)
{
    if (gBt.arb == 0) {
        return TRUE; /* survey-only host binding without an arbiter */
    }
    return (qcomArbiterLockAcquire(&gBt.arb->spmiLock, kTagSpmi, 0, BtArbDelay, 0, 0u, 0u) ==
            QCOM_OK) ? TRUE : FALSE;
}

VOID BtSpmiUnlock(VOID)
{
    if (gBt.arb != 0) {
        (VOID)qcomArbiterLockRelease(&gBt.arb->spmiLock, kTagSpmi);
    }
}

} /* namespace */

/* ============================================================================================
 * Pure defense-in-depth write gates
 * ============================================================================================ */
extern "C" BOOL bt_spmi_write_allowed(UINT16 ppid, UINT8 reg, UINT32 apidOwner)
{
    if (ppid != kBtEnPpid) {
        return FALSE;
    }
    if (pgWriteRegAllowed(reg) == FALSE) {
        return FALSE;
    }
    if (apidOwner != kSpmiEeAp) {
        return FALSE;
    }
    return TRUE;
}

extern "C" BOOL bt_gpio_write_allowed(UINT32 gpio)
{
    return tlmmPinWritable(gpio);
}

namespace {

/* ============================================================================================
 * Read-only survey (stage 1)
 * ============================================================================================ */
VOID BtSurveyReadBtEn(UINT8 reg, UINT16 bit, UINT8 *slot)
{
    UINT8 value = 0u;
    UINT32 status = 0u;
    const QcomSpmiIo io = BtSpmiIo();

    if (qcomSpmiRead8(&io, kSpmiBus, gBt.survey.btEnApid, reg, &value, &status) == QCOM_OK) {
        *slot = value;
        gBt.survey.btEnReadMask |= bit;
    }
}

VOID BtRunSurvey(VOID)
{
    QcomSpmiArbiter spmiInfo;
    QcomSpmiApid apid;
    BOOL probeOk = FALSE;
    BOOL findOk = FALSE;

    BtZeroBytes(&gBt.survey, (UINTN)sizeof(gBt.survey));

    gBt.survey.gccVoteWord = BtWinRd(kWinGcc, kGccQup2VoteReg);
    for (UINT32 i = 0u; i < kBranchCount; ++i) {
        const UINT32 cbcr = BtWinRd(kWinGcc, kBranches[i].cbcr);
        gBt.survey.branchCbcr[i] = cbcr;
        if ((cbcr & kCbcrClkOff) == 0u ||
            (kBranches[i].hwcg != FALSE && (cbcr & kCbcrHwCtl) != 0u &&
             (gBt.survey.gccVoteWord & kBranches[i].vote) != 0u)) {
            gBt.survey.branchRunningMask = (UINT8)(gBt.survey.branchRunningMask | (1u << i));
        }
    }
    {
        gBt.survey.rcgCmd = BtWinRd(kWinGcc, kGccS6Rcg + kRcgCmdOff);
        gBt.survey.rcgCfg = BtWinRd(kWinGcc, kGccS6Rcg + kRcgCfgOff);
        gBt.survey.rcgM = BtWinRd(kWinGcc, kGccS6Rcg + kRcgMOff);
        gBt.survey.rcgN = BtWinRd(kWinGcc, kGccS6Rcg + kRcgNOff);
        gBt.survey.rcgD = BtWinRd(kWinGcc, kGccS6Rcg + kRcgDOff);
        gBt.survey.rcgHz = rcgRate(gBt.survey.rcgCfg, gBt.survey.rcgM, gBt.survey.rcgN);
        gBt.survey.dfsCmd = BtWinRd(kWinGcc, kGccS6Rcg + kRcgDfsCmdOff);
        gBt.survey.dfsEnabled = ((gBt.survey.dfsCmd & 1u) != 0u) ? TRUE : FALSE;
        gBt.survey.dfsLevel = (UINT8)((gBt.survey.dfsCmd >> 1) & 0x0Fu);
    }
    gBt.survey.qupVersion = BtWinRd(kWinQup2Wrap, kQupHwVersionReg);
    gBt.survey.seFwRevision = BtWinRd(kWinSe14Uart, SE_GENI_FW_REVISION);

    for (UINT32 i = 0u; i < kPinCount; ++i) {
        gBt.survey.pinCfg[i] = BtWinRd(kWinTlmm, tlmmCtlOffset(kPins[i].gpio));
        gBt.survey.pinIo[i] = BtWinRd(kWinTlmm, tlmmIoOffset(kPins[i].gpio));
    }

    gBt.survey.smmuIdr0 = BtWinRd(kWinAppsSmmu, kSmmuIdr0);
    gBt.survey.smmuIdr1 = BtWinRd(kWinAppsSmmu, kSmmuIdr1);
    gBt.survey.smmuIdr2 = BtWinRd(kWinAppsSmmu, kSmmuIdr2);
    {
        UINT32 slots = gBt.survey.smmuIdr0 & 0xFFu;
        if (slots > kSmmuMaxSmr) {
            slots = kSmmuMaxSmr;
        }
        for (UINT32 i = 0u; i < slots; ++i) {
            const UINT32 smr = BtWinRd(kWinAppsSmmu, kSmmuSmrBase + 4u * i);
            if ((smr & kSmmuSmrValid) != 0u &&
                (smr & kSmmuSidMask) == (UINT32)kSmmuSid) {
                if (gBt.survey.smmuMatches == 0u) {
                    gBt.survey.smmuSlot = i;
                    gBt.survey.smmuS2cr = BtWinRd(kWinAppsSmmu, kSmmuS2CrBase + 4u * i);
                    gBt.survey.smmuStreamFound = TRUE;
                }
                ++gBt.survey.smmuMatches;
            }
        }
    }

    {
        const QcomSpmiIo spmiIo = BtSpmiIo();
        BtZeroBytes(&spmiInfo, (UINTN)sizeof(spmiInfo));
        BtZeroBytes(&apid, (UINTN)sizeof(apid));
        probeOk = (qcomSpmiProbe(&spmiIo, kSpmiBus, &spmiInfo) == QCOM_OK) ? TRUE : FALSE;
        gBt.survey.spmiVersion = spmiInfo.version;
        gBt.survey.spmiApidCount = spmiInfo.count;
        gBt.survey.spmiV7 = (probeOk != FALSE && spmiInfo.v7 != FALSE) ? TRUE : FALSE;
        if (probeOk != FALSE) {
            findOk = (qcomSpmiFindPpid(&spmiIo, kSpmiBus, kBtEnPpid, &apid) == QCOM_OK &&
                      apid.found != FALSE) ? TRUE : FALSE;
            if (findOk != FALSE) {
                gBt.survey.btEnFound = TRUE;
                gBt.survey.btEnApid = apid.apid;
                gBt.survey.btEnOwner = apid.owner;
            }
        }
        if (gBt.survey.btEnFound != FALSE && BtSpmiLock() != FALSE) {
            BtSurveyReadBtEn(kPgType, BT_SURVEY_TYPE, &gBt.survey.btEnType);
            BtSurveyReadBtEn(kPgSubtype, BT_SURVEY_SUBTYPE, &gBt.survey.btEnSubtype);
            BtSurveyReadBtEn(kPgStatus1, BT_SURVEY_STATUS1, &gBt.survey.btEnStatus1);
            BtSurveyReadBtEn(kPgRtSts, BT_SURVEY_RTSTS, &gBt.survey.btEnRtSts);
            BtSurveyReadBtEn(kPgMode, BT_SURVEY_MODE, &gBt.survey.btEnMode);
            BtSurveyReadBtEn(kPgVin, BT_SURVEY_VIN, &gBt.survey.btEnVin);
            BtSurveyReadBtEn(kPgPull, BT_SURVEY_PULL, &gBt.survey.btEnPull);
            BtSurveyReadBtEn(kPgOutSrc, BT_SURVEY_OUTSRC, &gBt.survey.btEnOutSrc);
            BtSurveyReadBtEn(kPgDigOut, BT_SURVEY_OUTCTL, &gBt.survey.btEnOutCtl);
            BtSurveyReadBtEn(kPgEn, BT_SURVEY_ENABLE, &gBt.survey.btEnEnable);
            BtSpmiUnlock();
        }
    }

    gBt.survey.valid = FALSE;
    if (gBt.survey.spmiV7 != FALSE && gBt.survey.btEnFound != FALSE &&
        gBt.survey.btEnOwner == kSpmiEeAp &&
        (gBt.survey.btEnReadMask & (BT_SURVEY_TYPE | BT_SURVEY_SUBTYPE)) ==
            (BT_SURVEY_TYPE | BT_SURVEY_SUBTYPE) &&
        gBt.survey.btEnType == kPgTypeGpio &&
        gBt.survey.btEnSubtype >= kPgSubtypeFirst &&
        gBt.survey.btEnSubtype <= kPgSubtypeLast) {
        gBt.survey.valid = TRUE;
    }
    gBt.surveyValid = gBt.survey.valid;
}

/* ============================================================================================
 * GCC vote + branch enable
 * ============================================================================================ */
BOOL BtGccUp(VOID)
{
    QcomRegIo gccIo = BtGccIo();
    UINT32 readback = 0u;

    if (gBt.arb == 0) {
        return FALSE;
    }
    if (qcomArbiterGccVoteSet(gBt.arb, &gccIo, kGccQup2VoteReg, kGccQup2VoteBits, &readback,
                              kTagGcc, 0, BtArbDelay, 0u, 0u) != QCOM_OK) {
        return FALSE;
    }
    gBt.gccVoteReadback = readback;
    for (UINT32 i = 0u; i < kBranchCount; ++i) {
        UINT32 last = 0u;
        if (qcomClkEnableBranch(&gccIo, kBranches[i].cbcr, kBranches[i].hwcg, 1000u, 1u,
                                &last) == FALSE) {
            BtLog(kLogError, "bt: gcc branch did not run");
            return FALSE;
        }
    }
    gBt.clocksOn = TRUE;
    return TRUE;
}

/* ============================================================================================
 * RPMh: six shared WCN rails over APPS RSC DRV-2 (cmd-db lookup from the mapped window)
 * ============================================================================================ */
UINT16 BtRd16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8));
}

UINT32 BtRd32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

BOOL BtCmdDbFind(const CHAR8 *name, QcomRpmhResource *out)
{
    UINT8 synth[168];
    UINT32 nameLen = 0u;

    if (name == 0 || out == 0) {
        return FALSE;
    }
    while (nameLen < 8u && name[nameLen] != 0) {
        ++nameLen;
    }
    if (nameLen == 0u || nameLen > 8u) {
        return FALSE;
    }
    BtZeroBytes(synth, (UINTN)sizeof(synth));
    for (UINT32 i = 0u; i < 36u; ++i) { /* 144-byte cmd-db header */
        const UINT32 word = BtWinRd(kWinCmdDb, 4u * i);
        for (UINT32 b = 0u; b < 4u; ++b) {
            synth[4u * i + b] = (UINT8)(word >> (8u * b));
        }
    }
    if (BtRd32(synth + 4u) != QCOM_RPMH_CMD_DB_MAGIC) {
        return FALSE;
    }
    for (UINT32 s = 0u; s < QCOM_RPMH_CMD_DB_SLAVES; ++s) {
        const UINT32 slave = 8u + s * QCOM_RPMH_CMD_DB_SLAVE_BYTES;
        if (BtRd16(synth + slave) == 0u) {
            break;
        }
        {
            const UINT32 heads = QCOM_RPMH_CMD_DB_HEADER + BtRd16(synth + slave + 2u);
            const UINT32 data = QCOM_RPMH_CMD_DB_HEADER + BtRd16(synth + slave + 4u);
            const UINT32 entries = BtRd16(synth + slave + 6u);
            if (heads > kCmdDbBytes || entries > 4096u ||
                (UINT64)heads + (UINT64)entries * QCOM_RPMH_CMD_DB_ENTRY_BYTES > kCmdDbBytes ||
                data > kCmdDbBytes) {
                return FALSE;
            }
            for (UINT32 e = 0u; e < entries; ++e) {
                const UINT32 at = heads + e * QCOM_RPMH_CMD_DB_ENTRY_BYTES;
                UINT8 entry[QCOM_RPMH_CMD_DB_ENTRY_BYTES];
                BOOL match = TRUE;

                for (UINT32 w = 0u; w < 6u; ++w) {
                    const UINT32 word = BtWinRd(kWinCmdDb, at + 4u * w);
                    for (UINT32 b = 0u; b < 4u; ++b) {
                        entry[4u * w + b] = (UINT8)(word >> (8u * b));
                    }
                }
                for (UINT32 i = 0u; i < 8u; ++i) {
                    const UINT8 want = (i < nameLen) ? (UINT8)name[i] : 0u;
                    if (entry[i] != want) {
                        match = FALSE;
                        break;
                    }
                }
                if (match == FALSE) {
                    continue;
                }
                /* Synthetic one-entry cmd-db image replayed through the L1 parser. */
                BtZeroBytes(synth, (UINTN)sizeof(synth));
                for (UINT32 i = 0u; i < 4u; ++i) {
                    synth[i] = 0u;
                }
                synth[4] = 0xDBu;
                synth[5] = 0x30u;
                synth[6] = 0x03u;
                synth[7] = 0x0Cu;
                synth[8] = 1u;              /* slave sid (nonzero) */
                synth[10] = 0u; synth[11] = 0u;   /* heads offset 0 */
                synth[12] = 24u; synth[13] = 0u;  /* data offset 24 */
                synth[14] = 1u; synth[15] = 0u;   /* one entry */
                for (UINT32 i = 0u; i < 24u; ++i) {
                    synth[144u + i] = entry[i];
                }
                synth[164] = 0u; synth[165] = 0u; /* auxLen = 0 */
                synth[166] = 0u; synth[167] = 0u; /* auxOff = 0 */
                if (qcomRpmhCmdDbParse(synth, (UINTN)sizeof(synth), name, out) == QCOM_OK) {
                    return TRUE;
                }
                return FALSE;
            }
        }
    }
    return FALSE;
}

BOOL BtRpmhVoteRails(BOOL enable)
{
    QcomRegIo rpmhIo = BtRpmhIo();
    QcomRpmhRscInfo info;
    QcomRpmhTcsLayout layout;

    if (gBt.arb == 0) {
        return FALSE;
    }
    if (qcomRpmhRscProbe(&rpmhIo, 0u, &info) != QCOM_OK) {
        return FALSE;
    }
    if (qcomRpmhLayout(info.hwMajor, info.ncmd, &layout) != QCOM_OK) {
        return FALSE;
    }
    for (UINT32 i = 0u; i < kRailCount; ++i) {
        QcomRpmhResource res;
        QcomRpmhCmd cmds[3];
        QcomRpmhResult result;
        UINT32 count = 0u;

        BtZeroBytes(&res, (UINTN)sizeof(res));
        if (BtCmdDbFind(kRails[i].resource, &res) == FALSE || res.valid == FALSE ||
            res.address == 0u) {
            BtLog(kLogError, "bt: rail resource missing");
            return FALSE;
        }
        if (enable != FALSE) {
            cmds[0].addr = res.address + kRailVrmVoltageOff;
            cmds[0].data = kRails[i].millivolts;
            cmds[0].waitForCompletion = FALSE;
            cmds[1].addr = res.address + kRailVrmEnableOff;
            cmds[1].data = 1u;
            cmds[1].waitForCompletion = FALSE;
            cmds[2].addr = res.address + kRailVrmModeOff;
            cmds[2].data = kRailVrmModeNpm;
            cmds[2].waitForCompletion = TRUE;
            count = 3u;
        } else {
            cmds[0].addr = res.address + kRailVrmEnableOff;
            cmds[0].data = 0u;
            cmds[0].waitForCompletion = TRUE;
            count = 1u;
        }
        if (qcomArbiterRpmhSend(gBt.arb, &rpmhIo, 0u, &layout, cmds, count,
                                kRpmhSendTimeoutUs, kRpmhSendPollUs, &result, kTagRpmh, 0,
                                BtArbDelay, 0u, 0u) != QCOM_OK) {
            BtLog(kLogError, "bt: rail vote failed");
            return FALSE;
        }
    }
    return TRUE;
}

/* ============================================================================================
 * BT_EN (PM8550VE GPIO3 @ SPMI SID 5) — gated writes only
 * ============================================================================================ */
BOOL BtBtEnWriteReg(UINT8 reg, UINT8 value)
{
    const QcomSpmiIo spi = BtSpmiIo();
    UINT32 status = 0u;

    if (bt_spmi_write_allowed(kBtEnPpid, reg, gBt.survey.btEnOwner) == FALSE ||
        gBt.survey.btEnFound == FALSE) {
        ++gBt.blockedWrites;
        BtLog(kLogWarn, "bt: blocked bt-en write");
        return FALSE;
    }
    if (qcomSpmiWrite8(&spi, kSpmiBus, gBt.survey.btEnApid, reg, value, &status) != QCOM_OK) {
        return FALSE;
    }
    if ((status & QCOM_SPMI_STATUS_DONE) == 0u) {
        return FALSE;
    }
    ++gBt.btEnWrites;
    return TRUE;
}

BOOL BtBtEnEnable(VOID)
{
    const QcomSpmiIo spi = BtSpmiIo();
    UINT8 current = 0u;
    UINT32 status = 0u;
    BOOL ok = TRUE;

    if (gBt.surveyValid == FALSE || BtSpmiLock() == FALSE) {
        return FALSE;
    }
    if ((gBt.survey.btEnOutSrc & kPgOutLevel) != 0u || gBt.btEnHigh != FALSE) {
        if (qcomSpmiRead8(&spi, kSpmiBus, gBt.survey.btEnApid, kPgOutSrc, &current,
                          &status) == QCOM_OK && (current & kPgOutLevel) != 0u) {
            ok = BtBtEnWriteReg(kPgOutSrc, 0u);
            if (ok != FALSE) {
                BtSleepMs(kBtEnLowMs);
            }
        }
    }
    if (ok != FALSE) {
        ok = BtBtEnWriteReg(kPgVin, kPgVin1);
    }
    if (ok != FALSE) {
        ok = BtBtEnWriteReg(kPgPull, kPgPullNone);
    }
    if (ok != FALSE) {
        ok = BtBtEnWriteReg(kPgMode, kPgModeOutput);
    }
    if (ok != FALSE) {
        ok = BtBtEnWriteReg(kPgOutSrc, kPgOutLevel);
    }
    if (ok != FALSE) {
        ok = BtBtEnWriteReg(kPgEn, kPgEnabled);
    }
    BtSpmiUnlock();
    if (ok != FALSE) {
        gBt.btEnHigh = TRUE;
    }
    return ok;
}

BOOL BtBtEnDisable(VOID)
{
    BOOL ok = TRUE;

    if (gBt.btEnHigh == FALSE) {
        return TRUE;
    }
    if (gBt.surveyValid != FALSE && BtSpmiLock() != FALSE) {
        ok = BtBtEnWriteReg(kPgOutSrc, 0u);
        BtSpmiUnlock();
    } else {
        ok = FALSE;
    }
    gBt.btEnHigh = FALSE;
    return ok;
}

/* ============================================================================================
 * TLMM UART pins (the gate admits 24..27 only)
 * ============================================================================================ */
BOOL BtTlmmWrite(UINT32 gpio, UINT32 offset, UINT32 value)
{
    if (bt_gpio_write_allowed(gpio) == FALSE) {
        ++gBt.blockedWrites;
        BtLog(kLogWarn, "bt: blocked gpio write");
        return FALSE;
    }
    BtWinWr(kWinTlmm, offset, value);
    return TRUE;
}

BOOL BtConfigureUartPins(VOID)
{
    for (UINT32 i = 0u; i < 4u; ++i) {
        const PinFact *pin = &kPins[i];
        const UINT32 ctlOffset = tlmmCtlOffset(pin->gpio);
        UINT32 ctl = BtWinRd(kWinTlmm, ctlOffset);

        if (pin->writable == FALSE) {
            return FALSE;
        }
        ctl &= ~(kTlmmPullMask | (kTlmmFuncMask << kTlmmFuncShift) |
                 (kTlmmDriveMask << kTlmmDriveShift) | kTlmmOutputEnable);
        ctl |= (pin->pull & kTlmmPullMask);
        ctl |= (pin->function & kTlmmFuncMask) << kTlmmFuncShift;
        ctl |= (kUartDriveField & kTlmmDriveMask) << kTlmmDriveShift;
        if (BtTlmmWrite(pin->gpio, ctlOffset, ctl) == FALSE) {
            return FALSE;
        }
        (VOID)BtWinRd(kWinTlmm, tlmmIoOffset(pin->gpio));
    }
    return TRUE;
}

/* ============================================================================================
 * SE6 clock: RCG table programming or DFS level selection
 * ============================================================================================ */
UINT32 BtPickRate(const UINT32 *rates, UINT32 count, UINT32 baud, UINT32 *outIndex)
{
    const UINT64 want = (UINT64)baud * (UINT64)kUartOversampling;
    UINT64 bestDelta = ~0ULL;
    UINT32 bestRate = 0u;
    UINT32 bestIndex = 0u;

    for (UINT32 i = 0u; i < count; ++i) {
        const UINT64 rate = rates[i];
        UINT64 div;
        UINT64 actual;
        UINT64 delta;

        if (rate == 0u) {
            continue;
        }
        div = (rate + want / 2u) / want;
        if (div == 0u) {
            div = 1u;
        }
        if (div > kSerClockDivMax) {
            continue;
        }
        actual = rate / div;
        delta = (actual > want) ? (actual - want) : (want - actual);
        if (delta < bestDelta) {
            bestDelta = delta;
            bestRate = (UINT32)rate;
            bestIndex = i;
        }
    }
    if (bestDelta == ~0ULL) {
        return 0u;
    }
    if (outIndex != 0) {
        *outIndex = bestIndex;
    }
    return bestRate;
}

BOOL BtProgramRcg(UINT32 hz)
{
    UINT32 index = 0u;
    UINT32 cfgNow, mNow, nNow, dNow, cfg, cmd;

    for (UINT32 i = 0u; i < kS6RateCount; ++i) {
        if (kS6Table[i].hz == hz) {
            index = i;
            break;
        }
        if (i + 1u == kS6RateCount) {
            return FALSE;
        }
    }
    {
        const RcgEntry *e = &kS6Table[index];
        const BOOL mnd = (e->n != 0u) ? TRUE : FALSE;

        cfgNow = BtWinRd(kWinGcc, kGccS6Rcg + kRcgCfgOff);
        mNow = BtWinRd(kWinGcc, kGccS6Rcg + kRcgMOff);
        nNow = BtWinRd(kWinGcc, kGccS6Rcg + kRcgNOff);
        dNow = BtWinRd(kWinGcc, kGccS6Rcg + kRcgDOff);
        cfg = (cfgNow & ~kRcgCfgOwnedMask) |
              ((UINT32)e->source << kRcgCfgSourceShift) | (UINT32)e->halfDivider;
        if (mnd != FALSE) {
            UINT32 twoD;
            UINT32 m;
            UINT32 n;
            UINT32 d;

            if (e->m != e->n) {
                cfg |= (2u << kRcgCfgModeShift);
            }
            twoD = (e->n < e->m) ? e->m
                                 : ((e->n > 2u * (UINT32)(e->n - e->m))
                                        ? 2u * (UINT32)(e->n - e->m)
                                        : e->n);
            m = (mNow & ~0xFFFFu) | (UINT32)e->m;
            n = (nNow & ~0xFFFFu) | (~(UINT32)(e->n - e->m) & 0xFFFFu);
            d = (dNow & ~0xFFFFu) | (~twoD & 0xFFFFu);
            BtWinWr(kWinGcc, kGccS6Rcg + kRcgMOff, m);
            BtWinWr(kWinGcc, kGccS6Rcg + kRcgNOff, n);
            BtWinWr(kWinGcc, kGccS6Rcg + kRcgDOff, d);
        }
        BtWinWr(kWinGcc, kGccS6Rcg + kRcgCfgOff, cfg);
    }
    cmd = BtWinRd(kWinGcc, kGccS6Rcg + kRcgCmdOff);
    BtWinWr(kWinGcc, kGccS6Rcg + kRcgCmdOff, (cmd & ~kRcgCmdUpdate) | kRcgCmdUpdate);
    for (UINT32 poll = 0u; poll < kRcgUpdatePolls; ++poll) {
        if ((BtWinRd(kWinGcc, kGccS6Rcg + kRcgCmdOff) & kRcgCmdUpdate) == 0u) {
            return TRUE;
        }
        BtDelayUs(1u);
    }
    return FALSE;
}

BOOL BtChooseSerialClock(UINT32 baud, UINT32 *outSerHz, UINT32 *outLevel, BOOL *outDfs)
{
    const UINT32 dfsCmd = BtWinRd(kWinGcc, kGccS6Rcg + kRcgDfsCmdOff);

    if ((dfsCmd & 1u) != 0u) {
        UINT32 rates[kRcgDfsLevels];
        UINT32 index = 0u;
        UINT32 rate;

        for (UINT32 level = 0u; level < kRcgDfsLevels; ++level) {
            const UINT32 cfg = BtWinRd(kWinGcc, kGccS6Rcg + kRcgDfsPerfOff + 4u * level);
            const UINT32 m = BtWinRd(kWinGcc, kGccS6Rcg + kRcgDfsMOff + 4u * level);
            const UINT32 n = BtWinRd(kWinGcc, kGccS6Rcg + kRcgDfsNOff + 4u * level);
            rates[level] = rcgRate(cfg, m, n);
        }
        rate = BtPickRate(rates, kRcgDfsLevels, baud, &index);
        if (rate == 0u) {
            return FALSE;
        }
        *outSerHz = rate;
        *outLevel = index;
        *outDfs = TRUE;
        return TRUE;
    }
    {
        UINT32 rates[kS6RateCount];
        UINT32 index = 0u;
        UINT32 rate;

        for (UINT32 i = 0u; i < kS6RateCount; ++i) {
            rates[i] = kS6Table[i].hz;
        }
        rate = BtPickRate(rates, kS6RateCount, baud, &index);
        (VOID)index;
        if (rate == 0u || BtProgramRcg(rate) == FALSE) {
            return FALSE;
        }
        *outSerHz = rate;
        *outLevel = 0u;
        *outDfs = FALSE;
        return TRUE;
    }
}

/* ============================================================================================
 * UART: configure, flow control, RX word unpack, loopback self-test
 * ============================================================================================ */
VOID BtUartSetFlow(BOOL on)
{
    BtWinWr(kWinSe14Uart, SE_UART_TX_TRANS_CFG, (on != FALSE) ? 0u : QCOM_GENI_UART_CTS_MASK);
    BtWinWr(kWinSe14Uart, SE_UART_MANUAL_RFR,
            (on != FALSE) ? 0u : (kRfrManual | kRfrNotReady));
}

BOOL BtUartConfigure(UINT32 baud, BOOL flowOn)
{
    QcomGeniIo seIo = BtSeIo();
    UINT32 serHz = 0u;
    UINT32 level = 0u;
    BOOL dfs = FALSE;

    if (BtChooseSerialClock(baud, &serHz, &level, &dfs) == FALSE) {
        return FALSE;
    }
    if (qcom_geni_uart_configure(&gBt.uart, &seIo, serHz, baud, BtGeniDelay, 0) != QCOM_OK) {
        return FALSE;
    }
    /* The L1 configure selects level 0; a DFS level choice is applied afterwards. */
    BtWinWr(kWinSe14Uart, SE_GENI_CLK_SEL, level & 7u);
    BtUartSetFlow(flowOn);
    gBt.serClkHz = serHz;
    gBt.baud = baud;
    gBt.uartReady = TRUE;
    return TRUE;
}

BOOL BtUartReadByte(UINT8 *out)
{
    UINT32 status;
    UINT32 words;
    UINT32 valid = 4u;
    UINT32 word;

    if (out == 0) {
        return FALSE;
    }
    if (gBt.rxPos < gBt.rxLen) {
        *out = gBt.rxPending[gBt.rxPos++];
        return TRUE;
    }
    status = BtWinRd(kWinSe14Uart, SE_GENI_RX_FIFO_STATUS);
    words = status & QCOM_GENI_RX_FIFO_WC_MASK;
    if (words == 0u) {
        return FALSE;
    }
    if (words == 1u && (status & QCOM_GENI_RX_FIFO_LAST) != 0u) {
        const UINT32 lastValid =
            (status >> QCOM_GENI_RX_FIFO_LAST_VALID_SHIFT) & QCOM_GENI_RX_FIFO_LAST_VALID_MASK;
        if (lastValid != 0u) {
            valid = lastValid;
        }
    }
    word = BtWinRd(kWinSe14Uart, SE_GENI_RX_FIFO);
    for (UINT32 i = 0u; i < valid; ++i) {
        gBt.rxPending[i] = (UINT8)(word >> (8u * i));
    }
    gBt.rxPos = 1u;
    gBt.rxLen = valid;
    *out = gBt.rxPending[0];
    ++gBt.rxBytes;
    return TRUE;
}

VOID BtUartRxClear(VOID)
{
    gBt.rxPos = 0u;
    gBt.rxLen = 0u;
    for (UINT32 i = 0u; i < 64u; ++i) {
        const UINT32 status = BtWinRd(kWinSe14Uart, SE_GENI_RX_FIFO_STATUS);
        if ((status & QCOM_GENI_RX_FIFO_WC_MASK) == 0u) {
            break;
        }
        (VOID)BtWinRd(kWinSe14Uart, SE_GENI_RX_FIFO);
    }
}

BOOL BtUartLoopbackTest(VOID)
{
    BOOL ok = TRUE;

    BtUartSetFlow(FALSE);
    BtUartRxClear();
    BtWinWr(kWinSe14Uart, SE_UART_LOOPBACK_CFG, kLoopbackRxTx | kLoopbackCtsRts);
    BtDelayUs(10u);
    for (UINT32 i = 0u; i < kLoopbackBytes && ok != FALSE; ++i) {
        if (qcom_geni_uart_putc(&gBt.uart, kLoopbackPattern[i], kLoopbackTimeoutUs) != QCOM_OK) {
            ok = FALSE;
        }
    }
    for (UINT32 i = 0u; i < kLoopbackBytes && ok != FALSE; ++i) {
        UINT8 got = 0u;
        BOOL have = FALSE;

        for (UINT32 spin = 0u; spin < kLoopbackTimeoutUs; ++spin) {
            if (BtUartReadByte(&got) != FALSE) {
                have = TRUE;
                break;
            }
            BtDelayUs(1u);
        }
        if (have == FALSE || got != kLoopbackPattern[i]) {
            ok = FALSE;
        }
    }
    BtWinWr(kWinSe14Uart, SE_UART_LOOPBACK_CFG, 0u);
    BtUartSetFlow(TRUE);
    BtUartRxClear();
    gBt.loopbackOk = ok;
    if (ok == FALSE) {
        BtLog(kLogWarn, "bt: uart loopback failed");
    }
    return ok;
}

/* ============================================================================================
 * HCI link over the UART (QCA state machine callbacks)
 * ============================================================================================ */
VOID BtLinkSink(VOID *ctx, UINT8 type, const UINT8 *packet, UINT32 length)
{
    (VOID)ctx;
    if (type == kH4Event && packet != 0 && length <= (UINT32)sizeof(gBt.ev)) {
        for (UINT32 i = 0u; i < length; ++i) {
            gBt.ev[i] = packet[i];
        }
        gBt.evLen = length;
        gBt.evReady = TRUE;
    }
}

BOOL BtLinkPump(VOID)
{
    UINT8 byte = 0u;

    while (gBt.evReady == FALSE && BtUartReadByte(&byte) != FALSE) {
        (VOID)h4DecoderFeed(&gBt.decoder, &byte, 1u, BtLinkSink, 0);
    }
    return gBt.evReady;
}

INT32 BtLinkSend(VOID *ctx, const UINT8 *bytes, UINT32 length)
{
    (VOID)ctx;
    if (bytes == 0 || length == 0u || gBt.uartReady == FALSE) {
        return -1;
    }
    for (UINT32 i = 0u; i < length; ++i) {
        if (qcom_geni_uart_putc(&gBt.uart, bytes[i], kUartTimeoutUs) != QCOM_OK) {
            ++gBt.hciTimeouts;
            return -1;
        }
    }
    gBt.txBytes += length;
    return 0;
}

INT32 BtLinkDrain(VOID *ctx, UINT32 timeoutMs)
{
    (VOID)ctx;
    if (gBt.uartReady == FALSE) {
        return -1;
    }
    if (timeoutMs > 1000u) {
        timeoutMs = 1000u;
    }
    return (qcom_geni_uart_flush(&gBt.uart, timeoutMs * 1000u) == QCOM_OK) ? 0 : -1;
}

INT32 BtLinkPollEvent(VOID *ctx, UINT8 *event, UINT32 cap, UINT32 timeoutMs)
{
    (VOID)ctx;
    if (event == 0 || cap == 0u) {
        return -1;
    }
    for (UINT32 ms = 0u; ; ++ms) {
        if (BtLinkPump() != FALSE) {
            UINT32 length = gBt.evLen;
            gBt.evReady = FALSE;
            gBt.evLen = 0u;
            if (length > cap) {
                return -1;
            }
            for (UINT32 i = 0u; i < length; ++i) {
                event[i] = gBt.ev[i];
            }
            ++gBt.hciEvents;
            return (INT32)length;
        }
        if (ms >= timeoutMs) {
            return 0;
        }
        BtSleepMs(1u);
    }
}

INT32 BtLinkSetBaud(VOID *ctx, UINT32 baud, BOOL flowOn)
{
    (VOID)ctx;
    if (baud == gBt.baud) {
        BtUartSetFlow(flowOn);
        return 0;
    }
    return (BtUartConfigure(baud, flowOn) != FALSE) ? 0 : -1;
}

VOID BtLinkSleepMs(VOID *ctx, UINT32 ms)
{
    (VOID)ctx;
    BtSleepMs(ms);
}

BOOL BtLinkFwSize(VOID *ctx, const CHAR8 *path, UINT32 *outBytes)
{
    (VOID)ctx;
    if (gBt.ops.firmware == 0 || gBt.ops.firmware->size == 0 || outBytes == 0) {
        return FALSE;
    }
    return gBt.ops.firmware->size(gBt.ops.firmware->ctx, path, outBytes);
}

BOOL BtLinkFwRead(VOID *ctx, const CHAR8 *path, UINT32 offset, UINT8 *dst, UINT32 length)
{
    (VOID)ctx;
    if (gBt.ops.firmware == 0 || gBt.ops.firmware->read == 0) {
        return FALSE;
    }
    return gBt.ops.firmware->read(gBt.ops.firmware->ctx, path, offset, dst, length);
}

VOID BtLinkStep(VOID *ctx, UINT32 step, const CHAR8 *name)
{
    (VOID)ctx;
    gBt.qcaStep = (INT32)step;
    BtLog(kLogDebug, name);
}

/* ============================================================================================
 * Power, controller bring-up, teardown
 * ============================================================================================ */
BOOL BtPowerUp(VOID)
{
    BOOL needPowerOn = FALSE;
    INT32 rc;

    if (gBt.arb == 0) {
        BtLog(kLogError, "bt: no arbiter bound");
        return FALSE;
    }
    rc = qcomArbiterWcnAcquire(gBt.arb, QCOM_WCN_CLIENT_BT, &needPowerOn);
    if (rc != QCOM_OK) {
        BtLog(kLogError, "bt: wcn acquire failed");
        return FALSE;
    }
    gBt.railHeld = TRUE;
    if (needPowerOn != FALSE) {
        if (BtRpmhVoteRails(TRUE) == FALSE) {
            BtLog(kLogError, "bt: rail power on failed");
            return FALSE;
        }
        gBt.railsVoted = TRUE;
        ++gBt.railPowerOns;
    }
    if (BtGccUp() == FALSE) {
        return FALSE;
    }
    if (BtConfigureUartPins() == FALSE) {
        return FALSE;
    }
    if (BtBtEnEnable() == FALSE) {
        BtLog(kLogError, "bt: bt-en failed");
        return FALSE;
    }
    BtSleepMs(kPmuPowerUpMs);
    return TRUE;
}

BOOL BtUartUp(VOID)
{
    if (BtUartConfigure(kInitBaud, TRUE) == FALSE) {
        BtLog(kLogError, "bt: uart configure failed");
        return FALSE;
    }
    if (BtUartLoopbackTest() == FALSE) {
        return FALSE;
    }
    gBt.baud = kInitBaud;
    return TRUE;
}

BOOL BtControllerUp(VOID)
{
    QcaOptions options;
    QcaIo io;
    UINT8 privateAddress[6];

    BtZeroBytes(privateAddress, (UINTN)sizeof(privateAddress));
    qcaOptionsInit(&options);
    {
        UINT32 requested = featureGetParam(FEATURE_PARAM_BT_BAUD);
        UINT8 code = 0u;

        if (requested < kMinBaud) {
            requested = kMinBaud;
        }
        if (requested > kMaxBaud) {
            requested = kMaxBaud;
        }
        options.operBaud = qcaSelectBaud(requested, &code);
    }
    options.ibs = 0u;
    options.deepSleep = 0u;
    options.fallbackBoardId = 0u;
    options.nvmBuffer = gBt.nvmBuffer;
    options.nvmBufferBytes = (UINT32)sizeof(gBt.nvmBuffer);

    if (gBt.ops.address != 0 && gBt.ops.address->getAddress != 0) {
        if (gBt.ops.address->getAddress(gBt.ops.address->ctx, privateAddress) != FALSE &&
            addressValid(privateAddress) != FALSE) {
            for (UINT32 i = 0u; i < 6u; ++i) {
                options.privateAddress[i] = privateAddress[i];
            }
            options.flags |= kQcaOptPrivateAddress;
        }
    }
    if (gBt.ops.address != 0 && gBt.ops.address->getSeed != 0) {
        UINT32 seedLen = 0u;
        if (gBt.ops.address->getSeed(gBt.ops.address->ctx, options.seed,
                                     (UINT32)sizeof(options.seed), &seedLen) != FALSE &&
            seedLen >= 8u && seedLen <= (UINT32)sizeof(options.seed)) {
            options.seedLen = seedLen;
        }
    }
    if (options.seedLen < 8u) {
        for (UINT32 i = 0u; i < (UINT32)sizeof(kFallbackSeed); ++i) {
            options.seed[i] = kFallbackSeed[i];
        }
        options.seedLen = (UINT32)sizeof(kFallbackSeed);
    }
    for (UINT32 i = 0u; i < 6u; ++i) {
        privateAddress[i] = 0u;
    }
    qcaSetupInit(&gBt.qca, &options);
    BtZeroBytes(&options.privateAddress, (UINTN)sizeof(options.privateAddress));
    BtZeroBytes(options.seed, (UINTN)sizeof(options.seed));

    BtZeroBytes(&io, (UINTN)sizeof(io));
    io.send = BtLinkSend;
    io.drain = BtLinkDrain;
    io.pollEvent = BtLinkPollEvent;
    io.setBaud = BtLinkSetBaud;
    io.sleepMs = BtLinkSleepMs;
    io.fwSize = BtLinkFwSize;
    io.fwRead = BtLinkFwRead;
    io.step = BtLinkStep;
    gBt.qcaStep = (INT32)kStepReset0;
    gBt.qcaError = 0;

    for (UINT32 iterations = 0u; iterations < 32u; ++iterations) {
        const INT32 rc = qcaSetupStep(&gBt.qca, &io);
        if (rc == 1) {
            gBt.qcaStep = (INT32)kStepDone;
            gBt.qcaError = 0;
            gBt.controllerReady = TRUE;
            gBt.baud = gBt.qca.result.baud;
            gBt.rampatchBytes = gBt.qca.result.rampatchBytes;
            gBt.nvmBytes = gBt.qca.result.nvmBytes;
            gBt.boardId = gBt.qca.result.boardId;
            gBt.boardIdValid = (gBt.qca.result.boardIdRead != FALSE ||
                                gBt.qca.result.boardIdOverride != FALSE) ? TRUE : FALSE;
            gBt.addressKind = gBt.qca.result.addressKind;
            gBt.addressWritten = gBt.qca.result.addressWritten;
            gBt.addressVerified = gBt.qca.result.addressVerified;
            gBt.firmwareReady =
                (gBt.qca.result.rampatchBytes != 0u && gBt.qca.result.nvmBytes != 0u) ? TRUE
                                                                                      : FALSE;
            BtLog(kLogInfo, "bt: controller ready");
            return TRUE;
        }
        if (rc < 0) {
            gBt.qcaStep = (INT32)gBt.qca.result.step;
            gBt.qcaError = rc;
            BtLog(kLogError, qcaErrorName(rc));
            return FALSE;
        }
    }
    gBt.qcaError = kQcaErrTransport;
    return FALSE;
}

VOID BtTeardown(VOID)
{
    if (gBt.controllerReady != FALSE && gBt.uartReady != FALSE) {
        UINT8 frame[kH4MaxCommandFrame];
        const UINT32 length = h4EncodeCommand(frame, (UINT32)sizeof(frame), kOpPreShutdown, 0, 0u);
        if (length != 0u) {
            (VOID)BtLinkSend(0, frame, length);
        }
    }
    if (gBt.btEnHigh != FALSE) {
        (VOID)BtBtEnDisable();
    }
    if (gBt.railHeld != FALSE && gBt.arb != 0) {
        BOOL needPowerOff = FALSE;
        if (qcomArbiterWcnRelease(gBt.arb, QCOM_WCN_CLIENT_BT, &needPowerOff) == QCOM_OK) {
            if (needPowerOff != FALSE) {
                if (BtRpmhVoteRails(FALSE) != FALSE) {
                    ++gBt.railPowerOffs;
                } else {
                    BtLog(kLogWarn, "bt: rail power off failed");
                }
                gBt.railsVoted = FALSE;
            }
        }
        gBt.railHeld = FALSE;
    }
    gBt.controllerReady = FALSE;
    gBt.firmwareReady = FALSE;
    gBt.uartReady = FALSE;
    gBt.loopbackOk = FALSE;
    gBt.btEnHigh = FALSE;
    gBt.clocksOn = FALSE;
    gBt.rxPos = 0u;
    gBt.rxLen = 0u;
    gBt.evReady = FALSE;
    gBt.evLen = 0u;
    h4DecoderReset(&gBt.decoder);
    gBt.railsVoted = FALSE;
}

/* Clears runtime state while preserving the bound ops (and optionally the survey). */
VOID BtResetState(BOOL keepSurvey)
{
    BtOps ops = gBt.ops;
    const BOOL bound = gBt.opsBound;
    QcomBusArbiter *arb = gBt.arb;
    const BtSurvey survey = gBt.survey;
    const BOOL surveyValid = gBt.surveyValid;
    const UINT32 sleeps = gBt.sleeps;
    const UINT32 wakes = gBt.wakes;
    const INT32 qcaStep = gBt.qcaStep;
    const INT32 qcaError = gBt.qcaError;

    BtZeroBytes(&gBt, (UINTN)sizeof(gBt));
    gBt.ops = ops;
    gBt.opsBound = bound;
    gBt.arb = arb;
    gBt.sleeps = sleeps;
    gBt.wakes = wakes;
    if (keepSurvey != FALSE) {
        gBt.survey = survey;
        gBt.surveyValid = surveyValid;
        gBt.qcaStep = qcaStep;
        gBt.qcaError = qcaError;
    } else {
        gBt.qcaStep = (INT32)kStepReset0;
        gBt.qcaError = 0;
    }
    h4DecoderInit(&gBt.decoder);
}

} /* namespace */

/* ============================================================================================
 * Public C ABI
 * ============================================================================================ */
extern "C" VOID bt_bind_ops(const BtOps *ops)
{
    if (gBt.stage != DRV_STAGE_INERT || gBt.railHeld != FALSE || gBt.btEnHigh != FALSE ||
        gBt.controllerReady != FALSE) {
        bt_reset();
    }
    BtZeroBytes(&gBt.ops, (UINTN)sizeof(gBt.ops));
    gBt.opsBound = FALSE;
    gBt.arb = 0;
    BtResetState(FALSE);
    if (ops != 0) {
        gBt.ops = *ops;
        gBt.opsBound = (ops->rd32 != 0 && ops->wr32 != 0) ? TRUE : FALSE;
        gBt.arb = (ops->arbiter != 0 && gBt.opsBound != FALSE)
                      ? reinterpret_cast<QcomBusArbiter *>(ops->arbiter)
                      : 0;
    }
}

extern "C" BOOL bt_init(VOID)
{
    const UINT32 requested = (UINT32)featureGetStage(FEATURE_SW_BT);
    const DriverStage stage = (requested > (UINT32)DRV_STAGE_ACTIVE)
                                  ? DRV_STAGE_ACTIVE
                                  : static_cast<DriverStage>(requested);

    if (stage == DRV_STAGE_INERT) {
        gBt.stage = DRV_STAGE_INERT;
        gBt.sleeping = FALSE;
        return TRUE; /* zero ops / MMIO accesses */
    }
    if (gBt.opsBound == FALSE) {
        return FALSE;
    }
    BtResetState(FALSE);
    gBt.sleeping = FALSE;
    gBt.stage = DRV_STAGE_INERT;

    BtLog(kLogInfo, "bt: survey");
    BtRunSurvey();
    if (stage == DRV_STAGE_SURVEY) {
        gBt.stage = DRV_STAGE_SURVEY;
        return TRUE;
    }
    if (gBt.surveyValid == FALSE) {
        BtLog(kLogWarn, "bt: survey invalid");
        BtTeardown();
        BtResetState(TRUE);
        gBt.stage = DRV_STAGE_INERT;
        return FALSE;
    }
    if (BtPowerUp() == FALSE) {
        BtLog(kLogError, "bt: power up failed");
        BtTeardown();
        BtResetState(TRUE);
        gBt.stage = DRV_STAGE_INERT;
        return FALSE;
    }
    if (BtUartUp() == FALSE) {
        BtLog(kLogError, "bt: uart up failed");
        BtTeardown();
        BtResetState(TRUE);
        gBt.stage = DRV_STAGE_INERT;
        return FALSE;
    }
    gBt.stage = DRV_STAGE_INIT;
    if (stage == DRV_STAGE_INIT) {
        return TRUE;
    }
    if (BtControllerUp() == FALSE) {
        BtLog(kLogError, "bt: controller up failed");
        BtTeardown();
        BtResetState(TRUE);
        gBt.stage = DRV_STAGE_INERT;
        return FALSE;
    }
    gBt.stage = DRV_STAGE_ACTIVE;
    return TRUE;
}

extern "C" VOID bt_reset(VOID)
{
    BtTeardown();
    BtResetState(TRUE);
    gBt.stage = DRV_STAGE_INERT;
    gBt.sleeping = FALSE;
}

extern "C" DriverStage bt_stage(VOID)
{
    return gBt.stage;
}

extern "C" BOOL bt_get_survey(BtSurvey *outSurvey)
{
    if (outSurvey == 0) {
        return FALSE;
    }
    *outSurvey = gBt.survey;
    return gBt.surveyValid;
}

extern "C" BOOL bt_get_status(BtStatus *outStatus)
{
    if (outStatus == 0) {
        return FALSE;
    }
    BtZeroBytes(outStatus, (UINTN)sizeof(*outStatus));
    outStatus->stage = gBt.stage;
    outStatus->surveyValid = gBt.surveyValid;
    outStatus->sleeping = gBt.sleeping;
    outStatus->railHeld = gBt.railHeld;
    outStatus->railsVoted = gBt.railsVoted;
    outStatus->btEnHigh = gBt.btEnHigh;
    outStatus->clocksRunning = gBt.clocksOn;
    outStatus->uartReady = gBt.uartReady;
    outStatus->loopbackOk = gBt.loopbackOk;
    outStatus->controllerReady = gBt.controllerReady;
    outStatus->firmwareReady = gBt.firmwareReady;
    outStatus->ready = (gBt.stage == DRV_STAGE_ACTIVE && gBt.sleeping == FALSE &&
                        gBt.controllerReady != FALSE) ? TRUE : FALSE;
    outStatus->baud = gBt.baud;
    outStatus->serClkHz = gBt.serClkHz;
    outStatus->gccVoteReadback = gBt.gccVoteReadback;
    outStatus->railPowerOns = gBt.railPowerOns;
    outStatus->railPowerOffs = gBt.railPowerOffs;
    outStatus->btEnWrites = gBt.btEnWrites;
    outStatus->blockedWrites = gBt.blockedWrites;
    outStatus->hciCommands = gBt.qca.result.commandsSent;
    outStatus->hciEvents = gBt.hciEvents;
    outStatus->hciTimeouts = gBt.hciTimeouts;
    outStatus->qcaStep = gBt.qcaStep;
    outStatus->qcaError = gBt.qcaError;
    outStatus->rampatchBytes = gBt.rampatchBytes;
    outStatus->nvmBytes = gBt.nvmBytes;
    outStatus->boardId = gBt.boardId;
    outStatus->boardIdValid = gBt.boardIdValid;
    outStatus->addressKind = gBt.addressKind;
    outStatus->addressWritten = gBt.addressWritten;
    outStatus->addressVerified = gBt.addressVerified;
    outStatus->sleeps = gBt.sleeps;
    outStatus->wakes = gBt.wakes;
    return TRUE;
}

extern "C" BOOL bt_ready(VOID)
{
    return (gBt.stage == DRV_STAGE_ACTIVE && gBt.sleeping == FALSE &&
            gBt.controllerReady != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL bt_sleep(VOID)
{
    if (gBt.stage == DRV_STAGE_INERT) {
        gBt.sleeping = TRUE;
        return TRUE;
    }
    if (gBt.sleeping != FALSE) {
        return TRUE;
    }
    BtLog(kLogInfo, "bt: sleep");
    BtTeardown();
    gBt.sleeping = TRUE;
    ++gBt.sleeps;
    return TRUE;
}

extern "C" BOOL bt_wake(VOID)
{
    if (gBt.sleeping == FALSE) {
        return bt_ready();
    }
    BtLog(kLogInfo, "bt: wake");
    ++gBt.wakes;
    gBt.sleeping = FALSE;
    if (bt_init() == FALSE) {
        gBt.sleeping = (gBt.stage == DRV_STAGE_INERT) ? TRUE : FALSE;
        return FALSE;
    }
    return bt_ready();
}
