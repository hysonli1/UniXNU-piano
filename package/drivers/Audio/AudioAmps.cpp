/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AudioAmps.cpp — four FourSemi FS19xx amplifiers: register codec, DEVID probe,
 * runtime preset validation/application and the fail-closed group sequence.
 *
 * Clean-room implementation from the register map and container layout facts in
 * AudioAmps.h / AudioHardware.h. No IEEE float, no heap, no static constructors.
 */
#include "types.h"
#include "AudioAmps.h"

namespace {

constexpr INT32 kProbeAttempts = 20;
constexpr UINT32 kProbeIntervalMs = 5u;
constexpr UINT32 kResetLowMs = 10u;
constexpr UINT32 kResetReleaseMs = 5u;
constexpr UINT32 kShutdownMs = 35u;
constexpr UINT32 kDelayCapMs = 100u;
constexpr UINT32 kWaitPolls = 35u;
constexpr UINT32 kSoftResetTries = 5u;

inline UINT16 Le16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8));
}

inline VOID DelayMs(AudioAmps *amps, UINT32 ms)
{
    if (amps != nullptr && amps->io.delayMs != nullptr && ms != 0u) {
        amps->io.delayMs(amps->io.ctx, ms);
    }
}

INT32 BusTransfer(AudioAmpBus *bus, UINT8 address, const UINT8 *tx, UINT32 txLen,
                  UINT8 *rx, UINT32 rxLen)
{
    if (bus == nullptr || tx == nullptr || txLen == 0u) {
        return AUDIO_AMP_ERR_ARG;
    }
    if (rx != nullptr && rxLen != 0u) {
        if (bus->bitI2c != nullptr) {
            return (qcomBitI2cWriteRead(bus->bitI2c, address, tx, txLen, rx, rxLen) == 0)
                       ? AUDIO_AMP_OK : AUDIO_AMP_ERR_BUS;
        }
        if (bus->transfer != nullptr) {
            return (bus->transfer(bus->ctx, address, tx, txLen, rx, rxLen) == 0)
                       ? AUDIO_AMP_OK : AUDIO_AMP_ERR_BUS;
        }
        return AUDIO_AMP_ERR_ARG;
    }
    if (bus->bitI2c != nullptr) {
        return (qcomBitI2cWrite(bus->bitI2c, address, tx, txLen) == 0)
                   ? AUDIO_AMP_OK : AUDIO_AMP_ERR_BUS;
    }
    if (bus->transfer != nullptr) {
        return (bus->transfer(bus->ctx, address, tx, txLen, nullptr, 0u) == 0)
                   ? AUDIO_AMP_OK : AUDIO_AMP_ERR_BUS;
    }
    return AUDIO_AMP_ERR_ARG;
}

INT32 AmpShutdown(AudioAmps *amps, UINT32 slot)
{
    INT32 first = AUDIO_AMP_OK;
    INT32 rc;

    rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_DACCTRL, AUDIO_AMP_DACCTRL_MUTE);
    if (rc != AUDIO_AMP_OK && first == AUDIO_AMP_OK) {
        first = rc;
    }
    rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_PWRCTRL, AUDIO_AMP_PWRCTRL_PWDN);
    if (rc != AUDIO_AMP_OK && first == AUDIO_AMP_OK) {
        first = rc;
    }
    DelayMs(amps, kShutdownMs);
    rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_SYSCTRL, 0u);
    if (rc != AUDIO_AMP_OK && first == AUDIO_AMP_OK) {
        first = rc;
    }
    amps->amp[slot].muted = (BOOL)1;
    amps->amp[slot].powered = (BOOL)0;
    return first;
}

INT32 AmpSoftReset(AudioAmps *amps, UINT32 slot)
{
    UINT32 attempt;

    for (attempt = 0u; attempt < kSoftResetTries; ++attempt) {
        INT32 rc;
        UINT16 chipini = 0u;

        /* The soft-reset write is not acknowledged by design: ignore its result. */
        (VOID)audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_PWRCTRL, AUDIO_AMP_PWRCTRL_I2CR);
        DelayMs(amps, 15u);
        rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_PWRCTRL, AUDIO_AMP_PWRCTRL_PWDN);
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpReadReg(amps, slot, AUDIO_AMP_REG_CHIPINI, &chipini);
        }
        if (rc == AUDIO_AMP_OK && (chipini == 0x0003u || chipini == 0x0300u)) {
            return AUDIO_AMP_OK;
        }
    }
    return AUDIO_AMP_ERR_TIMEOUT;
}

UINT16 FieldMask(UINT32 first, UINT32 width)
{
    UINT32 mask;

    if (width >= 16u) {
        mask = 0xFFFFu;
    } else {
        mask = (1u << width) - 1u;
    }
    return (UINT16)(mask << first);
}

