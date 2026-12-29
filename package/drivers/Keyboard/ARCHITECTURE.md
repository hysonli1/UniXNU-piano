# package/drivers/Keyboard (L3)

Nanosic WN8030 magnetic keyboard cover, 3-slot touchpad/clickpad, and dual Hall-switch
driver for Xiaomi Pad 8 Pro (`piano`, SM8750 "sun", macOS 27.3).

All code is authored cleanly under `BSD-2-Clause-Patent` with zero heap allocation,
zero floating point, zero static constructors, and zero `weak_import` declarations in
production sources.

## Board Wiring & Bootstrap Contract

Verified against `package/core/Board/BusMap.h`, `package/core/Board/PinMap.h`,
`package/services/Bootstrap/BootstrapDevices.def` (`piano-keyboard`, compatible
`"xiaomi,piano-keyboard"`), `refs/kernel/kernel_devicetree/qcom/piano-sm8750.dtsi`, and
`refs/kernel/kernel_devicetree/qcom/sun-pinctrl.dtsi`.

### Device Memory Windows (`PianoBoardNub` `"xiaomi,piano-keyboard"`)

| Index | Window | Base | Size | Required |
| --- | --- | --- | --- | --- |
| `[0]` | `BOARD_BUS_SE6_I2C_BASE` | `0x00A98000` | `0x00004000` (16 KiB) | Yes |
| `[1]` | `BOARD_BUS_SE13_I2C_BASE` | `0x00894000` | `0x00004000` (16 KiB) | Yes |
| `[2]` | `QCOM_SOC_TLMM_BASE` | `0x0F000000` (`0x00202000`) | full controller shifted by `0x100000` to `0x0F100000` | Yes |
| `[3]` | `QCOM_SOC_CMD_DB_BASE` | `0x81C60000` | `0x00020000` (128 KiB) | Optional |
| `[4]` | `QCOM_SOC_APPS_RSC_DRV2_BASE` | `0x16520000` | `0x00010000` (64 KiB) | Optional |

### Pins & Bus (Main TLMM, `BOARD_TLMM_GPIO_BASE = 0x0F100000`)

| Constant | GPIO | Direction / Polarity | Role |
| --- | --- | --- | --- |
| `BOARD_PIN_SE6_I2C_SDA_GPIO` | 56 | Open-drain bit-bang (`QcomBitI2c`) | WN8030 I2C SDA (`0x4C`) |
| `BOARD_PIN_SE6_I2C_SCL_GPIO` | 57 | Open-drain bit-bang (`QcomBitI2c`) | WN8030 I2C SCL (`0x4C`) |
| `BOARD_PIN_NANOSIC_STATUS_GPIO` | 95 | Input | WN8030 MCU status / wake |
| `BOARD_PIN_NANOSIC_IRQ_GPIO` | 97 | Input (rising edge / high ready) | WN8030 frame ready |
| `BOARD_PIN_NANOSIC_RST_GPIO` | 188 | Output, **active low** | WN8030 MCU reset |
| `BOARD_PIN_NANOSIC_SLEEP_GPIO` | 3 | Output, **active low** | WN8030 MCU sleep |
| `BOARD_PIN_HALL_LID_GPIO` | 80 | Input, **active low** (`0` = cover closed) | `xiaomi_hall` `lid_hall` |
| `BOARD_PIN_HALL_TABLE_GPIO` | 11 | Input, **active low** (`0` = folded back / tablet mode) | `xiaomi_hall` `table_hall` |

All firmware-reserved pads (`kBoardReservedGpios`: `{36..39, 48..51, 74}`) are registered
via `qcomTlmmReserve()` during adapter initialization.

### Power Rails (RPMh via L1 `QcomRpmh` + `QcomBusArbiter`)

- Arbitration tag: `QCOM_ARBITER_TAG('K','E','Y','B')` via `qcomArbiterRpmhSend()`.
- Resources resolved from `cmd-db` via `qcomRpmhCmdDbParse()`:
  - `"ldob11"` (`vreg_l11b_1p8`, `vddio`): **1800 mV** (enabled first on power-up, disabled second on power-down).
  - `"ldob14"` (`vreg_l14b_3p3`, `dvdd`): **3296 mV** (enabled second on power-up, disabled first on power-down).
