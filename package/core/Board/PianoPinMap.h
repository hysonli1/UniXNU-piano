/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano (Xiaomi Pad 8 Pro, SM8750) authoritative board TLMM pin truth table.
 *
 * Geometry (verified against the piano stock DT and on-device pinctrl evidence):
 *   - TLMM controller: 0x0F000000 + 0x01000000 (16 MiB, qcom,sun-tlmm / pinctrl@f000000).
 *   - GPIO n CTL/IO/INTR_CFG/INTR_STATUS live at 0x0F100000 + n * 0x1000 + {0x0, 0x4, 0x8, 0xC}.
 *   - 216 GPIOs (0..215). The firmware reserves {36..39, 48..51, 74}; HLOS must never claim them.
 *
 * Every Pin row is a physical wiring fact only; electrical config (pull/drive/function) is
 * owned by the pinctrl driver once it exists. Two pads are shared by the folio hall switches
 * and the pogo keyboard MCU interface (gpio11/table-pin, gpio80/lid-pin): both rows carry
 * shared=TRUE and the host test only tolerates a duplicate when every duplicate says so.
 *
 * Pure header-only C11 / C++20 data table: types.h widths only, zero static constructors,
 * zero MMIO, zero IOKit.
 */
#pragma once
#ifndef PIANO_BOARD_PIN_MAP_H
#define PIANO_BOARD_PIN_MAP_H

#include "types.h"

#ifndef TRUE
#define TRUE ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

#if defined(__cplusplus) && (__cplusplus >= 201703L)
#define PIANO_BOARD_PIN_CONSTEXPR inline constexpr
#elif defined(__cplusplus)
#define PIANO_BOARD_PIN_CONSTEXPR static constexpr
#elif defined(__GNUC__) || defined(__clang__)
#define PIANO_BOARD_PIN_CONSTEXPR static const __attribute__((unused))
#else
#define PIANO_BOARD_PIN_CONSTEXPR static const
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================
 * 1. TLMM Geometry (SM8750 "sun")
 * ============================================================================================ */

#define PIANO_BOARD_TLMM_BASE                 0x0F000000ULL /* pinctrl@f000000 */
#define PIANO_BOARD_TLMM_SIZE                 ((UINT32)0x01000000u)
#define PIANO_BOARD_TLMM_GPIO_BASE            0x0F100000ULL /* CTRL register of GPIO 0 */
#define PIANO_BOARD_TLMM_GPIO_STRIDE          ((UINT32)0x00001000u)
#define PIANO_BOARD_TLMM_GPIO_COUNT           ((UINT32)216u) /* GPIO 0..215 */
#define PIANO_BOARD_TLMM_GPIO_CTL_OFFSET      ((UINT32)0x0u)
#define PIANO_BOARD_TLMM_GPIO_IO_OFFSET       ((UINT32)0x4u)
#define PIANO_BOARD_TLMM_GPIO_INTR_CFG_OFFSET ((UINT32)0x8u)
#define PIANO_BOARD_TLMM_GPIO_INTR_STATUS_OFFSET ((UINT32)0xCu)

/* ============================================================================================
 * 2. Named Board Pin Constants (Main TLMM)
 * ============================================================================================ */

/* Display: panel reset + BOE panel id strap. */
#define PIANO_BOARD_PIN_PANEL_RESET_GPIO      ((UINT32)98u)
#define PIANO_BOARD_PIN_LCD_ID_GPIO           ((UINT32)100u)
#define PIANO_BOARD_LCD_VENDOR_BOE            ((UINT32)1u)

/* Touch: Novatek NT36532E interrupt. */
#define PIANO_BOARD_PIN_TOUCH_IRQ_GPIO        ((UINT32)162u)

/* Backlight: KTZ8866 hardware enable. */
#define PIANO_BOARD_PIN_BL_HWEN_GPIO          ((UINT32)2u)

