/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PolicyService.h — L4 Policy, Android/macOS dual-boot BootMailbox, and observe C ABI.
 *
 * Pure C11 / C++20 interface using types.h widths and L2.5 Contracts only.
 * Zero L3 driver or sibling service includes, zero static sysctl macros, zero weak imports.
 *
 * Dual feature switches (FeatureSwitches.def):
 *   - FEATURE_SW_POLICY  ("piano-policy")  gates PolicyEngine + PianoPolicyService;
 *   - FEATURE_SW_MAILBOX ("piano-mailbox") independently gates BootMailbox SPMI writes.
 *     Zero SPMI CHNLS writes occur unless BOTH switches are DRV_STAGE_ACTIVE AND
 *     qcomSpmiFindPpid() confirms EE0 owns PMK8550 SDAM2 PPID 0x071.
 */
#pragma once
#ifndef PIANO_POLICY_SERVICE_H
#define PIANO_POLICY_SERVICE_H

#include "types.h"
#include "BootArgsContract.h"
#include "CallerPrivilegeContract.h"
#include "CrossDriverContract.h"
#include "ObserveSysctlContract.h"
#include "PowerTelemetryContract.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

/* IOService::callPlatformFunction names (in addition to CROSS_PFN_SLEEP_CANCEL and
 * CROSS_PFN_PERF_INPUT from CrossDriverContract.h). */
#define PIANO_PFN_POLICY_POWER_KEY      "piano-policy-power-key"
#define PIANO_PFN_POLICY_OBSERVE        "piano-policy-observe"

/* IORegistry property keys published by PianoPolicyService. */
#define PIANO_PROP_POLICY_STAGE         "piano-policy-stage"
#define PIANO_PROP_MAILBOX_STAGE        "piano-mailbox-stage"
#define PIANO_PROP_MAILBOX_PENDING      "pending-next"
#define PIANO_PROP_MAILBOX_HAVE_ANDROID "have-android"
#define PIANO_PROP_MAILBOX_HAVE_MACOS   "have-macos"
#define PIANO_PROP_MAILBOX_WRITABLE     "piano-mailbox-writable"
#define PIANO_PROP_MAILBOX_EE0_OWNED    "piano-mailbox-ee0-owned"
#define PIANO_PROP_POLICY_PROFILE       "piano-policy-profile"
#define PIANO_PROP_POLICY_GPU_CEILING   "piano-policy-gpu-ceiling-khz"
#define PIANO_PROP_POLICY_DARK_IDLE     "piano-policy-dark-idle-mask"
#define PIANO_PROP_POLICY_CLAMSHELL_ALLOW "piano-policy-clamshell-allowed"
#define PIANO_PROP_POLICY_OBSERVE_READY "piano-policy-observe-ready"

/* Dual-boot OS inventory bits (Android + macOS ONLY; no Linux bit, no Windows bit). */
#define PIANO_BOOT_OS_ANDROID           BIT(1)
#define PIANO_BOOT_OS_MACOS             BIT(2)
#define PIANO_BOOT_OS_DUAL_MASK         (PIANO_BOOT_OS_ANDROID | PIANO_BOOT_OS_MACOS)

/* System wake source mask bits for clamshell policy. */
#define PIANO_WAKE_POWER_KEY            BIT(0)
#define PIANO_WAKE_LID                  BIT(1)
#define PIANO_WAKE_USB                  BIT(2)
#define PIANO_WAKE_VOLDOWN              BIT(3)
#define PIANO_WAKE_KEYBOARD             BIT(4)

/* Mailbox return codes (0 = success, negative = error). */
#define PIANO_MAILBOX_OK                0
#define PIANO_MAILBOX_ERR_PERM          (-1)
#define PIANO_MAILBOX_ERR_NOT_READY     (-2)
#define PIANO_MAILBOX_ERR_IO            (-5)
#define PIANO_MAILBOX_ERR_READ_ONLY     (-13)
#define PIANO_MAILBOX_ERR_NOT_INSTALLED (-19)
#define PIANO_MAILBOX_ERR_INVALID_TARGET (-22)

/* Observe sysctl formatter return codes (0 = success, negative = error). */
#define PIANO_OBSERVE_OK                0
#define PIANO_OBSERVE_ERR_PERM          (-1)
#define PIANO_OBSERVE_ERR_NOT_READY     (-2)
#define PIANO_OBSERVE_ERR_RO            (-13)
#define PIANO_OBSERVE_ERR_ARG           (-22)
#define PIANO_OBSERVE_ERR_OVERFLOW      (-34)

/* Runtime sysctl path name (no static SYSCTL macro registration in this module). */
#define PIANO_OBSERVE_SYSCTL_NAME       "machdep.piano.observe"