- VRM command register offsets from resource base address:
  - `+0x0`: voltage in mV (`1800` / `3296`)
  - `+0x4`: enable (`1` on, `0` off)
  - `+0x8`: mode (`7` = HPM)
- Power-up sequence sends `mode (+8 = 7)`, `voltage (+0 = mV)`, `enable (+4 = 1)`.
- Power-down asserts `SLEEP` (GPIO 3) and `RST` (GPIO 188) LOW, switches `SDA`/`SCL`
  (GPIO 56/57) to high-Z input with `QCOM_TLMM_PULL_NONE` **before** dropping rails to
  prevent leakage current into an unpowered MCU, then disables `ldob14` followed by `ldob11`.

## WN8030 Protocol (`Wn8030Protocol.h`)

- 7-bit I2C address: `BOARD_I2C_ADDR_NANOSIC803` (`0x4C`).
- Runtime command packet: **66 bytes** inner payload
  `{0x32, 0x00, channel, 0x31, 0x80, 0x38, cmd, len, payload[0..len-1], sum8(pkt[2..7+len]), 0...}`,
  channel `0x4E` (control) or `0x4F` (auth), max payload 57 bytes. Prefixed with register
  byte `0x4C` on I2C wire (67 bytes total).
- RX frame:
  - **68-byte wire frame** read from register `0x4C`: byte `0 & 0x7F == 0x57`, byte `1`
    length (`0x42` = 66), byte `2` frame type (`0x00` empty, or `0x39`/`0x4A`/`0x5B`/`0x6C`),
    packed reports at bytes `3..66`, trailer checksum at byte `67` = `sum8(wire[2..66])`.
  - **66-byte inner packet**: byte `0` frame type, packed reports at bytes `1..64`,
    trailer checksum at byte `65` = `sum8(pkt[0..64])`.
- Frame preflight is atomic: checksum mismatch, bad magic/type, unknown report ID,
  overrun, touchpad `contactCount > 5`, or invalid/bad-checksum attach vendor packet
  rejects the entire frame before any report is dispatched.
- Control commands: `0x21` touchpad enable (`0`/`1`), `0x23` backlight (`0..100`),
  `0x25` keyboard power keep-alive (`0`/`1`, repeated every **12 000 ms** while attached),
  `0x2E` indicator LEDs (`0xFD`/`0xFC` Caps Lock on/off, `0xF7`/`0xF3` Mic LED on/off),
  `0xA1` query attach.
- Vendor reports (`0x22` 16 B, `0x23` 32 B, `0x24`/`0x26` rest): routed via `bytes[2] == 0x38 && bytes[3] == 0x80`.
  Kind `0xA2` carries attach bit (`bytes[9] & 1`); kind `0x28` carries keyboard sleep state
  (`bytes[6]`, `0` = already asleep so `0x25=0` is skipped during blank/sleep to avoid
  waking an idle bridge).

## HID Descriptors & 3-Slot Touchpad/Clickpad (`KeyboardHid.h`)

- Non-Apple HID identity: Vendor `0x1AF4`, Product `0x504B`, Location `0x504B4200`.
- Three descriptors compiled as `constexpr` arrays (zero static init):
  - **Keyboard** (Report ID 5, 9 B input / 8 B boot report + 32 B NKRO bitmap + 1 B LED output;
    preserves previous keys on `ErrorRollOver`/`POSTFail`/`Undefined`).
  - **Consumer Control** (Report ID 6, 16-bit LE usage; `0x0079`/`0x007A`/`0x007C` drive
    cover backlight up/down/toggle).
  - **Touchpad/Clickpad** (relative 7-byte pointer report: 3 buttons, signed 16-bit X/Y
    at declared 400 DPI, signed 8-bit Wheel & AC Pan at declared 90 counts/inch).
