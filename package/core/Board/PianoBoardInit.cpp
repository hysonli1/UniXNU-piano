/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano Layer 2 explicit board boot-initialization manifest implementation.
 *
 * Registers the 21 board hooks into Layer 0's PianoInitTable (package/core/Common/init/
 * PianoInitTable.h). Zero IOKit headers, zero heap allocation, zero static constructors.
 * Every driver hook is a weak_import; omitted archives resolve to NULL and the optional
 * entries are skipped cleanly by the Layer 0 registry.
 *
 * The L0 "hwmon" slot is reserved for Task 3: this file deliberately does not call
 * hw_mon_init() or hw_mon_set_platform_identity() yet. When Task 3 decides to adopt the
 * HWMonitor subsystem, wire those two common symbols into `hooks.hwmon` (and set the
 * identity via hw_mon_set_platform_identity(PIANO_BOARD_NAME, PIANO_BOARD_SOC_NAME,
 * PIANO_BOARD_CPU_MODEL, PIANO_BOARD_CPU_COUNT)).
 */
#include "types.h"
#include "PianoBoardInit.h"
#include "PianoBoardIdentity.h"

#if !defined(PIANO_BOARD_INIT_HOST_TEST)
/* Optional driver hooks. Linking stays valid when an archive is omitted from the link:
 * unresolved weak_import symbols evaluate to NULL. */
extern "C" {
VOID piano_apps_smmu_adopt(VOID) __attribute__((weak_import));
VOID piano_ufs_storage_start(VOID) __attribute__((weak_import));
VOID piano_gpu_bringup(VOID) __attribute__((weak_import));
VOID piano_video_module_init(VOID) __attribute__((weak_import));
VOID piano_display_module_init(VOID) __attribute__((weak_import));
VOID piano_keystore_probe(VOID) __attribute__((weak_import));
VOID piano_backlight_probe(VOID) __attribute__((weak_import));
VOID piano_usb_debug_probe(VOID) __attribute__((weak_import));
VOID piano_touch_probe(VOID) __attribute__((weak_import));
VOID piano_buttons_probe(VOID) __attribute__((weak_import));
VOID piano_keyboard_probe(VOID) __attribute__((weak_import));
VOID piano_sensors_probe(VOID) __attribute__((weak_import));
VOID piano_battery_probe(VOID) __attribute__((weak_import));
VOID piano_audio_probe(VOID) __attribute__((weak_import));
VOID piano_charging_init(VOID) __attribute__((weak_import));
VOID piano_bt_probe_init(VOID) __attribute__((weak_import));
VOID piano_wifi_phase_a_init(VOID) __attribute__((weak_import));
VOID piano_power_halt_restart_init(VOID) __attribute__((weak_import));
VOID piano_display_post_init(VOID) __attribute__((weak_import));
VOID piano_gpu_late_start(VOID) __attribute__((weak_import));
} /* extern "C" */
#endif

namespace {

#if defined(PIANO_BOARD_INIT_HOST_TEST)
/* Zero-initialized .bss storage for host-test hook injection (no static constructor). */
PianoBoardInitHooks gHostHooks;
#endif

/* Build the PianoInitEntry table on the stack so weak_import symbols stay in code (GOT)
 * rather than static data relocations. The L0 hwmon entry is always optional: when Task 3
 * has not wired a hook it is NULL and PianoInitTable skips it. */
VOID RegisterManifest(const PianoBoardInitHooks *hooks)
{
    const PianoInitEntry entries[PIANO_BOARD_INIT_HOOK_COUNT] = {
        /* L0_CORE: 待任务 3 决策（hw_mon_init / hw_mon_set_platform_identity）。 */
        { "hwmon",           PIANO_INIT_L0_CORE,           10u, hooks->hwmon,
          PIANO_INIT_FLAG_OPTIONAL },

        /* L1_SOC: adopt Apps SMMU (0x15000000) before any peripheral touches it. */
        { "apps_smmu_adopt", PIANO_INIT_L1_SOC,            10u, hooks->apps_smmu_adopt,
          PIANO_INIT_FLAG_OPTIONAL },

        /* L2_STORAGE: native UFS storage before GPU/video/root wait. */
        { "ufs_storage",     PIANO_INIT_L2_STORAGE,        10u, hooks->ufs_storage,
          PIANO_INIT_FLAG_OPTIONAL },

        /* L3_EARLY_SERVICES: GPU bring-up, video and early display. */
        { "gpu_bringup",     PIANO_INIT_L3_EARLY_SERVICES, 10u, hooks->gpu_bringup,
          PIANO_INIT_FLAG_OPTIONAL },
        { "video",           PIANO_INIT_L3_EARLY_SERVICES, 20u, hooks->video,
          PIANO_INIT_FLAG_OPTIONAL },
        { "display",         PIANO_INIT_L3_EARLY_SERVICES, 30u, hooks->display,
          PIANO_INIT_FLAG_OPTIONAL },

        /* L4_PERIPHERALS: peripheral probe order. battery (65) before charging (80). */
        { "keystore",        PIANO_INIT_L4_PERIPHERALS,    10u, hooks->keystore,
          PIANO_INIT_FLAG_OPTIONAL },
        { "backlight",       PIANO_INIT_L4_PERIPHERALS,    20u, hooks->backlight,
          PIANO_INIT_FLAG_OPTIONAL },
        { "usb_debug",       PIANO_INIT_L4_PERIPHERALS,    30u, hooks->usb_debug,
          PIANO_INIT_FLAG_OPTIONAL },
        { "touch",           PIANO_INIT_L4_PERIPHERALS,    40u, hooks->touch,
          PIANO_INIT_FLAG_OPTIONAL },
        { "buttons",         PIANO_INIT_L4_PERIPHERALS,    50u, hooks->buttons,
          PIANO_INIT_FLAG_OPTIONAL },
        { "keyboard",        PIANO_INIT_L4_PERIPHERALS,    55u, hooks->keyboard,
          PIANO_INIT_FLAG_OPTIONAL },
        { "sensors",         PIANO_INIT_L4_PERIPHERALS,    60u, hooks->sensors,
          PIANO_INIT_FLAG_OPTIONAL },
        { "battery",         PIANO_INIT_L4_PERIPHERALS,    65u, hooks->battery,
          PIANO_INIT_FLAG_OPTIONAL },
        { "audio",           PIANO_INIT_L4_PERIPHERALS,    70u, hooks->audio,
          PIANO_INIT_FLAG_OPTIONAL },
        { "charging",        PIANO_INIT_L4_PERIPHERALS,    80u, hooks->charging,
          PIANO_INIT_FLAG_OPTIONAL },
        { "bluetooth",       PIANO_INIT_L4_PERIPHERALS,    90u, hooks->bluetooth,
          PIANO_INIT_FLAG_OPTIONAL },
        { "wifi",            PIANO_INIT_L4_PERIPHERALS,    100u, hooks->wifi,
          PIANO_INIT_FLAG_OPTIONAL },
        { "power_reset",     PIANO_INIT_L4_PERIPHERALS,    110u, hooks->power_reset,
          PIANO_INIT_FLAG_OPTIONAL },

        /* L5_POST_PERIPH: display preModLoad/postModLoad staging. */
        { "display_post",    PIANO_INIT_L5_POST_PERIPH,    10u, hooks->display_post,
          PIANO_INIT_FLAG_OPTIONAL },

        /* L6_LATE_GPU: strictly after every display/sensor staging step. */
        { "gpu_late_start",  PIANO_INIT_L6_LATE_GPU,       10u, hooks->gpu_late_start,
          PIANO_INIT_FLAG_OPTIONAL },
    };

    (VOID)piano_init_register_table(entries, PIANO_BOARD_INIT_HOOK_COUNT);
}

} /* namespace */

