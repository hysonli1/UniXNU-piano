/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano Layer 2 explicit board boot-initialization manifest.
 *
 * Single source of truth for the piano (Xiaomi Pad 8 Pro, SM8750) boot initialization sequence
 * across Layer 0's deterministic L0..L6 boot registry (package/core/Common/init/PianoInitTable.h):
 *
 *   L0_CORE:
 *     prio 10   "hwmon"           -> reserved slot; Task 3 decides whether to adopt HWMonitor
 *                                     (currently NULL / skipped, see PIANO_BOARD_INIT_HOOK_COUNT)
 *   L1_SOC:
 *     prio 10   "apps_smmu_adopt" -> piano_apps_smmu_adopt             optional/weak
 *   L2_STORAGE:
 *     prio 10   "ufs_storage"      -> piano_ufs_storage_start           optional/weak
 *   L3_EARLY_SERVICES:
 *     prio 10   "gpu_bringup"      -> piano_gpu_bringup                 optional/weak
 *     prio 20   "video"            -> piano_video_module_init           optional/weak
 *     prio 30   "display"          -> piano_display_module_init         optional/weak
 *   L4_PERIPHERALS:
 *     prio 10   "keystore"        -> piano_keystore_probe               optional/weak
 *     prio 20   "backlight"       -> piano_backlight_probe              optional/weak
 *     prio 30   "usb_debug"       -> piano_usb_debug_probe              optional/weak
 *     prio 40   "touch"           -> piano_touch_probe                  optional/weak
 *     prio 50   "buttons"         -> piano_buttons_probe                optional/weak
 *     prio 55   "keyboard"        -> piano_keyboard_probe               optional/weak
 *     prio 60   "sensors"         -> piano_sensors_probe                optional/weak
 *     prio 65   "battery"         -> piano_battery_probe                optional/weak
 *     prio 70   "audio"           -> piano_audio_probe                  optional/weak
 *     prio 80   "charging"        -> piano_charging_init                optional/weak
 *     prio 90   "bluetooth"       -> piano_bt_probe_init                optional/weak
 *     prio 100  "wifi"            -> piano_wifi_phase_a_init            optional/weak
 *     prio 110  "power_reset"     -> piano_power_halt_restart_init      optional/weak
 *   L5_POST_PERIPH:
 *     prio 10   "display_post"    -> piano_display_post_init            optional/weak
 *   L6_LATE_GPU:
 *     prio 10   "gpu_late_start"  -> piano_gpu_late_start               optional/weak
 *
 * Design invariants:
 *   - Every driver hook is a weak_import: an archive omitted from the link resolves to NULL
 *     and is skipped cleanly by the PIANO_INIT_FLAG_OPTIONAL entries of PianoInitTable.
 *   - RegisterManifest() builds the descriptor array on the stack (zero static constructors,
 *     zero heap, weak imports stay in code/GOT rather than static relocations).
 *   - L0 "hwmon" is reserved for Task 3; this manifest does not call hw_mon_init() or
 *     hw_mon_set_platform_identity() yet.
 *   - No IOKit headers, no heap allocation; freestanding C11 / C++20 compatible API.
 */
#pragma once
#ifndef PIANO_BOARD_INIT_H
#define PIANO_BOARD_INIT_H

#include "types.h"
#include "init/PianoInitTable.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PIANO_BOARD_INIT_HOOK_COUNT ((UINT32)21u)

/* Idempotently register all 21 piano board hooks into PianoInitTable. */
VOID piano_board_init_register_all(VOID);

/* Register and run L0_CORE..L1_SOC (hwmon slot + Apps SMMU adopt). Idempotent. */
VOID piano_board_init_run_early(VOID);

/* Register and run L0_CORE..L3_EARLY_SERVICES (storage, GPU bring-up, video, display). */
VOID piano_board_init_run_bsd(VOID);

/* Register and run L0_CORE..L4_PERIPHERALS. */
VOID piano_board_init_run_peripherals(VOID);

/* Register and run L5_POST_PERIPH (display staging). */
VOID piano_board_init_run_post_peripherals(VOID);

/* Register and run L6_LATE_GPU (must be after all preModLoad/postModLoad staging). */
VOID piano_board_init_run_late_gpu(VOID);

/* Register and run L0..L6. */
VOID piano_board_init_run_all(VOID);

/* Total number of manifest slots (21). */
UINT32 piano_board_init_hook_count(VOID);

/* Number of hooks whose PIANO_INIT_FLAG_OPTIONAL NULL slot was skipped vs run. These are
 * host diagnostics that forward to the Layer 0 registry. */
UINT32 piano_board_init_executed_count(VOID);

/* Manifest hook table; exposed so host tests can inject fake hooks and verify exact order. */
typedef struct PianoBoardInitHooks {
    PianoInitFn hwmon;           /* L0 prio 10  "hwmon"           (待任务 3 决策) */
    PianoInitFn apps_smmu_adopt; /* L1 prio 10  "apps_smmu_adopt" */
    PianoInitFn ufs_storage;     /* L2 prio 10  "ufs_storage" */
    PianoInitFn gpu_bringup;     /* L3 prio 10  "gpu_bringup" */
    PianoInitFn video;           /* L3 prio 20  "video" */
    PianoInitFn display;         /* L3 prio 30  "display" */
    PianoInitFn keystore;        /* L4 prio 10  "keystore" */
    PianoInitFn backlight;       /* L4 prio 20  "backlight" */
    PianoInitFn usb_debug;       /* L4 prio 30  "usb_debug" */
    PianoInitFn touch;           /* L4 prio 40  "touch" */
    PianoInitFn buttons;         /* L4 prio 50  "buttons" */
    PianoInitFn keyboard;        /* L4 prio 55  "keyboard" */
    PianoInitFn sensors;         /* L4 prio 60  "sensors" */
    PianoInitFn battery;         /* L4 prio 65  "battery" */
    PianoInitFn audio;           /* L4 prio 70  "audio" */
    PianoInitFn charging;        /* L4 prio 80  "charging" */
    PianoInitFn bluetooth;       /* L4 prio 90  "bluetooth" */
    PianoInitFn wifi;            /* L4 prio 100 "wifi" */
    PianoInitFn power_reset;     /* L4 prio 110 "power_reset" */
    PianoInitFn display_post;    /* L5 prio 10  "display_post" */
    PianoInitFn gpu_late_start;  /* L6 prio 10  "gpu_late_start" */
} PianoBoardInitHooks;

#if defined(PIANO_BOARD_INIT_HOST_TEST)
/* Host-test hook injection: copies `*hooks` (or clears all pointers when `hooks == NULL`). */
VOID piano_board_init_set_hooks_for_test(const PianoBoardInitHooks *hooks);
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_BOARD_INIT_H */
