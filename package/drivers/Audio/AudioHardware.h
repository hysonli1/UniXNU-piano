/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AudioHardware.h — verified OS4.0.5.0 audio wiring facts for the target tablet.
 *
 * Sources (facts only, no code or tables copied): the OS4.0.5.0 DTBO / stock DTB
 * (qcom,wcd-disabled = 1, the four foursemi,fs19xx nodes on the I2C hub SE0, the
 * LPAIF secondary TDM pins, iommus <&apps_smmu 0x1001 0x80> / <0x1041 0x20>), the
 * board truth tables in Board/{BusMap,PinMap,SmmuMap}.h, and the clean-room
 * hardware notes in refs/tablets/.../drivers/PianoAudio/AudioHw.h.
 *
 * Verified speaker path: qcom,wcd-disabled = 1. There is NO WCD939x speaker codec
 * path on this board. The only speakers are four FourSemi FS19xx smart amplifiers
 * at 7-bit addresses 0x34..0x37 on Hub SE0 (0x00980000, GPIO 64/65), each fed by
 * one 32-bit slot of the LPAIF secondary TDM (TDM1, GPIO 121..124, 48 kHz).
 *
 * Pure data + small helpers: types.h widths only, zero MMIO, zero IOKit.
 */
#pragma once
#ifndef AUDIO_HARDWARE_H
#define AUDIO_HARDWARE_H

#include "types.h"
#include "BusMap.h"
#include "PinMap.h"
#include "SmmuMap.h"
#include "QcomSocConfig.h"
#include "AdspContract.h"
#include "CrossDriverContract.h"

#ifndef AUDIO_HW_CONSTEXPR
#if defined(__cplusplus) && (__cplusplus >= 201703L)
#define AUDIO_HW_CONSTEXPR inline constexpr
#elif defined(__cplusplus)
#define AUDIO_HW_CONSTEXPR static constexpr
#else
#define AUDIO_HW_CONSTEXPR static const __attribute__((unused))
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------------------
 * 1. OS4.0.5.0 DTBO facts that change the plan
 * -------------------------------------------------------------------------------------- */

/* qcom,wcd-disabled = 1: the WCD939x codec/SoundWire speaker path is disabled. No
 * register of 0x06AD0000 / 0x06CA0000 is touched by this driver. */
#define AUDIO_WCD_DISABLED               1u
#define AUDIO_HAS_WCD_SPEAKER_PATH       0u

/* Four FourSemi FS19xx smart amplifiers: 8-bit register address, 16-bit value sent
 * most significant byte first. Register 0x03 DEVID reads 0x2900 on all four. */
#define AUDIO_AMP_COUNT                  ((UINT32)4u)
#define AUDIO_AMP_SLOT_COUNT             ((UINT32)4u)
#define AUDIO_AMP_DEVID_REG              ((UINT8)0x03u)
#define AUDIO_AMP_DEVID_VALUE            ((UINT16)0x2900u)
#define AUDIO_AMP_DEVID_FAMILY           ((UINT16)0x29u)
#define AUDIO_AMP_STATUS_REG             ((UINT8)0x00u)
#define AUDIO_AMP_REVID_REG              ((UINT8)0x04u)
#define AUDIO_AMP_I2C_FIRST_ADDR         BOARD_I2C_ADDR_FS19XX_FIRST /* 0x34 */
#define AUDIO_AMP_I2C_LAST_ADDR          BOARD_I2C_ADDR_FS19XX_LAST  /* 0x37 */

/* Amplifiers in TDM slot order. The slot-to-speaker order is the stock speaker DAI
 * link order: TL (0x35) slot 0, TR (0x37) slot 1, BL (0x34) slot 2, BR (0x36)
 * slot 3. Reset and interrupt pins are the board TLMM pads; reset is active low
 * (low = held in shutdown). */
typedef struct AudioHwAmp {
    const CHAR8 *position;
    UINT8        address;
    UINT8        slot;
    UINT32       resetGpio;
    UINT32       irqGpio;
} AudioHwAmp;