INT32 ApplyUnit(AudioAmps *amps, UINT32 slot, UINT16 unit, UINT16 value)
{
    const UINT8 reg = (UINT8)(unit & 0xFFu);
    const UINT32 first = (UINT32)((unit >> 8) & 0xFu);
    const UINT32 width = (UINT32)(((unit >> 12) & 0xFu) + 1u);
    UINT16 oldValue;
    UINT16 mask;
    UINT16 newValue;
    BOOL changed = (BOOL)0;
    INT32 rc;

    if (first == 0xFu) {
        if (width == 1u) {
            UINT32 delay = (UINT32)(value & 0xFFu);
            if (delay > kDelayCapMs) {
                delay = kDelayCapMs;
            }
            DelayMs(amps, delay);
            return AUDIO_AMP_OK;
        }
        if (width == 2u) {
            const UINT32 at = (UINT32)((value >> 8) & 0xFu);
            const UINT32 w = (UINT32)(((value >> 12) & 0xFu) + 1u);
            const UINT16 expected = (UINT16)(value & 0xFFu);
            const UINT16 fieldMask = FieldMask(at, w);
            UINT32 poll;

            if (at + w > 16u) {
                return AUDIO_AMP_ERR_PRESET_FORMAT;
            }
            for (poll = 0u; poll < kWaitPolls; ++poll) {
                UINT16 now;
                rc = audioAmpReadReg(amps, slot, reg, &now);
                if (rc != AUDIO_AMP_OK) {
                    return rc;
                }
                if ((UINT16)(now & fieldMask) == (UINT16)(expected << at)) {
                    return AUDIO_AMP_OK;
                }
                DelayMs(amps, 1u);
            }
            return AUDIO_AMP_OK; /* a wait that never matches is not a bus failure */
        }
        return AUDIO_AMP_OK; /* unknown special unit: skipped */
    }

    if (first + width > 16u) {
        return AUDIO_AMP_ERR_PRESET_FORMAT;
    }
    mask = FieldMask(first, width);
    rc = audioAmpReadReg(amps, slot, reg, &oldValue);
    if (rc != AUDIO_AMP_OK) {
        return rc;
    }
    newValue = (UINT16)((oldValue & (UINT16)~mask) | (UINT16)((value << first) & mask));
    newValue = audioAmpSafeRegisterValue(reg, newValue, &changed);
    (VOID)changed;
    return audioAmpWriteReg(amps, slot, reg, newValue);
}

} /* namespace */

INT32 audioAmpBusInit(AudioAmpBus *bus, AudioAmpTransferFn transfer,
                      AudioAmpDelayFn delayUs, VOID *ctx)
{
    if (bus == nullptr) {
        return AUDIO_AMP_ERR_ARG;
    }
    UINT8 *p = (UINT8 *)bus;
    UINTN i;
    for (i = 0u; i < sizeof(*bus); ++i) {
        p[i] = 0u;
    }
    if (transfer == nullptr) {
        return AUDIO_AMP_ERR_ARG;
    }
    bus->ctx = ctx;
    bus->transfer = transfer;
    bus->delayUs = delayUs;
    bus->bitI2c = nullptr;
    return AUDIO_AMP_OK;
}

INT32 audioAmpBusInitBitI2c(AudioAmpBus *bus, QcomBitI2c *bitI2c)
{
    if (bus == nullptr || bitI2c == nullptr) {
        return AUDIO_AMP_ERR_ARG;
    }
    UINT8 *p = (UINT8 *)bus;
    UINTN i;
    for (i = 0u; i < sizeof(*bus); ++i) {
        p[i] = 0u;
    }
    bus->bitI2c = bitI2c;
    return AUDIO_AMP_OK;
}

VOID audioAmpsInit(AudioAmps *amps, const AudioAmpsIo *io, const AudioAmpBus *bus)
{
    UINT32 slot;

    if (amps == nullptr) {
        return;
    }
    UINT8 *p = (UINT8 *)amps;
    UINTN i;
    for (i = 0u; i < sizeof(*amps); ++i) {
        p[i] = 0u;
    }
    if (io != nullptr) {
        amps->io = *io;
    }
    if (bus != nullptr) {
        amps->bus = *bus;
    }
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        amps->amp[slot].muted = (BOOL)1;
        amps->amp[slot].powered = (BOOL)0;
        amps->amp[slot].lastError = AUDIO_AMP_OK;
    }
    amps->initialized = (BOOL)1;
}

const CHAR8 *audioAmpPosition(UINT32 slot)
{
    if (slot >= AUDIO_AMP_COUNT) {
        return "";
    }
    return kAudioHwAmps[slot].position;
}

UINT8 audioAmpAddress(UINT32 slot)
{
    if (slot >= AUDIO_AMP_COUNT) {
        return 0u;
    }
    return kAudioHwAmps[slot].address;
}

