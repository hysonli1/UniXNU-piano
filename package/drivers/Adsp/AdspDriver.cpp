/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AdspDriver.cpp — L3 clean-room SM8750 ADSP driver core.
 *
 * Implements:
 *   - Stage 0 (DRV_STAGE_INERT): zero MMIO, zero reads/writes.
 *   - Stage 1 (DRV_STAGE_SURVEY): read-only survey strictly scoped to SMEM
 *     APPS-ADSP (0,2) and global (0xFFFE,0xFFFE) partitions, write-gated MMIO.
 *   - Stage 2 (DRV_STAGE_INIT): 20-step bring-up honoring piano-adsp-stop=N,
 *     PAS 36 (adsp_dtb.mdt) + PAS 1 (adsp.mdt) verifying unmappedBeforeAuth,
 *     HANDOVER proxy drop, GLINK (6 slots), QRTR v1 + ServLoc + 8-slot broker.
 *   - Stage 3 (DRV_STAGE_ACTIVE): PMIC GLINK AltMode/UCSI/Charger PD ServReg,
 *     fail-closed fatal latch (SMEM item 423, no auto-restart), sleep enter/exit.
 *
 * Zero heap allocation, zero static constructors (all large state lives in .bss),
 * zero floating point, zero weak_import, zero IOKit.
 */
#include "types.h"
#include "AdspDriver.h"
#include "time/ArchTimer.h"

struct AdspChannelHandle {
    BOOL                 used;
    BOOL                 isInternal;
    CHAR8                name[QCOM_GLINK_NAME];
    UINT32               intentSize;
    UINT32               intentCount;
    UINT8               *intentStorage;
    BOOL                 initiator;
    AdspChannelCallbacks cb;
    VOID                *ctx;
    QcomGlinkChannel    *glinkCh;
    UINT32               txHead;
    UINT32               txCount;
    UINT32               txLens[ADSP_CHANNEL_TX_QUEUE_DEPTH];
    UINT8                txData[ADSP_CHANNEL_TX_QUEUE_DEPTH][ADSP_MAX_MESSAGE];
};

namespace {

constexpr UINT32 kInternalIntentCount = 8u;
constexpr UINT32 kInternalIntentBytes = ADSP_MAX_MESSAGE;
constexpr UINT32 kDefaultQmpTimeoutMs = 1000u;
constexpr UINT32 kDefaultRpmhTimeoutUs = 100000u;
constexpr UINT32 kDefaultReadyTimeoutMs = 5000u;
constexpr UINT32 kDefaultMutexTries = 10000u;

struct AdspDriverState {
    BOOL               opsBound;
    AdspPlatformOps    ops;
    DriverStage        stage;
    INT32              bringupStep;
    INT32              lastError;
    BOOL               stoppedEarly;
    BOOL               readOnlyGate;
    UINT32             blockedWrites;

    /* SMEM & IPC handles */
    QcomSmem           smem;
    QcomSmemPartition  part;
    QcomSmemPartition  globalPart;
    BOOL               havePart;
    BOOL               haveGlobalPart;
    QcomSmp2p          smp2p;
    INT32              smp2pOutEntry;
    UINT32             slaveBits;
    BOOL               slaveFound;
    BOOL               doorbellsOn;
    QcomRegIo          ipccGateIo;
    QcomRegIo          rscGateIo;

    /* RPMh proxy rail state */
    QcomRpmhRscInfo    rscInfo;
    QcomRpmhTcsLayout  rscLayout;
    QcomRpmhPool       rscPool;
    QcomRpmhResource   lcx;
    QcomRpmhResource   lmx;
    BOOL               rscReady;
    BOOL               proxyVotesHeld;
    BOOL               handoverDropped;
    UINT32             proxyDropCount;

    /* PAS / MDT state (kept in .bss, never on stack) */
    QcomMdtImage       dtbMdt;
    QcomMdtImage       adspMdt;
    BOOL               dtbLoaded;
    BOOL               adspLoaded;
    QcomPasResult      dtbResult;
    QcomPasResult      adspResult;
    UINT8              metaBuf[ADSP_META_BUF_CAPACITY];

    /* GLINK / QRTR / Broker / PMIC GLINK (all in .bss) */
    QcomGlink          glink;
    BOOL               glinkStarted;
    BOOL               qrtrStarted;
    BOOL               pmicStarted;
    BOOL               servRegRequested;
    UINT32             linkGeneration;
    BOOL               glinkBrokenSeen;
    AdspChannelHandle  channels[ADSP_MAX_CHANNELS];
    AdspChannelHandle *ipcrtrCh;
    AdspChannelHandle *pmicCh;
    UINT8              ipcrtrIntents[kInternalIntentCount * kInternalIntentBytes];
    UINT8              pmicIntents[kInternalIntentCount * kInternalIntentBytes];
    AdspQrtr           qrtr;
    AdspQrtrBroker     broker;
    AdspPmicGlink      pmic;
    AdspPortEventCb    portCb;
    VOID              *portCbCtx;
    UINT8              servRegScratch[128];

