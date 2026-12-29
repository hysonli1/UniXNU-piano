/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Ktz8866.h — portable dual-KTZ8866 backlight controller logic for piano.
 *
 * Two Kinetic KTZ8866 ICs at 7-bit address 0x11, driven with the same brightness:
 *   primary   IC #0 on qupv3_hub_i2c3 @ 0x0098C000 (PIANO_BOARD_BUS_HUB_I2C3_BASE)
 *   secondary IC #1 on qupv3_se8_i2c  @ 0x00880000 (PIANO_BOARD_BUS_SE8_I2C_BASE)
 * Board wiring is read straight from Board/PianoBusMap.h + Board/PianoPinMap.h. The
 * hardware enable GPIO (PIANO_BOARD_PIN_BL_HWEN_GPIO = 2) is a read-only fact and is
 * never touched here; the panel strap (PIANO_BOARD_PIN_LCD_ID_GPIO = 100) is read-only
 * through the injected ops->readGpio100.
 *
 * Register facts (KTZ8866 datasheet; same table as the reference PianoBacklight driver):
 *   0x01 device ID ((id & 0xF8) == 0x20)
 *   0x02 BL_CFG1 (bit 3 BLED_MAP: 1 = linear, 0 = exponential)
 *   0x04 BL_BRT_LSB (code bits 2:0), 0x05 BL_BRT_MSB (code bits 10:3; takes effect)
 *   0x08 BL_EN (bit 7 SOFTWARE_RESET, bit 6 BL_EN, bits 5:0 the six current sinks)
 *   0x09..0x0E LCD bias (read-only here), 0x0F FLAG (latched faults, cleared by reading)
 *   0x10..0x15 options / PWM input / ramps / full-scale current (read-only here)
 *
 * Hard safety contract:
 *   - safeWrite() accepts ONLY 0x04, 0x05 and 0x08. Any other register (including the
 *     LCD bias 0x09..0x0E) is refused before the bus callback is invoked.
 *   - BL_EN: bit 7 is always 0, bits 5:0 are written back verbatim from that IC's own
 *     surveyed BL_EN, only bit 6 is set or cleared (enableValue).
 *   - Survey reads the 18 side-effect-free registers; FLAG (0x0F) is read only when
 *     readFlags is TRUE because reading it clears the latched faults.
 *   - Both ICs must pass survey (all required reads acknowledged + valid device ID);
 *     otherwise takeover is refused and the controller stays strictly read-only.
 *   - Ordering: primary IC #0 first, then secondary IC #1; 0x04 LSB before 0x05 MSB;
 *     power-on writes the code before setting BL_EN bit 6; power-off clears bit 6.
 *   - 8 consecutive failed write attempts latch writes disabled (fault isolation).
 *
 * Freestanding C++20: types.h / Board / Contracts headers only, zero heap, zero float,
 * zero static constructors (no default member initialisers; state is zero-initialised).
 */
#pragma once
#ifndef PIANO_BACKLIGHT_KTZ8866_H
#define PIANO_BACKLIGHT_KTZ8866_H

#include "types.h"
#include "BacklightDriver.h"
#include "Board/PianoBusMap.h"
#include "Board/PianoPinMap.h"
#include "Contracts/CrossDriverContract.h"

