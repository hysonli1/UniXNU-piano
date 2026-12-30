/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AudioAmps.h — the four FourSemi FS19xx smart amplifiers as one fail-safe group.
 *
 * Register codec: 8-bit register address, 16-bit value transmitted and received big
 * endian (MSB first) over an open-drain bit-banged I2C bus (QcomBitI2c). The bus is
 * injected: production binds a QcomBitI2c created over the Hub SE0 TLMM pads 64/65,
 * host tests bind a transfer callback. No code here ever configures an I2C pad as
 * push-pull high; whichever backend is bound must be open-drain.
 *
 * Safety rules enforced here:
 *   - all four or none: a missing or failing amplifier sends the whole group through
 *     the fail-safe sequence (mute, power down, then all four reset lines low);
 *   - only audioAmpsLoadPreset() configures registers, and its preset filter keeps
 *     PWRCTRL.PWDN set, DACCTRL mute set and VOLCTRL gain <= AUDIO_AMP_GAIN_MAX;
 *   - the group is left powered down, muted and held in reset after configuration;
 *   - the runtime preset (firmware/piano/fs19xx.fsm) is never embedded; it is rejected
 *     when missing, larger than AUDIO_AMP_PRESET_MAX_BYTES, or a malformed container.
 *
 * Portable C: zero heap, zero float, zero static constructors. Bus, reset lines and
 * delays belong to the caller.
 */
#pragma once
#ifndef AUDIO_AMPS_H
#define AUDIO_AMPS_H

#include "types.h"
#include "AudioHardware.h"
#include "pinctrl/QcomBitI2c.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- FS19xx registers (8-bit address, 16-bit big-endian value) ----------------------- */
#define AUDIO_AMP_REG_STATUS              0x00u
#define AUDIO_AMP_REG_DEVID               0x03u
#define AUDIO_AMP_REG_REVID               0x04u
#define AUDIO_AMP_REG_DIGSTAT             0x06u
#define AUDIO_AMP_REG_OTPACC              0x0bu
#define AUDIO_AMP_REG_CHIPINI             0x0eu
#define AUDIO_AMP_REG_PWRCTRL             0x10u
#define AUDIO_AMP_REG_SYSCTRL             0x11u
#define AUDIO_AMP_REG_SPKCOEF             0x14u
#define AUDIO_AMP_REG_VOLCTRL             0x16u
#define AUDIO_AMP_REG_I2SCTRL             0x17u
#define AUDIO_AMP_REG_DACCTRL             0x30u
#define AUDIO_AMP_REG_TSCTRL              0x4cu
#define AUDIO_AMP_REG_PLLCTRL1            0xa1u
#define AUDIO_AMP_REG_PLLCTRL2            0xa2u
#define AUDIO_AMP_REG_PLLCTRL3            0xa3u

#define AUDIO_AMP_PWRCTRL_PWDN            0x0001u /* powered down */
#define AUDIO_AMP_PWRCTRL_I2CR            0x0002u /* soft reset request (write not ACKed) */
#define AUDIO_AMP_DIGSTAT_DACRUN          0x0002u
#define AUDIO_AMP_SYSCTRL_ON              0x00efu
#define AUDIO_AMP_DACCTRL_MUTE            0x0310u
#define AUDIO_AMP_DACCTRL_UNMUTE          0x0210u
#define AUDIO_AMP_DACCTRL_MUTE_BIT        0x0100u
#define AUDIO_AMP_I2SCTRL_SR_SHIFT        12u
#define AUDIO_AMP_I2SCTRL_SR_MASK         0xf000u
#define AUDIO_AMP_I2SCTRL_DOE             0x0800u
#define AUDIO_AMP_SR_48K                  0x9u
#define AUDIO_AMP_TSCTRL_TSEN             0x0008u
#define AUDIO_AMP_OTPACC_KEY              0xca91u
#define AUDIO_AMP_PLL1_6M144              0x0260u
#define AUDIO_AMP_PLL2_6M144              0x0540u
#define AUDIO_AMP_PLL3_6M144              0x0018u

/* Gain is VOLCTRL bits 15:8 (0.375 dB per step, 255 = 0 dB); bits 7:0 = 0xC0. The
 * board-stage parameter range is 0..192 (192 = -23.6 dB), default 160 (-35.6 dB). */
#define AUDIO_AMP_GAIN_MAX                192u
#define AUDIO_AMP_GAIN_DEFAULT            160u
#define AUDIO_AMP_GAIN_FRAC_BITS          0x00c0u