    /* Health, fatal latch, sleep & survey */
    BOOL               fatalLatched;
    UINT32             fatalReports;
    UINT32             quietMask;
    BOOL               sleeping;
    CHAR8              crashReason[ADSP_HEALTH_CRASH_MAX];
    BOOL               hasSurvey;
    AdspSurvey         survey;
};

/* Strictly zero-initialized .bss (zero static constructors). */
AdspDriverState gAdsp;

VOID ZeroMem(VOID *dst, UINTN bytes)
{
    UINT8 *p = static_cast<UINT8 *>(dst);
    for (UINTN i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

VOID CopyMem(VOID *dst, const VOID *src, UINTN bytes)
{
    UINT8 *d = static_cast<UINT8 *>(dst);
    const UINT8 *s = static_cast<const UINT8 *>(src);
    for (UINTN i = 0u; i < bytes; ++i) {
        d[i] = s[i];
    }
}

UINT32 StrLenMax(const CHAR8 *s, UINT32 cap)
{
    UINT32 n = 0u;
    if (s == 0) {
        return 0u;
    }
    while (n < cap && s[n] != '\0') {
        ++n;
    }
    return n;
}

BOOL StrEq(const CHAR8 *a, const CHAR8 *b)
{
    UINT32 i = 0u;
    if (a == 0 || b == 0) {
        return FALSE;
    }
    while (a[i] != '\0' && a[i] == b[i]) {
        ++i;
    }
    return (a[i] == b[i]) ? TRUE : FALSE;
}

VOID CopyStrBounded(CHAR8 *dst, UINT32 cap, const CHAR8 *src)
{
    UINT32 i = 0u;
    if (dst == 0 || cap == 0u) {
        return;
    }
    if (src != 0) {
        while (i + 1u < cap && src[i] != '\0') {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

UINT64 NowContinuousUs(VOID)
{
    if (gAdsp.opsBound && gAdsp.ops.mmio.nowContinuousUs != 0) {
        return gAdsp.ops.mmio.nowContinuousUs(gAdsp.ops.mmio.timeCtx);
    }
    return archTimerNowUs();
}

UINT64 NowContinuousUsThunk(VOID *ctx)
{
    (VOID)ctx;
    return NowContinuousUs();
}

VOID DelayUs(VOID *ctx, UINT32 us)
{
    (VOID)ctx;
    if (gAdsp.opsBound && gAdsp.ops.mmio.delayUs != 0) {
        gAdsp.ops.mmio.delayUs(gAdsp.ops.mmio.timeCtx, us);
    }
}

VOID SleepMs(UINT32 ms)
{
    if (ms == 0u) {
        return;
    }
    if (gAdsp.opsBound && gAdsp.ops.mmio.sleepMs != 0) {
        gAdsp.ops.mmio.sleepMs(gAdsp.ops.mmio.timeCtx, ms);
    } else if (gAdsp.opsBound && gAdsp.ops.mmio.delayUs != 0) {
        gAdsp.ops.mmio.delayUs(gAdsp.ops.mmio.timeCtx, ms * 1000u);
    }
}

/* ---- Write-gated MMIO shims ------------------------------------------------------------- */
UINT32 IpccReadShim(VOID *ctx, UINT32 offset)
{
    (VOID)ctx;
    const AdspMmioWindows *m = &gAdsp.ops.mmio;
    if (m->ipccIoOverride.rd32 != 0) {
        return m->ipccIoOverride.rd32(m->ipccIoOverride.ctx, offset);
    }
    if (m->ipccBase == 0 || offset + 4u > m->ipccSize || (offset & 3u) != 0u) {
        return 0u;
    }
    return *reinterpret_cast<const volatile UINT32 *>(m->ipccBase + offset);
}

VOID IpccWriteShim(VOID *ctx, UINT32 offset, UINT32 value)
{
    (VOID)ctx;
    const AdspMmioWindows *m = &gAdsp.ops.mmio;
    if (gAdsp.readOnlyGate) {
        gAdsp.blockedWrites++;
        return;
    }
    if (m->ipccIoOverride.wr32 != 0) {
        m->ipccIoOverride.wr32(m->ipccIoOverride.ctx, offset, value);
        return;
    }
    if (m->ipccBase == 0 || offset + 4u > m->ipccSize || (offset & 3u) != 0u) {
        return;
    }
    *reinterpret_cast<volatile UINT32 *>(m->ipccBase + offset) = value;
}

UINT32 RscReadShim(VOID *ctx, UINT32 offset)
{
    (VOID)ctx;
    const AdspMmioWindows *m = &gAdsp.ops.mmio;
    if (m->rscIoOverride.rd32 != 0) {
        return m->rscIoOverride.rd32(m->rscIoOverride.ctx, offset);
    }
    if (m->rscDrv2Base == 0 || offset + 4u > m->rscDrv2Size || (offset & 3u) != 0u) {
        return 0u;
    }
    return *reinterpret_cast<const volatile UINT32 *>(m->rscDrv2Base + offset);
}

VOID RscWriteShim(VOID *ctx, UINT32 offset, UINT32 value)
{
    (VOID)ctx;
    const AdspMmioWindows *m = &gAdsp.ops.mmio;
    if (gAdsp.readOnlyGate) {
        gAdsp.blockedWrites++;
        return;
    }
    if (m->rscIoOverride.wr32 != 0) {
        m->rscIoOverride.wr32(m->rscIoOverride.ctx, offset, value);
        return;
    }
    if (m->rscDrv2Base == 0 || offset + 4u > m->rscDrv2Size || (offset & 3u) != 0u) {
        return;
    }
    *reinterpret_cast<volatile UINT32 *>(m->rscDrv2Base + offset) = value;
}

VOID BindGateIos(VOID)
{
    gAdsp.ipccGateIo.ctx = 0;
    gAdsp.ipccGateIo.rd32 = IpccReadShim;
    gAdsp.ipccGateIo.wr32 = IpccWriteShim;
    gAdsp.ipccGateIo.udelay = DelayUs;

    gAdsp.rscGateIo.ctx = 0;
    gAdsp.rscGateIo.rd32 = RscReadShim;
    gAdsp.rscGateIo.wr32 = RscWriteShim;
    gAdsp.rscGateIo.udelay = DelayUs;

    gAdsp.smem.base = gAdsp.ops.mmio.smemBase;
    gAdsp.smem.size = gAdsp.ops.mmio.smemSize;
}

BOOL ValidateWindows(const AdspMmioWindows *w)
{
    if (w == 0) {
        return FALSE;
    }
    if (w->smemBase == 0 || w->smemSize < ADSP_MIN_SMEM_SIZE) {
        return FALSE;
    }
    if (w->tcsrMutexBase == 0 || w->tcsrMutexSize < ADSP_MIN_TCSR_SIZE) {
        return FALSE;
    }
    if ((w->ipccIoOverride.rd32 == 0 || w->ipccIoOverride.wr32 == 0) &&
        (w->ipccBase == 0 || w->ipccSize < ADSP_MIN_IPCC_SIZE)) {
        return FALSE;
    }
    if (w->aossQmpBase == 0 || w->aossQmpSize < ADSP_MIN_AOSS_QMP_SIZE) {
        return FALSE;
    }
    if ((w->rscIoOverride.rd32 == 0 || w->rscIoOverride.wr32 == 0) &&
        (w->rscDrv2Base == 0 || w->rscDrv2Size < ADSP_MIN_RSC_DRV2_SIZE)) {
        return FALSE;
    }
    if (w->cmdDbBase == 0 || w->cmdDbSize < ADSP_MIN_CMD_DB_SIZE) {
        return FALSE;
    }
    return TRUE;
}

/* ---- Bounded SMEM item 423 crash reader (APPS-ADSP (0,2) then global) ------------------- */
VOID ReadCrashReason(CHAR8 *out, UINT32 cap)
{
    UINT32 offset = 0u;
    UINT32 size = 0u;
    INT32 rc = QcomSmemMissing;

    if (out == 0 || cap == 0u) {
        return;
    }
    out[0] = '\0';
    if (gAdsp.smem.base == 0) {
        return;
    }
    if (gAdsp.havePart) {
        rc = qcom_smem_find(&gAdsp.smem, &gAdsp.part, ADSP_SMEM_ITEM_CRASH_REASON,
                            &offset, &size);
    }
    if (rc != QcomSmemOk && gAdsp.haveGlobalPart) {
        rc = qcom_smem_find(&gAdsp.smem, &gAdsp.globalPart, ADSP_SMEM_ITEM_CRASH_REASON,
                            &offset, &size);
    }
    if (rc != QcomSmemOk || size == 0u || offset >= gAdsp.smem.size) {
        return;
    }
    UINT32 limit = cap - 1u;
    if (size < limit) {
        limit = size;
    }
    if (limit > gAdsp.smem.size - offset) {
        limit = gAdsp.smem.size - offset;
    }
    UINT32 pos = 0u;
    while (pos < limit) {
        const UINT32 absOff = offset + pos;
        const UINT32 word = qcom_smem_read32(&gAdsp.smem, absOff & ~3u);
        const CHAR8 ch = (CHAR8)((word >> ((absOff & 3u) * 8u)) & 0xFFu);
        if (ch == '\0') {
            break;
        }
        out[pos++] = ch;
    }
    out[pos] = '\0';
}

/* ---- Stage 1 read-only survey (strictly (0,2) and (0xFFFE,0xFFFE) SMEM) ----------------- */
BOOL RunSurveyInternal(AdspSurvey *out)
{
    const BOOL prevGate = gAdsp.readOnlyGate;
    UINT32 offset = 0u;
    UINT32 size = 0u;
    UINT32 bits = 0u;
    const UINT16 items[6] = {
        ADSP_SMEM_ITEM_SMP2P_IN,
        ADSP_SMEM_ITEM_SMP2P_OUT,
        ADSP_SMEM_ITEM_GLINK_DESC,
        ADSP_SMEM_ITEM_GLINK_TX,
        ADSP_SMEM_ITEM_GLINK_RX,
        ADSP_SMEM_ITEM_CRASH_REASON,
    };

    if (out == 0 || !gAdsp.opsBound) {
        return FALSE;
    }
    ZeroMem(out, sizeof(*out));
    gAdsp.readOnlyGate = TRUE;
    BindGateIos();

    out->smemPartRc = qcom_smem_partition(&gAdsp.smem, QCOM_SMEM_HOST_APPS,
                                          ADSP_SMEM_REMOTE_PID, &gAdsp.part);
    gAdsp.havePart = (out->smemPartRc == QcomSmemOk) ? TRUE : FALSE;

    if (qcom_smem_partition(&gAdsp.smem, QCOM_SMEM_HOST_GLOBAL,
                            QCOM_SMEM_HOST_GLOBAL, &gAdsp.globalPart) == QcomSmemOk) {
        gAdsp.haveGlobalPart = TRUE;
        out->globalPartFound = TRUE;
        out->itemMask |= ADSP_SURVEY_ITEM_GLOBAL_PART;
    } else {
        gAdsp.haveGlobalPart = FALSE;
    }

    if (gAdsp.havePart) {
        for (UINT32 i = 0u; i < 6u; ++i) {
            if (qcom_smem_find(&gAdsp.smem, &gAdsp.part, items[i], &offset, &size) == QcomSmemOk) {
                out->itemMask |= BIT(i);
            }
        }
        if (qcom_smp2p_read_smem_entry(&gAdsp.smem, &gAdsp.part, ADSP_SMEM_ITEM_SMP2P_IN,
                                       QCOM_SMEM_HOST_APPS, ADSP_SMEM_REMOTE_PID,
                                       ADSP_SMP2P_IN_ENTRY, &bits, 0, 0) != 0) {
            out->slaveFound = TRUE;
            out->slaveBits = bits;
            gAdsp.slaveFound = TRUE;
            gAdsp.slaveBits = bits;
        }
    }

    out->qmpProbeRc = qcom_qmp_probe(
        reinterpret_cast<const volatile UINT32 *>(gAdsp.ops.mmio.aossQmpBase),
        gAdsp.ops.mmio.aossQmpSize, &out->qmp);

    out->rscProbeRc = qcomRpmhRscProbe(&gAdsp.rscGateIo, 0u, &out->rsc);
    if (out->rscProbeRc == QCOM_OK) {
        gAdsp.rscInfo = out->rsc;
    }

    ReadCrashReason(out->crashReason, sizeof(out->crashReason));
    CopyStrBounded(gAdsp.crashReason, sizeof(gAdsp.crashReason), out->crashReason);

    out->blockedWrites = gAdsp.blockedWrites;
    out->valid = TRUE;
    gAdsp.survey = *out;
    gAdsp.hasSurvey = TRUE;
    gAdsp.readOnlyGate = prevGate;
    return TRUE;
}

/* ---- RPMh proxy vote helpers ------------------------------------------------------------ */
INT32 SendProxyVotes(UINT32 lcxVote, UINT32 lmxVote)
{
    QcomRpmhCmd cmds[2];
    QcomRpmhResult res;
    UINT32 lcxIdx = 0u;
    UINT32 lmxIdx = 0u;
    INT32 rc;

    if (!gAdsp.rscReady || !gAdsp.lcx.valid || !gAdsp.lmx.valid) {
        return QCOM_ERR_NODEV;
    }
    if (qcomRpmhLevelIndex(&gAdsp.lcx, lcxVote, &lcxIdx, 0) != QCOM_OK ||
        qcomRpmhLevelIndex(&gAdsp.lmx, lmxVote, &lmxIdx, 0) != QCOM_OK) {
        return QCOM_ERR_RANGE;
    }
    cmds[0].addr = gAdsp.lcx.address;
    cmds[0].data = lcxIdx;
    cmds[0].waitForCompletion = TRUE;
    cmds[1].addr = gAdsp.lmx.address;
    cmds[1].data = lmxIdx;
    cmds[1].waitForCompletion = TRUE;

    const UINT32 timeoutUs = (gAdsp.ops.rpmhTimeoutUs != 0u)
                                 ? gAdsp.ops.rpmhTimeoutUs
                                 : kDefaultRpmhTimeoutUs;
    rc = qcomRpmhSendActive(&gAdsp.rscGateIo, 0u, &gAdsp.rscLayout,
                            &gAdsp.rscPool, cmds, 2u, timeoutUs, 100u, &res);
    return rc;
}

VOID DropProxyVotes(BOOL fromHandover)
{
    if (!gAdsp.proxyVotesHeld) {
        return;
    }
    (VOID)SendProxyVotes(0u, 0u);
    gAdsp.proxyVotesHeld = FALSE;
    gAdsp.proxyDropCount++;
    if (fromHandover) {
        gAdsp.handoverDropped = TRUE;
    }
}

/* ---- Doorbell helpers ------------------------------------------------------------------- */
INT32 KickSmp2p(VOID *ctx)
{
    (VOID)ctx;
    return qcomIpccSend(&gAdsp.ipccGateIo, QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);
}

VOID KickGlink(VOID *ctx)
{
    (VOID)ctx;
    (VOID)qcomIpccSend(&gAdsp.ipccGateIo, QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP);
}

VOID KickAop(VOID *ctx)
{
    (VOID)ctx;
    (VOID)qcomIpccSend(&gAdsp.ipccGateIo, QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP);
}

UINT32 DrainDoorbells(VOID)
{
    UINT32 ids[16];
    UINT32 count = 0u;
    UINT32 mask = 0u;

    if (!gAdsp.doorbellsOn) {
        return 0u;
    }
    if (qcomIpccDrain(&gAdsp.ipccGateIo, ids, (UINT32)ARRAY_SIZE(ids), &count) <= 0) {
        return 0u;
    }
    const UINT32 dbGlink = qcomIpccDoorbellId(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP);
    const UINT32 dbSmp2p = qcomIpccDoorbellId(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);
    const UINT32 dbAop   = qcomIpccDoorbellId(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP);
    for (UINT32 i = 0u; i < count; ++i) {
        if (ids[i] == dbSmp2p) {
            mask |= BIT(0);
        } else if (ids[i] == dbGlink) {
            mask |= BIT(1);
        } else if (ids[i] == dbAop) {
            mask |= BIT(2);
        }
    }
    return mask;
}

/* ---- Fail-closed fatal latch ------------------------------------------------------------ */
VOID LatchFatal(VOID)
{
    const BOOL firstFatal = !gAdsp.fatalLatched;

    gAdsp.fatalLatched = TRUE;
    gAdsp.fatalReports++;
    if (firstFatal) {
        gAdsp.linkGeneration++;
    }
    gAdsp.quietMask |= ADSP_QUIET_FATAL;
    ReadCrashReason(gAdsp.crashReason, sizeof(gAdsp.crashReason));
    if (gAdsp.crashReason[0] == '\0') {
        CopyStrBounded(gAdsp.crashReason, sizeof(gAdsp.crashReason), "fatal");
    }
    adspPmicGlinkResetLink(&gAdsp.pmic);
    DropProxyVotes(FALSE);
}

VOID ServiceSmp2p(VOID)
{
    UINT32 offset = 0u;
    UINT32 size = 0u;
    UINT32 value = 0u;
    UINT32 changed = 0u;

    if (!gAdsp.havePart || gAdsp.smp2p.out == 0) {
        return;
    }
    if (gAdsp.smp2p.in == 0) {
        if (qcom_smem_find(&gAdsp.smem, &gAdsp.part, ADSP_SMEM_ITEM_SMP2P_IN,
                           &offset, &size) == QcomSmemOk &&
            size >= QCOM_SMP2P_ITEM_BYTES) {
            gAdsp.smp2p.in = reinterpret_cast<volatile UINT32 *>(gAdsp.smem.base + offset);
        } else {
            return;
        }
    }
    if (qcom_smp2p_service(&gAdsp.smp2p, ADSP_SMP2P_IN_ENTRY, &value, &changed) != 0) {
        (VOID)KickSmp2p(0);
    }
    gAdsp.slaveFound = TRUE;
    gAdsp.slaveBits = value;

    if ((changed & value & ADSP_SMP2P_BIT_FATAL) != 0u) {
        LatchFatal();
    } else if ((value & ADSP_SMP2P_BIT_FATAL) != 0u && !gAdsp.fatalLatched) {
        LatchFatal();
    }

    if ((value & ADSP_SMP2P_BIT_HANDOVER) != 0u && !gAdsp.handoverDropped) {
        DropProxyVotes(TRUE);
    }
}

/* ---- Channel queue helpers (reserved slots for driver traffic) -------------------------- */
INT32 EnqueueChannelTx(AdspChannelHandle *ch, const VOID *data, UINT32 length, UINT32 keepFree)
{
    UINT32 tail;

    if (ch == 0 || !ch->used || data == 0 || length == 0u || length > ADSP_MAX_MESSAGE) {
        return -2;
    }
    if (ch->txCount + keepFree >= ADSP_CHANNEL_TX_QUEUE_DEPTH) {
        return -1;
    }
    tail = (ch->txHead + ch->txCount) % ADSP_CHANNEL_TX_QUEUE_DEPTH;
    CopyMem(ch->txData[tail], data, length);
    ch->txLens[tail] = length;
    ch->txCount++;
    return 0;
}

INT32 QrtrSendThunk(VOID *ctx, const UINT8 *pkt, UINT32 length, UINT32 keepFree)
{
    (VOID)ctx;
    if (gAdsp.ipcrtrCh == 0) {
        return -1;
    }
    return EnqueueChannelTx(gAdsp.ipcrtrCh, pkt, length, keepFree);
}

INT32 PmicSendThunk(VOID *ctx, const UINT8 *data, UINT32 length)
{
    (VOID)ctx;
    if (gAdsp.pmicCh == 0) {
        return -1;
    }
    return EnqueueChannelTx(gAdsp.pmicCh, data, length, 0u);
}

VOID MaybeRequestServReg(VOID)
{
    if (!gAdsp.qrtrStarted || gAdsp.servRegRequested || !gAdsp.qrtr.helloReceived) {
        return;
    }
    for (UINT32 i = 0u; i < gAdsp.qrtr.remoteCount; ++i) {
        const AdspQrtrRemoteServer *s = &gAdsp.qrtr.remote[i];
        if (s->service == ADSP_SERVREG_SERVICE &&
            ((s->instance >> 8) == ADSP_SERVREG_ADSP_INSTANCE ||
             s->instance == ADSP_SERVREG_ADSP_INSTANCE)) {
            const UINT16 txn = (gAdsp.pmic.servRegTxn == 0u) ? 1u : gAdsp.pmic.servRegTxn++;
            const UINT32 len = adspServRegBuildRegister(gAdsp.servRegScratch,
                                                        sizeof(gAdsp.servRegScratch),
                                                        txn, ADSP_SERVREG_CHARGER_PD_PATH);
            if (len != 0u &&
                adspQrtrSendDataKeep(&gAdsp.qrtr, ADSP_QRTR_SERVREG_PORT,
                                     s->node, s->port, gAdsp.servRegScratch, len, 0u) == 0) {
                gAdsp.servRegRequested = TRUE;
            }
            break;
        }
    }
}

VOID ServRegRxThunk(VOID *ctx, UINT32 localPort, UINT32 srcNode, UINT32 srcPort,
                    const UINT8 *data, UINT32 length)
{
    (VOID)ctx;
    const INT32 ackLen = adspPmicGlinkHandleServReg(&gAdsp.pmic, data, length,
                                                    gAdsp.servRegScratch,
                                                    sizeof(gAdsp.servRegScratch));
    if (ackLen > 0) {
        (VOID)adspQrtrSendDataKeep(&gAdsp.qrtr, localPort, srcNode, srcPort,
                                   gAdsp.servRegScratch, (UINT32)ackLen, 0u);
    }
}

VOID IpcrtrStateCb(VOID *ctx, BOOL up)
{
    (VOID)ctx;
    if (up) {
        if (!gAdsp.qrtrStarted) {
            adspQrtrInit(&gAdsp.qrtr, ADSP_QRTR_LOCAL_NODE, QrtrSendThunk, 0);
            (VOID)adspQrtrEnableServLoc(&gAdsp.qrtr, 0, 0u);
            (VOID)adspQrtrAddClient(&gAdsp.qrtr, ADSP_QRTR_SERVREG_PORT, ServRegRxThunk, 0);
            adspQrtrBrokerBindExisting(&gAdsp.broker, &gAdsp.qrtr);
            gAdsp.qrtrStarted = TRUE;
        }
        (VOID)adspQrtrStart(&gAdsp.qrtr);
    } else {
        gAdsp.servRegRequested = FALSE;
        gAdsp.qrtr.helloReceived = FALSE;
        gAdsp.qrtr.remoteCount = 0u;
        gAdsp.qrtr.brokerDirty = TRUE;
    }
}

VOID IpcrtrRxCb(VOID *ctx, const UINT8 *data, UINT32 length)
{
    (VOID)ctx;
    if (!gAdsp.qrtrStarted) {
        return;
    }
    (VOID)adspQrtrReceive(&gAdsp.qrtr, data, length);
    MaybeRequestServReg();
}

VOID PmicStateCb(VOID *ctx, BOOL up)
{
    (VOID)ctx;
    if (up && gAdsp.stage == DRV_STAGE_ACTIVE) {
        if (!gAdsp.pmicStarted) {
            gAdsp.pmicStarted = TRUE;
        }
        (VOID)adspPmicGlinkSendAltModeEnable(&gAdsp.pmic);
        (VOID)adspPmicGlinkSendUcsiRead(&gAdsp.pmic);
    } else if (!up) {
        adspPmicGlinkResetLink(&gAdsp.pmic);
    }
}

VOID PmicRxCb(VOID *ctx, const UINT8 *data, UINT32 length)
{
    (VOID)ctx;
    if (gAdsp.stage == DRV_STAGE_ACTIVE) {
        (VOID)adspPmicGlinkHandleMessage(&gAdsp.pmic, data, length);
    }
}

VOID GlinkStateGlue(VOID *ctx, QcomGlinkChannel *gch, UINT8 up)
{
    AdspChannelHandle *ch = static_cast<AdspChannelHandle *>(ctx);
    (VOID)gch;
    if (ch == 0 || !ch->used) {
        return;
    }
    if (!up) {
        gAdsp.linkGeneration++;
    } else if (gAdsp.bringupStep >= ADSP_STEP_GLINK && gAdsp.bringupStep < ADSP_STEP_CHANNEL_UP) {
        gAdsp.bringupStep = ADSP_STEP_CHANNEL_UP;
    }
    if (ch->cb.onState != 0) {
        ch->cb.onState(ch->ctx, (up != 0u) ? TRUE : FALSE);
    }
}

VOID GlinkRxGlue(VOID *ctx, QcomGlinkChannel *gch, const UINT8 *data, UINT32 length)
{
    AdspChannelHandle *ch = static_cast<AdspChannelHandle *>(ctx);
    (VOID)gch;
    if (ch == 0 || !ch->used) {
        return;
    }
    if (ch->cb.onReceive != 0) {
        ch->cb.onReceive(ch->ctx, data, length);
    }
}

VOID RegisterGlinkChannels(VOID)
{
    const QcomGlinkClient glue = { GlinkStateGlue, GlinkRxGlue };

    if (!gAdsp.glinkStarted) {
        return;
    }
    for (UINT32 i = 0u; i < ADSP_MAX_CHANNELS; ++i) {
        AdspChannelHandle *ch = &gAdsp.channels[i];
        if (!ch->used || ch->glinkCh != 0) {
            continue;
        }
        ch->glinkCh = qcom_glink_channel(&gAdsp.glink, ch->name, ch->intentSize,
                                         ch->intentCount, ch->intentStorage,
                                         &glue, ch, ch->initiator ? 1u : 0u);
    }
}

VOID PumpChannelQueues(VOID)
{
    if (!gAdsp.glinkStarted || gAdsp.glink.broken != 0u) {
        return;
    }
    for (UINT32 round = 0u; round < ADSP_CHANNEL_TX_QUEUE_DEPTH; ++round) {
        BOOL progressed = FALSE;
        for (UINT32 i = 0u; i < ADSP_MAX_CHANNELS; ++i) {
            AdspChannelHandle *ch = &gAdsp.channels[i];
            if (!ch->used || ch->glinkCh == 0 || !ch->glinkCh->up || ch->txCount == 0u) {
                continue;
            }
            const INT32 rc = qcom_glink_send(&gAdsp.glink, ch->glinkCh,
                                             ch->txData[ch->txHead],
                                             ch->txLens[ch->txHead]);
            if (rc == QcomGlinkOk) {
                ch->txHead = (ch->txHead + 1u) % ADSP_CHANNEL_TX_QUEUE_DEPTH;
                ch->txCount--;
                progressed = TRUE;
            }
        }
        if (!progressed) {
            break;
        }
    }
}

VOID ServiceGlink(VOID)
{
    UINT32 offset = 0u;
    UINT32 size = 0u;

    if (!gAdsp.glinkStarted) {
        return;
    }
    if (gAdsp.glink.rx.data == 0 && gAdsp.havePart) {
        if (qcom_smem_find(&gAdsp.smem, &gAdsp.part, ADSP_SMEM_ITEM_GLINK_RX,
                           &offset, &size) == QcomSmemOk && size >= 64u) {
            qcom_glink_set_rx(&gAdsp.glink, gAdsp.smem.base + offset, size);
        }
    }
    RegisterGlinkChannels();
    (VOID)qcom_glink_poll(&gAdsp.glink);
    if (gAdsp.glink.broken != 0u && !gAdsp.glinkBrokenSeen) {
        gAdsp.glinkBrokenSeen = TRUE;
        gAdsp.linkGeneration++;
    }
    if (gAdsp.glink.version_acked != 0u && gAdsp.bringupStep >= ADSP_STEP_READY &&
        gAdsp.bringupStep < ADSP_STEP_GLINK) {
        gAdsp.bringupStep = ADSP_STEP_GLINK;
    }
    PumpChannelQueues();
    (VOID)qcom_glink_poll(&gAdsp.glink);

    for (UINT32 i = 0u; i < ADSP_MAX_CHANNELS; ++i) {
        if (gAdsp.channels[i].used && gAdsp.channels[i].glinkCh != 0 &&
            gAdsp.channels[i].glinkCh->up != 0u) {
            if (gAdsp.bringupStep >= ADSP_STEP_GLINK &&
                gAdsp.bringupStep < ADSP_STEP_CHANNEL_UP) {
                gAdsp.bringupStep = ADSP_STEP_CHANNEL_UP;
            }
            break;
        }
    }
    if (gAdsp.qrtrStarted) {
        (VOID)adspQrtrPoll(&gAdsp.qrtr);
        MaybeRequestServReg();
    }
    if (gAdsp.stage == DRV_STAGE_ACTIVE) {
        adspPmicGlinkPoll(&gAdsp.pmic);
    }
}

/* ---- Internal channel allocation -------------------------------------------------------- */
AdspChannelHandle *AllocChannelSlot(const CHAR8 *name, UINT32 intentSize, UINT32 intentCount,
                                    UINT8 *intentStorage, BOOL initiator,
                                    const AdspChannelCallbacks *cb, VOID *ctx,
                                    BOOL isInternal)
{
    UINT32 usedTotal = 0u;
    UINT32 usedExternal = 0u;
    AdspChannelHandle *freeSlot = 0;

    if (name == 0 || name[0] == '\0' || StrLenMax(name, QCOM_GLINK_NAME) >= QCOM_GLINK_NAME ||
        intentSize == 0u || intentCount == 0u ||
        intentCount > QCOM_GLINK_MAX_LOCAL_INTENTS || intentStorage == 0) {
        return 0;
    }
    for (UINT32 i = 0u; i < ADSP_MAX_CHANNELS; ++i) {
        AdspChannelHandle *ch = &gAdsp.channels[i];
        if (ch->used) {
            if (StrEq(ch->name, name)) {
                return 0; /* duplicate channel name refused */
            }
            usedTotal++;
            if (!ch->isInternal) {
                usedExternal++;
            }
        } else if (freeSlot == 0) {
            freeSlot = ch;
        }
    }
    if (freeSlot == 0 || usedTotal >= ADSP_MAX_CHANNELS) {
        return 0;
    }
    if (!isInternal && usedExternal >= (ADSP_MAX_CHANNELS - 2u)) {
        return 0; /* reserve 2 slots for IPCRTR + PMIC_RTR_ADSP_APPS */
    }
    ZeroMem(freeSlot, sizeof(*freeSlot));
    freeSlot->used = TRUE;
    freeSlot->isInternal = isInternal;
    CopyStrBounded(freeSlot->name, sizeof(freeSlot->name), name);
    freeSlot->intentSize = intentSize;
    freeSlot->intentCount = intentCount;
    freeSlot->intentStorage = intentStorage;
    freeSlot->initiator = initiator;
    if (cb != 0) {
        freeSlot->cb = *cb;
    }
    freeSlot->ctx = ctx;
    return freeSlot;
}

VOID EnsureInternalChannels(VOID)
{
    if (gAdsp.ipcrtrCh == 0) {
        const AdspChannelCallbacks cb = { IpcrtrStateCb, IpcrtrRxCb };
        gAdsp.ipcrtrCh = AllocChannelSlot(ADSP_GLINK_CH_IPCRTR, kInternalIntentBytes,
                                          kInternalIntentCount, gAdsp.ipcrtrIntents,
                                          FALSE, &cb, 0, TRUE);
    }
    if (gAdsp.pmicCh == 0) {
        const AdspChannelCallbacks cb = { PmicStateCb, PmicRxCb };
        gAdsp.pmicCh = AllocChannelSlot(ADSP_GLINK_CH_PMIC, kInternalIntentBytes,
                                        kInternalIntentCount, gAdsp.pmicIntents,
                                        TRUE, &cb, 0, TRUE);
    }
}

/* ---- SMEM item allocation under TCSR mutex 3 -------------------------------------------- */
INT32 AllocSmemItemLocked(UINT16 item, UINT32 bytes, UINT32 *outOffset, UINT32 *outSize)
{
    INT32 rc;

    if (!gAdsp.havePart) {
        return QcomSmemNoPartition;
    }
    if (qcom_smem_find(&gAdsp.smem, &gAdsp.part, item, outOffset, outSize) == QcomSmemOk) {
        return QcomSmemOk;
    }
    if (!qcom_smem_hw_lock(gAdsp.ops.mmio.tcsrMutexBase,
                           QCOM_SOC_TCSR_SMEM_MUTEX, kDefaultMutexTries)) {
        return QCOM_ERR_BUSY;
    }
    rc = qcom_smem_alloc(&gAdsp.smem, &gAdsp.part, item, bytes);
    qcom_smem_hw_unlock(gAdsp.ops.mmio.tcsrMutexBase, QCOM_SOC_TCSR_SMEM_MUTEX);
    if (rc != QcomSmemOk && rc != QcomSmemExists) {
        return rc;
    }
    return qcom_smem_find(&gAdsp.smem, &gAdsp.part, item, outOffset, outSize);
}

/* ---- PAS image bring-up (steps 8..12 for DTB, 13..17 for ADSP) -------------------------- */
INT32 PasBufferRead(VOID *ctx, UINT64 offset, VOID *to, BYTES length)
{
    const AdspFirmwareImageDesc *d = static_cast<const AdspFirmwareImageDesc *>(ctx);
    if (d == 0 || d->mdtBuffer == 0 || to == 0 ||
        offset > d->mdtBufferSize || (UINT64)length > d->mdtBufferSize - offset) {
        return QCOM_ERR_IO;
    }
    CopyMem(to, static_cast<const UINT8 *>(d->mdtBuffer) + offset, length);
    return QCOM_OK;
}

BOOL ShouldStopBefore(INT32 step, UINT32 stopParam)
{
    if (stopParam != 0u && step >= (INT32)stopParam) {
        gAdsp.stoppedEarly = TRUE;
        return TRUE;
    }
    return FALSE;
}

/* Returns: 0 = fully loaded & authenticated, 1 = cleanly stopped early, <0 = error. */
INT32 BringupPasImage(QcomMdtImage *mdt, const AdspFirmwareImageDesc *fw,
                      UINT32 pasId, UINT64 carveoutPa, UINT64 carveoutSize,
                      INT32 firstStep, UINT32 stopParam,
                      QcomPasResult *outRes, BOOL *outAuthDone)
{
    QcomPasRequest req;
    INT32 rc;
    VOID *metaVa;
    UINT64 metaPa;
    UINT64 metaCap;

    *outAuthDone = FALSE;
    ZeroMem(outRes, sizeof(*outRes));
    ZeroMem(mdt, sizeof(*mdt));

    if (ShouldStopBefore(firstStep, stopParam)) {
        return 1;
    }

    if (fw->mdtBuffer != 0 && fw->mdtBufferSize != 0u) {
        rc = qcom_mdt_parse_buffer(mdt, fw->mdtBuffer, fw->mdtBufferSize);
    } else if (fw->mdtRead != 0 && fw->fileSize != 0u) {
        rc = qcom_mdt_parse(mdt, fw->fileSize, fw->mdtRead, fw->mdtCtx);
    } else {
        return QCOM_ERR_ARG;
    }
    if (rc != QcomMdtOk) {
        return rc;
    }
    rc = qcom_mdt_check_carveout(mdt, carveoutPa, carveoutSize);
    if (rc != QcomMdtOk) {
        return rc;
    }

    metaVa = (gAdsp.ops.metadataVa != 0) ? gAdsp.ops.metadataVa : gAdsp.metaBuf;
    metaCap = (gAdsp.ops.metadataVa != 0) ? gAdsp.ops.metadataCapacity
                                          : (UINT64)sizeof(gAdsp.metaBuf);
    metaPa = (gAdsp.ops.metadataVa != 0) ? gAdsp.ops.metadataPa
                                         : (UINT64)(UINTPTR)gAdsp.metaBuf;

    ZeroMem(&req, sizeof(req));
    req.pasId = pasId;
    req.carveoutPa = carveoutPa;
    req.carveoutSize = carveoutSize;
    req.image = mdt;
    req.mdtRead = fw->mdtRead;
    req.mdtCtx = fw->mdtCtx;
    req.mdtBuffer = fw->mdtBuffer;
    req.mdtBufferSize = fw->mdtBufferSize;
    req.metadataVa = metaVa;
    req.metadataPa = metaPa;
    req.metadataCapacity = metaCap;

    const INT32 authStep = firstStep + 4;
    if (stopParam == 0u || (INT32)stopParam > authStep) {
        /* Full load via L1 qcomPasLoad(); strictly enforce unmappedBeforeAuth. */
        rc = qcomPasLoad(&req, &gAdsp.ops.pasOps, outRes);
        if (rc != QCOM_OK) {
            return rc;
        }
        if (!outRes->unmappedBeforeAuth || !outRes->authIssued) {
            return QCOM_ERR_STATE;
        }
        gAdsp.bringupStep = authStep;
        *outAuthDone = TRUE;
        return 0;
    }

    /* Partial bring-up stopping cleanly before stopParam (inside firstStep+1..authStep). */
    const UINT64 metaLen = qcom_mdt_metadata_size(mdt);
    if (metaLen == 0u || metaLen > metaCap) {
        return QCOM_ERR_RANGE;
    }
    if (fw->mdtBuffer != 0) {
        rc = qcom_mdt_metadata_buffer(mdt, fw->mdtBuffer, fw->mdtBufferSize,
                                      static_cast<UINT8 *>(metaVa), metaCap);
    } else {
        rc = qcom_mdt_metadata(mdt, fw->mdtRead, fw->mdtCtx,
                               static_cast<UINT8 *>(metaVa), metaCap);
    }
    if (rc != QcomMdtOk) {
        return rc;
    }
    outRes->metadataBytes = metaLen;
    gAdsp.bringupStep = firstStep; /* META */

    if (ShouldStopBefore(firstStep + 1, stopParam)) {
        return 1;
    }
    const QcomPasOps *pops = &gAdsp.ops.pasOps;
    if (pops->map == 0 || pops->unmap == 0 || pops->load == 0 || pops->zero == 0) {
        return QCOM_ERR_ARG;
    }
    rc = pops->map(pops->ctx, carveoutPa, carveoutSize);
    if (rc != QCOM_OK) {
        return rc;
    }
    QcomScmResult scm;
    rc = qcomScmPasInitImage(pasId, metaPa, &scm);
    if (rc != QCOM_OK) {
        pops->unmap(pops->ctx, carveoutPa, carveoutSize);
        return rc;
    }
    outRes->steps++;
    gAdsp.bringupStep = firstStep + 1; /* INIT */

    if (ShouldStopBefore(firstStep + 2, stopParam)) {
        pops->unmap(pops->ctx, carveoutPa, carveoutSize);
        return 1;
    }
    rc = qcomScmPasMemSetup(pasId, carveoutPa, mdt->aligned_span, &scm);
    if (rc != QCOM_OK) {
        pops->unmap(pops->ctx, carveoutPa, carveoutSize);
        return rc;
    }
    outRes->steps++;
    gAdsp.bringupStep = firstStep + 2; /* SETUP */

    if (ShouldStopBefore(firstStep + 3, stopParam)) {
        pops->unmap(pops->ctx, carveoutPa, carveoutSize);
        return 1;
    }
    QcomMdtReadFn pieceRead = (fw->mdtBuffer != 0) ? PasBufferRead : fw->mdtRead;
    VOID *pieceCtx = (fw->mdtBuffer != 0) ? const_cast<AdspFirmwareImageDesc *>(fw) : fw->mdtCtx;
    const UINT32 pieces = qcom_mdt_piece_count(mdt);
    for (UINT32 idx = 0u; idx < pieces; ++idx) {
        QcomMdtPiece piece;
        if (qcom_mdt_piece_layout(mdt, idx, &piece) != QcomMdtOk) {
            pops->unmap(pops->ctx, carveoutPa, carveoutSize);
            return QCOM_ERR_PROTOCOL;
        }
        if (!piece.loadable) {
            continue;
        }
        const UINT64 dstPa = carveoutPa + piece.offset;
        rc = pops->load(pops->ctx, idx, dstPa, piece.file_size, 0u, pieceRead, pieceCtx);
        if (rc == QCOM_OK && piece.memory_size > piece.file_size) {
            rc = pops->zero(pops->ctx, dstPa + piece.file_size, piece.memory_size - piece.file_size);
        }
        if (rc != QCOM_OK) {
            pops->unmap(pops->ctx, carveoutPa, carveoutSize);
            return rc;
        }
        if (pops->clean != 0) {
            pops->clean(pops->ctx, dstPa, piece.memory_size);
        }
        outRes->segmentsLoaded++;
        outRes->bytesLoaded += (UINT32)piece.file_size;
    }
    /* Always unmap carveout before stopping prior to AUTH_AND_RESET. */
    pops->unmap(pops->ctx, carveoutPa, carveoutSize);
    outRes->unmappedBeforeAuth = TRUE;
    gAdsp.bringupStep = firstStep + 3; /* LOAD */

    if (ShouldStopBefore(authStep, stopParam)) {
        return 1;
    }
    return 0;
}

VOID CloseFirmwareIfNeeded(const AdspFirmwareImageDesc *desc)
{
    if (desc != 0 && desc->handle != 0 && gAdsp.ops.closeFirmware != 0) {
        gAdsp.ops.closeFirmware(gAdsp.ops.fwCtx, desc->handle);
    }
}

VOID ResetRuntimeState(BOOL preserveFatal)
{
    const BOOL savedFatal = gAdsp.fatalLatched;
    const UINT32 savedReports = gAdsp.fatalReports;
    const UINT32 savedLinkGen = gAdsp.linkGeneration;
    const UINT32 savedQuiet = gAdsp.quietMask;
    CHAR8 savedCrash[ADSP_HEALTH_CRASH_MAX];
    const BOOL savedOpsBound = gAdsp.opsBound;
    AdspPlatformOps savedOps;
    AdspPortEventCb savedPortCb = gAdsp.portCb;
    VOID *savedPortCbCtx = gAdsp.portCbCtx;

    CopyStrBounded(savedCrash, sizeof(savedCrash), gAdsp.crashReason);
    CopyMem(&savedOps, &gAdsp.ops, sizeof(savedOps));

    ZeroMem(&gAdsp, sizeof(gAdsp));
    gAdsp.opsBound = savedOpsBound;
    CopyMem(&gAdsp.ops, &savedOps, sizeof(savedOps));
    gAdsp.portCb = savedPortCb;
    gAdsp.portCbCtx = savedPortCbCtx;
    gAdsp.stage = DRV_STAGE_INERT;
    gAdsp.bringupStep = ADSP_STEP_NONE;
    gAdsp.smp2pOutEntry = -1;
    adspQrtrBrokerInit(&gAdsp.broker, &gAdsp.qrtr);
    adspPmicGlinkInit(&gAdsp.pmic, PmicSendThunk, 0, NowContinuousUsThunk, 0);
    if (savedPortCb != 0) {
        adspPmicGlinkSetPortCallback(&gAdsp.pmic, savedPortCb, savedPortCbCtx);
    }

    if (preserveFatal) {
        gAdsp.fatalLatched = savedFatal;
        gAdsp.fatalReports = savedReports;
        gAdsp.linkGeneration = savedLinkGen;
        gAdsp.quietMask = savedQuiet;
        CopyStrBounded(gAdsp.crashReason, sizeof(gAdsp.crashReason), savedCrash);
    }
}

} /* namespace */

extern "C" {

BOOL adsp_init(VOID)
{
    const DriverStage targetStage = featureGetStage(FEATURE_SW_ADSP);
    const UINT32 stopParam = featureGetParam(FEATURE_PARAM_ADSP_STOP);
    AdspSurvey survey;
    AdspFirmwareImageDesc dtbFw;
    AdspFirmwareImageDesc adspFw;
    INT32 rc;

    if (targetStage == DRV_STAGE_INERT) {
        return TRUE; /* Stage 0: zero MMIO reads/writes */
    }
    if (targetStage != DRV_STAGE_SURVEY && targetStage != DRV_STAGE_INIT &&
        targetStage != DRV_STAGE_ACTIVE) {
        return FALSE;
    }
    /* Fail-closed fatal latch: never auto-restart for the rest of the boot. */
    if (gAdsp.fatalLatched) {
        return FALSE;
    }
    if (!gAdsp.opsBound || !ValidateWindows(&gAdsp.ops.mmio)) {
        return FALSE;
    }

    gAdsp.stage = targetStage;
    gAdsp.stoppedEarly = FALSE;
    gAdsp.lastError = 0;
    BindGateIos();

    if (targetStage == DRV_STAGE_SURVEY) {
        gAdsp.readOnlyGate = TRUE;
        return RunSurveyInternal(&survey);
    }

    /* ---- Stage 2 (DRV_STAGE_INIT) / Stage 3 (DRV_STAGE_ACTIVE): 20-step bring-up ---- */
    adspPmicGlinkInit(&gAdsp.pmic, PmicSendThunk, 0, NowContinuousUsThunk, 0);
    if (gAdsp.portCb != 0) {
        adspPmicGlinkSetPortCallback(&gAdsp.pmic, gAdsp.portCb, gAdsp.portCbCtx);
    }
    gAdsp.readOnlyGate = FALSE;

    /* Step 1: Mapped */
    if (ShouldStopBefore(ADSP_STEP_MAPPED, stopParam)) {
        return TRUE;
    }
    gAdsp.bringupStep = ADSP_STEP_MAPPED;

    /* Step 2: Surveyed (strictly read-only, APPS-ADSP (0,2) + global only) */
    if (ShouldStopBefore(ADSP_STEP_SURVEYED, stopParam)) {
        return TRUE;
    }
    if (!RunSurveyInternal(&survey)) {
        gAdsp.lastError = QCOM_ERR_IO;
        gAdsp.bringupStep = -ADSP_STEP_SURVEYED;
        return FALSE;
    }
    gAdsp.bringupStep = ADSP_STEP_SURVEYED;

    /* Step 3: Firmware opened */
    if (ShouldStopBefore(ADSP_STEP_FIRMWARE, stopParam)) {
        return TRUE;
    }
    ZeroMem(&dtbFw, sizeof(dtbFw));
    ZeroMem(&adspFw, sizeof(adspFw));
    if (gAdsp.ops.openFirmware == 0) {
        gAdsp.lastError = QCOM_ERR_NODEV;
        gAdsp.bringupStep = -ADSP_STEP_FIRMWARE;
        return FALSE;
    }
    rc = gAdsp.ops.openFirmware(gAdsp.ops.fwCtx, TRUE, &dtbFw);
    if (rc != QCOM_OK) {
        gAdsp.lastError = rc;
        gAdsp.bringupStep = -ADSP_STEP_FIRMWARE;
        return FALSE;
    }
    rc = gAdsp.ops.openFirmware(gAdsp.ops.fwCtx, FALSE, &adspFw);
    if (rc != QCOM_OK) {
        CloseFirmwareIfNeeded(&dtbFw);
        gAdsp.lastError = rc;
        gAdsp.bringupStep = -ADSP_STEP_FIRMWARE;
        return FALSE;
    }
    gAdsp.bringupStep = ADSP_STEP_FIRMWARE;

    /* Step 4: Outbound SMP2P item 429 ("master-kernel") */
    if (ShouldStopBefore(ADSP_STEP_SMP2P, stopParam)) {
        CloseFirmwareIfNeeded(&dtbFw);
        CloseFirmwareIfNeeded(&adspFw);
        return TRUE;
    }
    {
        UINT32 outOff = 0u;
        UINT32 outSize = 0u;
        rc = AllocSmemItemLocked(ADSP_SMEM_ITEM_SMP2P_OUT, QCOM_SMP2P_ITEM_BYTES,
                                 &outOff, &outSize);
        if (rc != QcomSmemOk || outSize < QCOM_SMP2P_ITEM_BYTES) {
            CloseFirmwareIfNeeded(&dtbFw);
            CloseFirmwareIfNeeded(&adspFw);
            gAdsp.lastError = rc;
            gAdsp.bringupStep = -ADSP_STEP_SMP2P;
            return FALSE;
        }
        qcom_smp2p_init_out(&gAdsp.smp2p,
                            reinterpret_cast<volatile UINT32 *>(gAdsp.smem.base + outOff),
                            QCOM_SMEM_HOST_APPS, ADSP_SMEM_REMOTE_PID);
        gAdsp.smp2pOutEntry = qcom_smp2p_add_entry(&gAdsp.smp2p, ADSP_SMP2P_OUT_ENTRY);
        if (gAdsp.smp2pOutEntry < 0) {
            CloseFirmwareIfNeeded(&dtbFw);
            CloseFirmwareIfNeeded(&adspFw);
            gAdsp.lastError = gAdsp.smp2pOutEntry;
            gAdsp.bringupStep = -ADSP_STEP_SMP2P;
            return FALSE;
        }
    }
    gAdsp.bringupStep = ADSP_STEP_SMP2P;

    /* Step 5: IPCC doorbells (LPASS signal 0 GLINK, signal 2 SMP2P; AOP signal 0 QMP) */
    if (ShouldStopBefore(ADSP_STEP_DOORBELLS, stopParam)) {
        CloseFirmwareIfNeeded(&dtbFw);
        CloseFirmwareIfNeeded(&adspFw);
        return TRUE;
    }
    rc = qcomIpccInit(&gAdsp.ipccGateIo);
    if (rc == QCOM_OK) {
        rc = qcomIpccEnable(&gAdsp.ipccGateIo, QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP);
    }
    if (rc == QCOM_OK) {
        rc = qcomIpccEnable(&gAdsp.ipccGateIo, QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);
    }
    if (rc == QCOM_OK) {
        rc = qcomIpccEnable(&gAdsp.ipccGateIo, QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP);
    }
    if (rc != QCOM_OK) {
        CloseFirmwareIfNeeded(&dtbFw);
        CloseFirmwareIfNeeded(&adspFw);
        gAdsp.lastError = rc;
        gAdsp.bringupStep = -ADSP_STEP_DOORBELLS;
        return FALSE;
    }
    gAdsp.doorbellsOn = TRUE;
    (VOID)KickSmp2p(0);
    gAdsp.bringupStep = ADSP_STEP_DOORBELLS;

    /* Step 6: AOSS QMP load_state */
    if (ShouldStopBefore(ADSP_STEP_LOAD_STATE, stopParam)) {
        CloseFirmwareIfNeeded(&dtbFw);
        CloseFirmwareIfNeeded(&adspFw);
        return TRUE;
    }
    {
        QcomQmpSendOpts qopts;
        BOOL wasOpen = FALSE;
        UINT32 magic = 0u;
        ZeroMem(&qopts, sizeof(qopts));
        qopts.kick = KickAop;
        qopts.now_ms = [](VOID *) -> UINT32 { return (UINT32)(NowContinuousUs() / 1000u); };
        qopts.sleep_ms = [](VOID *, UINT32 ms) { SleepMs(ms); };
        qopts.poll = [](VOID *) {
            if (gAdsp.ops.pollHook != 0) {
                gAdsp.ops.pollHook(gAdsp.ops.pollHookCtx, ADSP_STEP_LOAD_STATE);
            }
            (VOID)DrainDoorbells();
        };
        const UINT32 tmo = (gAdsp.ops.qmpTimeoutMs != 0u) ? gAdsp.ops.qmpTimeoutMs
                                                          : kDefaultQmpTimeoutMs;
        qopts.open_timeout_ms = tmo;
        qopts.send_timeout_ms = tmo;
        rc = qcom_qmp_send_blocking(
            reinterpret_cast<volatile UINT32 *>(gAdsp.ops.mmio.aossQmpBase),
            gAdsp.ops.mmio.aossQmpSize,
            ADSP_QMP_LOAD_STATE_MSG, &qopts, &wasOpen, &magic);
        if (rc != 0) {
            CloseFirmwareIfNeeded(&dtbFw);
            CloseFirmwareIfNeeded(&adspFw);
            gAdsp.lastError = rc;
            gAdsp.bringupStep = -ADSP_STEP_LOAD_STATE;
            return FALSE;
        }
    }
    gAdsp.bringupStep = ADSP_STEP_LOAD_STATE;

    /* Step 7: RPMh proxy votes for lcx.lvl / lmx.lvl */
    if (ShouldStopBefore(ADSP_STEP_RAILS, stopParam)) {
        CloseFirmwareIfNeeded(&dtbFw);
        CloseFirmwareIfNeeded(&adspFw);
        return TRUE;
    }
    rc = qcomRpmhCmdDbParse(gAdsp.ops.mmio.cmdDbBase, gAdsp.ops.mmio.cmdDbSize,
                            ADSP_RPMH_RAIL_LCX, &gAdsp.lcx);
    if (rc == QCOM_OK) {
        rc = qcomRpmhCmdDbParse(gAdsp.ops.mmio.cmdDbBase, gAdsp.ops.mmio.cmdDbSize,
                                ADSP_RPMH_RAIL_LMX, &gAdsp.lmx);
    }
    if (rc == QCOM_OK) {
        rc = qcomRpmhRscProbe(&gAdsp.rscGateIo, 0u, &gAdsp.rscInfo);
    }
    if (rc == QCOM_OK) {
        rc = qcomRpmhLayout(gAdsp.rscInfo.hwMajor, gAdsp.rscInfo.ncmd, &gAdsp.rscLayout);
    }
    if (rc != QCOM_OK) {
        CloseFirmwareIfNeeded(&dtbFw);
        CloseFirmwareIfNeeded(&adspFw);
        gAdsp.lastError = rc;
        gAdsp.bringupStep = -ADSP_STEP_RAILS;
        return FALSE;
    }
    qcomRpmhPoolInit(&gAdsp.rscPool,
                     (gAdsp.rscInfo.ntcs < QCOM_SOC_APPS_RSC_ACTIVE_TCS)
                         ? gAdsp.rscInfo.ntcs
                         : QCOM_SOC_APPS_RSC_ACTIVE_TCS);
    gAdsp.rscReady = TRUE;
    gAdsp.proxyVotesHeld = TRUE;
    {
        const UINT32 topLcx = (gAdsp.lcx.levelCount != 0u)
                                  ? (UINT32)gAdsp.lcx.levels[gAdsp.lcx.levelCount - 1u]
                                  : 0u;
        const UINT32 topLmx = (gAdsp.lmx.levelCount != 0u)
                                  ? (UINT32)gAdsp.lmx.levels[gAdsp.lmx.levelCount - 1u]
                                  : 0u;
        rc = SendProxyVotes(topLcx, topLmx);
        if (rc != QCOM_OK) {
            DropProxyVotes(FALSE);
            CloseFirmwareIfNeeded(&dtbFw);
            CloseFirmwareIfNeeded(&adspFw);
            gAdsp.lastError = rc;
            gAdsp.bringupStep = -ADSP_STEP_RAILS;
            return FALSE;
        }
    }
    gAdsp.bringupStep = ADSP_STEP_RAILS;

    /* Steps 8..12: adsp_dtb.mdt (PAS 36) */
    rc = BringupPasImage(&gAdsp.dtbMdt, &dtbFw, BOARD_PAS_ADSP_DTB_ID,
                         BOARD_PAS_ADSP_DTB_PHYS, BOARD_PAS_ADSP_DTB_SIZE,
                         ADSP_STEP_DTB_META, stopParam,
                         &gAdsp.dtbResult, &gAdsp.dtbLoaded);
    if (rc != 0) {
        CloseFirmwareIfNeeded(&dtbFw);
        CloseFirmwareIfNeeded(&adspFw);
        if (rc > 0) {
            return TRUE;
        }
        if (gAdsp.dtbResult.steps > 0u) {
            (VOID)qcomPasShutdown(BOARD_PAS_ADSP_DTB_ID, 0);
        }
        DropProxyVotes(FALSE);
        gAdsp.lastError = rc;
        gAdsp.bringupStep = -(gAdsp.bringupStep + 1);
        return FALSE;
    }

    /* Steps 13..17: adsp.mdt (PAS 1) */
    rc = BringupPasImage(&gAdsp.adspMdt, &adspFw, BOARD_PAS_ADSP_ID,
                         BOARD_PAS_ADSP_PHYS, BOARD_PAS_ADSP_SIZE,
                         ADSP_STEP_META, stopParam,
                         &gAdsp.adspResult, &gAdsp.adspLoaded);
    CloseFirmwareIfNeeded(&dtbFw);
    CloseFirmwareIfNeeded(&adspFw);
    if (rc != 0) {
        if (rc > 0) {
            return TRUE;
        }
        if (gAdsp.adspResult.steps > 0u) {
            (VOID)qcomPasShutdown(BOARD_PAS_ADSP_ID, 0);
        }
        (VOID)qcomPasShutdown(BOARD_PAS_ADSP_DTB_ID, 0);
        DropProxyVotes(FALSE);
        gAdsp.lastError = rc;
        gAdsp.bringupStep = -(gAdsp.bringupStep + 1);
        return FALSE;
    }

    /* Step 18: Wait for SMP2P slave-kernel READY (or FATAL) */
    if (ShouldStopBefore(ADSP_STEP_READY, stopParam)) {
        return TRUE;
    }
    {
        const UINT64 startUs = NowContinuousUs();
        const UINT32 readyTmoMs = (gAdsp.ops.readyTimeoutMs != 0u)
                                      ? gAdsp.ops.readyTimeoutMs
                                      : kDefaultReadyTimeoutMs;
        const UINT64 limitUs = (UINT64)readyTmoMs * 1000u;
        BOOL gotReady = FALSE;

        for (UINT32 iter = 0u; iter < 10000u; ++iter) {
            if (gAdsp.ops.pollHook != 0) {
                gAdsp.ops.pollHook(gAdsp.ops.pollHookCtx, ADSP_STEP_READY);
            }
            (VOID)DrainDoorbells();
            ServiceSmp2p();
            if (gAdsp.fatalLatched) {
                (VOID)qcomPasShutdown(BOARD_PAS_ADSP_ID, 0);
                (VOID)qcomPasShutdown(BOARD_PAS_ADSP_DTB_ID, 0);
                gAdsp.lastError = QCOM_ERR_IO;
                gAdsp.bringupStep = -ADSP_STEP_READY;
                return FALSE;
            }
            if ((gAdsp.slaveBits & ADSP_SMP2P_BIT_READY) != 0u) {
                gotReady = TRUE;
                break;
            }
            if ((NowContinuousUs() - startUs) >= limitUs) {
                break;
            }
            SleepMs(1u);
        }
        if (!gotReady) {
            (VOID)qcomPasShutdown(BOARD_PAS_ADSP_ID, 0);
            (VOID)qcomPasShutdown(BOARD_PAS_ADSP_DTB_ID, 0);
            DropProxyVotes(FALSE);
            gAdsp.lastError = QCOM_ERR_TIMEOUT;
            gAdsp.bringupStep = -ADSP_STEP_READY;
            return FALSE;
        }
    }
    gAdsp.bringupStep = ADSP_STEP_READY;

    /* Step 19: GLINK transport (SMEM 478/479/480, 6 channel slots) */
    if (ShouldStopBefore(ADSP_STEP_GLINK, stopParam)) {
        return TRUE;
    }
    {
        UINT32 descOff = 0u;
        UINT32 descSize = 0u;
        UINT32 txOff = 0u;
        UINT32 txSize = 0u;
        UINT32 rxOff = 0u;
        UINT32 rxSize = 0u;
        const UINT32 wantTx = (gAdsp.ops.glinkTxFifoBytes != 0u)
                                  ? gAdsp.ops.glinkTxFifoBytes
                                  : ADSP_GLINK_DEFAULT_TX_FIFO;
        QcomGlinkFifo txFifo;
        QcomGlinkFifo rxFifo;

        rc = AllocSmemItemLocked(ADSP_SMEM_ITEM_GLINK_DESC, 32u, &descOff, &descSize);
        if (rc == QcomSmemOk) {
            rc = AllocSmemItemLocked(ADSP_SMEM_ITEM_GLINK_TX, wantTx, &txOff, &txSize);
        }
        if (rc != QcomSmemOk || descSize < QCOM_GLINK_DESC_BYTES || txSize < 64u) {
            gAdsp.lastError = rc;
            gAdsp.bringupStep = -ADSP_STEP_GLINK;
            return FALSE;
        }
        volatile UINT8 *rxData = 0;
        UINT32 rxLen = 0u;
        if (qcom_smem_find(&gAdsp.smem, &gAdsp.part, ADSP_SMEM_ITEM_GLINK_RX,
                           &rxOff, &rxSize) == QcomSmemOk && rxSize >= 64u) {
            rxData = gAdsp.smem.base + rxOff;
            rxLen = rxSize;
        }
        qcom_glink_desc_fifos(
            reinterpret_cast<volatile UINT32 *>(gAdsp.smem.base + descOff),
            0u, gAdsp.smem.base + txOff, txSize, rxData, rxLen, &txFifo, &rxFifo);
        qcom_glink_init(&gAdsp.glink, txFifo, rxFifo, KickGlink, 0);
        gAdsp.glinkStarted = TRUE;
        EnsureInternalChannels();
        RegisterGlinkChannels();

        for (UINT32 round = 0u; round < 16u; ++round) {
            if (gAdsp.ops.pollHook != 0) {
                gAdsp.ops.pollHook(gAdsp.ops.pollHookCtx, ADSP_STEP_GLINK);
            }
            ServiceGlink();
            if (gAdsp.glink.version_acked != 0u) {
                break;
            }
        }
        if (gAdsp.glink.version_acked != 0u && gAdsp.bringupStep < ADSP_STEP_GLINK) {
            gAdsp.bringupStep = ADSP_STEP_GLINK;
        }
    }

    /* Step 20: Wait/poll for channel up (honoring piano-adsp-stop=20) */
    if (ShouldStopBefore(ADSP_STEP_CHANNEL_UP, stopParam)) {
        return TRUE;
    }
    for (UINT32 round = 0u; round < 16u; ++round) {
        if (gAdsp.ops.pollHook != 0) {
            gAdsp.ops.pollHook(gAdsp.ops.pollHookCtx, ADSP_STEP_CHANNEL_UP);
        }
        ServiceGlink();
        if (gAdsp.bringupStep >= ADSP_STEP_CHANNEL_UP) {
            break;
        }
    }
    return TRUE;
}

VOID adsp_reset(VOID)
{
    ResetRuntimeState(FALSE);
}

VOID adsp_bind_ops(const AdspPlatformOps *ops)
{
    ResetRuntimeState(FALSE);
    if (ops == 0) {
        gAdsp.opsBound = FALSE;
        ZeroMem(&gAdsp.ops, sizeof(gAdsp.ops));
        return;
    }
    gAdsp.ops = *ops;
    gAdsp.opsBound = TRUE;
    BindGateIos();
}

BOOL adsp_bind_mmio_windows(const AdspMmioWindows *windows)
{
    if (!ValidateWindows(windows)) {
        return FALSE;
    }
    gAdsp.ops.mmio = *windows;
    gAdsp.opsBound = TRUE;
    BindGateIos();
    return TRUE;
}

DriverStage adsp_stage(VOID)
{
    return gAdsp.stage;
}

INT32 adsp_bringup_step(VOID)
{
    return gAdsp.bringupStep;
}

const CHAR8 *adsp_stage_name(INT32 step)
{
    static const CHAR8 *const kNames[] = {
        "none",
        "mapped",
        "surveyed",
        "firmware",
        "smp2p",
        "doorbells",
        "load-state",
        "rails",
        "dtb-meta",
        "dtb-init",
        "dtb-setup",
        "dtb-load",
        "dtb-auth",
        "meta",
        "init",
        "setup",
        "load",
        "auth",
        "ready",
        "glink",
        "channel-up",
    };
    const INT32 idx = (step < 0) ? -step : step;
    if (idx < 0 || (UINT32)idx >= (UINT32)ARRAY_SIZE(kNames)) {
        return "unknown";
    }
    return kNames[idx];
}

BOOL adsp_survey(AdspSurvey *out)
{
    if (out == 0 || !gAdsp.opsBound) {
        return FALSE;
    }
    if (gAdsp.stage == DRV_STAGE_INERT) {
        if (!ValidateWindows(&gAdsp.ops.mmio)) {
            return FALSE;
        }
    }
    return RunSurveyInternal(out);
}

BOOL adsp_poll(VOID)
{
    if (gAdsp.stage == DRV_STAGE_INERT || !gAdsp.opsBound) {
        return FALSE;
    }
    if (gAdsp.stage == DRV_STAGE_SURVEY) {
        AdspSurvey s;
        return RunSurveyInternal(&s);
    }
    if (gAdsp.sleeping || gAdsp.fatalLatched) {
        return FALSE;
    }
    (VOID)DrainDoorbells();
    ServiceSmp2p();
    if (gAdsp.fatalLatched) {
        return FALSE;
    }
    ServiceGlink();
    return TRUE;
}

BOOL adsp_get_health(AdspHealthSnapshot *out)
{
    if (out == 0) {
        return FALSE;
    }
    ZeroMem(out, sizeof(*out));
    out->version = ADSP_CONTRACT_VERSION;
    out->stage = gAdsp.bringupStep;
    const BOOL glinkUp = (gAdsp.glinkStarted && gAdsp.glink.version_acked != 0u &&
                          gAdsp.glink.broken == 0u)
                             ? TRUE
                             : FALSE;
    const BOOL qrtrUp = (gAdsp.qrtrStarted && gAdsp.qrtr.helloReceived) ? TRUE : FALSE;
    const BOOL fatalBit = ((gAdsp.slaveBits & ADSP_SMP2P_BIT_FATAL) != 0u) ? TRUE : FALSE;
    out->fatal = (gAdsp.fatalLatched || fatalBit) ? TRUE : FALSE;
    out->fatalReports = gAdsp.fatalReports;
    out->linkGeneration = gAdsp.linkGeneration;
    out->chargerPdState = gAdsp.pmic.chargerPdState;
    out->chargerGeneration = gAdsp.pmic.chargerGeneration;
    out->quietMask = gAdsp.quietMask;
    out->dspUp = (!out->fatal && gAdsp.fatalReports == 0u &&
                  gAdsp.bringupStep >= ADSP_STEP_CHANNEL_UP &&
                  ((gAdsp.slaveBits & ADSP_SMP2P_BIT_READY) != 0u) &&
                  glinkUp && qrtrUp)
                     ? TRUE
                     : FALSE;
    CopyStrBounded(out->crashReason, sizeof(out->crashReason), gAdsp.crashReason);
    return TRUE;
}

BOOL adsp_get_usbc_snapshot(UsbcConnectorSnapshot *out)
{
    if (out == 0) {
        return FALSE;
    }
    if (gAdsp.fatalLatched) {
        ZeroMem(out, sizeof(*out));
        return FALSE;
    }
    return adspPmicGlinkGetUsbcSnapshot(&gAdsp.pmic, out);
}

BOOL adsp_get_last_port_event(UsbcPortEvent *out)
{
    return adspPmicGlinkGetLastPortEvent(&gAdsp.pmic, out);
}

VOID adsp_register_port_callback(AdspPortEventCb cb, VOID *ctx)
{
    gAdsp.portCb = cb;
    gAdsp.portCbCtx = ctx;
    adspPmicGlinkSetPortCallback(&gAdsp.pmic, cb, ctx);
}

VOID adsp_port_done(VOID)
{
    adspPmicGlinkPortDone(&gAdsp.pmic);
    PumpChannelQueues();
}

AdspChannelHandle *adsp_register_channel(const CHAR8 *name, UINT32 intentSize,
                                               UINT32 intentCount, UINT8 *intentStorage,
                                               BOOL initiator,
                                               const AdspChannelCallbacks *cb, VOID *ctx)
{
    AdspChannelHandle *ch = AllocChannelSlot(name, intentSize, intentCount, intentStorage,
                                             initiator, cb, ctx, FALSE);
    if (ch != 0 && gAdsp.glinkStarted) {
        RegisterGlinkChannels();
    }
    return ch;
}

INT32 adsp_channel_send(AdspChannelHandle *ch, const VOID *data, UINT32 length)
{
    if (gAdsp.fatalLatched) {
        return -1;
    }
    const INT32 rc = EnqueueChannelTx(ch, data, length, 0u);
    if (rc == 0) {
        PumpChannelQueues();
    }
    return rc;
}

INT32 adsp_qrtr_open(UINT32 service, UINT32 instance,
                           const AdspQrtrClientCallbacks *cb, VOID *ctx)
{
    return adspQrtrBrokerOpen(&gAdsp.broker, &gAdsp.qrtr, service, instance, cb, ctx);
}

INT32 adsp_qrtr_server(UINT32 localPort, QrtrServerInfo *out)
{
    return adspQrtrBrokerServer(&gAdsp.broker, localPort, out);
}

INT32 adsp_qrtr_send(UINT32 localPort, UINT32 dstNode, UINT32 dstPort,
                           const VOID *data, UINT32 length)
{
    if (gAdsp.fatalLatched) {
        return -1;
    }
    const INT32 rc = adspQrtrBrokerSend(&gAdsp.broker, &gAdsp.qrtr, localPort,
                                        dstNode, dstPort,
                                        static_cast<const UINT8 *>(data), length);
    if (rc == 0) {
        PumpChannelQueues();
    }
    return rc;
}

VOID adsp_qrtr_close(UINT32 localPort)
{
    adspQrtrBrokerClose(&gAdsp.broker, &gAdsp.qrtr, localPort);
    PumpChannelQueues();
}

INT32 adsp_sleep_enter(UINT32 timeoutMs)
{
    (VOID)timeoutMs;
    gAdsp.sleeping = TRUE;
    gAdsp.quietMask |= ADSP_QUIET_SLEEP;
    DropProxyVotes(FALSE);
    return 0;
}

VOID adsp_sleep_exit(VOID)
{
    gAdsp.quietMask &= ~ADSP_QUIET_SLEEP;
    gAdsp.sleeping = FALSE;
    if (gAdsp.opsBound && !gAdsp.fatalLatched &&
        (gAdsp.stage == DRV_STAGE_INIT || gAdsp.stage == DRV_STAGE_ACTIVE)) {
        (VOID)DrainDoorbells();
        ServiceSmp2p();
        if (!gAdsp.fatalLatched) {
            ServiceGlink();
        }
    }
}

VOID adsp_quiet_set(UINT32 bits, BOOL on)
{
    if (on) {
        gAdsp.quietMask |= bits;
    } else {
        gAdsp.quietMask &= ~bits;
    }
}

BOOL adsp_get_pas_results(AdspPasSummary *out)
{
    if (out == 0) {
        return FALSE;
    }
    out->dtbLoaded = gAdsp.dtbLoaded;
    out->dtbResult = gAdsp.dtbResult;
    out->adspLoaded = gAdsp.adspLoaded;
    out->adspResult = gAdsp.adspResult;
    out->proxyVotesHeld = gAdsp.proxyVotesHeld;
    out->handoverDropped = gAdsp.handoverDropped;
    out->proxyDropCount = gAdsp.proxyDropCount;
    return TRUE;
}

} /* extern "C" */
