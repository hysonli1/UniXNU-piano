/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano (Xiaomi Pad 8 Pro, SM8750 "sun") authoritative power, SPMI, RPMh and memory truth table.
 *
 * Consolidates the board power topology and the memory map:
 *   1. SPMI0 PMIC slave IDs (0..15) for the PMK8550 / PM8550 / PMIH010x / PMR735D / PM8010
 *      family. Multiple PMIC dies may legitimately share one SID (e.g. PM8550VS_D and
 *      PM8550VE_D are both SID 3), so the host test checks range, not SID uniqueness.
 *   2. ADC5-Gen3 channels: the 11 core thermistors plus the charger / die / VPH / VBAT /
 *      current channels. The upper nibble of each ADC code is the SPMI SID (0x744 -> SID 7).
 *   3. RPMh resources: gfx.lvl, cx.lvl, mx.lvl, mmcx.lvl, MC4 (DDR BCM), SH5 (LLCC BCM).
 *   4. Complete low-4G reserved memory map. Top-level windows come from the piano
 *      OS4.0.5.0 firmware memory map (the same list as pianoPkg MemoryMapLib.c) plus the
 *      reserved-memory nodes of the piano DT. Named PAS carveouts and cmd-db are CHILD rows
 *      contained in PIL_Reserved / AOP. The 12G SKU has DDR top 0xB00000000; the high DRAM
 *      class is 0x800000000 + 12 GiB and its hole-free run is 0x8C0000000..0xB00000000
 *      (9 GiB). The low 2 GiB DRAM window at 0x80000000 holds the reserved map below 4 GiB.
 *      The XNU contiguous window is 0x8C0000000 + 0x240000000 (9216 MiB, 9 GiB) and the
 *      darwinboot-memory-size limit is 9212 MiB. /pram is 0xAFFE00000 + 1 MiB and lives
 *      inside the XNU window, so it is a PRAM row (not a top-level reserved window).
 *
 * Pure header-only C11 / C++20 data tables: types.h widths only, zero static constructors,
 * zero MMIO, zero IOKit.
 */
#pragma once
#ifndef PIANO_BOARD_POWER_MAP_H
#define PIANO_BOARD_POWER_MAP_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#if defined(__cplusplus) && (__cplusplus >= 201703L)
#define PIANO_BOARD_POWER_CONSTEXPR inline constexpr
#elif defined(__cplusplus)
#define PIANO_BOARD_POWER_CONSTEXPR static constexpr
#elif defined(__GNUC__) || defined(__clang__)
#define PIANO_BOARD_POWER_CONSTEXPR static const __attribute__((unused))
#else
#define PIANO_BOARD_POWER_CONSTEXPR static const
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================
 * 1. SPMI0 PMIC Slaves
 * ============================================================================================ */

#define PIANO_BOARD_SPMI_SID_MAX            ((UINT32)15u)
#define PIANO_BOARD_SPMI_PMIC_COUNT         17u

typedef struct PianoBoardPmic {
    const CHAR8 *name;
    const CHAR8 *role;
    UINT32       sid; /* SID on SPMI0, 0..15 */
} PianoBoardPmic;

PIANO_BOARD_POWER_CONSTEXPR PianoBoardPmic kPianoSpmiPmics[PIANO_BOARD_SPMI_PMIC_COUNT] = {
    { "pmk8550", "primary/xo/rtc", 0u },
    { "pm8550", "primary", 1u },
    { "pm8550vs_c", "bucks-c", 2u },
    { "pm8550vs_d", "bucks-d", 3u },
    { "pm8550ve_d", "ldos-d", 3u },
    { "pmd802x", "pmd", 4u },
    { "pm8550vs_e", "bucks-e", 4u },
    { "pm8550vs_f", "bucks-f", 5u },
    { "pm8550ve_f", "ldos-f", 5u },
    { "pm8550vs_g", "bucks-g", 6u },
    { "pm8550ve_g", "ldos-g", 6u },
    { "pmih010x", "charger/battery", 7u },
    { "pm8550ve_i", "ldos-i", 8u },
    { "pm8550vs_j", "bucks-j", 9u },
    { "pmr735d", "ldos", 10u },
    { "pm8010_m", "ldos-m", 12u },
    { "pm8010_n", "ldos-n", 13u },
};

/* ============================================================================================
 * 2. ADC5-Gen3 Channels (11 Core Thermistors + Key Voltage/Current/Temp Channels)
 * ============================================================================================ */