#if defined(PIANO_BOARD_INIT_HOST_TEST)
extern "C" VOID piano_board_init_set_hooks_for_test(const PianoBoardInitHooks *hooks)
{
    if (hooks == nullptr) {
        const PianoBoardInitHooks empty = {
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        };
        gHostHooks = empty;
        return;
    }
    gHostHooks = *hooks;
}
#endif

extern "C" VOID piano_board_init_register_all(VOID)
{
#if defined(PIANO_BOARD_INIT_HOST_TEST)
    RegisterManifest(&gHostHooks);
#else
    PianoBoardInitHooks hooks;
    /* L0 hwmon: deliberately NULL — 待任务 3 决策 whether to adopt HWMonitor. */
    hooks.hwmon           = nullptr;
    hooks.apps_smmu_adopt = piano_apps_smmu_adopt;
    hooks.ufs_storage     = piano_ufs_storage_start;
    hooks.gpu_bringup     = piano_gpu_bringup;
    hooks.video           = piano_video_module_init;
    hooks.display         = piano_display_module_init;
    hooks.keystore        = piano_keystore_probe;
    hooks.backlight       = piano_backlight_probe;
    hooks.usb_debug       = piano_usb_debug_probe;
    hooks.touch           = piano_touch_probe;
    hooks.buttons         = piano_buttons_probe;
    hooks.keyboard        = piano_keyboard_probe;
    hooks.sensors         = piano_sensors_probe;
    hooks.battery         = piano_battery_probe;
    hooks.audio           = piano_audio_probe;
    hooks.charging        = piano_charging_init;
    hooks.bluetooth       = piano_bt_probe_init;
    hooks.wifi            = piano_wifi_phase_a_init;
    hooks.power_reset     = piano_power_halt_restart_init;
    hooks.display_post    = piano_display_post_init;
    hooks.gpu_late_start  = piano_gpu_late_start;
    RegisterManifest(&hooks);
#endif
}

extern "C" VOID piano_board_init_run_early(VOID)
{
    piano_board_init_register_all();
    (VOID)piano_init_run_range(PIANO_INIT_L0_CORE, PIANO_INIT_L1_SOC);
}

extern "C" VOID piano_board_init_run_bsd(VOID)
{
    piano_board_init_register_all();
    (VOID)piano_init_run_range(PIANO_INIT_L0_CORE, PIANO_INIT_L3_EARLY_SERVICES);
}

extern "C" VOID piano_board_init_run_peripherals(VOID)
{
    piano_board_init_register_all();
    (VOID)piano_init_run_range(PIANO_INIT_L0_CORE, PIANO_INIT_L4_PERIPHERALS);
}

extern "C" VOID piano_board_init_run_post_peripherals(VOID)
{
    piano_board_init_register_all();
    (VOID)piano_init_run_level(PIANO_INIT_L5_POST_PERIPH);
}

extern "C" VOID piano_board_init_run_late_gpu(VOID)
{
    piano_board_init_register_all();
    (VOID)piano_init_run_level(PIANO_INIT_L6_LATE_GPU);
}

extern "C" VOID piano_board_init_run_all(VOID)
{
    piano_board_init_register_all();
    (VOID)piano_init_run_all();
}

extern "C" UINT32 piano_board_init_hook_count(VOID)
{
    return PIANO_BOARD_INIT_HOOK_COUNT;
}

extern "C" UINT32 piano_board_init_executed_count(VOID)
{
    return piano_init_entry_count();
}