INT32 audioAmpReadReg(AudioAmps *amps, UINT32 slot, UINT8 reg, UINT16 *value)
{
    UINT8 tx[1];
    UINT8 rx[2];
    INT32 rc;
    AudioAmp *amp;

    if (amps == nullptr || value == nullptr || slot >= AUDIO_AMP_COUNT) {
        return AUDIO_AMP_ERR_ARG;
    }
    amp = &amps->amp[slot];
    if (amps->bus.bitI2c == nullptr && amps->bus.transfer == nullptr) {
        amp->lastError = AUDIO_AMP_ERR_ARG;
        return AUDIO_AMP_ERR_ARG;
    }
    tx[0] = reg;
    rx[0] = 0u;
    rx[1] = 0u;
    rc = BusTransfer(&amps->bus, kAudioHwAmps[slot].address, tx, 1u, rx, 2u);
    amp->reads++;
    if (rc != AUDIO_AMP_OK) {
        amp->busErrors++;
        amp->lastError = rc;
        return rc;
    }
    *value = (UINT16)(((UINT16)rx[0] << 8) | (UINT16)rx[1]);
    return AUDIO_AMP_OK;
}

INT32 audioAmpWriteReg(AudioAmps *amps, UINT32 slot, UINT8 reg, UINT16 value)
{
    UINT8 tx[3];
    INT32 rc;
    AudioAmp *amp;

    if (amps == nullptr || slot >= AUDIO_AMP_COUNT) {
        return AUDIO_AMP_ERR_ARG;
    }
    amp = &amps->amp[slot];
    if (amps->bus.bitI2c == nullptr && amps->bus.transfer == nullptr) {
        amp->lastError = AUDIO_AMP_ERR_ARG;
        return AUDIO_AMP_ERR_ARG;
    }
    tx[0] = reg;
    tx[1] = (UINT8)(value >> 8);
    tx[2] = (UINT8)(value & 0xFFu);
    rc = BusTransfer(&amps->bus, kAudioHwAmps[slot].address, tx, 3u, nullptr, 0u);
    amp->writes++;
    if (rc != AUDIO_AMP_OK) {
        amp->busErrors++;
        amp->lastError = rc;
        return rc;
    }
    return AUDIO_AMP_OK;
}

INT32 audioAmpReadDevId(AudioAmps *amps, UINT32 slot, UINT16 *devid)
{
    return audioAmpReadReg(amps, slot, AUDIO_AMP_DEVID_REG, devid);
}

INT32 audioAmpsVerifyDevId(AudioAmps *amps, UINT32 slot)
{
    UINT16 devid = 0u;
    UINT16 revid = 0u;
    INT32 rc;

    if (amps == nullptr || slot >= AUDIO_AMP_COUNT) {
        return AUDIO_AMP_ERR_ARG;
    }
    rc = audioAmpReadReg(amps, slot, AUDIO_AMP_DEVID_REG, &devid);
    if (rc != AUDIO_AMP_OK) {
        return rc;
    }
    if (devid != AUDIO_AMP_DEVID_VALUE) {
        amps->amp[slot].lastError = AUDIO_AMP_ERR_DEVID;
        return AUDIO_AMP_ERR_DEVID;
    }
    rc = audioAmpReadReg(amps, slot, AUDIO_AMP_REVID_REG, &revid);
    if (rc != AUDIO_AMP_OK) {
        return rc;
    }
    amps->amp[slot].devid = devid;
    amps->amp[slot].revid = revid;
    amps->amp[slot].identified = (BOOL)1;
    return AUDIO_AMP_OK;
}

UINT16 audioAmpSafeRegisterValue(UINT8 reg, UINT16 value, BOOL *outChanged)
{
    UINT16 v = value;
    BOOL changed = (BOOL)0;

    if (reg == AUDIO_AMP_REG_PWRCTRL) {
        if ((v & AUDIO_AMP_PWRCTRL_PWDN) == 0u) {
            v = (UINT16)(v | AUDIO_AMP_PWRCTRL_PWDN);
            changed = (BOOL)1;
        }
    } else if (reg == AUDIO_AMP_REG_DACCTRL) {
        if ((v & AUDIO_AMP_DACCTRL_MUTE_BIT) == 0u) {
            v = (UINT16)(v | AUDIO_AMP_DACCTRL_MUTE_BIT);
            changed = (BOOL)1;
        }
    } else if (reg == AUDIO_AMP_REG_VOLCTRL) {
        if ((UINT32)(v >> 8) > AUDIO_AMP_GAIN_MAX) {
            v = (UINT16)((AUDIO_AMP_GAIN_MAX << 8) | (v & 0x00FFu));
            changed = (BOOL)1;
        }
    }
    if (outChanged != nullptr) {
        *outChanged = changed;
    }
    return v;
}

