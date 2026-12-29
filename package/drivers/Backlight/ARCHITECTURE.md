# package/drivers/Backlight (L3)

Dual-KTZ8866 display backlight driver for piano (Xiaomi Pad 8 Pro, SM8750 "sun").
`BacklightDriver.cpp` exports the C ABI; `Ktz8866.h` is the portable, header-only
controller logic (freestanding C++20, zero heap, zero float, zero static constructors).

## Board wiring (single source of truth: `Board/PianoBusMap.h`, `Board/PianoPinMap.h`)

| Fact | Constant | Value |
| --- | --- | --- |
| 7-bit I2C address (both ICs) | `PIANO_BOARD_I2C_ADDR_KTZ8866` | `0x11` |
| Primary IC #0 bus | `PIANO_BOARD_BUS_HUB_I2C3_BASE` | `0x0098C000` (qupv3_hub_i2c3, hub SE3) |
| Secondary IC #1 bus | `PIANO_BOARD_BUS_SE8_I2C_BASE` | `0x00880000` (qupv3_se8_i2c, QUP2 SE8) |
| Hardware enable | `PIANO_BOARD_PIN_BL_HWEN_GPIO` | GPIO 2 — read-only fact, **never written** |
| Panel strap | `PIANO_BOARD_PIN_LCD_ID_GPIO` | GPIO 100 — read-only via `readGpio100` |

`Ktz8866.h` reuses those constants directly (`kAddress`, `kPrimaryBusBase`,
`kSecondaryBusBase`, `kHwenGpio`, `kPanelIdGpio`). The panel variant comes from
`pianoPanelFromGpio100`: 1 = BOE NT36532E, 0 = CSOT, `< 0` = unknown.

## 3-register safety contract

Only `0x04 BL_BRT_LSB`, `0x05 BL_BRT_MSB` and `0x08 BL_EN` may be written. `safeWrite()`
rejects any other register **before** the injected `writeReg` callback is invoked, so the
LCD bias (`0x09..0x0E`), config (`0x02`), `FLAG` (`0x0F`), options/PWM/ramps/current
(`0x10..0x15`) are strictly read-only here.

- **BL_EN**: bit 7 (`SOFTWARE_RESET`) is always 0; bits 5:0 (the six current sinks) are
  written back verbatim from that IC's own surveyed `BL_EN` (the two ICs may differ, e.g.
  `0x3F` vs `0x1F`); only bit 6 (`BL_EN`) is set or cleared — `enableValue(found, on)`.
- **Survey**: 18 side-effect-free registers (`0x01..0x05`, `0x08..0x0E`, `0x10..0x15`) on
  both ICs. `FLAG` (`0x0F`) is read only when `piano-backlight-flags=1`, because reading it
  clears the latched faults.
- **Takeover**: both ICs must pass survey (all required reads acknowledged and
  `(id & 0xF8) == 0x20`). If either IC is missing or has a bad ID, takeover is refused and
  the controller stays strictly read-only (zero writes, even in stage 3).
- **Ordering**: primary IC #0 first, then secondary IC #1; brightness always writes
  `0x04 LSB` (`code & 0x07`) before `0x05 MSB` (`code >> 3`); power-on writes the code first
  and then sets `BL_EN` bit 6; power-off clears bit 6 while preserving bits 5:0.
- **Fault isolation**: 8 consecutive failed write attempts (`errorLimit = 8`) latch writes
  disabled; a successful write resets the consecutive counter.

## Stage ladder (`PianoFeatureSwitches.def`)

| Stage | Behaviour | Writes | Setters |
| --- | --- | --- | --- |
| 0 `INERT` (default) | `piano_backlight_init()` returns TRUE immediately | 0 | FALSE |
| 1 `SURVEY` | read-only survey of both ICs + GPIO100 panel strap | 0 | FALSE |
| 2 `INIT` | survey + dual-IC takeover check, caches found code/lit | 0 | FALSE |
| 3 `ACTIVE` | takeover + runtime `set_percent` / `set_code` / `set_power` | enabled | TRUE when taken over |

Stage 0 performs **zero** I2C reads/writes and **zero** GPIO reads. Parameters:

- `piano-backlight-min` → `PIANO_PARAM_BL_MIN_CODE` (1..2047, default 32): floor code.
- `piano-backlight-boot` → `PIANO_PARAM_BL_BOOT_PCT` (0..100, default 0): when > 0, stage 3
  applies that initial percentage once takeover succeeds (code first, then BL_EN);
  when 0, the found code/lit state is preserved with zero writes.
- `piano-backlight-flags` → `PIANO_PARAM_BL_FLAGS` (0/1, default 0): read `FLAG` (0x0F).

## Brightness / DISPLAY-003 full range

- 11-bit code range `0..2047`. `BL_CFG1 (0x02)` bit 3 (`0x08`) set = linear map, clear =
  exponential; detected from the primary IC and stored (`Controller::exponential()`).
- Floor clamp for every lit request: a lit panel never goes dark by a step
  (`set_percent(0)`/`set_code(0)` clamp to `piano-backlight-min`; use `set_power(FALSE)` to
  blank). `set_percent`/`set_code` leave the panel lit; `set_power(TRUE)` writes the code
  before enabling.
- Full-range 100 % maps exactly to `2047` on both maps (DISPLAY-003 full-range
  reachability; the SDR-only endpoint 1952 is not a cap). `fullRangeCode()` carries the
  `AndroidBrightness.h` `pa_full_*` endpoint mapping (SDR 178..1952 → full 178..2047,
  1952 → 2047) as a pure-integer helper; the calibrated `pa_sdr_points` table is not
  duplicated here.

## Exported ABI (C11-clean `BacklightDriver.h`, `extern "C"`)

Injectable `BacklightBusOps` (no `weak_import`): `ctx`, `readReg(ctx, icIndex, reg, *val)`,
`writeReg(ctx, icIndex, reg, val)`, optional `done(ctx)`, optional
`readGpio100(ctx)` (1 BOE / 0 CSOT / <0 unknown).

`piano_backlight_init`, `piano_backlight_reset`, `piano_backlight_bind_ops`,
`piano_backlight_stage`, `piano_backlight_set_percent`, `piano_backlight_set_code`,
`piano_backlight_set_power`, `piano_backlight_get_code`, `piano_backlight_is_lit`,
`piano_backlight_panel_variant`.

## Build / tests

- `build.mk`: `DEPS := Common Contracts Qcom Board`; `SRCS := BacklightDriver.cpp`;
  `EXPORTS` lists all 10 C symbols. No host-only / debug / bring-up source lists.
- `tests/run-host-tests.sh` (not in `SRCS`): C11 + C++20 header probes, production compile
  with `-Wframe-larger-than=2048` (and `-mgeneral-regs-only` when host clang supports it),
  archive gate, and an ASan/UBSan register-model test. The model hard-traps on any write
  outside `{0x04, 0x05, 0x08}`, on `BL_EN` bit 7, on changing `BL_EN` bits 5:0, and on a
  `0x05` write not immediately preceded on the same IC by `0x04`.
