/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano Layer 2 slim early-boot initialization manifest implementation.
 *
 * Registers only 4 early/late hooks into Layer 0's PianoInitTable:
 *   L0 hwmon, L1 apps_smmu_adopt, L2 ufs_storage, L5 late_init.
 * L3 drivers/<Mod> and L4 services/<Mod> self-register through native IOKit matching (STAGE=kernel)
 * or auto-generated PianoLateInitTable (STAGE=late); do not hardcode peripheral lists here.
 *
 * Zero IOKit headers, zero heap allocation, zero static constructors. */
#include "types.h"
#include "PianoBoardInit.h"
#include "PianoBoardIdentity.h"
#include "hwmonitor/HwMonitor.h"

#if !defined(PIANO_BOARD_INIT_HOST_TEST)
/* Optional driver hooks. Linking stays valid when an archive is omitted from the link:
 * unresolved weak_import symbols evaluate to NULL. */
extern "C" {
VOID piano_apps_smmu_adopt(VOID) __attribute__((weak_import));
VOID piano_ufs_storage_start(VOID) __attribute__((weak_import));
VOID piano_late_init_run(VOID) __attribute__((weak_import));
} /* extern "C" */
#endif

namespace {

#if defined(PIANO_BOARD_INIT_HOST_TEST)
/* Zero-initialized .bss storage for host-test hook injection (no static constructor). */
PianoBoardInitHooks gHostHooks;
#endif

/* Build the PianoInitEntry table on the stack so weak_import symbols stay in code (GOT)
 * rather than static data relocations. All entries are marked optional so host tests
 * can omit any subset cleanly. */
VOID RegisterManifest(const PianoBoardInitHooks *hooks)
{
    const PianoInitEntry entries[PIANO_BOARD_INIT_HOOK_COUNT] = {
        /* L0_CORE: initialize Plan C+ hwmonitor and populate board identity. */
        { "hwmon",           PIANO_INIT_L0_CORE,        10u, hooks->hwmon,
          PIANO_INIT_FLAG_OPTIONAL },

        /* L1_SOC: adopt Apps SMMU (0x15000000) before any peripheral touches it. */
        { "apps_smmu_adopt", PIANO_INIT_L1_SOC,         10u, hooks->apps_smmu_adopt,
          PIANO_INIT_FLAG_OPTIONAL },

        /* L2_STORAGE: native UFS storage before root mount wait. */
        { "ufs_storage",     PIANO_INIT_L2_STORAGE,     10u, hooks->ufs_storage,
          PIANO_INIT_FLAG_OPTIONAL },

        /* L5_POST_PERIPH: run auto-generated STAGE=late Apple-parent subclass constructors. */
        { "late_init",       PIANO_INIT_L5_POST_PERIPH, 10u, hooks->late_init,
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
            nullptr, nullptr, nullptr, nullptr,
        };
        gHostHooks = empty;
        return;
    }
    gHostHooks = *hooks;
}
#endif

extern "C" VOID piano_board_hwmon_init(VOID)
{
    hw_mon_init();
    hw_mon_set_platform_identity(PIANO_BOARD_NAME,
                                 PIANO_BOARD_SOC_NAME,
                                 PIANO_BOARD_CPU_MODEL " " PIANO_BOARD_CPU_CLUSTER_LAYOUT,
                                 PIANO_BOARD_CPU_COUNT);
}

extern "C" VOID piano_board_init_register_all(VOID)
{
#if defined(PIANO_BOARD_INIT_HOST_TEST)
    RegisterManifest(&gHostHooks);
#else
    PianoBoardInitHooks hooks;
    hooks.hwmon           = piano_board_hwmon_init;
    hooks.apps_smmu_adopt = piano_apps_smmu_adopt;
    hooks.ufs_storage     = piano_ufs_storage_start;
    hooks.late_init       = piano_late_init_run;
    RegisterManifest(&hooks);
#endif
}

extern "C" VOID piano_board_init_run_early(VOID)
{
    piano_board_init_register_all();
    (VOID)piano_init_run_range(PIANO_INIT_L0_CORE, PIANO_INIT_L1_SOC);
}

extern "C" VOID piano_board_init_run_storage(VOID)
{
    piano_board_init_register_all();
    (VOID)piano_init_run_range(PIANO_INIT_L0_CORE, PIANO_INIT_L2_STORAGE);
}

extern "C" VOID piano_board_init_run_late(VOID)
{
    piano_board_init_register_all();
    (VOID)piano_init_run_level(PIANO_INIT_L5_POST_PERIPH);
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