namespace pianobacklight {

/* ---- board wiring (single source of truth: Board/PianoBusMap.h + PianoPinMap.h) ---- */
constexpr UINT8  kAddress          = PIANO_BOARD_I2C_ADDR_KTZ8866;          /* 0x11 */
constexpr UINT64 kPrimaryBusBase   = PIANO_BOARD_BUS_HUB_I2C3_BASE;         /* 0x0098C000 */
constexpr UINT64 kSecondaryBusBase = PIANO_BOARD_BUS_SE8_I2C_BASE;          /* 0x00880000 */
constexpr UINT32 kHwenGpio         = PIANO_BOARD_PIN_BL_HWEN_GPIO;          /* 2, read-only */
constexpr UINT32 kPanelIdGpio      = PIANO_BOARD_PIN_LCD_ID_GPIO;           /* 100, read-only */
constexpr UINT32 kIcs              = 2u;

enum : UINT8 {
    kRegId      = 0x01, kRegCfg1 = 0x02, kRegCfg2 = 0x03,
    kRegBrtLsb  = 0x04, kRegBrtMsb = 0x05,
    kRegEn      = 0x08,
    kRegLcd1    = 0x09, kRegLcd2 = 0x0A, kRegLcd3 = 0x0B,
    kRegBoost   = 0x0C, kRegOutp = 0x0D, kRegOutn = 0x0E,
    kRegFlag    = 0x0F,
    kRegOpt1    = 0x10, kRegOpt2 = 0x11,
    kRegPwmLsb  = 0x12, kRegPwmMsb = 0x13,
    kRegRamp    = 0x14, kRegIfs = 0x15,
    kRegCount   = 0x16
};

constexpr UINT8  kEnSoftReset  = 0x80u;
constexpr UINT8  kEnBacklight  = 0x40u;
constexpr UINT8  kEnSinks      = 0x3Fu;
constexpr UINT8  kCfg1LinearMap = 0x08u;
constexpr UINT16 kFullScale    = 2047u;
constexpr UINT16 kDefaultFloor = 32u;
constexpr UINT32 kErrorLimit   = 8u;

/* The 18 side-effect-free survey registers; FLAG (0x0F) is read only with readFlags. */
constexpr UINT8 kSurveyRegs[18] = {
    kRegId, kRegCfg1, kRegCfg2, kRegBrtLsb, kRegBrtMsb,
    kRegEn, kRegLcd1, kRegLcd2, kRegLcd3, kRegBoost, kRegOutp, kRegOutn,
    kRegOpt1, kRegOpt2, kRegPwmLsb, kRegPwmMsb, kRegRamp, kRegIfs,
};
constexpr UINT32 kSurveyCount = 18u;

/* DISPLAY-003 full-range constants (AndroidBrightness.h pa_full_*): the calibrated SDR
 * code interval is stretched onto the full 11-bit endpoint. */
constexpr UINT16 kSdrMinCode = 178u;
constexpr UINT16 kSdrMaxCode = 1952u;
constexpr UINT16 kHbmMaxCode = 2047u;

/* ---- pure helpers ------------------------------------------------------------------ */

inline BOOL idIsKtz8866(UINT8 id)
{
    return ((id & 0xF8u) == 0x20u) ? TRUE : FALSE;
}

inline UINT16 codeOf(UINT8 lsb, UINT8 msb)
{
    return (UINT16)(((UINT16)msb << 3) | (UINT16)(lsb & 0x07u));
}

inline UINT32 percentOf(UINT16 code)
{
    return ((UINT32)code * 100u + (UINT32)(kFullScale / 2u)) / (UINT32)kFullScale;
}

/* The ONLY registers a write may name. LCD bias (0x09..0x0E), config, FLAG, options,
 * PWM input, ramps and current are read-only for this driver. */
inline BOOL isWritableRegister(UINT8 reg)
{
    return (reg == kRegBrtLsb || reg == kRegBrtMsb || reg == kRegEn) ? TRUE : FALSE;
}

/* BL_EN value: bit 7 (software reset) always 0, bits 5:0 (current sinks) verbatim from
 * `found`, only bit 6 (backlight enable) set or cleared. */
inline UINT8 enableValue(UINT8 found, BOOL on)
{
    return (UINT8)((found & kEnSinks) | ((on != FALSE) ? kEnBacklight : 0u));
}

/* 0..100 % -> 11-bit code. Both BL_CFG1 maps use the code-range fraction: under the
 * linear map that is a fraction of sink current; under the exponential map the code is
 * already perceptual, so the same fraction is the perceived level. 100 % is 2047 for
 * both maps (DISPLAY-003 full-range reachability); a lit request never goes below floor. */
inline UINT16 codeForPercent(UINT32 percent, UINT16 floor, BOOL exponential)
{
    const UINT32 p = (percent > 100u) ? 100u : percent;
    UINT32 code;
    (VOID)exponential; /* both maps reach kFullScale at 100 %; see the comment above */
    code = (p * (UINT32)kFullScale + 50u) / 100u;
    if (code > (UINT32)kFullScale) {
        code = (UINT32)kFullScale;
    }
    if (floor >= kFullScale) {
        return kFullScale;
    }
    if (code < (UINT32)floor) {
        code = (UINT32)floor;
    }
    return (UINT16)code;
}

/* AndroidBrightness.h pa_full_code endpoint mapping (pure integer, no table):
 * SDR code 178..1952 -> full-range code 178..2047, 1952 -> 2047 exactly. */
inline UINT16 fullRangeCode(UINT16 sdrCode)
{
    if (sdrCode <= kSdrMinCode) {
        return kSdrMinCode;
    }
    if (sdrCode >= kSdrMaxCode) {
        return kHbmMaxCode;
    }
    {
        const UINT32 sdrSpan = (UINT32)(kSdrMaxCode - kSdrMinCode);
        const UINT32 fullSpan = (UINT32)(kHbmMaxCode - kSdrMinCode);
        return (UINT16)(kSdrMinCode +
                        ((UINT32)(sdrCode - kSdrMinCode) * fullSpan + sdrSpan / 2u) / sdrSpan);
    }
}

/* ---- controller state ---------------------------------------------------------------- */

struct Config {
    UINT16 floor;       /* 1..2047 */
    UINT32 bootPercent; /* 0..100; 0 preserves the level found at boot */
    BOOL   readFlags;   /* read FLAG (0x0F) during survey; reading clears latched faults */
    UINT32 errorLimit;  /* consecutive failed write attempts before writes latch off */
};

struct IcState {
    BOOL   answered;    /* every required survey read was acknowledged */
    BOOL   idValid;     /* device ID read and (id & 0xF8) == 0x20 */
    UINT8  reg[kRegCount];
    BOOL   have[kRegCount];
    BOOL   lit;         /* BL_EN bit 6 as last read or written */
    UINT16 code;        /* 11-bit code as last read or written */
    BOOL   enableKnown;
    BOOL   codeKnown;
    UINT16 foundCode;
    BOOL   foundLit;
};

class Controller {
public:
    /* Zero all state. No bus access. */
    VOID reset()
    {
        UINT8 *bytes = reinterpret_cast<UINT8 *>(this);
        for (UINTN i = 0u; i < sizeof(Controller); ++i) {
            bytes[i] = 0u;
        }
    }

