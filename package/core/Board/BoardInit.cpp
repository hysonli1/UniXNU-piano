/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano Layer 2 slim early-boot initialization manifest implementation.
 *
 * Registers only 4 early/late hooks into Layer 0's InitTable:
 *   L0 hwmon (telemetry identity), L1 apps_smmu_adopt, L2 ufs_storage, L5 late_init.
 * L3 drivers/<Mod> and L4 services/<Mod> self-register through native IOKit matching (STAGE=kernel)
 * or auto-generated PianoLateInitTable (STAGE=late); do not hardcode peripheral lists here.
 *
 * Zero IOKit headers, zero heap allocation, zero static constructors. */
#include "types.h"
#include "BoardInit.h"
#include "BoardIdentity.h"
#include "PowerTelemetryContract.h"

#if !defined(BOARD_INIT_HOST_TEST)
/* Optional driver hooks. Linking stays valid when an archive is omitted from the link:
 * unresolved weak_import symbols evaluate to NULL. */
extern "C" {
VOID board_apps_smmu_adopt(VOID) __attribute__((weak_import));
VOID board_ufs_storage_start(VOID) __attribute__((weak_import));
VOID board_late_init_run(VOID) __attribute__((weak_import));
} /* extern "C" */
#endif

namespace {

#if defined(BOARD_INIT_HOST_TEST)
/* Zero-initialized .bss storage for host-test hook injection (no static constructor). */
BoardInitHooks gHostHooks;
#endif

/* Build the PianoInitEntry table on the stack so weak_import symbols stay in code (GOT)
 * rather than static data relocations. All entries are marked optional so host tests
 * can omit any subset cleanly. */
VOID RegisterManifest(const BoardInitHooks *hooks)
{
    const InitEntry entries[BOARD_INIT_HOOK_COUNT] = {
        /* L0_CORE: reset the Plan C+ telemetry slot and populate board identity. */
        { "hwmon",           INIT_TBL_L0_CORE,        10u, hooks->hwmon,
          INIT_TBL_FLAG_OPTIONAL },

        /* L1_SOC: adopt Apps SMMU (0x15000000) before any peripheral touches it. */
        { "apps_smmu_adopt", INIT_TBL_L1_SOC,         10u, hooks->apps_smmu_adopt,
          INIT_TBL_FLAG_OPTIONAL },

        /* L2_STORAGE: native UFS storage before root mount wait. */
        { "ufs_storage",     INIT_TBL_L2_STORAGE,     10u, hooks->ufs_storage,
          INIT_TBL_FLAG_OPTIONAL },

        /* L5_POST_PERIPH: run auto-generated STAGE=late Apple-parent subclass constructors. */
        { "late_init",       INIT_TBL_L5_POST_PERIPH, 10u, hooks->late_init,
          INIT_TBL_FLAG_OPTIONAL },
    };

    (VOID)init_table_register_table(entries, BOARD_INIT_HOOK_COUNT);
}

} /* namespace */

#if defined(BOARD_INIT_HOST_TEST)
extern "C" VOID board_init_set_hooks_for_test(const BoardInitHooks *hooks)
{
    if (hooks == nullptr) {
        const BoardInitHooks empty = {
            nullptr, nullptr, nullptr, nullptr,
        };
        gHostHooks = empty;
        return;
    }
    gHostHooks = *hooks;
}
#endif

extern "C" VOID board_hwmon_init(VOID)
{
    telemetryReset();
    telemetryInitIdentity(BOARD_NAME, BOARD_SOC_NAME, BOARD_CPU_COUNT);
}

extern "C" VOID board_init_register_all(VOID)
{
#if defined(BOARD_INIT_HOST_TEST)
    RegisterManifest(&gHostHooks);
#else
    BoardInitHooks hooks;
    hooks.hwmon           = board_hwmon_init;
    hooks.apps_smmu_adopt = board_apps_smmu_adopt;
    hooks.ufs_storage     = board_ufs_storage_start;
    hooks.late_init       = board_late_init_run;
    RegisterManifest(&hooks);
#endif
}

extern "C" VOID board_init_run_early(VOID)
{
    board_init_register_all();
    (VOID)init_table_run_range(INIT_TBL_L0_CORE, INIT_TBL_L1_SOC);
}

extern "C" VOID board_init_run_storage(VOID)
{
    board_init_register_all();
    (VOID)init_table_run_range(INIT_TBL_L0_CORE, INIT_TBL_L2_STORAGE);
}

extern "C" VOID board_init_run_late(VOID)
{
    board_init_register_all();
    (VOID)init_table_run_level(INIT_TBL_L5_POST_PERIPH);
}

extern "C" VOID board_init_run_all(VOID)
{
    board_init_register_all();
    (VOID)init_table_run_all();
}

extern "C" UINT32 board_init_hook_count(VOID)
{
    return BOARD_INIT_HOOK_COUNT;
}

extern "C" UINT32 board_init_executed_count(VOID)
{
    return init_table_entry_count();
}