typedef enum PianoBoardAdcKind {
    PIANO_BOARD_ADC_THERMISTOR = 1u,
    PIANO_BOARD_ADC_VOLTAGE    = 2u,
    PIANO_BOARD_ADC_CURRENT    = 3u,
    PIANO_BOARD_ADC_TEMP       = 4u,
} PianoBoardAdcKind;

typedef struct PianoBoardAdcChannel {
    const CHAR8      *name;
    UINT16            code; /* SPMI SID in bits [11:8], channel in bits [7:0] */
    PianoBoardAdcKind kind;
} PianoBoardAdcChannel;

#define PIANO_BOARD_ADC_CHANNEL_COUNT     21u
#define PIANO_BOARD_ADC_CORE_THERM_COUNT  11u

PIANO_BOARD_POWER_CONSTEXPR PianoBoardAdcChannel
    kPianoBoardAdcChannels[PIANO_BOARD_ADC_CHANNEL_COUNT] = {
        /* 11 core thermistors (indices 0..10). */
        { "pmih010x_batt_therm",     (UINT16)0x744u, PIANO_BOARD_ADC_THERMISTOR },
        { "pmih010x_conn_therm",     (UINT16)0x747u, PIANO_BOARD_ADC_THERMISTOR },
        { "pmih010x_quiet_therm",    (UINT16)0x74Au, PIANO_BOARD_ADC_THERMISTOR },
        { "pmih010x_charger1_therm", (UINT16)0x74Du, PIANO_BOARD_ADC_THERMISTOR },
        { "pm8550_cpu_therm",        (UINT16)0x144u, PIANO_BOARD_ADC_THERMISTOR },
        { "pm8550_flash_therm",      (UINT16)0x145u, PIANO_BOARD_ADC_THERMISTOR },
        { "pm8550_wifi_therm",       (UINT16)0x146u, PIANO_BOARD_ADC_THERMISTOR },
        { "pm8550_display_therm",    (UINT16)0x149u, PIANO_BOARD_ADC_THERMISTOR },
        { "pm8550_backlight_therm",  (UINT16)0x14Au, PIANO_BOARD_ADC_THERMISTOR },
        { "pm8550_conn_therm2",      (UINT16)0x14Bu, PIANO_BOARD_ADC_THERMISTOR },
        { "pmk8550_xo_therm",        (UINT16)0x044u, PIANO_BOARD_ADC_THERMISTOR },

        /* Auxiliary charger / die / VPH / VBAT / current channels. */
        { "pmih010x_chg_temp",       (UINT16)0x710u, PIANO_BOARD_ADC_TEMP },
        { "pmih010x_iin",            (UINT16)0x717u, PIANO_BOARD_ADC_CURRENT },
        { "pmih010x_lite_die_temp",  (UINT16)0x718u, PIANO_BOARD_ADC_TEMP },
        { "pmih010x_vph_pwr",        (UINT16)0x78Eu, PIANO_BOARD_ADC_VOLTAGE },
        { "pmih010x_vbat_sns_qbg",   (UINT16)0x78Fu, PIANO_BOARD_ADC_VOLTAGE },
        { "pmih010x_ichg_fb",        (UINT16)0x7A1u, PIANO_BOARD_ADC_CURRENT },
        { "pm8550_vph_pwr",          (UINT16)0x18Eu, PIANO_BOARD_ADC_VOLTAGE },
        { "pmk8550_die_temp",        (UINT16)0x003u, PIANO_BOARD_ADC_TEMP },
        { "pm8550_die_temp",         (UINT16)0x103u, PIANO_BOARD_ADC_TEMP },
        { "pmih010x_die_temp",       (UINT16)0x703u, PIANO_BOARD_ADC_TEMP },
    };

/* ============================================================================================
 * 3. RPMh Resources (APPS RSC)
 * ============================================================================================ */

typedef enum PianoBoardRpmhKind {
    PIANO_BOARD_RPMH_ARC = 1u, /* ARC level resource, e.g. gfx.lvl / cx.lvl */
    PIANO_BOARD_RPMH_BCM = 2u, /* BCM bus clock resource, e.g. MC4 / SH5 */
} PianoBoardRpmhKind;

typedef struct PianoBoardRpmhResource {
    const CHAR8        *name; /* exact AOP cmd-db resource name, <= 8 chars */
    PianoBoardRpmhKind  kind;
    const CHAR8        *subsystem;
} PianoBoardRpmhResource;

#define PIANO_BOARD_RPMH_RESOURCE_COUNT 6u