/* Audio: 4x FS19xx speaker amplifiers (reset + interrupt pairs). */
#define PIANO_BOARD_PIN_FS19XX_RST0_GPIO      ((UINT32)107u)
#define PIANO_BOARD_PIN_FS19XX_RST1_GPIO      ((UINT32)108u)
#define PIANO_BOARD_PIN_FS19XX_RST2_GPIO      ((UINT32)128u)
#define PIANO_BOARD_PIN_FS19XX_RST3_GPIO      ((UINT32)129u)
#define PIANO_BOARD_PIN_FS19XX_IRQ0_GPIO      ((UINT32)66u)
#define PIANO_BOARD_PIN_FS19XX_IRQ1_GPIO      ((UINT32)67u)
#define PIANO_BOARD_PIN_FS19XX_IRQ2_GPIO      ((UINT32)81u)
#define PIANO_BOARD_PIN_FS19XX_IRQ3_GPIO      ((UINT32)84u)

/* Keyboard: Nanosic WN8030 MCU status/irq/reset. */
#define PIANO_BOARD_PIN_NANOSIC_STATUS_GPIO   ((UINT32)95u)
#define PIANO_BOARD_PIN_NANOSIC_IRQ_GPIO      ((UINT32)97u)
#define PIANO_BOARD_PIN_NANOSIC_RST_GPIO      ((UINT32)188u)

/* Pogo keyboard dock. kb_back/front share the folio hall pads (gpio11/gpio80). */
#define PIANO_BOARD_PIN_POGO_KB_BACK_GPIO     ((UINT32)11u)
#define PIANO_BOARD_PIN_POGO_KB_FRONT_GPIO    ((UINT32)80u)
#define PIANO_BOARD_PIN_POGO_LP_NEN_GPIO      ((UINT32)99u)
#define PIANO_BOARD_PIN_POGO_REV_BOOST_GPIO   ((UINT32)120u)
#define PIANO_BOARD_PIN_POGO_REV_TXON_GPIO    ((UINT32)14u)

/* Hall: folio table/lid switches (same two pads as the pogo rows above). */
#define PIANO_BOARD_PIN_HALL_TABLE_GPIO       ((UINT32)11u)
#define PIANO_BOARD_PIN_HALL_LID_GPIO         ((UINT32)80u)

/* Fingerprint and NFC / NTAG interrupts. */
#define PIANO_BOARD_PIN_FP_IRQ_GPIO           ((UINT32)85u)
#define PIANO_BOARD_PIN_NTAG_IRQ_GPIO         ((UINT32)209u)

/* Wi-Fi / Bluetooth (WCN7860 "peach") and USB role switch. */
#define PIANO_BOARD_PIN_WLAN_EN_GPIO          ((UINT32)16u)
#define PIANO_BOARD_PIN_BT_SW_GPIO            ((UINT32)18u)
#define PIANO_BOARD_PIN_WLAN_SW_GPIO          ((UINT32)19u)
#define PIANO_BOARD_PIN_HOST_SOL_GPIO         ((UINT32)202u)
#define PIANO_BOARD_PIN_DEV_SOL_GPIO          ((UINT32)203u)
#define PIANO_BOARD_PIN_PCIE0_CLKREQ_GPIO     ((UINT32)103u)

/* ============================================================================================
 * 3. Pin Truth Table
 * ============================================================================================ */

typedef struct PianoBoardPin {
    const CHAR8 *name;
    const CHAR8 *subsystem;
    UINT32       gpio;   /* 0..215 on SM8750 */
    const CHAR8 *role;   /* "irq" / "reset" / "enable" / "id" / "status" / "control" / "clkreq" */
    BOOL         shared; /* TRUE iff the same pad is intentionally listed for another function */
} PianoBoardPin;

#define PIANO_BOARD_PIN_COUNT 30u

