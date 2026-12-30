/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SensorsDriver.cpp — staged, strictly read-only ADSP SSC sensor hub client. */
#include "SensorsDriver.h"

namespace {

constexpr UINT32 kRpcScratchBytes = 2048u;
constexpr UINT32 kSmmuFlagValid = 0x80000000u;

struct SensorsGlobal {
    BOOL initialized;
    BOOL opsBound;
    SensorsPlatformOps ops;
    DriverStage targetStage;
    INT32 step;
    SnsGovernor guard;
    SnsGovernorConfig guardOverride;
    BOOL hasGuardOverride;
    AdspHealthSnapshot health;
    BOOL healthSeen;
    BOOL healthy;
    SnsAls als;
    SnsAxes axes;
    SnsOrient orient;
    SnsRotation rotationCfgState;
    SnsRotationConfig rotCfg;
    SensorsSnsChannel ch[SNS_CH_COUNT];
    SnsPack pack;
    SnsRpc rpc;
    BOOL packPresent;
    BOOL packLoaded;
    BOOL packMalformed;
    SensorsSurvey survey;
    UINT32 rateHz;
    BOOL lightValid;
    UINT32 milliLux;
    BOOL targetValid;
    UINT32 lightTargetPermille;
    INT32 edge;
    INT32 rotationValue;
    UINT32 seq;
    BOOL attached;
    BOOL hall;
    BOOL locked;
    BOOL asleep;
    BOOL haveAccel;
    UINT64 lastAccelMs;
    UINT16 txn;
    UINT32 snsSent;
    UINT32 snsReceived;
    UINT64 updatedMs;
    UINT8 rpcScratch[kRpcScratchBytes];
};

SensorsGlobal gSns;

VOID ZeroMem(VOID *dst, UINTN bytes)
{
    UINT8 *p = static_cast<UINT8 *>(dst);
    for (UINTN i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

BOOL sameText(const CHAR8 *a, const CHAR8 *b)
{
    if (a == 0 || b == 0) {
        return (BOOL)0;
    }
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return (*a == *b) ? (BOOL)1 : (BOOL)0;
}

UINT64 snsNow(VOID)
{
    if (gSns.opsBound == (BOOL)0 || gSns.ops.nowMs == 0) {
        return 0u;
    }
    return gSns.ops.nowMs(gSns.ops.ctx);
}

BOOL smmuRead32(UINT32 offset, UINT32 *out)
{
    const volatile UINT8 *base = gSns.ops.smmuBase;
    if (base == 0 || out == 0 || (((UINTN)base & 3u) != 0u) || (offset & 3u) != 0u ||
        offset > gSns.ops.smmuSize || (gSns.ops.smmuSize - offset) < 4u) {
        return (BOOL)0;
    }
    const volatile UINT32 *reg =
        reinterpret_cast<const volatile UINT32 *>(const_cast<const volatile UINT8 *>(base + offset));
    *out = *reg;
    return (BOOL)1;
}

VOID resetChannels(BOOL keepSuid)
{
    for (UINT32 i = 0u; i < SNS_CH_COUNT; ++i) {
        const SnsSuid suid = gSns.ch[i].suid;
        const BOOL found = gSns.ch[i].suidFound;
        gSns.ch[i].suidSent = (BOOL)0;
        gSns.ch[i].attrSent = (BOOL)0;
        gSns.ch[i].attrDone = (BOOL)0;
        gSns.ch[i].enabled = (BOOL)0;
        gSns.ch[i].unsupported = (BOOL)0;
        if (keepSuid != (BOOL)0) {
            gSns.ch[i].suid = suid;
            gSns.ch[i].suidFound = found;
        } else {
            gSns.ch[i].suidFound = (BOOL)0;
            gSns.ch[i].suid.low = 0u;
            gSns.ch[i].suid.high = 0u;
        }
    }
}

VOID clearOutputs(VOID)
{
    gSns.lightValid = (BOOL)0;
    gSns.milliLux = 0u;
    gSns.targetValid = (BOOL)0;
    gSns.lightTargetPermille = 0u;
    gSns.edge = SNS_EDGE_NONE;
    gSns.rotationValue = -1;
    gSns.haveAccel = (BOOL)0;
    gSns.lastAccelMs = 0u;
    snsAlsInit(&gSns.als);
    snsOrientInit(&gSns.orient);
    snsRotationInit(&gSns.rotationCfgState);
}

/* =====================================================================================
 * Stage 1: read-only arena + Apps SMMU survey / bypass plan
 * ===================================================================================== */

VOID surveyStreams(const UINT32 idr0, const UINT32 idr1, const UINT32 idr2)
{
    UINT32 groups;
    UINT32 banks;
    UINT32 pages;
    UINT32 freeSlot = 0xFFFFFFFFu;
    UINT64 used[2] = { 0u, 0u };
    UINT32 matches[SNS_SMMU_STREAM_COUNT] = { 0u, 0u };
    const UINT16 sid[SNS_SMMU_STREAM_COUNT] = { SNS_STREAM_A, SNS_STREAM_B };
    const UINT16 mask[SNS_SMMU_STREAM_COUNT] = { SNS_STREAM_A_MASK, SNS_STREAM_B_MASK };

    (VOID)idr2;
    gSns.survey.idr[0] = idr0;
    gSns.survey.idr[1] = idr1;
    gSns.survey.idr[2] = idr2;
    gSns.survey.smmuValid = (BOOL)0;
    for (UINT32 i = 0u; i < SNS_SMMU_STREAM_COUNT; ++i) {
        gSns.survey.stream[i].sid = sid[i];
        gSns.survey.stream[i].mask = mask[i];
        gSns.survey.stream[i].error = SNS_SMMU_ERR_GEOMETRY;
    }
    groups = idr0 & 0xFFu;
    banks = idr1 & 0xFFu;
    pages = 1u << (((idr1 >> 28) & 7u) + 1u);
    if ((idr0 & (1u << 30)) == 0u || (idr2 & (1u << 12)) == 0u ||
        (idr1 & 0x80000000u) != 0u || groups == 0u || groups > 128u ||
        banks < 2u || banks > 128u || pages > 128u ||
        ((gSns.ops.smmuSize / 4096u) < (pages + banks))) {
        return;
    }
    gSns.survey.smrGroups = groups;
    gSns.survey.cbBanks = banks;
    gSns.survey.tablePages = pages;
    gSns.survey.smmuValid = (BOOL)1;
    for (UINT32 i = 0u; i < SNS_SMMU_STREAM_COUNT; ++i) {
        gSns.survey.stream[i].error = SNS_SMMU_OK;
    }

    for (UINT32 i = 0u; i < groups; ++i) {
        UINT32 smr = 0u;
        UINT32 s2cr = 0u;
        if (smmuRead32(0x800u + 4u * i, &smr) == (BOOL)0 ||
            smmuRead32(0xC00u + 4u * i, &s2cr) == (BOOL)0) {
            for (UINT32 k = 0u; k < SNS_SMMU_STREAM_COUNT; ++k) {
                gSns.survey.stream[k].error = SNS_SMMU_ERR_READ;
            }
            return;
        }
        if ((smr & kSmmuFlagValid) == 0u) {
            if (freeSlot == 0xFFFFFFFFu) {
                freeSlot = i;
            }
            continue;
        }
        if (((s2cr >> 16) & 3u) == 0u) {
            const UINT32 b = s2cr & 0xFFu;
            if (b < banks) {
                used[b / 64u] |= (UINT64)1u << (b % 64u);
            }
        }
        for (UINT32 k = 0u; k < SNS_SMMU_STREAM_COUNT; ++k) {
            const UINT32 m = (smr >> 16) & 0x7FFFu;
            if (((((UINT32)sid[k] ^ (smr & 0x7FFFu)) & 0x7FFFu) & ~m) == 0u) {
                ++matches[k];
                if (matches[k] == 1u) {
                    gSns.survey.stream[k].slot = i;
                    gSns.survey.stream[k].smr = smr;
                    gSns.survey.stream[k].s2cr = s2cr;
                }
            }
        }
    }

    for (UINT32 k = 0u; k < SNS_SMMU_STREAM_COUNT; ++k) {
        SensorsSmmuStream *st = &gSns.survey.stream[k];
        UINT32 freeBank = 0xFFFFFFFFu;
        if (matches[k] > 1u) {
            st->found = (BOOL)1;
            st->error = SNS_SMMU_ERR_MULTIPLE;
            continue;
        }
        if (matches[k] == 1u) {
            st->found = (BOOL)1;
            if (((st->smr >> 16) & 0x7FFFu) != 0u) {
                st->error = SNS_SMMU_ERR_MASKED;
                continue;
            }
            if (((st->s2cr >> 16) & 3u) == 1u) {
                st->keep = (BOOL)1;
                st->error = SNS_SMMU_OK;
                continue;
            }
            if (((st->s2cr >> 16) & 3u) == 0u) {
                const UINT32 b = st->s2cr & 0xFFu;
                UINT32 sctlr = 0u;
                UINT32 cba2r = 0u;
                UINT32 cbar = 0u;
                if (b < banks &&
                    smmuRead32((pages + b) * 4096u, &sctlr) == (BOOL)1 &&
                    smmuRead32(0x1800u + 4u * b, &cba2r) == (BOOL)1 &&
                    smmuRead32(0x1000u + 4u * b, &cbar) == (BOOL)1 &&
                    (sctlr & 1u) == 0u && (cba2r & 1u) != 0u &&
                    cbar == 0x00010000u) {
                    st->keep = (BOOL)1;
                    st->bank = b;
                    st->error = SNS_SMMU_OK;
                    continue;
                }
            }
        } else {
            st->needsBypass = (BOOL)1;
            if (freeSlot == 0xFFFFFFFFu) {
                st->error = SNS_SMMU_ERR_NO_RESOURCE;
                continue;
            }
            st->slot = freeSlot;
        }
        /* Plan a bypass context bank for the stream (plan only: never written). */
        for (UINT32 idx = banks - 1u; idx-- > 0u;) {
            UINT32 sctlr = 0u;
            if (((used[idx / 64u] >> (idx % 64u)) & 1u) != 0u) {
                continue;
            }
            if (smmuRead32((pages + idx) * 4096u, &sctlr) == (BOOL)0) {
                st->error = SNS_SMMU_ERR_READ;
                freeBank = 0xFFFFFFFFu;
                break;
            }
            if ((sctlr & 1u) != 0u) {
                continue;
            }
            freeBank = idx;
            break;
        }
        if (st->error == SNS_SMMU_ERR_READ) {
            continue;
        }
        if (freeBank == 0xFFFFFFFFu) {
            st->error = SNS_SMMU_ERR_NO_RESOURCE;
            continue;
        }
        st->bank = freeBank;
        st->needsBypass = (BOOL)1;
        st->error = SNS_SMMU_OK;
    }
}

BOOL runSurvey(VOID)
{
    const UINT64 pa = (gSns.ops.arenaPa != 0u) ? gSns.ops.arenaPa : SNS_ARENA_BASE;
    const UINT64 size = (gSns.ops.arenaSize != 0u) ? gSns.ops.arenaSize : SNS_ARENA_SIZE;
    BOOL arenaOk = (BOOL)0;
    BOOL smmuOk = (BOOL)0;
    UINT32 idr0 = 0u;
    UINT32 idr1 = 0u;
    UINT32 idr2 = 0u;

    ZeroMem(&gSns.survey, sizeof(gSns.survey));
    gSns.survey.arenaPa = pa;
    gSns.survey.arenaSize = size;
    gSns.survey.blockedWrites = 0u;
    if (pa != 0u && size != 0u && (pa & 0xFFFu) == 0u && (size & 0xFFFu) == 0u &&
        pa < 0x100000000ull && size <= (0x100000000ull - pa) &&
        adspDspRangeInSlice(pa, size, SNS_ARENA_SLICE_BASE, SNS_ARENA_SLICE_SIZE) != (BOOL)0) {
        arenaOk = (BOOL)1;
    }
    gSns.survey.arenaValid = arenaOk;

    if (gSns.ops.smmuBase == 0 || gSns.ops.smmuSize < 0x2Cu) {
        gSns.survey.smmuValid = (BOOL)0;
    } else if (smmuRead32(0x20u, &idr0) == (BOOL)0 ||
               smmuRead32(0x24u, &idr1) == (BOOL)0 ||
               smmuRead32(0x28u, &idr2) == (BOOL)0) {
        gSns.survey.smmuValid = (BOOL)0;
    } else {
        surveyStreams(idr0, idr1, idr2);
        smmuOk = gSns.survey.smmuValid;
    }

    gSns.survey.packPresent = (gSns.ops.pack != 0 && gSns.ops.packSize != 0u) ? (BOOL)1 : (BOOL)0;
    gSns.packPresent = gSns.survey.packPresent;
    gSns.packLoaded = (BOOL)0;
    gSns.packMalformed = (BOOL)0;
    if (gSns.packPresent != (BOOL)0) {
        if (snsPackOpen(&gSns.pack, gSns.ops.pack, gSns.ops.packSize) == 0) {
            gSns.packLoaded = (BOOL)1;
            gSns.survey.packValid = (BOOL)1;
            gSns.survey.packEntries = gSns.pack.entries;
            gSns.survey.packSize = gSns.ops.packSize;
        } else {
            gSns.packMalformed = (BOOL)1;
            gSns.survey.packValid = (BOOL)0;
        }
    }
    gSns.survey.guardState = gSns.guard.state;
    gSns.survey.guardReason = gSns.guard.reason;
    gSns.survey.valid = (arenaOk != (BOOL)0 && smmuOk != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    for (UINT32 k = 0u; k < SNS_SMMU_STREAM_COUNT; ++k) {
        if (gSns.survey.stream[k].error != SNS_SMMU_OK) {
            gSns.survey.valid = (BOOL)0;
        }
    }
    return gSns.survey.valid;
}

/* =====================================================================================
 * Stage 3: SNS lifecycle
 * ===================================================================================== */

BOOL sendFrame(const UINT8 *frame, UINT32 length)
{
    UINT64 now;
    BOOL ok;
    if (gSns.ops.snsSend == 0 || frame == 0 || length == 0u) {
        return (BOOL)0;
    }
    now = snsNow();
    if (snsGovernorMayRequest(&gSns.guard, now) == (BOOL)0) {
        return (BOOL)0;
    }
    ok = (gSns.ops.snsSend(gSns.ops.ctx, frame, length) != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    snsGovernorResult(&gSns.guard, ok, now);
    if (ok != (BOOL)0) {
        ++gSns.snsSent;
    }
    return ok;
}

BOOL sendClientRequest(const SnsSuid *suid, UINT32 msgId, const UINT8 *payload,
                       UINT32 payloadLength)
{
    UINT8 message[160];
    UINT8 frame[256];
    const UINT32 m = snsBuildClientRequest(message, (UINT32)sizeof(message), suid, msgId,
                                           SNS_DELIVERY_WAKEUP, payload, payloadLength, -1);
    UINT32 f;
    if (m == 0u) {
        return (BOOL)0;
    }
    f = snsQmiBuildRequest(frame, (UINT32)sizeof(frame), gSns.txn, message, m, -1);
    if (f == 0u) {
        return (BOOL)0;
    }
    ++gSns.txn;
    return sendFrame(frame, f);
}

BOOL sendSsuidLookup(SensorsSnsChannel *ch, UINT32 channel)
{
    static const CHAR8 *const kTypes[SNS_CH_COUNT] = { SNS_TYPE_LIGHT, SNS_TYPE_ACCEL };
    UINT8 payload[32];
    UINT32 n;
    if (channel >= SNS_CH_COUNT) {
        return (BOOL)0;
    }
    (VOID)ch;
    n = snsBuildSsuidReq(payload, (UINT32)sizeof(payload), kTypes[channel], (BOOL)1, (BOOL)1);
    if (n == 0u) {
        return (BOOL)0;
    }
    return sendClientRequest(&kSnsSuidLookup, SNS_MSG_SUID_REQ, payload, n);
}

BOOL pumpChannels(VOID)
{
    BOOL sentAny = (BOOL)0;
    UINT8 payload[16];
    for (UINT32 i = 0u; i < SNS_CH_COUNT; ++i) {
        SensorsSnsChannel *ch = &gSns.ch[i];
        if (ch->unsupported != (BOOL)0) {
            continue;
        }
        if (ch->suidFound == (BOOL)0 && ch->suidSent == (BOOL)0) {
            if (sendSsuidLookup(ch, i) != (BOOL)0) {
                ch->suidSent = (BOOL)1;
                sentAny = (BOOL)1;
            }
        }
    }
    for (UINT32 i = 0u; i < SNS_CH_COUNT; ++i) {
        SensorsSnsChannel *ch = &gSns.ch[i];
        if (ch->suidFound == (BOOL)0 || ch->attrSent != (BOOL)0 ||
            ch->unsupported != (BOOL)0) {
            continue;
        }
        if (sendClientRequest(&ch->suid, SNS_MSG_ATTR_REQ, 0, 0u) != (BOOL)0) {
            ch->attrSent = (BOOL)1;
            sentAny = (BOOL)1;
        }
    }
    for (UINT32 i = 0u; i < SNS_CH_COUNT; ++i) {
        SensorsSnsChannel *ch = &gSns.ch[i];
        if (ch->attrDone == (BOOL)0 || ch->enabled != (BOOL)0 ||
            ch->unsupported != (BOOL)0) {
            continue;
        }
        if (i == (UINT32)SNS_CH_LIGHT) {
            if (sendClientRequest(&ch->suid, SNS_MSG_ON_CHANGE_CONFIG, 0, 0u) != (BOOL)0) {
                ch->enabled = (BOOL)1;
                sentAny = (BOOL)1;
            }
        } else {
            const UINT32 n = snsBuildSensorConfig(payload, (UINT32)sizeof(payload),
                                                  snsRateBits(gSns.rateHz));
            if (n != 0u &&
                sendClientRequest(&ch->suid, SNS_MSG_SENSOR_CONFIG, payload, n) != (BOOL)0) {
                ch->enabled = (BOOL)1;
                sentAny = (BOOL)1;
            }
        }
    }
    return sentAny;
}

BOOL startSnsLifecycle(VOID)
{
    if (gSns.targetStage < DRV_STAGE_ACTIVE || gSns.ops.snsSend == 0 ||
        gSns.guard.state != SNS_GUARD_RUN || gSns.asleep != (BOOL)0) {
        return (BOOL)0;
    }
    if (pumpChannels() != (BOOL)0) {
        gSns.step = 3;
        return (BOOL)1;
    }
    return (gSns.step == 3) ? (BOOL)1 : (BOOL)0;
}

/* =====================================================================================
 * Bring-up and teardown
 * ===================================================================================== */

BOOL advanceBringup(VOID)
{
    if (gSns.initialized == (BOOL)0 || gSns.targetStage == DRV_STAGE_INERT) {
        return (BOOL)1;
    }
    if (gSns.opsBound == (BOOL)0) {
        return (BOOL)0;
    }
    if (gSns.step < 1) {
        if (runSurvey() == (BOOL)0) {
            return (BOOL)0;
        }
        gSns.step = 1;
    }
    if (gSns.step < 2 && gSns.targetStage >= DRV_STAGE_INIT) {
        if (gSns.guard.latched != (BOOL)0) {
            return (BOOL)0;
        }
        if (gSns.packMalformed != (BOOL)0) {
            return (BOOL)0;
        }
        snsRpcInit(&gSns.rpc, (gSns.packLoaded != (BOOL)0) ? &gSns.pack : 0);
        gSns.step = 2;
    }
    if (gSns.step < 3 && gSns.targetStage >= DRV_STAGE_ACTIVE) {
        (VOID)startSnsLifecycle();
    }
    return (BOOL)1;
}

VOID dropStreams(BOOL tellDsp)
{
    UINT8 payload[8];
    if (tellDsp != (BOOL)0 && gSns.ops.snsSend != 0 &&
        gSns.guard.state == SNS_GUARD_RUN) {
        for (UINT32 i = 0u; i < SNS_CH_COUNT; ++i) {
            SensorsSnsChannel *ch = &gSns.ch[i];
            if (ch->enabled != (BOOL)0 && ch->suidFound != (BOOL)0) {
                (VOID)sendClientRequest(&ch->suid, SNS_MSG_DISABLE_REQ, payload, 0u);
            }
        }
    }
    resetChannels((BOOL)1);
    clearOutputs();
    if (gSns.targetStage >= DRV_STAGE_ACTIVE) {
        gSns.step = 2;
    }
}

VOID teardownOnStrike(VOID)
{
    resetChannels((BOOL)1);
    clearOutputs();
    for (UINT32 i = 0u; i < SNS_RPC_MAX_FILES; ++i) {
        gSns.rpc.fileUsed[i] = (BOOL)0;
        gSns.rpc.filePosition[i] = 0u;
    }
}

INT32 computeSnsState(VOID)
{
    if (gSns.targetStage < DRV_STAGE_ACTIVE || gSns.asleep != (BOOL)0) {
        return SNS_SNS_OFF;
    }
    if (gSns.guard.latched != (BOOL)0) {
        return SNS_SNS_FAILED;
    }
    if (gSns.guard.state != SNS_GUARD_RUN || gSns.ops.snsSend == 0) {
        return SNS_SNS_WAIT_GUARD;
    }
    if (gSns.ch[SNS_CH_LIGHT].enabled != (BOOL)0 &&
        gSns.ch[SNS_CH_ACCEL].enabled != (BOOL)0) {
        return SNS_SNS_STREAMING;
    }
    if (gSns.ch[0].attrSent != (BOOL)0 || gSns.ch[1].attrSent != (BOOL)0 ||
        gSns.ch[0].attrDone != (BOOL)0 || gSns.ch[1].attrDone != (BOOL)0) {
        return SNS_SNS_ATTR;
    }
    if (gSns.step >= 3) {
        return SNS_SNS_SUID;
    }
    return SNS_SNS_WAIT_GUARD;
}

VOID refreshState(SensorsState *out)
{
    ZeroMem(out, sizeof(*out));
    out->stage = (INT32)gSns.targetStage;
    out->step = gSns.step;
    out->guardState = gSns.guard.state;
    out->guardReason = gSns.guard.reason;
    out->guardLatched = gSns.guard.latched;
    out->packValid = gSns.packLoaded;
    out->packEntries = gSns.survey.packEntries;
    out->packSize = (gSns.packPresent != (BOOL)0) ? gSns.ops.packSize : 0u;
    out->smmuValid = gSns.survey.smmuValid;
    out->smmuKeep[0] = gSns.survey.stream[0].keep;
    out->smmuKeep[1] = gSns.survey.stream[1].keep;
    out->rateHz = gSns.rateHz;
    out->healthSeen = gSns.healthSeen;
    out->healthy = gSns.healthy;
    out->lightValid = gSns.lightValid;
    out->milliLux = gSns.milliLux;
    out->targetValid = gSns.targetValid;
    out->lightTargetPermille = gSns.lightTargetPermille;
    out->edge = gSns.edge;
    out->rotation = gSns.rotationValue;
    out->seq = gSns.seq;
    out->snsState = computeSnsState();
    out->attached = gSns.attached;
    out->hall = gSns.hall;
    out->locked = gSns.locked;
    out->asleep = gSns.asleep;
    out->requests = gSns.guard.requests;
    out->refused = gSns.guard.refused;
    out->failures = gSns.guard.failures;
    out->rpcCalls = gSns.rpc.calls;
    out->rpcOpens = gSns.rpc.opens;
    out->rpcReads = gSns.rpc.reads;
    out->rpcRefused = gSns.rpc.refused;
    out->rpcMissing = gSns.rpc.missing;
    out->snsSent = gSns.snsSent;
    out->snsReceived = gSns.snsReceived;
    out->updatedMs = gSns.updatedMs;
}

VOID updateSurveyGuard(VOID)
{
    gSns.survey.guardState = gSns.guard.state;
    gSns.survey.guardReason = gSns.guard.reason;
}

} /* namespace */

extern "C" {

BOOL sensors_init(VOID)
{
    SensorsPlatformOps savedOps;
    BOOL savedBound;
    SnsGovernorConfig savedCfg;
    BOOL savedHasCfg;
    UINT32 rate;

    if (gSns.initialized != (BOOL)0 && gSns.guard.latched != (BOOL)0) {
        return (BOOL)0; /* the boot latch survives re-init; only sensors_reset clears it */
    }
    savedOps = gSns.ops;
    savedBound = gSns.opsBound;
    savedCfg = gSns.guardOverride;
    savedHasCfg = gSns.hasGuardOverride;
    ZeroMem(&gSns, sizeof(gSns));
    gSns.ops = savedOps;
    gSns.opsBound = savedBound;
    gSns.guardOverride = savedCfg;
    gSns.hasGuardOverride = savedHasCfg;

    gSns.initialized = (BOOL)1;
    gSns.targetStage = featureGetStage(FEATURE_SW_SENSORS);
    if (gSns.targetStage > DRV_STAGE_ACTIVE) {
        gSns.targetStage = DRV_STAGE_INERT;
    }
    rate = featureGetParam(FEATURE_PARAM_SENSORS_RATE);
    if (rate < SNS_RATE_MIN_HZ || rate > SNS_RATE_MAX_HZ) {
        rate = SNS_RATE_DEFAULT_HZ;
    }
    gSns.rateHz = rate;
    snsGovernorInit(&gSns.guard, (gSns.hasGuardOverride != (BOOL)0) ? &gSns.guardOverride : 0);
    snsAlsInit(&gSns.als);
    snsOrientInit(&gSns.orient);
    snsRotationInit(&gSns.rotationCfgState);
    snsRotationDefaults(&gSns.rotCfg);
    snsAxesIdentity(&gSns.axes);
    {
        SnsAxes gyro;
        SnsAxes mag;
        (VOID)snsAxesParse(SNS_ACCEL_AXES, &gSns.axes, &gyro, &mag);
    }
    gSns.edge = SNS_EDGE_NONE;
    gSns.rotationValue = -1;
    gSns.step = 0;
    snsRpcInit(&gSns.rpc, 0);
    if (gSns.targetStage == DRV_STAGE_INERT) {
        return (BOOL)1;
    }
    if (gSns.opsBound == (BOOL)0) {
        return (BOOL)0;
    }
    return advanceBringup();
}

VOID sensors_reset(VOID)
{
    SensorsPlatformOps savedOps;
    BOOL savedBound;
    SnsGovernorConfig savedCfg;
    BOOL savedHasCfg;

    savedOps = gSns.ops;
    savedBound = gSns.opsBound;
    savedCfg = gSns.guardOverride;
    savedHasCfg = gSns.hasGuardOverride;
    ZeroMem(&gSns, sizeof(gSns));
    gSns.ops = savedOps;
    gSns.opsBound = savedBound;
    gSns.guardOverride = savedCfg;
    gSns.hasGuardOverride = savedHasCfg;
}

VOID sensors_bind_ops(const SensorsPlatformOps *ops)
{
    if (ops == 0) {
        gSns.opsBound = (BOOL)0;
        ZeroMem(&gSns.ops, sizeof(gSns.ops));
        return;
    }
    gSns.ops = *ops;
    gSns.opsBound = (BOOL)1;
    if (gSns.initialized != (BOOL)0 && gSns.guard.latched == (BOOL)0) {
        gSns.step = 0;
        gSns.packLoaded = (BOOL)0;
        gSns.packMalformed = (BOOL)0;
        gSns.packPresent = (BOOL)0;
        ZeroMem(&gSns.survey, sizeof(gSns.survey));
        snsRpcInit(&gSns.rpc, 0);
    }
}

VOID sensors_configure_guard(const SnsGovernorConfig *cfg)
{
    if (cfg == 0) {
        gSns.hasGuardOverride = (BOOL)0;
        return;
    }
    gSns.guardOverride = *cfg;
    gSns.hasGuardOverride = (BOOL)1;
    if (gSns.initialized != (BOOL)0 && gSns.guard.latched == (BOOL)0) {
        gSns.guard.cfg = *cfg;
        if (gSns.guard.cfg.backoffFirstMs == 0u) {
            gSns.guard.cfg.backoffFirstMs = 1u;
        }
        if (gSns.guard.cfg.backoffMaxMs < gSns.guard.cfg.backoffFirstMs) {
            gSns.guard.cfg.backoffMaxMs = gSns.guard.cfg.backoffFirstMs;
        }
        if (gSns.guard.cfg.bucket == 0u) {
            gSns.guard.cfg.bucket = 1u;
        }
    }
}

DriverStage sensors_stage(VOID)
{
    return gSns.targetStage;
}

INT32 sensors_bringup_step(VOID)
{
    return gSns.step;
}

const CHAR8 *sensors_stage_name(INT32 step)
{
    switch (step) {
    case DRV_STAGE_INERT: return "inert";
    case DRV_STAGE_SURVEY: return "survey";
    case DRV_STAGE_INIT: return "init";
    case DRV_STAGE_ACTIVE: return "active";
    default: return "?";
    }
}

BOOL sensors_survey(SensorsSurvey *out)
{
    BOOL ok;
    if (gSns.initialized == (BOOL)0 || gSns.opsBound == (BOOL)0 ||
        gSns.targetStage == DRV_STAGE_INERT) {
        if (out != 0) {
            ZeroMem(out, sizeof(*out));
        }
        return (BOOL)0;
    }
    ok = runSurvey();
    if (ok != (BOOL)0 && gSns.step < 1) {
        gSns.step = 1;
    }
    updateSurveyGuard();
    if (out != 0) {
        *out = gSns.survey;
    }
    return ok;
}

BOOL sensors_get_survey(SensorsSurvey *out)
{
    if (out == 0) {
        return (BOOL)0;
    }
    updateSurveyGuard();
    *out = gSns.survey;
    return gSns.survey.valid;
}

BOOL sensors_set_health(const AdspHealthSnapshot *health)
{
    UINT64 now;
    INT32 state;
    if (gSns.initialized == (BOOL)0) {
        return (BOOL)0;
    }
    now = snsNow();
    gSns.healthSeen = (BOOL)1;
    gSns.healthy = (BOOL)0;
    if (health != 0) {
        gSns.health = *health;
        gSns.healthy = adspHealthIsUsable(&gSns.health);
    } else {
        ZeroMem(&gSns.health, sizeof(gSns.health));
    }
    state = snsGovernorObserve(&gSns.guard, health, now);
    updateSurveyGuard();
    if (state == SNS_GUARD_OFF) {
        teardownOnStrike();
    }
    gSns.updatedMs = now;
    return (gSns.healthy != (BOOL)0) ? (BOOL)1 : (BOOL)0;
}

VOID sensors_set_conditions(BOOL keyboardAttached, BOOL hallClosed, BOOL locked)
{
    UINT64 now = snsNow();
    const BOOL coverChanged = ((gSns.attached != (BOOL)0) != (keyboardAttached != (BOOL)0)) ||
                              ((gSns.hall != (BOOL)0) != (hallClosed != (BOOL)0));
    gSns.attached = keyboardAttached;
    gSns.hall = hallClosed;
    gSns.locked = locked;
    if (coverChanged != (BOOL)0) {
        gSns.rotationCfgState.edge = SNS_EDGE_NONE;
    }
    if (gSns.guard.latched != (BOOL)0 || gSns.asleep != (BOOL)0) {
        return;
    }
    {
        const INT32 rot = snsRotationStep(&gSns.rotationCfgState, &gSns.rotCfg, gSns.edge,
                                          gSns.attached, gSns.hall, gSns.locked, now);
        if (rot >= 0) {
            gSns.rotationValue = rot;
            ++gSns.seq;
        }
    }
    gSns.updatedMs = now;
}

VOID sensors_set_sleep(BOOL asleep)
{
    if (gSns.initialized == (BOOL)0) {
        return;
    }
    asleep = (asleep != (BOOL)0) ? (BOOL)1 : (BOOL)0;
    if (asleep == gSns.asleep) {
        return;
    }
    gSns.asleep = asleep;
    if (asleep != (BOOL)0) {
        dropStreams((BOOL)1);
    } else {
        if (gSns.targetStage >= DRV_STAGE_ACTIVE) {
            gSns.step = 2;
        }
    }
    gSns.updatedMs = snsNow();
}

BOOL sensors_poll(VOID)
{
    UINT64 now;
    if (gSns.initialized == (BOOL)0 || gSns.targetStage == DRV_STAGE_INERT ||
        gSns.opsBound == (BOOL)0) {
        return (BOOL)0;
    }
    now = snsNow();
    if (gSns.healthSeen != (BOOL)0) {
        const INT32 before = gSns.guard.state;
        const INT32 state = snsGovernorObserve(&gSns.guard, &gSns.health, now);
        updateSurveyGuard();
        if (state == SNS_GUARD_OFF) {
            teardownOnStrike();
            gSns.updatedMs = now;
            return (BOOL)0;
        }
        if (before == SNS_GUARD_RUN && state != SNS_GUARD_RUN) {
            dropStreams((BOOL)0);
        }
    }
    if (gSns.asleep != (BOOL)0) {
        gSns.updatedMs = now;
        return (BOOL)1;
    }
    if (advanceBringup() == (BOOL)0) {
        gSns.updatedMs = now;
        return (BOOL)0;
    }
    if (gSns.step == 3 && gSns.targetStage >= DRV_STAGE_ACTIVE &&
        gSns.guard.state == SNS_GUARD_RUN && gSns.ops.snsSend != 0) {
        (VOID)pumpChannels();
        if (gSns.lightValid != (BOOL)0) {
            const INT32 target = snsAlsStep(&gSns.als, (BOOL)0, 0, now);
            if (target >= 0) {
                gSns.targetValid = (BOOL)1;
                gSns.lightTargetPermille = (UINT32)target;
                ++gSns.seq;
            }
        }
    }
    gSns.updatedMs = now;
    return (BOOL)1;
}

BOOL sensors_get_state(SensorsState *out)
{
    if (out == 0) {
        return (BOOL)0;
    }
    refreshState(out);
    return (gSns.initialized != (BOOL)0) ? (BOOL)1 : (BOOL)0;
}

UINT32 sensors_rate_hz(VOID)
{
    return gSns.rateHz;
}

INT32 sensors_sns_receive(const UINT8 *data, UINT32 length)
{
    SnsQmi qmi;
    BOOL hasClient = (BOOL)0;
    UINT64 clientId = 0u;
    const UINT8 *message = 0;
    UINT32 messageLength = 0u;
    SnsEvents events;
    SnsEvent ev;
    INT32 r;
    UINT64 now;

    if (gSns.initialized == (BOOL)0) {
        return -1;
    }
    if (snsQmiParse(data, length, &qmi) != 0) {
        return -1;
    }
    if (snsQmiReportParse(&qmi, &hasClient, &clientId, &message, &messageLength) != 0) {
        return -1;
    }
    (VOID)hasClient;
    (VOID)clientId;
    if (snsEventsOpen(&events, message, messageLength) != 0) {
        return -1;
    }
    now = snsNow();
    while ((r = snsEventsNext(&events, &ev)) == 1) {
        ++gSns.snsReceived;
        if (ev.msgId == SNS_MSG_SUID_EVENT && events.hasSuid != (BOOL)0 &&
            snsSuidEqual(&events.suid, &kSnsSuidLookup) != (BOOL)0) {
            SnsSuidEvent suidEvent;
            if (snsParseSuidEvent(ev.payload, ev.length, &suidEvent) != 0) {
                return -1;
            }
            for (UINT32 i = 0u; i < SNS_CH_COUNT; ++i) {
                static const CHAR8 *const kTypes[SNS_CH_COUNT] = { SNS_TYPE_LIGHT, SNS_TYPE_ACCEL };
                if (suidEvent.count == 0u || suidEvent.dataType[0] == '\0') {
                    continue;
                }
                if (sameText(suidEvent.dataType, kTypes[i]) == (BOOL)0) {
                    continue;
                }
                if (gSns.ch[i].suidFound == (BOOL)0) {
                    gSns.ch[i].suid = suidEvent.suid[0];
                    gSns.ch[i].suidFound = (BOOL)1;
                    gSns.ch[i].suidSent = (BOOL)1;
                    gSns.ch[i].attrSent = (BOOL)0;
                    gSns.ch[i].attrDone = (BOOL)0;
                    gSns.ch[i].enabled = (BOOL)0;
                }
            }
        } else if (ev.msgId == SNS_MSG_ATTR_EVENT && events.hasSuid != (BOOL)0) {
            for (UINT32 i = 0u; i < SNS_CH_COUNT; ++i) {
                if (gSns.ch[i].suidFound == (BOOL)0 ||
                    snsSuidEqual(&events.suid, &gSns.ch[i].suid) == (BOOL)0) {
                    continue;
                }
                {
                    SnsAttrSummary attr;
                    if (snsParseAttrEvent(ev.payload, ev.length, &attr) != 0) {
                        return -1;
                    }
                    if (attr.available == 0) {
                        gSns.ch[i].unsupported = (BOOL)1;
                    }
                    gSns.ch[i].attrDone = (BOOL)1;
                    gSns.ch[i].attrSent = (BOOL)1;
                }
            }
        } else if (ev.msgId == SNS_MSG_SENSOR_EVENT && events.hasSuid != (BOOL)0) {
            for (UINT32 i = 0u; i < SNS_CH_COUNT; ++i) {
                if (gSns.ch[i].suidFound == (BOOL)0 ||
                    snsSuidEqual(&events.suid, &gSns.ch[i].suid) == (BOOL)0) {
                    continue;
                }
                if (i == (UINT32)SNS_CH_LIGHT) {
                    SnsSensorSample sample;
                    if (snsParseSensorEvent(ev.payload, ev.length, &sample) != 0) {
                        return -1;
                    }
                    if (sample.count >= 1u && gSns.guard.state == SNS_GUARD_RUN &&
                        gSns.asleep == (BOOL)0) {
                        const INT32 milli = snsFloatToMilli(sample.data[0]);
                        const INT32 target = snsAlsStep(&gSns.als, (BOOL)1, milli, now);
                        gSns.lightValid = (BOOL)1;
                        gSns.milliLux = (milli > 0) ? (UINT32)milli : 0u;
                        ++gSns.seq;
                        if (target >= 0) {
                            gSns.targetValid = (BOOL)1;
                            gSns.lightTargetPermille = (UINT32)target;
                            ++gSns.seq;
                        }
                    }
                } else {
                    SnsSensorSample sample;
                    UINT32 gap;
                    if (snsParseSensorEvent(ev.payload, ev.length, &sample) != 0) {
                        return -1;
                    }
                    gap = 1000u / gSns.rateHz;
                    if (gap == 0u) {
                        gap = 1u;
                    }
                    if (sample.count >= 3u && gSns.guard.state == SNS_GUARD_RUN &&
                        gSns.asleep == (BOOL)0 &&
                        (gSns.haveAccel == (BOOL)0 || now >= gSns.lastAccelMs + (UINT64)gap)) {
                        const INT32 edge = snsOrientSample(&gSns.orient, &gSns.axes,
                                                           sample.data, now);
                        gSns.haveAccel = (BOOL)1;
                        gSns.lastAccelMs = now;
                        if (edge >= 0) {
                            gSns.edge = edge;
                            ++gSns.seq;
                        }
                        if (gSns.edge >= 0) {
                            const INT32 rot = snsRotationStep(
                                &gSns.rotationCfgState, &gSns.rotCfg, gSns.edge,
                                gSns.attached, gSns.hall, gSns.locked, now);
                            if (rot >= 0) {
                                gSns.rotationValue = rot;
                                ++gSns.seq;
                            }
                        }
                    }
                }
            }
        } else if (ev.msgId == SNS_MSG_ERROR_EVENT) {
            INT64 error = 0;
            if (snsParseErrorEvent(ev.payload, ev.length, &error) != 0) {
                return -1;
            }
            (VOID)error;
            gSns.guard.failures++;
            snsGovernorResult(&gSns.guard, (BOOL)0, now);
            for (UINT32 i = 0u; i < SNS_CH_COUNT; ++i) {
                gSns.ch[i].enabled = (BOOL)0;
                gSns.ch[i].attrDone = (BOOL)0;
                gSns.ch[i].attrSent = (BOOL)0;
            }
        }
    }
    if (r < 0) {
        return -1;
    }
    gSns.updatedMs = now;
    return (INT32)gSns.snsReceived;
}

INT32 sensors_rpc_dispatch(const UINT8 *blob, UINT32 length, UINT32 sc,
                           UINT8 *answer, UINT32 answerCapacity, UINT32 *answerLength)
{
    SnsRpcCall call;
    INT32 rc;
    if (answerLength != 0) {
        *answerLength = 0u;
    }
    if (gSns.initialized == (BOOL)0 || gSns.opsBound == (BOOL)0) {
        return SNS_RPC_EBADPARM;
    }
    if (gSns.guard.state == SNS_GUARD_OFF) {
        /* A dying DSP is never touched; callers still get an immediate error. */
        return SNS_RPC_EUNSUPPORTED;
    }
    if (gSns.packLoaded == (BOOL)0) {
        return SNS_RPC_EFAILED;
    }
    rc = snsRpcUnpack(blob, length, sc, gSns.rpcScratch, kRpcScratchBytes, &call);
    if (rc != SNS_RPC_OK) {
        return rc;
    }
    rc = snsRpcServe(&gSns.rpc, &call);
    if (rc == SNS_RPC_OK) {
        const UINT32 n = snsRpcPackAnswer(&call, answer, answerCapacity);
        if (answerLength != 0) {
            *answerLength = n;
        }
    }
    gSns.updatedMs = snsNow();
    return rc;
}

} /* extern "C" */
