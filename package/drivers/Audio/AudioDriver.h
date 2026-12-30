/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AudioDriver.h — L3 audio driver C ABI for the target tablet (SM8750).
 *
 * Board facts live in AudioHardware.h; amplifier sequencing in AudioAmps.h; GPR /
 * AudioReach sequencing, rotation and limiter in AudioReach.h.
 *
 * Stage ladder (FEATURE_SW_AUDIO = "piano-audio", default 0):
 *   0 INERT  : audio_init() returns TRUE with zero MMIO, zero I2C, zero GPIO and
 *              zero DSP accesses.
 *   1 SURVEY : read-only main TLMM CFG/IO of the fourteen audio pins and the Apps
 *              SMMU global stream-match page for SIDs 0x1001/0x1041. It NEVER maps
 *              or touches the VA macro / LPI TLMM windows and sends no DSP command.
 *   2 INIT   : stage 1 survey + ADSP health read (strict read-only client) +
 *              FS19xx DEVID probe + runtime preset validation/application +
 *              TDM plan (tone admitted only when FEATURE_PARAM_AUDIO_TONE == 1).
 *   3 ACTIVE : stage 2 + SPF probe over the injected "adsp_apps" GPR transport.
 *
 * Strict read-only ADSP client: this module NEVER starts, stops or restarts the DSP,
 * never votes its rails, and never writes a DSP power/clock register. Every DSP
 * command is preceded by adspHealthIsUsable(); any health anomaly latches the
 * fail-closed state: no further DSP command is sent and all four amplifiers are
 * muted, powered down and held in reset.
 *
 * audio_reset() contract: it clears all software state (stage, survey, amps, plan,
 * SPF probe, health latch) and drops the bound platform ops. It performs NO hardware
 * access. Callers that may have live amplifiers MUST call audio_fail_safe() first
 * (the XNU wrapper's stop()/free() does). The bounded ledger is preserved across
 * audio_reset() so its monotonic counters remain meaningful.
 *
 * audio_init() returns FALSE only for a missing binding/mandatory survey window (or
 * an unreadable stage at 0/1). Once stage 2/3 starts, amplifier, preset or ADSP
 * health failures latch the fail-closed state and return TRUE: the caller can then
 * register the service and observe the fault through audio_get_status() and
 * audio_poll() (the XNU wrapper publishes it as piano-audio-fault / active = 0).
 */
#pragma once
#ifndef AUDIO_DRIVER_H
#define AUDIO_DRIVER_H

#include "types.h"
#include "BootArgsContract.h"
#include "AdspContract.h"
#include "CrossDriverContract.h"
#include "AudioHardware.h"
#include "AudioAmps.h"
#include "AudioReach.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Bounded, zero-heap ledger (numeric metadata only, never PCM) ------------------- */
#define AUDIO_LEDGER_ENTRIES             ((UINT32)128u)

typedef enum AudioLedgerKind {
    AUDIO_LEDGER_NONE = 0,
    AUDIO_LEDGER_INIT = 1,
    AUDIO_LEDGER_STAGE = 2,
    AUDIO_LEDGER_SURVEY = 3,
    AUDIO_LEDGER_AMP_PROBE = 4,
    AUDIO_LEDGER_PRESET = 5,
    AUDIO_LEDGER_PLAN = 6,
    AUDIO_LEDGER_SPF_SEND = 7,
    AUDIO_LEDGER_SPF_RECV = 8,
    AUDIO_LEDGER_SPF_READY = 9,
    AUDIO_LEDGER_SPF_TIMEOUT = 10,
    AUDIO_LEDGER_HEALTH_OK = 11,
    AUDIO_LEDGER_HEALTH_FAULT = 12,
    AUDIO_LEDGER_FAIL_SAFE = 13,
    AUDIO_LEDGER_FAIL_SAFE_DONE = 14,
    AUDIO_LEDGER_DSP_REJECT = 15,
    AUDIO_LEDGER_POLL = 16,
    AUDIO_LEDGER_ROTATION = 17,
    AUDIO_LEDGER_PRM_CONFIRM = 18,
    AUDIO_LEDGER_VA_BLOCKED = 19,
    AUDIO_LEDGER_VA_ACCESS = 20,
    AUDIO_LEDGER_LPI_BLOCKED = 21,
    AUDIO_LEDGER_LPI_ACCESS = 22,
    AUDIO_LEDGER_RESET = 23,
} AudioLedgerKind;

typedef struct AudioLedgerEntry {
    UINT32 seq;        /* monotonic 1-based sequence */
    UINT64 timeUs;     /* injected monotonic time, diagnostic only */
    UINT16 kind;       /* AudioLedgerKind */
    UINT16 slot;       /* amplifier slot or 0 */
    UINT32 a;
    UINT32 b;
    UINT32 c;
} AudioLedgerEntry;

typedef struct AudioLedger {
    AudioLedgerEntry entries[AUDIO_LEDGER_ENTRIES];
    UINT32 written;      /* atomic monotonic total events ever written */
    UINT32 overwritten;  /* atomic monotonic count of events overwritten (written - 128) */
} AudioLedger;

/* ---- Survey snapshots ---------------------------------------------------------------- */
typedef struct AudioPinSurvey {
    UINT32 gpio;
    UINT32 cfg;
    UINT32 io;
    BOOL   read;
} AudioPinSurvey;

typedef struct AudioSmmuStreamSurvey {
    BOOL   present;
    UINT32 slot;
    UINT32 smr;
    UINT32 s2cr;
} AudioSmmuStreamSurvey;

typedef struct AudioSurvey {
    BOOL valid;
    AudioPinSurvey pins[AUDIO_HW_PIN_COUNT];
    UINT32 tlmmReads;
    UINT32 smmuReads;
    UINT32 smmuIdr0;
    UINT32 smmuIdr1;
    UINT32 smmuIdr2;
    UINT32 smmuSmrCount;
    AudioSmmuStreamSurvey streamA; /* 0x1001 / mask 0x0080 */
    AudioSmmuStreamSurvey streamB; /* 0x1041 / mask 0x0020 */
} AudioSurvey;

/* ---- Fault / status ------------------------------------------------------------------ */
typedef enum AudioFaultReason {
    AUDIO_FAULT_NONE = 0,
    AUDIO_FAULT_ADSP_HEALTH_UNAVAILABLE = 1,
    AUDIO_FAULT_ADSP_HEALTH_UNUSABLE = 2,
    AUDIO_FAULT_AMP_PROBE = 3,
    AUDIO_FAULT_PRESET = 4,
    AUDIO_FAULT_MANUAL = 5,
} AudioFaultReason;

typedef struct AudioDriverStatus {
    UINT32 stage;                 /* DriverStage */
    BOOL   initialized;
    BOOL   opsBound;
    BOOL   faultLatched;
    UINT32 faultReason;
    BOOL   adspHealthUsable;
    BOOL   toneEnabled;           /* FEATURE_PARAM_AUDIO_TONE == 1 */
    BOOL   ampProbeOk;
    BOOL   presetLoaded;
    UINT32 ampPresentMask;
    UINT32 ampConfiguredMask;
    UINT32 ampResetErrors;
    UINT32 ampOffErrors;
    UINT32 presetBytes;
    UINT8  presetVerdict;
    BOOL   planValid;
    AudioReachTdmPlan plan;
    BOOL   spfSupported;
    BOOL   spfInitialized;
    BOOL   spfReady;
    UINT32 spfState;
    UINT32 spfQueries;
    UINT32 spfAnswers;
    UINT32 spfErrors;
    UINT32 dspCommands;
    UINT32 dspRejected;
    UINT32 healthChecks;
    UINT32 vaAccesses;
    UINT32 lpiAccesses;
    BOOL   prmClocksConfirmed;
    UINT32 rotation;
    BOOL   active;
    UINT32 ledgerWritten;
    UINT32 ledgerOverwritten;
} AudioDriverStatus;

/* ---- Platform injection -------------------------------------------------------------- */
typedef struct AudioMmioWindows {
    volatile UINT8 *tlmmBase;
    UINT32          tlmmSize;
    volatile UINT8 *smmuBase;
    UINT32          smmuSize;
    volatile UINT8 *vaMacroBase;
    UINT32          vaMacroSize;
    volatile UINT8 *lpiTlmmBase;
    UINT32          lpiTlmmSize;
} AudioMmioWindows;

/* loadPreset: 0 success, 1 missing, negative error. gprReceive: >0 length, 0 none.
 * adspHealth must only read an ADSP health snapshot (CROSS_PFN_ADSP_HEALTH). This
 * module never gets a handle that can start/stop/vote the DSP. */
typedef struct AudioPlatformOps {
    AudioMmioWindows mmio;
    VOID              *ctx;
    QcomBitI2c        *i2cBus;       /* production open-drain QcomBitI2c, or NULL */
    AudioAmpTransferFn i2cTransfer;  /* host/test transfer callback, or NULL */
    AudioAmpDelayFn    delayUs;
    VOID             (*delayMs)(VOID *ctx, UINT32 ms);
    INT32            (*resetSet)(VOID *ctx, UINT32 slot, BOOL release);
    INT32            (*loadPreset)(VOID *ctx, const CHAR8 *path, UINT8 *buffer,
                                   UINT32 capacity, UINT32 *outSize);
    UINT32           (*speakerRotation)(VOID *ctx);
    BOOL             (*adspHealth)(VOID *ctx, AdspHealthSnapshot *out);
    INT32            (*gprSend)(VOID *ctx, const UINT8 *data, UINT32 length);
    INT32            (*gprReceive)(VOID *ctx, UINT8 *data, UINT32 capacity,
                                   UINT32 *outLength);
    UINT64           (*nowUs)(VOID *ctx);
} AudioPlatformOps;

/* ---- Exported C ABI (audio_* only, see build.mk EXPORTS) ----------------------------- */
VOID        audio_bind_ops(const AudioPlatformOps *ops);
BOOL        audio_init(VOID);
VOID        audio_reset(VOID);
DriverStage audio_stage(VOID);
BOOL        audio_survey(AudioSurvey *out);
BOOL        audio_get_status(AudioDriverStatus *out);
BOOL        audio_poll(VOID);
VOID        audio_fail_safe(VOID);

/* Integration seam: set only after the PRM clock request answers confirmed the VA
 * macro/TDM clocks are running. Until then VA macro and LPI TLMM reads are refused. */
#define AUDIO_DRIVER_OK              0
#define AUDIO_DRIVER_ERR_ARG         (-1)
#define AUDIO_DRIVER_ERR_NOT_READY   (-2)
VOID        audio_driver_prm_confirm(BOOL confirmed);
INT32       audio_driver_va_read32(UINT32 offset, UINT32 *out);
INT32       audio_driver_lpi_read32(UINT32 offset, UINT32 *out);

/* Read-only view of the bounded ledger (never dereference for longer than a snapshot). */
const AudioLedger *audio_driver_ledger(VOID);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_DRIVER_H */