INT32 audioAmpsHoldReset(AudioAmps *amps)
{
    UINT32 slot;
    UINT32 errors = 0u;

    if (amps == nullptr || amps->io.resetSet == nullptr) {
        return AUDIO_AMP_ERR_ARG;
    }
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        if (amps->io.resetSet(amps->io.ctx, slot, (BOOL)0) != 0) {
            errors++;
        }
    }
    amps->resetErrors += errors;
    amps->resetHeld = (errors == 0u) ? (BOOL)1 : (BOOL)0;
    return (errors == 0u) ? AUDIO_AMP_OK : AUDIO_AMP_ERR_BUS;
}

INT32 audioAmpsFailSafe(AudioAmps *amps)
{
    UINT32 slot;
    UINT32 errors = 0u;

    if (amps == nullptr) {
        return AUDIO_AMP_ERR_ARG;
    }
    if (!amps->initialized) {
        return AUDIO_AMP_ERR_ARG;
    }
    amps->failSafe = (BOOL)1;
    amps->configuredMask = 0u;
    /* Mute first, then power down; both writes are attempted for all four even if
     * one of them fails. Reset is the final, always-attempted gate. */
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        INT32 rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_DACCTRL, AUDIO_AMP_DACCTRL_MUTE);
        if (rc != AUDIO_AMP_OK) {
            errors++;
        }
        rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_PWRCTRL, AUDIO_AMP_PWRCTRL_PWDN);
        if (rc != AUDIO_AMP_OK) {
            errors++;
        }
        amps->amp[slot].muted = (BOOL)1;
        amps->amp[slot].powered = (BOOL)0;
        amps->amp[slot].configured = (BOOL)0;
    }
    DelayMs(amps, kShutdownMs);
    if (audioAmpsHoldReset(amps) != AUDIO_AMP_OK) {
        errors++;
    }
    amps->offErrors += errors;
    amps->lastError = (errors == 0u) ? AUDIO_AMP_OK : AUDIO_AMP_ERR_BUS;
    return amps->lastError;
}

INT32 audioAmpsProbe(AudioAmps *amps)
{
    UINT32 slot;
    INT32 firstError = AUDIO_AMP_OK;

    if (amps == nullptr || !amps->initialized || amps->io.resetSet == nullptr) {
        return AUDIO_AMP_ERR_ARG;
    }
    if (amps->bus.bitI2c == nullptr && amps->bus.transfer == nullptr) {
        return AUDIO_AMP_ERR_ARG;
    }
    amps->failSafe = (BOOL)0;
    amps->presentMask = 0u;
    amps->configuredMask = 0u;
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        amps->amp[slot].identified = (BOOL)0;
        amps->amp[slot].configured = (BOOL)0;
        amps->amp[slot].powered = (BOOL)0;
        amps->amp[slot].muted = (BOOL)1;
        amps->amp[slot].devid = 0u;
        amps->amp[slot].revid = 0u;
        if (amps->io.resetSet(amps->io.ctx, slot, (BOOL)0) != 0) {
            amps->resetErrors++;
            if (firstError == AUDIO_AMP_OK) {
                firstError = AUDIO_AMP_ERR_BUS;
            }
        }
    }
    DelayMs(amps, kResetLowMs);
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        if (amps->io.resetSet(amps->io.ctx, slot, (BOOL)1) != 0) {
            amps->resetErrors++;
            if (firstError == AUDIO_AMP_OK) {
                firstError = AUDIO_AMP_ERR_BUS;
            }
        }
    }
    amps->resetHeld = (BOOL)0;
    DelayMs(amps, kResetReleaseMs);

    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        UINT16 devid = 0u;
        INT32 rc = AUDIO_AMP_ERR_BUS;
        UINT32 attempt;

        for (attempt = 0u; attempt < (UINT32)kProbeAttempts; ++attempt) {
            rc = audioAmpReadDevId(amps, slot, &devid);
            if (rc == AUDIO_AMP_OK && devid != 0u && devid != 0xFFFFu) {
                break;
            }
            DelayMs(amps, kProbeIntervalMs);
        }
        if (rc != AUDIO_AMP_OK) {
            if (firstError == AUDIO_AMP_OK) {
                firstError = rc;
            }
            continue;
        }
        if (devid != AUDIO_AMP_DEVID_VALUE) {
            amps->amp[slot].lastError = AUDIO_AMP_ERR_DEVID;
            if (firstError == AUDIO_AMP_OK) {
                firstError = AUDIO_AMP_ERR_DEVID;
            }
            continue;
        }
        rc = audioAmpsVerifyDevId(amps, slot);
        if (rc != AUDIO_AMP_OK) {
            if (firstError == AUDIO_AMP_OK) {
                firstError = rc;
            }
            continue;
        }
        amps->presentMask |= (1u << slot);
    }

    if (firstError == AUDIO_AMP_OK && amps->presentMask != 0x0Fu) {
        firstError = AUDIO_AMP_ERR_DEVID;
    }
    if (firstError != AUDIO_AMP_OK) {
        amps->lastError = firstError;
        (VOID)audioAmpsFailSafe(amps);
        return firstError;
    }
    amps->lastError = AUDIO_AMP_OK;
    return AUDIO_AMP_OK;
}

