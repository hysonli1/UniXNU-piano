/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AudioReach.h — AudioReach GPR command sequencing, speaker rotation, TDM plan and
 * the integer-only software limiter for the SM8750 audio path.
 *
 * Layering: the GPR packet codec is L1 Qcom's qcomGprEncode/Decode/Spf* and the
 * DSP DMA slice validation is L2.5 AdspContract's adspDspRangeInSlice() over
 * ADSP_DSP_MEM_AUDIO_BASE/SIZE. The GPR channel identity is the contract's
 * ADSP_CH_AUDIO_GPR ("adsp_apps").
 *
 * The sequencer sends exactly one APM/PRM command at a time; the caller passes the
 * packet to the ADSP transport and feeds the matching reply back. On the first
 * forward error (non-zero status, missing answer, timeout, local action failure)
 * the completed steps (including the failed step) are undone in strict reverse
 * order. Undo commands continue in reverse order even if one undo itself fails.
 *
 * Pure logic: no I/O, no heap, no float, no static constructors.
 */
#pragma once
#ifndef AUDIO_REACH_H
#define AUDIO_REACH_H

#include "types.h"
#include "AdspContract.h"
#include "BootArgsContract.h"
#include "CrossDriverContract.h"
#include "AudioHardware.h"
#include "gpr/QcomGpr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- AudioReach APM/PRM identities and opcodes --------------------------------------- */
#define AUDIO_REACH_APM_INSTANCE         ((UINT32)1u)
#define AUDIO_REACH_PRM_INSTANCE         ((UINT32)2u)
#define AUDIO_REACH_PORT_APM             ((UINT32)1u)
#define AUDIO_REACH_PORT_PRM             ((UINT32)2u)
#define AUDIO_REACH_PORT_DATA            ((UINT32)0x10000000u)

#define AUDIO_REACH_OP_GRAPH_OPEN        0x01001000u
#define AUDIO_REACH_OP_GRAPH_PREPARE     0x01001001u
#define AUDIO_REACH_OP_GRAPH_START       0x01001002u
#define AUDIO_REACH_OP_GRAPH_STOP        0x01001003u
#define AUDIO_REACH_OP_GRAPH_CLOSE       0x01001004u
#define AUDIO_REACH_OP_SET_CFG           0x01001006u
#define AUDIO_REACH_OP_GET_CFG           0x01001007u
#define AUDIO_REACH_OP_MEM_MAP           0x0100100cu
#define AUDIO_REACH_OP_MEM_UNMAP         0x0100100du
#define AUDIO_REACH_OP_PRM_REQUEST       0x0100100fu
#define AUDIO_REACH_OP_PRM_RELEASE       0x01001010u
#define AUDIO_REACH_OP_APM_SPF_STATE     0x02001007u
#define AUDIO_REACH_OP_BASIC_RESULT      QCOM_GPR_OP_BASIC_RESULT
#define AUDIO_REACH_OP_MEM_MAP_DONE      0x02001001u
#define AUDIO_REACH_OP_PRM_REQUEST_DONE  0x02001002u
#define AUDIO_REACH_OP_PRM_RELEASE_DONE  0x02001003u
#define AUDIO_REACH_OP_APM_GET_SPF_STATE QCOM_GPR_OP_APM_GET_SPF_STATE

#define AUDIO_REACH_SPF_MAX_QUERIES      ((UINT32)3u)
#define AUDIO_REACH_MAX_STEPS            ((UINT32)16u)
#define AUDIO_REACH_MAX_PACKET           QCOM_GPR_MAX_PACKET
#define AUDIO_REACH_TOKEN_UNDO_BASE      ((UINT32)0x100u)
#define AUDIO_REACH_TOKEN_SPAN           ((UINT32)0x200u)

/* PRM clock/hardware ids from the verified speaker path. */
#define AUDIO_REACH_CLK_TDM_IBIT         0x202u /* LPASS_CLK_ID_TDM_IBIT, SECONDARY_TDM_RX_0 */
#define AUDIO_REACH_CLK_TX_CORE_MCLK     0x30cu /* LPASS_CLK_ID_TX_CORE_MCLK */
#define AUDIO_REACH_VA_MCLK_HZ           19200000u
#define AUDIO_REACH_HW_MACRO             1u
#define AUDIO_REACH_HW_DCODEC            2u

/* ---- Parameter ranges (FeatureSwitches.def is the source of truth) ------------------- */
#define AUDIO_REACH_GAIN_MIN             0u
#define AUDIO_REACH_GAIN_MAX             192u
#define AUDIO_REACH_GAIN_DEFAULT         160u
#define AUDIO_REACH_CEILING_MIN          1u
#define AUDIO_REACH_CEILING_MAX          60u
#define AUDIO_REACH_CEILING_DEFAULT      20u
#define AUDIO_REACH_CHANNELS             4u

/* AudioReach channel ids carried by the four TDM slots at rotation 0. */
#define AUDIO_REACH_CH_FL                AUDIO_CH_FL
#define AUDIO_REACH_CH_FR                AUDIO_CH_FR
#define AUDIO_REACH_CH_LS                AUDIO_CH_LS
#define AUDIO_REACH_CH_RS                AUDIO_CH_RS

