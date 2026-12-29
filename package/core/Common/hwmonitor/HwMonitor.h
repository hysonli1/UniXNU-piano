/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* HwMonitor.h — L0 Plan C+ lock-free SeqLock telemetry bus (NO framebuffer OSD HUD). */
#pragma once
#ifndef PIANO_HW_MONITOR_H
#define PIANO_HW_MONITOR_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HWMON_MAX_SLOTS  ((UINT32)32u)
#define HWMON_KEY_MAX    ((UINT32)32u)
#define HWMON_ID_MAX     ((UINT32)32u)

typedef enum HwMonUnit {
    HWMON_UNIT_RAW     = 0,
    HWMON_UNIT_MILLI_C = 1,
    HWMON_UNIT_MV      = 2,
    HWMON_UNIT_MA      = 3,
    HWMON_UNIT_MW      = 4,
    HWMON_UNIT_KHZ     = 5,
    HWMON_UNIT_PERCENT = 6,
} HwMonUnit;

typedef struct HwMonSlot {
    UINT32    seq; /* even = stable, odd = write in progress */
    CHAR8     key[HWMON_KEY_MAX];
    INT64     value;
    HwMonUnit unit;
    UINT64    updatedContinuousUs;
    BOOL      valid;
} HwMonSlot;

typedef struct HwMonIdentity {
    CHAR8  board[HWMON_ID_MAX];
    CHAR8  soc[HWMON_ID_MAX];
    CHAR8  cpuModel[HWMON_ID_MAX];
    UINT32 cpuCount;
} HwMonIdentity;

typedef VOID (*HwMonEmitFn)(VOID *ctx, const CHAR8 *line);

VOID hw_mon_init(VOID);
VOID hw_mon_reset_for_test(VOID);
VOID hw_mon_set_platform_identity(const CHAR8 *board, const CHAR8 *soc,
                                  const CHAR8 *cpuModel, UINT32 cpuCount);
const HwMonIdentity *hw_mon_get_identity(VOID);

BOOL hw_mon_publish(const CHAR8 *key, INT64 value, HwMonUnit unit, UINT64 nowContinuousUs);
BOOL hw_mon_withdraw(const CHAR8 *key);
BOOL hw_mon_read(const CHAR8 *key, HwMonSlot *out);
UINT32 hw_mon_format_kv(CHAR8 *outBuf, UINT32 cap, BOOL *outOverflow);
BOOL hw_mon_handle_command(const CHAR8 *cmd, HwMonEmitFn emit, VOID *ctx);

#ifdef __cplusplus
}
#endif
#endif /* PIANO_HW_MONITOR_H */