UINT16 audioPresetCrc16(const UINT8 *data, UINT32 length)
{
    UINT16 crc = 0u;
    UINT32 i;

    for (i = 0u; i < length; ++i) {
        UINT32 bit;
        crc = (UINT16)(crc ^ data[i]);
        for (bit = 0u; bit < 8u; ++bit) {
            if ((crc & 1u) != 0u) {
                crc = (UINT16)((crc >> 1) ^ 0xA001u);
            } else {
                crc = (UINT16)(crc >> 1);
            }
        }
    }
    return crc;
}

INT32 audioPresetCheck(const UINT8 *data, UINT32 size, UINT32 *outDescriptors)
{
    UINT32 count;
    UINT32 crc;

    if (data == nullptr || size == 0u) {
        return AUDIO_PRESET_ERR_MISSING;
    }
    if (size > AUDIO_AMP_PRESET_MAX_BYTES) {
        return AUDIO_PRESET_ERR_TOO_BIG;
    }
    if (size < AUDIO_PRESET_HEADER_BYTES) {
        return AUDIO_PRESET_ERR_SHORT;
    }
    if ((UINT32)Le16(data + AUDIO_PRESET_SIZE_AT) != size) {
        return AUDIO_PRESET_ERR_SIZE_FIELD;
    }
    crc = (UINT32)Le16(data + AUDIO_PRESET_CRC_AT);
    if ((UINT32)audioPresetCrc16(data + AUDIO_PRESET_COUNT_AT,
                                 size - AUDIO_PRESET_COUNT_AT) != crc) {
        return AUDIO_PRESET_ERR_CRC;
    }
    count = (UINT32)Le16(data + AUDIO_PRESET_COUNT_AT);
    if (AUDIO_PRESET_HEADER_BYTES + 4u * count > size) {
        return AUDIO_PRESET_ERR_INDEX;
    }
    if (outDescriptors != nullptr) {
        *outDescriptors = count;
    }
    return AUDIO_PRESET_OK;
}

namespace {

INT32 FindBlockList(const UINT8 *block, UINT32 room, UINT16 wantedType, UINT32 unitBytes,
                    const UINT8 **outList, UINT32 *outCount)
{
    const UINT32 lists = (UINT32)Le16(block + AUDIO_PRESET_BLOCK_LISTS_AT);
    UINT32 i;

    *outList = nullptr;
    *outCount = 0u;
    if (AUDIO_PRESET_BLOCK_HEAD + 4u * lists > room) {
        return AUDIO_PRESET_ERR_BAD_LIST;
    }
    for (i = 0u; i < lists; ++i) {
        const UINT8 *entry = block + AUDIO_PRESET_BLOCK_HEAD + 4u * i;
        const UINT16 type = Le16(entry + 2u);
        UINT32 at;
        UINT32 count;

        if (type != wantedType) {
            continue;
        }
        at = AUDIO_PRESET_BLOCK_HEAD + (UINT32)Le16(entry);
        if (at + 2u > room) {
            return AUDIO_PRESET_ERR_BAD_LIST;
        }
        count = (UINT32)Le16(block + at);
        if (at + 2u + count * unitBytes > room) {
            return AUDIO_PRESET_ERR_BAD_LIST;
        }
        *outList = block + at + 2u;
        *outCount = count;
        return AUDIO_PRESET_OK;
    }
    return AUDIO_PRESET_OK; /* absent list means empty */
}

} /* namespace */

