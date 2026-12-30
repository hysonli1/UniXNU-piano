/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CrossDriverContract.h — runtime property/PFN names, ceiling arbiter, panel & storage modes (L2.5). */
#pragma once
#ifndef CORE_CONTRACTS_CROSS_DRIVER_CONTRACT_H
#define CORE_CONTRACTS_CROSS_DRIVER_CONTRACT_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONTRACTS_ABI_VERSION  ((UINT32)1u)

/* Standard IORegistry property keys (cross-layer runtime contract). */
#define CROSS_PROP_DISPLAY_POWER      "piano-display-power"
#define CROSS_PROP_KEYBOARD_ATTACHED  "piano-keyboard-attached"
#define CROSS_PROP_KEYBOARD_HALL      "piano-keyboard-hall"
#define CROSS_PROP_THERMAL_STATE      "thermal-state"
#define CROSS_PROP_TOUCH_ROTATION     "piano-touch-rotation"
#define CROSS_PROP_SPEAKER_ROTATION   "piano-speaker-rotation"
#define CROSS_PROP_SENSORS_LUX          "piano-sensors-lux"
#define CROSS_PROP_SENSORS_LIGHT_TARGET "piano-sensors-light-target"
#define CROSS_PROP_SENSORS_EDGE         "piano-sensors-edge"
#define CROSS_PROP_SENSORS_SEQ          "piano-sensors-seq"
#define CROSS_PROP_WIFI_ASSOCIATED      "piano-wifi-associated"
#define CROSS_PROP_BT_READY             "piano-bt-ready"
#define CROSS_PROP_AUDIO_ACTIVE         "piano-audio-active"

/* Standard IOService::callPlatformFunction names. */
#define CROSS_PFN_GPU_CEILING         "piano-gpu-ceiling"
#define CROSS_PFN_THERMAL_PROFILE     "piano-thermal-profile"
#define CROSS_PFN_POWER_CHARGE_LIMIT  "piano-power-charge-limit"
#define CROSS_PFN_SLEEP_CANCEL        "piano-sleep-cancel"
#define CROSS_PFN_PERF_INPUT          "piano-perf-input"
#define CROSS_PFN_ADSP_HEALTH         "piano-adsp-health"
#define CROSS_PFN_ADSP_PORT_EVENT     "piano-adsp-port-event"
#define CROSS_PFN_USB_HANDOFF         "piano-usb-handoff"
#define CROSS_PFN_USBC_SNAPSHOT       "piano-usbc-snapshot"
#define CROSS_PFN_NULLETH_STAND_DOWN    "PianoNullEthernetStandDown"
#define CROSS_PFN_ALS_LIGHT_TARGET      "piano-als-light-target"
#define CROSS_PFN_DISPLAY_ROTATION      "piano-display-rotation"

/* Multi-client min-wins ceiling arbiter (e.g. GPU max clock kHz). */
#define CEILING_SLOTS               ((UINT32)8u)
#define CEILING_SLOT_THERMAL        ((UINT32)0u)
#define CEILING_SLOT_POLICY_LPM     ((UINT32)1u)
#define CEILING_SLOT_BATTERY_GUARD  ((UINT32)2u)

typedef struct CeilingArbiter {
    UINT32 defaultMax;
    UINT32 slotLimit[CEILING_SLOTS]; /* 0 = no limit from this slot */
} CeilingArbiter;

static inline VOID ceilingArbiterInit(CeilingArbiter *arb, UINT32 defaultMax)
{
    UINT32 i;
    if (arb == 0) {
        return;
    }
    arb->defaultMax = defaultMax;
    for (i = 0u; i < CEILING_SLOTS; ++i) {
        arb->slotLimit[i] = 0u;
    }
}

static inline BOOL ceilingArbiterSet(CeilingArbiter *arb, UINT32 slot, UINT32 limit)
{
    if (arb == 0 || slot >= CEILING_SLOTS) {
        return (BOOL)0;
    }
    arb->slotLimit[slot] = limit;
    return (BOOL)1;
}

static inline UINT32 ceilingArbiterEffective(const CeilingArbiter *arb)
{
    UINT32 eff;
    UINT32 i;
    if (arb == 0) {
        return 0u;
    }
    eff = arb->defaultMax;
    for (i = 0u; i < CEILING_SLOTS; ++i) {
        const UINT32 v = arb->slotLimit[i];
        if (v != 0u && v < eff) {
            eff = v;
        }
    }
    return eff;
}

/* Dark-idle coordination domain bits and pre-lit barrier. */
#define DARK_IDLE_DPU     BIT(0)
#define DARK_IDLE_GPU     BIT(1)
#define DARK_IDLE_THERMAL BIT(2)
#define DARK_IDLE_POLLERS BIT(3)

typedef struct DarkIdleState {
    UINT32 activeMask;
    BOOL   preLitReady;
} DarkIdleState;

/* Dual-panel batch variant (piano ships BOE NT36532E and CSOT panels). */
typedef enum PanelVariant {
    PANEL_VARIANT_UNKNOWN      = 0,
    PANEL_VARIANT_BOE_NT36532E = 1,
    PANEL_VARIANT_CSOT         = 2,
} PanelVariant;

static inline PanelVariant panelVariantFromGpio100(INT32 gpio100Level)
{
    if (gpio100Level == 1) {
        return PANEL_VARIANT_BOE_NT36532E;
    }
    if (gpio100Level == 0) {
        return PANEL_VARIANT_CSOT;
    }
    return PANEL_VARIANT_UNKNOWN;
}

/* UFS storage publication decoupling (Android + macOS dual-boot, no Windows). */
typedef enum StoragePublishMode {
    STORAGE_MODE_RAM_VOLATILE          = 0,
    STORAGE_MODE_OFFICIAL_MULTI_WINDOW = 1,
    STORAGE_MODE_SINGLE_APFS_CONTAINER = 2,
} StoragePublishMode;

#ifdef __cplusplus
}
#endif
#endif /* PIANO_CROSS_DRIVER_CONTRACT_H */