    VOID configure(const BacklightBusOps *ops, const Config &config)
    {
        reset();
        ops_ = ops;
        cfg_ = config;
        if (cfg_.floor < 1u) {
            cfg_.floor = 1u;
        }
        if (cfg_.floor > kFullScale) {
            cfg_.floor = kFullScale;
        }
        if (cfg_.bootPercent > 100u) {
            cfg_.bootPercent = 100u;
        }
        if (cfg_.errorLimit == 0u) {
            cfg_.errorLimit = kErrorLimit;
        }
        panel_ = PIANO_PANEL_UNKNOWN;
    }

    /* Stage 1/2/3: read-only survey of both ICs (+ GPIO100 panel strap). No writes.
     * Returns TRUE when both ICs answered as KTZ8866s and takeover is allowed. */
    BOOL survey()
    {
        BOOL bothOk = TRUE;
        if (ops_ == 0 || ops_->readReg == 0) {
            surveyed_ = TRUE;
            takeover_ = FALSE;
            return FALSE;
        }
        for (UINT32 i = 0u; i < kIcs; ++i) {
            IcState &s = ic_[i];
            for (UINT32 r = 0u; r < (UINT32)kRegCount; ++r) {
                s.reg[r] = 0u;
                s.have[r] = FALSE;
            }
            s.answered = TRUE;
            s.idValid = FALSE;
            s.lit = FALSE;
            s.code = 0u;
            s.enableKnown = FALSE;
            s.codeKnown = FALSE;
            s.foundCode = 0u;
            s.foundLit = FALSE;
            for (UINT32 n = 0u; n < kSurveyCount; ++n) {
                const UINT8 reg = kSurveyRegs[n];
                UINT8 value = 0u;
                const BOOL ok = readRegister(i, reg, &value);
                s.reg[reg] = value;
                s.have[reg] = ok;
                if (ok == FALSE) {
                    s.answered = FALSE;
                }
            }
            if (cfg_.readFlags != FALSE) {
                UINT8 value = 0u;
                const BOOL ok = readRegister(i, kRegFlag, &value);
                s.reg[kRegFlag] = value;
                s.have[kRegFlag] = ok;
                if (ok == FALSE) {
                    s.answered = FALSE;
                }
            }
            s.idValid = ((s.have[kRegId] != FALSE) &&
                         (idIsKtz8866(s.reg[kRegId]) != FALSE)) ? TRUE : FALSE;
            s.codeKnown = ((s.have[kRegBrtLsb] != FALSE) &&
                           (s.have[kRegBrtMsb] != FALSE)) ? TRUE : FALSE;
            if (s.codeKnown != FALSE) {
                s.code = codeOf(s.reg[kRegBrtLsb], s.reg[kRegBrtMsb]);
            }
            s.enableKnown = s.have[kRegEn];
            if (s.enableKnown != FALSE) {
                s.lit = ((s.reg[kRegEn] & kEnBacklight) != 0u) ? TRUE : FALSE;
            }
            s.foundCode = s.code;
            s.foundLit = s.lit;
            if (s.answered == FALSE || s.idValid == FALSE) {
                bothOk = FALSE;
            }
        }
        panel_ = PIANO_PANEL_UNKNOWN;
        if (ops_->readGpio100 != 0) {
            panel_ = pianoPanelFromGpio100(ops_->readGpio100(ops_->ctx));
        }
        finish();
        surveyed_ = TRUE;
        takeover_ = bothOk;
        exponential_ = FALSE;
        code_ = (ic_[0].codeKnown != FALSE) ? ic_[0].code : 0u;
        lit_ = ((ic_[0].foundLit != FALSE) && (ic_[1].foundLit != FALSE)) ? TRUE : FALSE;
        if (bothOk != FALSE) {
            exponential_ = ((ic_[0].reg[kRegCfg1] & kCfg1LinearMap) == 0u) ? TRUE : FALSE;
        }
        return bothOk;
    }