/* ---- Runtime preset container (read at run time from the owner's own copy) ----------- */
#define AUDIO_AMP_PRESET_PATH             "firmware/piano/fs19xx.fsm"
#define AUDIO_AMP_PRESET_MAX_BYTES        65536u
#define AUDIO_AMP_PRESET_MIN_BYTES        28u
#define AUDIO_PRESET_HEADER_BYTES         28u
#define AUDIO_PRESET_SIZE_AT              22u
#define AUDIO_PRESET_CRC_AT               24u
#define AUDIO_PRESET_COUNT_AT             26u
#define AUDIO_PRESET_BLOCK_HEAD           40u
#define AUDIO_PRESET_BLOCK_VERSION_AT     0u
#define AUDIO_PRESET_BLOCK_LISTS_AT       26u
#define AUDIO_PRESET_BLOCK_ADDRESS_AT     30u
#define AUDIO_PRESET_BLOCK_TYPE_AT        32u
#define AUDIO_PRESET_DESC_BLOCK           0u
#define AUDIO_PRESET_LIST_SPEAKER         1u
#define AUDIO_PRESET_LIST_COMMON          2u
#define AUDIO_PRESET_LIST_SCENES          3u
#define AUDIO_PRESET_SCENE_MUSIC          0x0001u

/* ---- Result codes -------------------------------------------------------------------- */
#define AUDIO_AMP_OK                      0
#define AUDIO_AMP_ERR_ARG                 (-1)
#define AUDIO_AMP_ERR_BUS                 (-2)
#define AUDIO_AMP_ERR_DEVID               (-3)
#define AUDIO_AMP_ERR_STATE               (-4)
#define AUDIO_AMP_ERR_TIMEOUT             (-5)
#define AUDIO_AMP_ERR_PRESET_MISSING      (-6)
#define AUDIO_AMP_ERR_PRESET_SIZE         (-7)
#define AUDIO_AMP_ERR_PRESET_FORMAT       (-8)
#define AUDIO_AMP_ERR_PRESET_CRC          (-9)
#define AUDIO_AMP_ERR_PRESET_DEVICE       (-10)
#define AUDIO_AMP_ERR_PRESET_BLOCK        (-11)

/* Preset parser verdicts (a separate small enum so callers can report precisely). */
#define AUDIO_PRESET_OK                   0
#define AUDIO_PRESET_ERR_ARG              1
#define AUDIO_PRESET_ERR_MISSING          2
#define AUDIO_PRESET_ERR_TOO_BIG          3
#define AUDIO_PRESET_ERR_SHORT            4
#define AUDIO_PRESET_ERR_SIZE_FIELD       5
#define AUDIO_PRESET_ERR_CRC              6
#define AUDIO_PRESET_ERR_INDEX            7
#define AUDIO_PRESET_ERR_NO_BLOCK         8
#define AUDIO_PRESET_ERR_BAD_BLOCK        9
#define AUDIO_PRESET_ERR_WRONG_DEVICE     10
#define AUDIO_PRESET_ERR_BAD_LIST         11

/* ---- Injected bus -------------------------------------------------------------------- */
/* Transfer out (usually 3 bytes {reg, MSB, LSB}) and optionally read back inLen bytes.
 * Returns 0 on success. For the production path audioAmpBusInitBitI2c() wraps a
 * QcomBitI2c whose io callbacks are open-drain. */
typedef INT32 (*AudioAmpTransferFn)(VOID *ctx, UINT8 addr7, const UINT8 *tx, UINT32 txLen,
                                    UINT8 *rx, UINT32 rxLen);
typedef VOID (*AudioAmpDelayFn)(VOID *ctx, UINT32 us);

typedef struct AudioAmpBus {
    VOID               *ctx;
    AudioAmpTransferFn  transfer;
    AudioAmpDelayFn     delayUs;
    QcomBitI2c         *bitI2c; /* non-null when backed by QcomBitI2c */
} AudioAmpBus;

/* Bind a transfer/delay callback (host tests, or an existing open-drain adapter). */
INT32 audioAmpBusInit(AudioAmpBus *bus, AudioAmpTransferFn transfer,
                      AudioAmpDelayFn delayUs, VOID *ctx);
/* Bind a QcomBitI2c master (open-drain only: QcomBitI2c never drives a line high). */
INT32 audioAmpBusInitBitI2c(AudioAmpBus *bus, QcomBitI2c *bitI2c);