PIANO_BOARD_POWER_CONSTEXPR PianoBoardRpmhResource
    kPianoRpmhResources[PIANO_BOARD_RPMH_RESOURCE_COUNT] = {
        { "gfx.lvl", PIANO_BOARD_RPMH_ARC, "gpu" },
        { "cx.lvl", PIANO_BOARD_RPMH_ARC, "cpu" },
        { "mx.lvl", PIANO_BOARD_RPMH_ARC, "cpu" },
        { "mmcx.lvl", PIANO_BOARD_RPMH_ARC, "camera/display" },
        { "MC4", PIANO_BOARD_RPMH_BCM, "ddr" },
        { "SH5", PIANO_BOARD_RPMH_BCM, "llcc" },
    };

/* ============================================================================================
 * 4. 12G Memory Map: DRAM, XNU Window, /pram
 * ============================================================================================ */

#define PIANO_BOARD_DDR_TOP                 0xB00000000ULL
#define PIANO_BOARD_DDR_CLASS_BYTES         (12ULL * 1024ULL * 1024ULL * 1024ULL) /* nominal 12G class */
#define PIANO_BOARD_HIGH_DRAM_BASE          0x800000000ULL /* high DRAM: base + class = top */
#define PIANO_BOARD_LOW_DRAM_BASE           0x80000000ULL /* low 2 GiB DRAM window */
#define PIANO_BOARD_LOW4G_TOP               0x100000000ULL

/* XNU contiguous window (dts memory@8c0000000 reg = <0x8 0xc0000000 0x2 0x40000000>). */
#define PIANO_BOARD_XNU_WINDOW_BASE         0x8C0000000ULL
#define PIANO_BOARD_XNU_WINDOW_SIZE         0x240000000ULL /* 9216 MiB = 9 GiB */
#define PIANO_BOARD_XNU_DARWINBOOT_SIZE_MIB 9212u
#define PIANO_BOARD_XNU_DARWINBOOT_BYTES    (9212ULL * 1024ULL * 1024ULL)

/* /pram panic region: last-but-one MiB just below the 12G DRAM top, inside the XNU window. */
#define PIANO_BOARD_PRAM_BASE               0xAFFE00000ULL
#define PIANO_BOARD_PRAM_SIZE               0x00100000ULL /* 1 MiB */

/* ============================================================================================
 * 5. Reserved Memory Table (Low-4G Firmware Map + Named Children + 12G Windows)
 * ============================================================================================ */

typedef enum PianoBoardMemKind {
    PIANO_BOARD_MEM_FIRMWARE   = 1u, /* top-level firmware memory window below 4 GiB */
    PIANO_BOARD_MEM_CONTAINER  = 2u, /* top-level window containing named CHILD rows */
    PIANO_BOARD_MEM_CHILD      = 3u, /* named carveout contained in `parent` */
    PIANO_BOARD_MEM_XNU_WINDOW = 4u, /* XNU contiguous DRAM window (above 4 GiB) */
    PIANO_BOARD_MEM_PRAM       = 5u, /* /pram inside the XNU window */
} PianoBoardMemKind;

typedef struct PianoBoardReservedMem {
    const CHAR8        *name;
    const CHAR8        *subsystem;
    UINT64              physBase;
    UINT64              size;
    BOOL                noMap;
    PianoBoardMemKind   kind;
    const CHAR8        *parent; /* NULL unless kind == CHILD / PRAM */
} PianoBoardReservedMem;

#define PIANO_BOARD_RESERVED_MEM_COUNT 39u

