/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PolicyService.h — L4 Policy, Android/macOS dual-boot BootMailbox, and observe C ABI.
 *
 * Pure C11 / C++20 interface using types.h widths and L2.5 Contracts only.
 * Zero L3 driver or sibling service includes, zero static sysctl macros, zero weak imports.
 *
 * Dual feature switches (FeatureSwitches.def):
 *   - FEATURE_SW_POLICY  ("piano-policy")  gates PolicyEngine + PolicyService;
 *   - FEATURE_SW_MAILBOX ("piano-mailbox") independently gates BootMailbox SPMI writes.
 *     Zero SPMI CHNLS writes occur unless BOTH switches are DRV_STAGE_ACTIVE AND
 *     qcomSpmiFindPpid() confirms EE0 owns PMK8550 SDAM2 PPID 0x071.
 */
#pragma once
#ifndef SERVICES_POLICY_SERVICE_H
#define SERVICES_POLICY_SERVICE_H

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
#define POLICY_PFN_POWER_KEY      "piano-policy-power-key"
#define POLICY_PFN_OBSERVE        "piano-policy-observe"

/* IORegistry property keys published by PolicyService. */
#define POLICY_PROP_STAGE         "piano-policy-stage"
#define MAILBOX_PROP_STAGE        "piano-mailbox-stage"
#define MAILBOX_PROP_PENDING      "pending-next"
#define MAILBOX_PROP_HAVE_ANDROID "have-android"
#define MAILBOX_PROP_HAVE_MACOS   "have-macos"
#define MAILBOX_PROP_WRITABLE     "piano-mailbox-writable"
#define MAILBOX_PROP_EE0_OWNED    "piano-mailbox-ee0-owned"
#define POLICY_PROP_PROFILE       "piano-policy-profile"
#define POLICY_PROP_GPU_CEILING   "piano-policy-gpu-ceiling-khz"
#define POLICY_PROP_DARK_IDLE     "piano-policy-dark-idle-mask"
#define POLICY_PROP_CLAMSHELL_ALLOW "piano-policy-clamshell-allowed"
#define POLICY_PROP_OBSERVE_READY "piano-policy-observe-ready"

/* Dual-boot OS inventory bits (Android + macOS ONLY; no Linux bit, no Windows bit). */
#define BOOT_OS_ANDROID           BIT(1)
#define BOOT_OS_MACOS             BIT(2)
#define BOOT_OS_DUAL_MASK         (BOOT_OS_ANDROID | BOOT_OS_MACOS)

/* System wake source mask bits for clamshell policy. */
#define POLICY_WAKE_POWER_KEY            BIT(0)
#define POLICY_WAKE_LID                  BIT(1)
#define POLICY_WAKE_USB                  BIT(2)
#define POLICY_WAKE_VOLDOWN              BIT(3)
#define POLICY_WAKE_KEYBOARD             BIT(4)

/* Mailbox return codes (0 = success, negative = error). */
#define MAILBOX_OK                0
#define MAILBOX_ERR_PERM          (-1)
#define MAILBOX_ERR_NOT_READY     (-2)
#define MAILBOX_ERR_IO            (-5)
#define MAILBOX_ERR_READ_ONLY     (-13)
#define MAILBOX_ERR_NOT_INSTALLED (-19)
#define MAILBOX_ERR_INVALID_TARGET (-22)

/* Observe sysctl formatter return codes (0 = success, negative = error). */
#define OBSERVE_OK                0
#define OBSERVE_ERR_PERM          (-1)
#define OBSERVE_ERR_NOT_READY     (-2)
#define OBSERVE_ERR_RO            (-13)
#define OBSERVE_ERR_ARG           (-22)
#define OBSERVE_ERR_OVERFLOW      (-34)

/* Runtime sysctl path name (no static SYSCTL macro registration in this module). */
#define OBSERVE_SYSCTL_NAME       "machdep.piano.observe"

#ifdef __cplusplus
extern "C" {
#endif

/* Valid dual-boot targets for Xiaomi Pad 8 Pro (piano). Value 3 is intentionally absent
 * and rejected at runtime (Android + macOS dual-boot only). */
typedef enum BootTarget {
    BOOT_TARGET_NONE     = 0,
    BOOT_TARGET_ANDROID  = 1,
    BOOT_TARGET_MACOS    = 2,
    BOOT_TARGET_MENU     = 4,
    BOOT_TARGET_FASTBOOT = 5,
} BootTarget;

typedef enum PolicyProfile {
    POLICY_PROFILE_BALANCED    = 0,
    POLICY_PROFILE_POWER_SAVER = 1,
    POLICY_PROFILE_PERFORMANCE = 2,
} PolicyProfile;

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
    PolicyProfile thermalProfile;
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
    BootTarget pendingTarget;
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
BOOL        policy_init(VOID);
VOID        policy_reset(VOID);
VOID        policy_bind_ops(const PolicyPlatformOps *ops);
DriverStage policy_stage(VOID);
BOOL        policy_evaluate(const PolicyInputs *inputs, UINT64 nowMs,
                                  PolicyOutputs *out);
BOOL        policy_handle_power_key(UINT32 heldMs, UINT64 nowMs,
                                          PolicyOutputs *out);
VOID        policy_sleep_cancel(VOID);
BOOL        policy_perf_input(UINT32 durationMs, UINT64 nowMs);
BOOL        policy_get_snapshot(PolicySnapshot *out);

/* Dual-boot PMK8550 SDAM2 BootMailbox C ABI. */
DriverStage mailbox_stage(VOID);
INT32       mailbox_configure(UINT8 offset, UINT32 installedOsMask);
INT32       mailbox_read_pending(BootTarget *outTarget, BOOL *outCorrupted);
INT32       mailbox_request_next(const CallerCreds *creds, BootTarget target);
INT32       mailbox_clear_pending(const CallerCreds *creds);
BOOL        mailbox_handle_power_off(VOID);
BOOL        mailbox_get_state(BootMailboxState *out);

/* Root-only, read-only machdep.piano.observe formatter C ABI. */
INT32       observe_read(BOOL isRoot, BOOL isWrite, CHAR8 *outBuf, UINT32 outCap,
                               UINT32 *outLen);

#ifdef __cplusplus
}
#endif
#endif /* SERVICES_POLICY_SERVICE_H */