AUDIO_HW_CONSTEXPR AudioHwAmp kAudioHwAmps[AUDIO_AMP_COUNT] = {
    { "Top Left",     0x35u, 0u, BOARD_PIN_FS19XX_RST3_GPIO, BOARD_PIN_FS19XX_IRQ3_GPIO },
    { "Top Right",    0x37u, 1u, BOARD_PIN_FS19XX_RST1_GPIO, BOARD_PIN_FS19XX_IRQ1_GPIO },
    { "Bottom Left",  0x34u, 2u, BOARD_PIN_FS19XX_RST2_GPIO, BOARD_PIN_FS19XX_IRQ0_GPIO },
    { "Bottom Right", 0x36u, 3u, BOARD_PIN_FS19XX_RST0_GPIO, BOARD_PIN_FS19XX_IRQ2_GPIO },
};

/* --------------------------------------------------------------------------------------
 * 2. TDM frame: LPAIF secondary interface (TDM1), internal long sync
 * -------------------------------------------------------------------------------------- */

/* 48 kHz x 4 slots x 32 bits = 6,144,000 Hz bit clock. */
#define AUDIO_TDM_RATE_HZ                ((UINT32)48000u)
#define AUDIO_TDM_SLOTS                  ((UINT32)4u)
#define AUDIO_TDM_SLOT_BITS              ((UINT32)32u)
#define AUDIO_TDM_BIT_CLOCK_HZ           ((UINT32)6144000u)
#define AUDIO_TDM_LPAIF_TYPE             ((UINT32)0u) /* LPAIF */
#define AUDIO_TDM_INTF_IDX               ((UINT32)1u) /* secondary TDM */
#define AUDIO_TDM_SLOT_MASK              ((UINT32)0x0000000Fu)
#define AUDIO_TDM_SYNC_MODE              ((UINT32)1u) /* long sync */
#define AUDIO_TDM_DATA_DELAY             ((UINT32)1u)

/* Logical PCM channel ids (AudioReach channel types) carried by the four slots at
 * the stock (unrotated) orientation: FL, FR, LS, RS = TL, TR, BL, BR. */
#define AUDIO_CH_FL                      ((UINT8)1u)
#define AUDIO_CH_FR                      ((UINT8)2u)
#define AUDIO_CH_LS                      ((UINT8)4u)
#define AUDIO_CH_RS                      ((UINT8)5u)

/* --------------------------------------------------------------------------------------
 * 3. Pins: main TLMM (14 audio pins), Hub I2C0, TDM1, per-amp reset/IRQ
 * -------------------------------------------------------------------------------------- */

#define AUDIO_I2C_BUS_BASE               BOARD_BUS_HUB_I2C0_BASE /* 0x00980000 */
#define AUDIO_I2C_BUS_SIZE               BOARD_BUS_QUP_SE_SIZE
#define AUDIO_I2C_SDA_GPIO               BOARD_PIN_HUB_I2C0_SDA_GPIO /* 64 */
#define AUDIO_I2C_SCL_GPIO               BOARD_PIN_HUB_I2C0_SCL_GPIO /* 65 */

#define AUDIO_TDM1_SCK_GPIO              BOARD_PIN_TDM1_SCK_GPIO     /* 121 */
#define AUDIO_TDM1_DATA0_GPIO            BOARD_PIN_TDM1_DATA0_GPIO   /* 122 */
#define AUDIO_TDM1_WS_GPIO               BOARD_PIN_TDM1_WS_GPIO      /* 123 */
#define AUDIO_TDM1_DATA1_GPIO            BOARD_PIN_TDM1_DATA1_GPIO   /* 124 */

#define AUDIO_TLMM_GPIO_OFFSET           ((UINT32)(BOARD_TLMM_GPIO_BASE - BOARD_TLMM_BASE))
#define AUDIO_TLMM_PIN_BYTES             ((UINT32)8u) /* CFG + IO are the survey words */

typedef enum AudioHwPinRole {
    AUDIO_PIN_ROLE_BUS   = 0,
    AUDIO_PIN_ROLE_RESET = 1,
    AUDIO_PIN_ROLE_IRQ   = 2,
    AUDIO_PIN_ROLE_TDM   = 3,
} AudioHwPinRole;

typedef struct AudioHwPin {
    const CHAR8    *name;
    UINT32          gpio;
    AudioHwPinRole  role;
    UINT32          ampSlot; /* valid for RESET/IRQ: 0..3, else 0 */
} AudioHwPin;

#define AUDIO_HW_PIN_COUNT               ((UINT32)14u)

/* Exactly the fourteen audio pads on the main TLMM: 2 bus, 4 reset, 4 IRQ, 4 TDM.
 * Stage 1 reads CFG (+0x0) and IO (+0x4) of each pad, read-only. */