INT32 audioPresetFind(const UINT8 *data, UINT32 size, UINT8 address, UINT16 devid,
                      AudioPresetBlock *out)
{
    UINT32 descriptors = 0u;
    UINT32 i;
    const UINT8 *block = nullptr;
    UINT32 room;
    INT32 rc;
    UINT32 listCount = 0u;
    const UINT8 *list = nullptr;

    if (out == nullptr) {
        return AUDIO_PRESET_ERR_ARG;
    }
    rc = audioPresetCheck(data, size, &descriptors);
    if (rc != AUDIO_PRESET_OK) {
        return rc;
    }
    UINT8 *zero = (UINT8 *)out;
    UINTN z;
    for (z = 0u; z < sizeof(*out); ++z) {
        zero[z] = 0u;
    }
    for (i = 0u; i < descriptors && block == nullptr; ++i) {
        const UINT8 *entry = data + AUDIO_PRESET_HEADER_BYTES + 4u * i;
        const UINT32 at = (UINT32)Le16(entry);
        const UINT16 type = Le16(entry + 2u);

        if (type != AUDIO_PRESET_DESC_BLOCK || at + AUDIO_PRESET_BLOCK_HEAD > size) {
            continue;
        }
        if ((UINT32)Le16(data + at + AUDIO_PRESET_BLOCK_ADDRESS_AT) == (UINT32)address) {
            block = data + at;
        }
    }
    if (block == nullptr) {
        return AUDIO_PRESET_ERR_NO_BLOCK;
    }
    room = (UINT32)(data + size - block);
    out->version = Le16(block + AUDIO_PRESET_BLOCK_VERSION_AT);
    out->type = Le16(block + AUDIO_PRESET_BLOCK_TYPE_AT);
    if ((out->version & 0x8000u) == 0u) {
        return AUDIO_PRESET_ERR_BAD_BLOCK;
    }
    if ((UINT32)(out->type >> 8) != (UINT32)(devid >> 8)) {
        return AUDIO_PRESET_ERR_WRONG_DEVICE;
    }
    rc = FindBlockList(block, room, AUDIO_PRESET_LIST_SPEAKER, 2u, &list, &listCount);
    if (rc != AUDIO_PRESET_OK) {
        return rc;
    }
    if (list != nullptr && listCount > 1u) {
        out->tcoef = Le16(list + 2u);
    }
    rc = FindBlockList(block, room, AUDIO_PRESET_LIST_COMMON, 4u,
                       &out->common, &out->commonCount);
    if (rc != AUDIO_PRESET_OK) {
        return rc;
    }
    rc = FindBlockList(block, room, AUDIO_PRESET_LIST_SCENES, 6u,
                       &out->scenes, &out->sceneCount);
    if (rc != AUDIO_PRESET_OK) {
        return rc;
    }
    return AUDIO_PRESET_OK;
}

INT32 audioAmpsLoadPreset(AudioAmps *amps, const UINT8 *data, UINT32 size)
{
    UINT32 slot;
    UINT32 descriptors = 0u;
    INT32 verdict;
    INT32 rc = AUDIO_AMP_OK;

    if (amps == nullptr || !amps->initialized) {
        return AUDIO_AMP_ERR_ARG;
    }
    amps->presetBytes = size;
    verdict = audioPresetCheck(data, size, &descriptors);
    if (verdict != AUDIO_PRESET_OK) {
        amps->presetVerdict = (UINT8)verdict;
        if (verdict == AUDIO_PRESET_ERR_MISSING) {
            amps->lastError = AUDIO_AMP_ERR_PRESET_MISSING;
        } else if (verdict == AUDIO_PRESET_ERR_TOO_BIG) {
            amps->lastError = AUDIO_AMP_ERR_PRESET_SIZE;
        } else if (verdict == AUDIO_PRESET_ERR_CRC) {
            amps->lastError = AUDIO_AMP_ERR_PRESET_CRC;
        } else {
            amps->lastError = AUDIO_AMP_ERR_PRESET_FORMAT;
        }
        {
            const INT32 error = amps->lastError;
            (VOID)audioAmpsFailSafe(amps);
            return error;
        }
    }
    amps->presetVerdict = (UINT8)verdict;

    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        AudioPresetBlock block;
        UINT32 i;

        if (!amps->amp[slot].identified) {
            rc = AUDIO_AMP_ERR_STATE;
            goto fail;
        }
        rc = audioPresetFind(data, size, kAudioHwAmps[slot].address,
                             AUDIO_AMP_DEVID_VALUE, &block);
        if (rc != AUDIO_PRESET_OK) {
            rc = (rc == AUDIO_PRESET_ERR_NO_BLOCK) ? AUDIO_AMP_ERR_PRESET_BLOCK
                                                   : AUDIO_AMP_ERR_PRESET_DEVICE;
            goto fail;
        }
        rc = AmpSoftReset(amps, slot);
        if (rc != AUDIO_AMP_OK) {
            goto fail;
        }
        rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_SPKCOEF,
                              (UINT16)((UINT32)block.tcoef << 1));
        if (rc != AUDIO_AMP_OK) {
            goto fail;
        }
        for (i = 0u; i < block.commonCount; ++i) {
            const UINT8 *u = block.common + i * 4u;
            rc = ApplyUnit(amps, slot, Le16(u), Le16(u + 2u));
            if (rc != AUDIO_AMP_OK) {
                goto fail;
            }
        }
        for (i = 0u; i < block.sceneCount; ++i) {
            const UINT8 *s = block.scenes + i * 6u;
            if ((Le16(s) & AUDIO_PRESET_SCENE_MUSIC) != 0u) {
                rc = ApplyUnit(amps, slot, Le16(s + 2u), Le16(s + 4u));
                if (rc != AUDIO_AMP_OK) {
                    goto fail;
                }
            }
        }
        rc = AmpShutdown(amps, slot);
        if (rc != AUDIO_AMP_OK) {
            goto fail;
        }
        amps->amp[slot].configured = (BOOL)1;
        amps->amp[slot].muted = (BOOL)1;
        amps->amp[slot].powered = (BOOL)0;
        amps->configuredMask |= (1u << slot);
    }

    if (audioAmpsHoldReset(amps) != AUDIO_AMP_OK) {
        amps->lastError = AUDIO_AMP_ERR_BUS;
        return AUDIO_AMP_ERR_BUS;
    }
    amps->lastError = AUDIO_AMP_OK;
    return AUDIO_AMP_OK;