PIANO_BOARD_POWER_CONSTEXPR PianoBoardReservedMem
    kPianoReservedMemory[PIANO_BOARD_RESERVED_MEM_COUNT] = {
        { "gunyah_hyp", "el2", 0x80000000ULL, 0x01200000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "rsrv0", "firmware", 0x81960000ULL, 0x000A0000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "xbl_dt", "firmware", 0x81A00000ULL, 0x00040000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "aop", "aop", 0x81C00000ULL, 0x000A0000ULL, TRUE,
          PIANO_BOARD_MEM_CONTAINER, NULL },
        { "aop_cmd_db_mem", "rpmh", 0x81C60000ULL, 0x00020000ULL, TRUE,
          PIANO_BOARD_MEM_CHILD, "aop" },
        { "uefi_log", "firmware", 0x81CE4000ULL, 0x00010000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "smem_mem", "ipc", 0x81D00000ULL, 0x00200000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "pdp_ns", "firmware", 0x81F00000ULL, 0x00100000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "pvm_fw", "firmware", 0x824A0000ULL, 0x00100000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "global_sync", "firmware", 0x82600000ULL, 0x00100000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "pil_reserved", "firmware", 0x89E00000ULL, 0x19700000ULL, TRUE,
          PIANO_BOARD_MEM_CONTAINER, NULL },
        { "mpss", "modem", 0x8BA00000ULL, 0x0F600000ULL, TRUE,
          PIANO_BOARD_MEM_CHILD, "pil_reserved" },
        { "spss", "security", 0x9B0A0000ULL, 0x001E0000ULL, TRUE,
          PIANO_BOARD_MEM_CHILD, "pil_reserved" },
        { "video", "video", 0x9C300000ULL, 0x00800000ULL, TRUE,
          PIANO_BOARD_MEM_CHILD, "pil_reserved" },
        { "cvp", "cvp", 0x9CB00000ULL, 0x00700000ULL, TRUE,
          PIANO_BOARD_MEM_CHILD, "pil_reserved" },
        { "cdsp", "cdsp", 0x9D200000ULL, 0x01900000ULL, TRUE,
          PIANO_BOARD_MEM_CHILD, "pil_reserved" },
        { "soccp", "soccp", 0x9EC00000ULL, 0x00180000ULL, TRUE,
          PIANO_BOARD_MEM_CHILD, "pil_reserved" },
        { "adsp", "adsp", 0x9EE00000ULL, 0x04580000ULL, TRUE,
          PIANO_BOARD_MEM_CHILD, "pil_reserved" },
        { "display_demura", "display", 0xA3500000ULL, 0x02C80000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "fd_reserved", "uefi", 0xA7000000ULL, 0x00100000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "uefi_fd", "uefi", 0xA7100000ULL, 0x00300000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "uefi_fd_reserved", "uefi", 0xA7400000ULL, 0x00200000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "cpu_vectors", "uefi", 0xA7600000ULL, 0x00001000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "info_blk", "uefi", 0xA7601000ULL, 0x00001000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "mmu_page_tables", "uefi", 0xA7602000ULL, 0x00003000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "log_buffer", "uefi", 0xA7605000ULL, 0x00008000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "uefi_stack", "uefi", 0xA760D000ULL, 0x00040000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "sec_heap", "uefi", 0xA764D000ULL, 0x0008C000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "sched_heap", "uefi", 0xA76D9000ULL, 0x00400000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "fv_region", "uefi", 0xA7AD9000ULL, 0x00400000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "uefi_resv", "uefi", 0xA7ED9000ULL, 0x00127000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "kernel", "uefi", 0xA8000000ULL, 0x10000000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "xbl_ramdump", "firmware", 0xB8000000ULL, 0x001C0000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "dbi_dump", "firmware", 0xB81C0000ULL, 0x05770000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "dxe_heap", "uefi", 0xBD930000ULL, 0x1A5D0000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "Piano_Log", "uefi-log", 0xD7F00000ULL, 0x00100000ULL, FALSE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },
        { "splash_region", "display", 0xFC800000ULL, 0x02B00000ULL, TRUE,
          PIANO_BOARD_MEM_FIRMWARE, NULL },

        /* Above 4 GiB: the 12G SKU XNU window and the /pram carveout inside it. */
        { "xnu_window", "xnu", PIANO_BOARD_XNU_WINDOW_BASE, PIANO_BOARD_XNU_WINDOW_SIZE, FALSE,
          PIANO_BOARD_MEM_XNU_WINDOW, NULL },
        { "pram", "xnu-panic", PIANO_BOARD_PRAM_BASE, PIANO_BOARD_PRAM_SIZE, TRUE,
          PIANO_BOARD_MEM_PRAM, "xnu_window" },
    };

/* ============================================================================================
 * 6. Pure Helpers
 * ============================================================================================ */

static inline BOOL pianoBoardMemRangesOverlap(UINT64 baseA, UINT64 sizeA, UINT64 baseB,
                                              UINT64 sizeB)
{
    if ((sizeA == 0u) || (sizeB == 0u)) {
        return FALSE;
    }
    return ((baseA < (baseB + sizeB)) && (baseB < (baseA + sizeA))) ? TRUE : FALSE;
}

static inline BOOL pianoBoardMemContains(UINT64 outerBase, UINT64 outerSize, UINT64 innerBase,
                                         UINT64 innerSize)
{
    return ((innerBase >= outerBase) && (innerSize <= outerSize) &&
            ((innerBase - outerBase) <= (outerSize - innerSize))) ? TRUE : FALSE;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_BOARD_POWER_MAP_H */