    /* Stage 2: takeover check only. No writes; the found code/lit were cached by survey. */
    BOOL start() const
    {
        return ((surveyed_ != FALSE) && (takeover_ != FALSE)) ? TRUE : FALSE;
    }

    /* Stage 3: takeover + optional initial boot level (piano-backlight-boot).
     * bootPercent == 0 preserves the found code and lit state with zero writes. */
    BOOL activate()
    {
        if (start() == FALSE) {
            return FALSE;
        }
        if (cfg_.bootPercent == 0u) {
            return TRUE;
        }
        {
            const BOOL ok = applyLit(levelCode(cfg_.bootPercent));
            finish();
            return ok;
        }
    }

    BOOL takeoverReady() const { return takeover_; }
    BOOL faulted() const { return faulted_; }
    BOOL exponential() const { return exponential_; }
    UINT16 code() const { return code_; }
    BOOL isLit() const { return lit_; }
    PianoPanelVariant panel() const { return panel_; }
    UINT16 floor() const { return cfg_.floor; }
    UINT32 readCount() const { return reads_; }
    UINT32 writeCount() const { return writes_; }
    UINT32 failedWriteCount() const { return writeFailures_; }
    const IcState &ic(UINT32 index) const { return ic_[(index < kIcs) ? index : 0u]; }

    /* Runtime brightness: 0..100 %, floor-clamped, panel ends lit. */
    BOOL setPercent(UINT32 percent)
    {
        BOOL ok;
        if (takeover_ == FALSE || faulted_ != FALSE) {
            return FALSE;
        }
        ok = applyLit(levelCode(percent));
        finish();
        return ok;
    }

    /* Runtime brightness: 11-bit code, floor-clamped, panel ends lit. */
    BOOL setCode(UINT16 code)
    {
        BOOL ok;
        if (takeover_ == FALSE || faulted_ != FALSE) {
            return FALSE;
        }
        ok = applyLit(clampCode(code));
        finish();
        return ok;
    }

    /* Runtime power. On: code first, then BL_EN bit 6 on both ICs. Off: BL_EN bit 6
     * cleared on both ICs, bits 5:0 preserved, the code stays. */
    BOOL setPower(BOOL on)
    {
        BOOL ok;
        if (takeover_ == FALSE || faulted_ != FALSE) {
            return FALSE;
        }
        if (on != FALSE) {
            ok = (lit_ != FALSE) ? TRUE : applyLit(code_);
        } else {
            ok = (lit_ == FALSE) ? TRUE : powerOff();
        }
        finish();
        return ok;
    }