fail:
    amps->amp[slot].lastError = rc;
    amps->lastError = rc;
    (VOID)audioAmpsFailSafe(amps);
    return rc;
}

INT32 audioAmpsStart(AudioAmps *amps, UINT32 gain, UINT32 bitClockHz)
{
    UINT32 slot;
    UINT32 g;

    if (amps == nullptr || !amps->initialized) {
        return AUDIO_AMP_ERR_ARG;
    }
    if (bitClockHz != AUDIO_TDM_BIT_CLOCK_HZ) {
        return AUDIO_AMP_ERR_ARG;
    }
    if (amps->configuredMask != 0x0Fu) {
        return AUDIO_AMP_ERR_STATE;
    }
    if ((amps->bus.bitI2c == nullptr && amps->bus.transfer == nullptr) ||
        amps->io.resetSet == nullptr) {
        return AUDIO_AMP_ERR_STATE;
    }
    g = (gain > AUDIO_AMP_GAIN_MAX) ? AUDIO_AMP_GAIN_MAX : gain;
    amps->failSafe = (BOOL)0;

    /* Release the group from the reset hold left by configuration. */
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        if (amps->io.resetSet(amps->io.ctx, slot, (BOOL)0) != 0) {
            amps->resetErrors++;
        }
    }
    DelayMs(amps, kResetLowMs);
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        if (amps->io.resetSet(amps->io.ctx, slot, (BOOL)1) != 0) {
            amps->resetErrors++;
        }
    }
    amps->resetHeld = (BOOL)0;
    DelayMs(amps, kResetReleaseMs);

    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        UINT16 i2s = 0u;
        UINT16 ts = 0u;
        INT32 rc;

        rc = audioAmpReadReg(amps, slot, AUDIO_AMP_REG_I2SCTRL, &i2s);
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_I2SCTRL,
                                  (UINT16)((i2s & (UINT16)~(AUDIO_AMP_I2SCTRL_SR_MASK | AUDIO_AMP_I2SCTRL_DOE)) |
                                           (UINT16)(AUDIO_AMP_SR_48K << AUDIO_AMP_I2SCTRL_SR_SHIFT) |
                                           AUDIO_AMP_I2SCTRL_DOE));
        }
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_OTPACC, AUDIO_AMP_OTPACC_KEY);
        }
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_PLLCTRL1, AUDIO_AMP_PLL1_6M144);
        }
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_PLLCTRL2, AUDIO_AMP_PLL2_6M144);
        }
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_PLLCTRL3, AUDIO_AMP_PLL3_6M144);
        }
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_OTPACC, 0u);
        }
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_SYSCTRL, AUDIO_AMP_SYSCTRL_ON);
        }
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_PWRCTRL, 0u);
        }
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_VOLCTRL,
                                  (UINT16)((g << 8) | AUDIO_AMP_GAIN_FRAC_BITS));
        }
        DelayMs(amps, 10u);
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpReadReg(amps, slot, AUDIO_AMP_REG_TSCTRL, &ts);
        }
        if (rc == AUDIO_AMP_OK) {
            rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_TSCTRL,
                                  (UINT16)(ts | AUDIO_AMP_TSCTRL_TSEN));
        }
        if (rc != AUDIO_AMP_OK) {
            amps->lastError = rc;
            (VOID)audioAmpsFailSafe(amps);
            return rc;
        }
        amps->amp[slot].powered = (BOOL)1;
        amps->amp[slot].muted = (BOOL)1; /* always start muted; unmute is explicit */
    }
    amps->lastError = AUDIO_AMP_OK;
    return AUDIO_AMP_OK;
}