PIANO_BOARD_PIN_CONSTEXPR PianoBoardPin kPianoBoardPins[PIANO_BOARD_PIN_COUNT] = {
    /* Display (2 pins) */
    { "panel_reset", "display", 98u, "reset", FALSE },
    { "lcd_id", "display", 100u, "id", FALSE },

    /* Touch (1 pin) */
    { "touch_irq", "touch", 162u, "irq", FALSE },

    /* Backlight (1 pin) */
    { "bl_hwen", "backlight", 2u, "enable", FALSE },

    /* Audio: FS19xx x4 (8 pins) */
    { "fs19xx_rst0", "audio", 107u, "reset", FALSE },
    { "fs19xx_rst1", "audio", 108u, "reset", FALSE },
    { "fs19xx_rst2", "audio", 128u, "reset", FALSE },
    { "fs19xx_rst3", "audio", 129u, "reset", FALSE },
    { "fs19xx_irq0", "audio", 66u, "irq", FALSE },
    { "fs19xx_irq1", "audio", 67u, "irq", FALSE },
    { "fs19xx_irq2", "audio", 81u, "irq", FALSE },
    { "fs19xx_irq3", "audio", 84u, "irq", FALSE },

    /* Keyboard MCU (3 pins) */
    { "nanosic_status", "keyboard", 95u, "status", FALSE },
    { "nanosic_irq", "keyboard", 97u, "irq", FALSE },
    { "nanosic_rst", "keyboard", 188u, "reset", FALSE },

    /* Pogo dock (5 pins) */
    { "pogo_kb_back", "pogo", 11u, "control", TRUE },
    { "pogo_kb_front", "pogo", 80u, "control", TRUE },
    { "pogo_lp_nen", "pogo", 99u, "enable", FALSE },
    { "pogo_rev_boost", "pogo", 120u, "control", FALSE },
    { "pogo_rev_txon", "pogo", 14u, "control", FALSE },

    /* Hall switches (2 pins, shared with the pogo keyboard rows) */
    { "hall_table", "hall", 11u, "irq", TRUE },
    { "hall_lid", "hall", 80u, "irq", TRUE },

    /* Fingerprint (1 pin) */
    { "fp_irq", "fingerprint", 85u, "irq", FALSE },

    /* NFC / NTAG (1 pin) */
    { "ntag_irq", "ntag", 209u, "irq", FALSE },

    /* Wi-Fi / Bluetooth / USB role (6 pins) */
    { "wlan_en", "wifi", 16u, "enable", FALSE },
    { "bt_sw", "bluetooth", 18u, "control", FALSE },
    { "wlan_sw", "wifi", 19u, "control", FALSE },
    { "host_sol", "usb", 202u, "control", FALSE },
    { "dev_sol", "usb", 203u, "control", FALSE },
    { "pcie0_clkreq", "wifi", 103u, "clkreq", FALSE },
};

/* ============================================================================================
 * 4. Firmware-Reserved GPIOs (gpio-reserved-ranges in the piano stock DT)
 * ============================================================================================ */

typedef struct PianoBoardGpioRange {
    UINT32 first;
    UINT32 count;
} PianoBoardGpioRange;

#define PIANO_BOARD_RESERVED_GPIO_RANGE_COUNT 3u
#define PIANO_BOARD_RESERVED_GPIO_COUNT       9u

PIANO_BOARD_PIN_CONSTEXPR PianoBoardGpioRange
    kPianoReservedGpioRanges[PIANO_BOARD_RESERVED_GPIO_RANGE_COUNT] = {
        { 36u, 4u }, /* 36..39 */
        { 48u, 4u }, /* 48..51 */
        { 74u, 1u }, /* 74     */
    };

PIANO_BOARD_PIN_CONSTEXPR UINT32
    kPianoReservedGpios[PIANO_BOARD_RESERVED_GPIO_COUNT] = {
        36u, 37u, 38u, 39u, 48u, 49u, 50u, 51u, 74u,
    };

/* ============================================================================================
 * 5. Pure Helpers
 * ============================================================================================ */

static inline UINT64 pianoBoardPinPhys(UINT32 gpio)
{
    return PIANO_BOARD_TLMM_GPIO_BASE + (UINT64)gpio * (UINT64)PIANO_BOARD_TLMM_GPIO_STRIDE;
}

static inline BOOL pianoBoardGpioIsReserved(UINT32 gpio)
{
    UINT32 index;

    for (index = 0u; index < PIANO_BOARD_RESERVED_GPIO_RANGE_COUNT; ++index) {
        const UINT32 first = kPianoReservedGpioRanges[index].first;
        const UINT32 count = kPianoReservedGpioRanges[index].count;
        if ((gpio >= first) && (gpio < (first + count))) {
            return TRUE;
        }
    }
    return FALSE;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PIANO_BOARD_PIN_MAP_H */