#ifdef __cplusplus
extern "C" {
#endif

/* Valid dual-boot targets for Xiaomi Pad 8 Pro (piano). Value 3 is intentionally absent
 * and rejected at runtime (Android + macOS dual-boot only). */
typedef enum PianoBootTarget {
    PIANO_BOOT_TARGET_NONE     = 0,
    PIANO_BOOT_TARGET_ANDROID  = 1,
    PIANO_BOOT_TARGET_MACOS    = 2,
    PIANO_BOOT_TARGET_MENU     = 4,
    PIANO_BOOT_TARGET_FASTBOOT = 5,
} PianoBootTarget;

typedef enum PianoPolicyProfile {
    PIANO_POLICY_PROFILE_BALANCED    = 0,
    PIANO_POLICY_PROFILE_POWER_SAVER = 1,
    PIANO_POLICY_PROFILE_PERFORMANCE = 2,
} PianoPolicyProfile;

typedef struct PolicyInputs {
    BOOL   lidKnown;
    BOOL   lidClosed;
    BOOL   keyboardAttached;
    BOOL   displayKnown;
    BOOL   displayOn;
    BOOL   acKnown;
    BOOL   acOnline;
    BOOL   lpmEnabled;
    BOOL   thermalKnown;
    UINT32 thermalPressure;          /* 0=normal, 1=moderate, 2=heavy, 3=critical */
    BOOL   powerKeyPressed;
    UINT32 powerKeyHeldMs;
    BOOL   sleeping;
    BOOL   sleepCapable;
    UINT32 wakeMask;
    BOOL   externalDisplay;
    UINT32 thermalGpuCeilingKhz;     /* 0 = no limit from thermal slot */
    UINT32 batteryGuardGpuCeilingKhz; /* 0 = no limit from battery-guard slot */
} PolicyInputs;

typedef struct PolicyOutputs {
    BOOL               clamshellSleepAllowed;
    BOOL               requestSleepNow;
    BOOL               requestDisplayWake;
    PianoPolicyProfile thermalProfile;
    UINT32             gpuCeilingKhz;
    UINT32             gpuLpmSlotKhz;
    UINT32             darkIdleMask;
    BOOL               perfBoostActive;
    BOOL               sleepCancelled;
} PolicyOutputs;

typedef struct BootMailboxState {
    DriverStage     stage;
    UINT16          sdamPpid;
    UINT8           sdamOffset;
    UINT32          installedOsMask;
    BOOL            surveyed;
    BOOL            ppidFound;
    BOOL            ee0Owned;
    BOOL            writable;
    UINT32          apid;
    UINT32          owner;
    PianoBootTarget pendingTarget;
    BOOL            corrupted;
    UINT8           rawBytes[2];
    UINT32          readCount;
    UINT32          writeCount;
    UINT32          deniedWriteCount;
} BootMailboxState;

typedef struct PolicySnapshot {
    DriverStage      stage;
    DriverStage      mailboxStage;
    BOOL             seenLidOpen;
    PolicyInputs     inputs;
    PolicyOutputs    outputs;
    BootMailboxState mailbox;
    UINT32           evalCount;
    UINT32           sleepCancelCount;
    UINT32           perfInputCount;
    UINT32           powerKeyCount;
    UINT32           observeReadCount;
    UINT32           observeDeniedCount;
} PolicySnapshot;

typedef struct PolicyObserveRequest {
    BOOL    isRoot;
    BOOL    isWrite;
    CHAR8  *buf;
    UINT32  cap;
    UINT32  outLen;
} PolicyObserveRequest;

/* Platform callbacks injected by PolicyHwAdapter or host tests. */
typedef struct PolicyPlatformOps {
    VOID *ctx;
    BOOL   (*probeSdam2)(VOID *ctx, BOOL *outFound, UINT32 *outApid, UINT32 *outOwner);
    BOOL   (*readSdam8)(VOID *ctx, UINT8 reg, UINT8 *outVal);
    BOOL   (*writeSdam8)(VOID *ctx, UINT8 reg, UINT8 val);
    VOID   (*setWritesAllowed)(VOID *ctx, BOOL allowed);
    VOID   (*setAllowedOffset)(VOID *ctx, UINT8 offset);
    UINT64 (*nowMs)(VOID *ctx);
    UINT64 (*nowContinuousUs)(VOID *ctx);
} PolicyPlatformOps;

/* Policy lifecycle & state machine C ABI. */
BOOL        piano_policy_init(VOID);
VOID        piano_policy_reset(VOID);
VOID        piano_policy_bind_ops(const PolicyPlatformOps *ops);
DriverStage piano_policy_stage(VOID);
BOOL        piano_policy_evaluate(const PolicyInputs *inputs, UINT64 nowMs,
                                  PolicyOutputs *out);
BOOL        piano_policy_handle_power_key(UINT32 heldMs, UINT64 nowMs,
                                          PolicyOutputs *out);
VOID        piano_policy_sleep_cancel(VOID);
BOOL        piano_policy_perf_input(UINT32 durationMs, UINT64 nowMs);
BOOL        piano_policy_get_snapshot(PolicySnapshot *out);

/* Dual-boot PMK8550 SDAM2 BootMailbox C ABI. */
DriverStage piano_mailbox_stage(VOID);
INT32       piano_mailbox_configure(UINT8 offset, UINT32 installedOsMask);
INT32       piano_mailbox_read_pending(PianoBootTarget *outTarget, BOOL *outCorrupted);
INT32       piano_mailbox_request_next(const CallerCreds *creds, PianoBootTarget target);
INT32       piano_mailbox_clear_pending(const CallerCreds *creds);
BOOL        piano_mailbox_handle_power_off(VOID);
BOOL        piano_mailbox_get_state(BootMailboxState *out);

/* Root-only, read-only machdep.piano.observe formatter C ABI. */
INT32       piano_observe_read(BOOL isRoot, BOOL isWrite, CHAR8 *outBuf, UINT32 outCap,
                               UINT32 *outLen);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_POLICY_SERVICE_H */
