/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CrossDriverContract.h — runtime property/PFN names, ceiling arbiter, panel & storage modes (L2.5). */
#pragma once
#ifndef PIANO_CROSS_DRIVER_CONTRACT_H
#define PIANO_CROSS_DRIVER_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_CONTRACTS_ABI_VERSION  ((UINT32)1u)

/* Standard IORegistry property keys (cross-layer runtime contract). */
#define PIANO_PROP_DISPLAY_POWER      "piano-display-power"
#define PIANO_PROP_KEYBOARD_ATTACHED  "piano-keyboard-attached"
#define PIANO_PROP_KEYBOARD_HALL      "piano-keyboard-hall"
#define PIANO_PROP_THERMAL_STATE      "thermal-state"
#define PIANO_PROP_TOUCH_ROTATION     "piano-touch-rotation"
#define PIANO_PROP_SPEAKER_ROTATION   "piano-speaker-rotation"

/* Standard IOService::callPlatformFunction names. */
#define PIANO_PFN_GPU_CEILING         "piano-gpu-ceiling"
#define PIANO_PFN_THERMAL_PROFILE     "piano-thermal-profile"
#define PIANO_PFN_POWER_CHARGE_LIMIT  "piano-power-charge-limit"
#define PIANO_PFN_SLEEP_CANCEL        "piano-sleep-cancel"
#define PIANO_PFN_PERF_INPUT          "piano-perf-input"

/* Multi-client min-wins ceiling arbiter (e.g. GPU max clock kHz). */
#define PIANO_CEILING_SLOTS               ((UINT32)8u)
#define PIANO_CEILING_SLOT_THERMAL        ((UINT32)0u)
#define PIANO_CEILING_SLOT_POLICY_LPM     ((UINT32)1u)
#define PIANO_CEILING_SLOT_BATTERY_GUARD  ((UINT32)2u)

typedef struct PianoCeilingArbiter {
    UINT32 defaultMax;
    UINT32 slotLimit[PIANO_CEILING_SLOTS]; /* 0 = no limit from this slot */
} PianoCeilingArbiter;

static inline VOID pianoCeilingInit(PianoCeilingArbiter *arb, UINT32 defaultMax)
{
    UINT32 i;
    if (arb == 0) {
        return;
    }
    arb->defaultMax = defaultMax;
    for (i = 0u; i < PIANO_CEILING_SLOTS; ++i) {
        arb->slotLimit[i] = 0u;
    }
}

static inline BOOL pianoCeilingSet(PianoCeilingArbiter *arb, UINT32 slot, UINT32 limit)
{
    if (arb == 0 || slot >= PIANO_CEILING_SLOTS) {
        return (BOOL)0;
    }
    arb->slotLimit[slot] = limit;
    return (BOOL)1;
}

static inline UINT32 pianoCeilingEffective(const PianoCeilingArbiter *arb)
{
    UINT32 eff;
    UINT32 i;
    if (arb == 0) {
        return 0u;
    }
    eff = arb->defaultMax;
    for (i = 0u; i < PIANO_CEILING_SLOTS; ++i) {
        const UINT32 v = arb->slotLimit[i];
        if (v != 0u && v < eff) {
            eff = v;
        }
    }
    return eff;
}

/* Dark-idle coordination domain bits and pre-lit barrier. */
#define PIANO_DARK_IDLE_DPU     BIT(0)
#define PIANO_DARK_IDLE_GPU     BIT(1)
#define PIANO_DARK_IDLE_THERMAL BIT(2)
#define PIANO_DARK_IDLE_POLLERS BIT(3)

typedef struct PianoDarkIdleState {
    UINT32 activeMask;
    BOOL   preLitReady;
} PianoDarkIdleState;

/* Dual-panel batch variant (piano ships BOE NT36532E and CSOT panels). */
typedef enum PianoPanelVariant {
    PIANO_PANEL_UNKNOWN      = 0,
    PIANO_PANEL_BOE_NT36532E = 1,
    PIANO_PANEL_CSOT         = 2,
} PianoPanelVariant;

static inline PianoPanelVariant pianoPanelFromGpio100(INT32 gpio100Level)
{
    if (gpio100Level == 1) {
        return PIANO_PANEL_BOE_NT36532E;
    }
    if (gpio100Level == 0) {
        return PIANO_PANEL_CSOT;
    }
    return PIANO_PANEL_UNKNOWN;
}

/* UFS storage publication decoupling (Android + macOS dual-boot, no Windows). */
typedef enum PianoStoragePublishMode {
    PIANO_STORAGE_RAM_VOLATILE          = 0,
    PIANO_STORAGE_OFFICIAL_MULTI_WINDOW = 1,
    PIANO_STORAGE_SINGLE_APFS_CONTAINER = 2,
} PianoStoragePublishMode;

#ifdef __cplusplus
}
#endif
#endif /* PIANO_CROSS_DRIVER_CONTRACT_H */