/* ---- GPR packet helpers -------------------------------------------------------------- */

/* One GPR packet: header + optional raw payload. dstPort is the destination instance
 * (APM 1, PRM 2); srcPort is the application port whose answer is awaited. */
UINT32 audioReachBuildPacket(UINT8 *out, UINT32 capacity, UINT32 dstPort, UINT32 srcPort,
                             UINT32 token, UINT32 opcode, const VOID *payload,
                             UINT32 payloadBytes);

/* A BASIC_RESULT packet for a command: payload {opcode, status}. Used by tests and
 * by peers that need to construct the exact answer frame. */
UINT32 audioReachBuildBasicResult(UINT8 *out, UINT32 capacity, UINT32 dstPort,
                                  UINT32 srcPort, UINT32 token, UINT32 opcode,
                                  UINT32 status);

/* Send a packet to the ADSP with a business-level word payload: used for the small
 * APM graph commands / PRM requests / MEM_MAP requests of the TDM plan. */
UINT32 audioReachBuildGraphCommand(UINT8 *out, UINT32 capacity, UINT32 srcPort,
                                   UINT32 token, UINT32 opcode, UINT32 subgraph);
UINT32 audioReachBuildPrmClock(UINT8 *out, UINT32 capacity, UINT32 srcPort, UINT32 token,
                               UINT32 clockId, UINT32 hz, BOOL enable);
UINT32 audioReachBuildMemMap(UINT8 *out, UINT32 capacity, UINT32 srcPort, UINT32 token,
                             UINT64 address, UINT32 bytes);

/* SPF probe wrappers over qcomGprSpf* (kept separate so the sequencer never owns a
 * probe state machine). */
VOID   audioReachSpfInit(QcomGprSpfProbe *probe, UINT32 port, UINT32 maxQueries);
UINT32 audioReachSpfNext(QcomGprSpfProbe *probe, UINT8 out[QCOM_GPR_HEADER_BYTES]);
INT32  audioReachSpfReceive(QcomGprSpfProbe *probe, const UINT8 *data, UINT32 length);
INT32  audioReachSpfTimeout(QcomGprSpfProbe *probe);

/* ---- Single-step sequencer ----------------------------------------------------------- */

typedef struct AudioReachStep AudioReachStep;
typedef UINT32 (*AudioReachEncodeFn)(const AudioReachStep *step, UINT8 *out,
                                     UINT32 capacity, UINT32 port, UINT32 token,
                                     VOID *ctx);
typedef INT32 (*AudioReachLocalFn)(VOID *ctx);

struct AudioReachStep {
    const CHAR8 *name;
    UINT32       dstPort;       /* APM 1 or PRM 2 */
    BOOL         prm;           /* TRUE: answers come back on the PRM port */
    UINT32       opcode;        /* forward command opcode (0 = do not check) */
    UINT32       answerOpcode;  /* expected answer GPR opcode (BASIC_RESULT or PRM done) */
    AudioReachEncodeFn encode;  /* NULL: local-only step */
    AudioReachEncodeFn undo;    /* NULL and undoLocal NULL: nothing to undo */
    UINT32       undoOpcode;
    UINT32       undoAnswerOpcode;
    AudioReachLocalFn local;
    AudioReachLocalFn undoLocal;
    VOID        *ctx;
};

enum AudioReachSeqState {
    AUDIO_REACH_SEQ_IDLE      = 0,
    AUDIO_REACH_SEQ_WAITING   = 1,
    AUDIO_REACH_SEQ_UP        = 2,
    AUDIO_REACH_SEQ_UNWINDING = 3,
    AUDIO_REACH_SEQ_DOWN      = 4,
    AUDIO_REACH_SEQ_FAILED    = 5,
};

#define AUDIO_REACH_SEQ_OK               0
#define AUDIO_REACH_SEQ_ERR_STATUS       1
#define AUDIO_REACH_SEQ_ERR_TIMEOUT      2
#define AUDIO_REACH_SEQ_ERR_BUILD        3
#define AUDIO_REACH_SEQ_ERR_LOCAL        4
#define AUDIO_REACH_SEQ_ERR_ABORT        5
#define AUDIO_REACH_SEQ_ERR_HEALTH       6
#define AUDIO_REACH_SEQ_ERR_ANSWER       7

#define AUDIO_REACH_SEQ_RECEIVE_IGNORED  0
#define AUDIO_REACH_SEQ_RECEIVE_ADVANCED 1
#define AUDIO_REACH_SEQ_RECEIVE_ERROR    2

typedef struct AudioReachSequencer {
    const AudioReachStep *steps;
    UINT32 count;
    UINT32 port;
    UINT32 prmPort;
    UINT32 tokenBase;
    VOID  *ctx;
    UINT32 state;
    INT32  error;
    UINT32 lastStatus;
    UINT32 lastAnswerOpcode;
    INT32  pending;          /* index of the in-flight step, -1 none */
    BOOL   pendingUndo;
    UINT32 pendingToken;
    UINT32 pendingPort;
    UINT32 pendingOpcode;
    UINT32 pendingAnswerOpcode;
    INT32  next;             /* next forward step */
    INT32  undo;             /* next step to undo during unwinding */
    UINT32 done;
    UINT32 commandsSent;
    UINT32 undoCommandsSent;
    UINT32 answers;
    UINT32 ignored;
    UINT32 timeouts;
    UINT32 undoErrors;
    UINT32 localActions;
    UINT32 errorStep;
    BOOL   dspDown;
} AudioReachSequencer;