AUDIO_HW_CONSTEXPR AudioHwPin kAudioHwPins[AUDIO_HW_PIN_COUNT] = {
    { "hub_i2c0_sda",  AUDIO_I2C_SDA_GPIO,      AUDIO_PIN_ROLE_BUS,   0u },
    { "hub_i2c0_scl",  AUDIO_I2C_SCL_GPIO,      AUDIO_PIN_ROLE_BUS,   0u },
    { "amp_tl_reset",  BOARD_PIN_FS19XX_RST3_GPIO, AUDIO_PIN_ROLE_RESET, 0u },
    { "amp_tr_reset",  BOARD_PIN_FS19XX_RST1_GPIO, AUDIO_PIN_ROLE_RESET, 1u },
    { "amp_bl_reset",  BOARD_PIN_FS19XX_RST2_GPIO, AUDIO_PIN_ROLE_RESET, 2u },
    { "amp_br_reset",  BOARD_PIN_FS19XX_RST0_GPIO, AUDIO_PIN_ROLE_RESET, 3u },
    { "amp_tl_irq",    BOARD_PIN_FS19XX_IRQ3_GPIO, AUDIO_PIN_ROLE_IRQ,   0u },
    { "amp_tr_irq",    BOARD_PIN_FS19XX_IRQ1_GPIO, AUDIO_PIN_ROLE_IRQ,   1u },
    { "amp_bl_irq",    BOARD_PIN_FS19XX_IRQ0_GPIO, AUDIO_PIN_ROLE_IRQ,   2u },
    { "amp_br_irq",    BOARD_PIN_FS19XX_IRQ2_GPIO, AUDIO_PIN_ROLE_IRQ,   3u },
    { "tdm1_sck",      AUDIO_TDM1_SCK_GPIO,     AUDIO_PIN_ROLE_TDM,   0u },
    { "tdm1_data0",    AUDIO_TDM1_DATA0_GPIO,   AUDIO_PIN_ROLE_TDM,   0u },
    { "tdm1_ws",       AUDIO_TDM1_WS_GPIO,      AUDIO_PIN_ROLE_TDM,   0u },
    { "tdm1_data1",    AUDIO_TDM1_DATA1_GPIO,   AUDIO_PIN_ROLE_TDM,   0u },
};

/* --------------------------------------------------------------------------------------
 * 4. Apps SMMU: the two DSP PCM streams (global page survey only at stage 1)
 * -------------------------------------------------------------------------------------- */

#define AUDIO_SMMU_BASE                  BOARD_APPS_SMMU_BASE
#define AUDIO_SMMU_SIZE                  BOARD_APPS_SMMU_SIZE
#define AUDIO_SMMU_SID_A                 BOARD_SMMU_SID_AUDIO_ION_A   /* 0x1001 */
#define AUDIO_SMMU_MASK_A                BOARD_SMMU_MASK_AUDIO_ION_A  /* 0x0080 */
#define AUDIO_SMMU_SID_B                 BOARD_SMMU_SID_AUDIO_ION_B   /* 0x1041 */
#define AUDIO_SMMU_MASK_B                BOARD_SMMU_MASK_AUDIO_ION_B  /* 0x0020 */
#define AUDIO_SMMU_MAX_SMR               ((UINT32)128u)

/* Read-only global register subset used by the survey. Context banks are never read. */
#define AUDIO_SMMU_REG_IDR0              0x0020u
#define AUDIO_SMMU_REG_IDR1              0x0024u
#define AUDIO_SMMU_REG_IDR2              0x0028u
#define AUDIO_SMMU_REG_SMR_BASE          0x0800u
#define AUDIO_SMMU_REG_S2CR_BASE         0x0C00u
#define AUDIO_SMMU_SMR_VALID             ((UINT32)1u << 31)
#define AUDIO_SMMU_SMR_SID_MASK          ((UINT32)BOARD_APPS_SMMU_SID_MASK)
#define AUDIO_SMMU_SMR_MASK_SHIFT        16u

/* --------------------------------------------------------------------------------------
 * 5. LPASS blocks: PRM-gated, never touched at stage 1
 * -------------------------------------------------------------------------------------- */

#define AUDIO_VA_MACRO_BASE              0x07660000ULL
#define AUDIO_VA_MACRO_SIZE              ((UINT32)0x00002000u)
#define AUDIO_LPI_TLMM_BASE              0x07760000ULL
#define AUDIO_LPI_TLMM_SIZE              ((UINT32)0x00020000u)
#define AUDIO_VA_LPI_REQUIRE_PRM         1u