INT32 audioAmpsMute(AudioAmps *amps, BOOL mute)
{
    UINT32 slot;
    INT32 first = AUDIO_AMP_OK;

    if (amps == nullptr || !amps->initialized) {
        return AUDIO_AMP_ERR_ARG;
    }
    if (mute == (BOOL)0) {
        for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
            if (!amps->amp[slot].powered) {
                return AUDIO_AMP_ERR_STATE;
            }
        }
    }
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        INT32 rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_DACCTRL,
                                    mute ? AUDIO_AMP_DACCTRL_MUTE
                                         : AUDIO_AMP_DACCTRL_UNMUTE);
        if (rc != AUDIO_AMP_OK) {
            if (first == AUDIO_AMP_OK) {
                first = rc;
            }
        } else {
            amps->amp[slot].muted = mute;
        }
    }
    if (first != AUDIO_AMP_OK) {
        amps->lastError = first;
        (VOID)audioAmpsFailSafe(amps);
    }
    return first;
}

INT32 audioAmpsGain(AudioAmps *amps, UINT32 gain)
{
    UINT32 slot;
    UINT32 g;

    if (amps == nullptr || !amps->initialized) {
        return AUDIO_AMP_ERR_ARG;
    }
    if (amps->configuredMask != 0x0Fu) {
        return AUDIO_AMP_ERR_STATE;
    }
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        if (!amps->amp[slot].powered) {
            return AUDIO_AMP_ERR_STATE;
        }
    }
    g = (gain > AUDIO_AMP_GAIN_MAX) ? AUDIO_AMP_GAIN_MAX : gain;
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        INT32 rc = audioAmpWriteReg(amps, slot, AUDIO_AMP_REG_VOLCTRL,
                                    (UINT16)((g << 8) | AUDIO_AMP_GAIN_FRAC_BITS));
        if (rc != AUDIO_AMP_OK) {
            amps->lastError = rc;
            (VOID)audioAmpsFailSafe(amps);
            return rc;
        }
    }
    return AUDIO_AMP_OK;
}

INT32 audioAmpsReadStatus(AudioAmps *amps)
{
    UINT32 slot;
    INT32 first = AUDIO_AMP_OK;

    if (amps == nullptr || !amps->initialized) {
        return AUDIO_AMP_ERR_ARG;
    }
    for (slot = 0u; slot < AUDIO_AMP_COUNT; ++slot) {
        UINT16 status = 0u;
        INT32 rc;
        if (!amps->amp[slot].identified) {
            continue;
        }
        rc = audioAmpReadReg(amps, slot, AUDIO_AMP_REG_STATUS, &status);
        if (rc == AUDIO_AMP_OK) {
            amps->amp[slot].status = status;
        } else if (first == AUDIO_AMP_OK) {
            first = rc;
        }
    }
    return first;
}

const CHAR8 *audioAmpErrorName(INT32 error)
{
    switch (error) {
    case AUDIO_AMP_OK: return "ok";
    case AUDIO_AMP_ERR_ARG: return "bad argument";
    case AUDIO_AMP_ERR_BUS: return "bus error";
    case AUDIO_AMP_ERR_DEVID: return "wrong device id";
    case AUDIO_AMP_ERR_STATE: return "bad state";
    case AUDIO_AMP_ERR_TIMEOUT: return "timeout";
    case AUDIO_AMP_ERR_PRESET_MISSING: return "preset missing";
    case AUDIO_AMP_ERR_PRESET_SIZE: return "preset too large";
    case AUDIO_AMP_ERR_PRESET_FORMAT: return "preset malformed";
    case AUDIO_AMP_ERR_PRESET_CRC: return "preset CRC mismatch";
    case AUDIO_AMP_ERR_PRESET_DEVICE: return "preset for another device";
    case AUDIO_AMP_ERR_PRESET_BLOCK: return "preset block missing";
    default: return "unknown";
    }
}

const CHAR8 *audioPresetErrorName(INT32 verdict)
{
    switch (verdict) {
    case AUDIO_PRESET_OK: return "ok";
    case AUDIO_PRESET_ERR_ARG: return "bad argument";
    case AUDIO_PRESET_ERR_MISSING: return "missing";
    case AUDIO_PRESET_ERR_TOO_BIG: return "too large";
    case AUDIO_PRESET_ERR_SHORT: return "shorter than header";
    case AUDIO_PRESET_ERR_SIZE_FIELD: return "size field mismatch";
    case AUDIO_PRESET_ERR_CRC: return "CRC mismatch";
    case AUDIO_PRESET_ERR_INDEX: return "descriptors past end";
    case AUDIO_PRESET_ERR_NO_BLOCK: return "no block for address";
    case AUDIO_PRESET_ERR_BAD_BLOCK: return "block not valid";
    case AUDIO_PRESET_ERR_WRONG_DEVICE: return "wrong device type";
    case AUDIO_PRESET_ERR_BAD_LIST: return "list past end";
    default: return "unknown";
    }
}