    /* The ONLY path to the write callback. Refuses any register outside the three-register
     * whitelist, any BL_EN with bit 7 set or bits 5:0 changed, and any write before
     * takeover or after the fault latch — all before touching the bus ops. */
    BOOL safeWrite(UINT32 ic, UINT8 reg, UINT8 value)
    {
        BOOL ok;
        if (ic >= kIcs || ops_ == 0 || ops_->writeReg == 0) {
            return FALSE;
        }
        if (isWritableRegister(reg) == FALSE) {
            return FALSE;
        }
        if (takeover_ == FALSE || faulted_ != FALSE) {
            return FALSE;
        }
        if (reg == kRegEn) {
            if ((value & kEnSoftReset) != 0u) {
                return FALSE;
            }
            if (ic_[ic].have[kRegEn] != FALSE &&
                ((value & kEnSinks) != (ic_[ic].reg[kRegEn] & kEnSinks))) {
                return FALSE;
            }
        }
        ++writes_;
        ok = ops_->writeReg(ops_->ctx, ic, reg, value);
        if (ok != FALSE) {
            writeFailures_ = 0u;
            ic_[ic].reg[reg] = value;
            if (reg == kRegEn) {
                ic_[ic].lit = ((value & kEnBacklight) != 0u) ? TRUE : FALSE;
                ic_[ic].enableKnown = TRUE;
            }
        } else {
            if (writeFailures_ < 0xFFFFFFFFu) {
                ++writeFailures_;
            }
            if (writeFailures_ >= cfg_.errorLimit) {
                faulted_ = TRUE;
            }
        }
        return ok;
    }

private:
    BOOL readRegister(UINT32 ic, UINT8 reg, UINT8 *outVal)
    {
        if (ops_ == 0 || ops_->readReg == 0 || ic >= kIcs || outVal == 0) {
            return FALSE;
        }
        ++reads_;
        return ops_->readReg(ops_->ctx, ic, reg, outVal);
    }

    VOID finish()
    {
        if (ops_ != 0 && ops_->done != 0) {
            ops_->done(ops_->ctx);
        }
    }

    UINT16 clampCode(UINT16 code) const
    {
        if (code > kFullScale) {
            return kFullScale;
        }
        if (code < cfg_.floor) {
            return cfg_.floor;
        }
        return code;
    }

    UINT16 levelCode(UINT32 percent) const
    {
        return codeForPercent(percent, cfg_.floor, exponential_);
    }

    BOOL writeCode(UINT32 ic, UINT16 code)
    {
        const UINT16 clamped = clampCode(code);
        const UINT8 lsb = (UINT8)(clamped & 0x07u);
        const UINT8 msb = (UINT8)(clamped >> 3);
        if (safeWrite(ic, kRegBrtLsb, lsb) == FALSE) {
            return FALSE;
        }
        if (safeWrite(ic, kRegBrtMsb, msb) == FALSE) {
            return FALSE;
        }
        ic_[ic].code = clamped;
        ic_[ic].codeKnown = TRUE;
        return TRUE;
    }

    BOOL writeEnable(UINT32 ic, BOOL on)
    {
        const UINT8 found = ic_[ic].reg[kRegEn];
        const UINT8 value = enableValue(found, on);
        if (value == found) {
            ic_[ic].lit = (on != FALSE) ? TRUE : FALSE;
            ic_[ic].enableKnown = TRUE;
            return TRUE;
        }
        if (safeWrite(ic, kRegEn, value) == FALSE) {
            return FALSE;
        }
        return TRUE;
    }

    /* Code first to both ICs (primary #0, then secondary #1), then — only when the panel
     * was dark — BL_EN bit 6 on both ICs. */
    BOOL applyLit(UINT16 code)
    {
        const UINT16 clamped = clampCode(code);
        const BOOL wasLit = lit_;
        if (takeover_ == FALSE || faulted_ != FALSE) {
            return FALSE;
        }
        if (writeCode(0u, clamped) == FALSE) {
            return FALSE;
        }
        if (writeCode(1u, clamped) == FALSE) {
            return FALSE;
        }
        code_ = clamped;
        if (wasLit == FALSE) {
            if (writeEnable(0u, TRUE) == FALSE) {
                return FALSE;
            }
            if (writeEnable(1u, TRUE) == FALSE) {
                return FALSE;
            }
        }
        lit_ = TRUE;
        return TRUE;
    }

    BOOL powerOff()
    {
        if (writeEnable(0u, FALSE) == FALSE) {
            return FALSE;
        }
        if (writeEnable(1u, FALSE) == FALSE) {
            return FALSE;
        }
        lit_ = FALSE;
        return TRUE;
    }

    const BacklightBusOps *ops_;
    Config cfg_;
    IcState ic_[kIcs];
    UINT16 code_;
    BOOL lit_;
    BOOL surveyed_;
    BOOL takeover_;
    BOOL faulted_;
    BOOL exponential_;
    PianoPanelVariant panel_;
    UINT32 writeFailures_;
    UINT32 reads_;
    UINT32 writes_;
};

} /* namespace pianobacklight */

#endif /* PIANO_BACKLIGHT_KTZ8866_H */