/* --------------------------------------------------------------------------------------
 * 6. BoardNub `xiaomi,piano-audio` four MMIO windows (BootstrapDevices.def order)
 * -------------------------------------------------------------------------------------- */

typedef enum AudioHwWindowIndex {
    AUDIO_WIN_TLMM      = 0u, /* main TLMM 0x0F000000 + QCOM_SOC_TLMM_SIZE */
    AUDIO_WIN_APPS_SMMU = 1u, /* Apps SMMU 0x15000000 + 0x100000 */
    AUDIO_WIN_VA_MACRO  = 2u, /* VA macro 0x07660000 + 0x2000 (PRM-gated) */
    AUDIO_WIN_LPI_TLMM  = 3u, /* LPI TLMM 0x07760000 + 0x20000 (PRM-gated) */
    AUDIO_WIN_COUNT     = 4u,
} AudioHwWindowIndex;

#define AUDIO_WIN_TLMM_BASE              QCOM_SOC_TLMM_BASE
#define AUDIO_WIN_TLMM_SIZE              QCOM_SOC_TLMM_SIZE
#define AUDIO_WIN_SMMU_BASE              BOARD_APPS_SMMU_BASE
#define AUDIO_WIN_SMMU_SIZE              BOARD_APPS_SMMU_SIZE
#define AUDIO_WIN_VA_MACRO_BASE          AUDIO_VA_MACRO_BASE
#define AUDIO_WIN_VA_MACRO_SIZE          AUDIO_VA_MACRO_SIZE
#define AUDIO_WIN_LPI_TLMM_BASE          AUDIO_LPI_TLMM_BASE
#define AUDIO_WIN_LPI_TLMM_SIZE          AUDIO_LPI_TLMM_SIZE

/* Minimum accepted mapping sizes for the XNU wrapper. TLMM must cover GPIO 129
 * inclusive so the QcomTlmm instance can address every audio reset pad. */
#define AUDIO_MIN_TLMM_WINDOW            ((UINT32)(AUDIO_TLMM_GPIO_OFFSET + \
                                          (BOARD_PIN_FS19XX_RST3_GPIO + 1u) * BOARD_TLMM_GPIO_STRIDE))
#define AUDIO_MIN_SMMU_WINDOW            ((UINT32)(AUDIO_SMMU_REG_S2CR_BASE + \
                                          AUDIO_SMMU_MAX_SMR * 4u))
#define AUDIO_MIN_VA_WINDOW              AUDIO_WIN_VA_MACRO_SIZE
#define AUDIO_MIN_LPI_WINDOW             AUDIO_WIN_LPI_TLMM_SIZE

/* --------------------------------------------------------------------------------------
 * 7. GPR / AudioReach channel identity
 * -------------------------------------------------------------------------------------- */

#define AUDIO_GPR_CHANNEL                ADSP_CH_AUDIO_GPR  /* "adsp_apps" */
#define AUDIO_GPR_DOMAIN_ADSP            ((UINT32)2u)
#define AUDIO_GPR_DOMAIN_APPS            ((UINT32)3u)
#define AUDIO_GPR_SERVICE_APM            ((UINT32)1u)
#define AUDIO_GPR_SERVICE_PRM            ((UINT32)2u)
#define AUDIO_GPR_PORT_APM               ((UINT32)1u)
#define AUDIO_GPR_PORT_PRM               ((UINT32)2u)
#define AUDIO_GPR_PORT_DATA              ((UINT32)0x10000000u)

/* --------------------------------------------------------------------------------------
 * 8. Small pure helpers
 * -------------------------------------------------------------------------------------- */

static inline BOOL audioHwPinIndexForGpio(UINT32 gpio, UINT32 *outIndex)
{
    UINT32 i;

    if (outIndex == 0) {
        return (BOOL)0;
    }
    for (i = 0u; i < AUDIO_HW_PIN_COUNT; ++i) {
        if (kAudioHwPins[i].gpio == gpio) {
            *outIndex = i;
            return (BOOL)1;
        }
    }
    return (BOOL)0;
}

static inline UINT32 audioHwTdmBitClock(VOID)
{
    return (UINT32)(AUDIO_TDM_RATE_HZ * AUDIO_TDM_SLOTS * AUDIO_TDM_SLOT_BITS);
}

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_HARDWARE_H */