/* ---- Injected group IO: reset lines (active low) and millisecond delays --------------- */
typedef struct AudioAmpsIo {
    VOID *ctx;
    /* release TRUE drives the slot's reset pad high (out of shutdown); FALSE holds low. */
    INT32 (*resetSet)(VOID *ctx, UINT32 slot, BOOL release);
    VOID  (*delayMs)(VOID *ctx, UINT32 ms);
} AudioAmpsIo;

/* ---- State --------------------------------------------------------------------------- */
typedef struct AudioAmp {
    BOOL   identified;
    BOOL   configured;
    BOOL   powered;
    BOOL   muted;
    UINT16 devid;
    UINT16 revid;
    UINT16 status;
    UINT32 reads;
    UINT32 writes;
    UINT32 busErrors;
    INT32  lastError;
} AudioAmp;

typedef struct AudioAmps {
    AudioAmpsIo  io;
    AudioAmpBus  bus;
    AudioAmp     amp[AUDIO_AMP_COUNT];
    UINT32       presentMask;
    UINT32       configuredMask;
    UINT32       resetErrors;
    UINT32       offErrors;
    UINT32       presetBytes;
    UINT8        presetVerdict;
    BOOL         initialized;
    BOOL         resetHeld;
    BOOL         failSafe;
    INT32        lastError;
} AudioAmps;

/* ---- Preset parser (pure) ------------------------------------------------------------ */
typedef struct AudioPresetBlock {
    const UINT8 *common;      /* common_count units of 4 bytes {unit, value} */
    UINT32       commonCount;
    const UINT8 *scenes;      /* scene_count units of 6 bytes {mask, unit, value} */
    UINT32       sceneCount;
    UINT16       tcoef;
    UINT16       version;
    UINT16       type;
} AudioPresetBlock;

UINT16 audioPresetCrc16(const UINT8 *data, UINT32 length);
INT32  audioPresetCheck(const UINT8 *data, UINT32 size, UINT32 *outDescriptors);
INT32  audioPresetFind(const UINT8 *data, UINT32 size, UINT8 address, UINT16 devid,
                       AudioPresetBlock *out);

/* ---- Group API ----------------------------------------------------------------------- */
VOID  audioAmpsInit(AudioAmps *amps, const AudioAmpsIo *io, const AudioAmpBus *bus);
const CHAR8 *audioAmpPosition(UINT32 slot);
UINT8 audioAmpAddress(UINT32 slot);

/* Raw register codec over the injected bus. Reads two big-endian bytes. */
INT32 audioAmpReadReg(AudioAmps *amps, UINT32 slot, UINT8 reg, UINT16 *value);
INT32 audioAmpWriteReg(AudioAmps *amps, UINT32 slot, UINT8 reg, UINT16 value);
INT32 audioAmpReadDevId(AudioAmps *amps, UINT32 slot, UINT16 *devid);
INT32 audioAmpsVerifyDevId(AudioAmps *amps, UINT32 slot);

/* The preset safety filter applied to one full register value: PWRCTRL keeps PWDN,
 * DACCTRL keeps the mute bit, VOLCTRL caps bits 15:8 at AUDIO_AMP_GAIN_MAX. */
UINT16 audioAmpSafeRegisterValue(UINT8 reg, UINT16 value, BOOL *outChanged);

/* Reset lines low, release, 5 ms, then poll DEVID/REVID for each amplifier. On any
 * mismatch/short the whole group goes through audioAmpsFailSafe() and an error returns. */
INT32 audioAmpsProbe(AudioAmps *amps);

/* Validate and apply the runtime preset. Missing/too large/malformed presets are
 * rejected without any register write. Every amplifier is configured powered down,
 * muted, and the group ends with reset lines low. Any failure -> group fail-safe. */
INT32 audioAmpsLoadPreset(AudioAmps *amps, const UINT8 *data, UINT32 size);

/* Power all four, muted, at min(gain, AUDIO_AMP_GAIN_MAX). Requires 48 kHz/6.144 MHz. */
INT32 audioAmpsStart(AudioAmps *amps, UINT32 gain, UINT32 bitClockHz);
INT32 audioAmpsMute(AudioAmps *amps, BOOL mute);
INT32 audioAmpsGain(AudioAmps *amps, UINT32 gain);
INT32 audioAmpsReadStatus(AudioAmps *amps);

/* Fail-closed sequence: mute every DAC, power every amplifier down, then drive all four
 * reset lines low. Every step is attempted even if earlier bus transfers fail. */
INT32 audioAmpsFailSafe(AudioAmps *amps);
INT32 audioAmpsHoldReset(AudioAmps *amps);

const CHAR8 *audioAmpErrorName(INT32 error);
const CHAR8 *audioPresetErrorName(INT32 verdict);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_AMPS_H */