VOID audioReachSeqInit(AudioReachSequencer *seq, const AudioReachStep *steps,
                       UINT32 count, UINT32 apmPort, UINT32 prmPort,
                       UINT32 tokenBase, VOID *ctx);
/* Runs local steps inline, then returns the next forward/undo packet to send, or 0.
 * Call again after every receive/timeout/abort/stop. */
UINT32 audioReachSeqNext(AudioReachSequencer *seq, UINT8 *out, UINT32 capacity);
/* Feed one received GPR packet. Only the awaited token/port/opcode is accepted. */
INT32 audioReachSeqReceive(AudioReachSequencer *seq, const UINT8 *in, UINT32 length);
VOID audioReachSeqTimeout(AudioReachSequencer *seq);
/* Abort and unwind. dspDown=TRUE skips remote undo commands but still runs local undo. */
VOID audioReachSeqAbort(AudioReachSequencer *seq, INT32 error, BOOL dspDown);
VOID audioReachSeqStop(AudioReachSequencer *seq);
const CHAR8 *audioReachSeqErrorName(INT32 error);

/* ---- Speaker rotation channel remap -------------------------------------------------- */
/* The cross-driver property value is either a quarter-turn count (0..3) or degrees
 * (0, 90, 180, 270). One quarter turn clockwise rotates the logical four-channel
 * field by one TDM slot: physical slot i carries base[(i + q) & 3]. */
UINT32 audioReachRotationQuarterTurns(UINT32 rawRotation);
UINT32 audioReachChannelForSlot(UINT32 rawRotation, UINT32 slot);
UINT32 audioReachSlotForChannel(UINT32 rawRotation, UINT32 channelIndex);
VOID   audioReachChannelRemap(UINT32 rawRotation, UINT8 channelForSlot[AUDIO_REACH_CHANNELS]);

/* ---- TDM plan ------------------------------------------------------------------------ */
typedef struct AudioReachTdmPlan {
    UINT32 rate;
    UINT32 slots;
    UINT32 slotBits;
    UINT32 bitClockHz;
    UINT32 lpaifType;
    UINT32 intfIdx;
    UINT32 slotMask;
    UINT32 syncMode;
    UINT32 dataDelay;
    UINT32 gain;               /* 0..192 */
    UINT32 ceilingDb;          /* 1..60 dBFS down */
    UINT32 rotationQuarter;
    BOOL   toneEnabled;        /* strictly FEATURE_PARAM_AUDIO_TONE == 1 */
    BOOL   dmaMapped;
    UINT64 dmaAddress;
    UINT32 dmaBytes;
    UINT8  channelForSlot[AUDIO_REACH_CHANNELS]; /* logical channel id per physical slot */
} AudioReachTdmPlan;

/* Validate the TDM frame and parameter ranges. tone is admitted only when exactly 1.
 * The DMA buffer stays unmapped until audioReachTdmPlanSetBuffer(). */
INT32 audioReachTdmPlanInit(AudioReachTdmPlan *plan, UINT32 gain, UINT32 ceilingDb,
                            UINT32 tone, UINT32 rawRotation);
INT32 audioReachTdmPlanSetBuffer(AudioReachTdmPlan *plan, UINT64 pa, UINT32 bytes);

/* DMA slice containment: whole [pa, pa+bytes) inside the 2 MiB AudioReach slice
 * (ADSP_DSP_MEM_AUDIO_BASE/SIZE), via adspDspRangeInSlice(). */
BOOL audioReachDspRangeValid(UINT64 pa, UINT64 bytes);

/* ---- Integer-only software limiter --------------------------------------------------- */
typedef struct AudioReachLimiter {
    UINT32 gain;
    UINT32 ceilingDb;
    UINT32 gainQ30;
    UINT32 ceilingLinear;
    UINT32 processed;
    UINT32 limited;
    UINT32 peakInput;
    UINT32 peakOutput;
} AudioReachLimiter;

/* Clamp the parameter to the FeatureSwitches.def range; out-of-range values map to the
 * nearest end (the boot-arg parser itself falls back to the default). */
UINT32 audioReachGainClamp(UINT32 gain);
UINT32 audioReachCeilingClamp(UINT32 ceilingDb);

VOID  audioReachLimiterInit(AudioReachLimiter *limiter, UINT32 gain, UINT32 ceilingDb);
/* Applies the gain factor then a brick-wall ceiling around full scale. Integer-only. */
INT32 audioReachLimiterSample16(AudioReachLimiter *limiter, INT32 sample);
VOID  audioReachLimiterProcess16(AudioReachLimiter *limiter, INT16 *samples, UINT32 count);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_REACH_H */