- 3-slot touchpad edge cases (integer-only, zero float):
  - Continuation frames (`contactCount == 0` right after `contactCount > 3`) keep state
    instead of prematurely lifting active fingers.
  - Palm rejection (`tip == 1 && confidence == 0`) drops the contact and disqualifies tap
    if the contact was previously a finger.
  - Contact-ID sorting prevents slot-swap cursor jumps; finger-count or ID-set changes
    rebase centroid, motion, scroll accumulators, and axis lock.
  - Resting thumb rejection ignores contacts in the bottom fifth (`y >= 1708`) while
    another confident contact sits above it, with `150`-count exit hysteresis.
  - Clickpad physical press edge latches Right click when `>= 2` confident fingers are
    within `45 mm` (`1530` isotropic X-counts), otherwise Left click (including wide
    thumb-rest + index presses), with `50 ms` press-settle suppression.
  - Two-finger scroll locks vertical/horizontal axis after `40` isotropic X-counts at
    2:1 dominance; 60 ms pause gap resets scroll lock without dropping gentle 1-finger steps.
  - Tap-to-click (`<= 220 ms`, `<= 150` X-counts, 1/2/3 fingers -> L/R/M) is suppressed
    during typing (`250 ms` after a keypress), physical presses, palms, rested-thumb
    fallbacks, and scrolling.

## Stage Ladder & Runtime Policy (`KeyboardDriver.{h,cpp}`)

Feature switches from `FeatureSwitches.def`:
- `FEATURE_SW_KEYBOARD` (`"piano-kb"`, default `0` = `DRV_STAGE_INERT`)
- `FEATURE_PARAM_KB_BL_TIMEOUT_S` (`"piano-kb-bl-timeout"`, default `30`, range `0..600`,
  `0` = never auto-off)

| Stage | Behavior | Side Effects |
| --- | --- | --- |
| `0 DRV_STAGE_INERT` | `probe()` returns `nullptr`, `start()` and `init()` refuse | Zero maps, zero GPIO/I2C/RPMh accesses |
| `1 DRV_STAGE_SURVEY` | Reads TLMM CFG/IO for 8 pins, Hall levels, `cmd-db` entries, RSC ID/config | **Strictly read-only**: zero writes, zero I2C, zero RPMh votes |
| `2 DRV_STAGE_INIT` | Survey + assert RST/SLEEP low + `ldob11`/`ldob14` RPMh enable + release RST/SLEEP + WN8030 probe (`0x5C` boot ROM `0xC8`, fallback `0x4C` runtime read) | Powers rails and probes MCU |
| `3 DRV_STAGE_ACTIVE` | Full frame decoding, attach/detach SM, 12 s keep-alive, Caps LED, backlight level + idle timeout, sleep/detach power-down, Hall suppression (`lid_hall == closed` OR `table_hall == folded` releases held inputs and turns off backlight/touchpad) | Full runtime service |

## Architecture Files

- `build.mk` — module definition (`DEPS := Common Contracts Qcom Board`, 21 `EXPORTS`)
- `Wn8030Protocol.h` — framing, checksums, command builders, vendor & Hall polarity helpers
- `KeyboardHid.h` — HID descriptors, keyboard/consumer encoders, 3-slot touchpad/clickpad decoder
- `KeyboardDriver.{h,cpp}` — portable C++20 controller and `piano_keyboard_*` C ABI
- `KeyboardHwAdapter.{h,cpp}` — L1 `QcomBitI2c` + `QcomTlmm` + `QcomRpmh` + `QcomBusArbiter` adapter
- `xnu/KeyboardXnu.{h,cpp}` — `PianoKeyboardService : IOService` wrapper matching `"xiaomi,piano-keyboard"`
- `tests/keyboard_test.cpp`, `tests/keyboard_xnu_test.cpp`, `tests/run-host-tests.sh` — ASan/UBSan host tests via `scripts/piano/host-test-common.sh`

## Verification

```sh
make -f scripts/piano/piano.mk Keyboard
bash scripts/check-device.sh --only Keyboard --full
```
