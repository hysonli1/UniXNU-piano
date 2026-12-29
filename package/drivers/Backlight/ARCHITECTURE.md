# package/drivers/Backlight (L3)

Dual-KTZ8866 display backlight driver for piano (Xiaomi Pad 8 Pro, SM8750 "sun").
`BacklightDriver.cpp` exports the C ABI; `Ktz8866.h` is the portable, header-only
controller logic (freestanding C++20, zero heap, zero float, zero static constructors).
`BacklightHwAdapter.{h,cpp}` binds that ABI to the real QUPv3 GENI I2C engines (plus an
optional read-only TLMM binding), and `xnu/BacklightXnu.cpp` is the XNU `IOService`
wrapper (compiled only by the kernel builder, or against `scripts/piano/mock_xnu` in the
host test).

## Board wiring (single source of truth: `Board/BusMap.h`, `Board/PinMap.h`)

| Fact | Constant | Value |
| --- | --- | --- |
| 7-bit I2C address (both ICs) | `PIANO_BOARD_I2C_ADDR_KTZ8866` | `0x11` |
| Primary IC #0 bus | `PIANO_BOARD_BUS_HUB_I2C3_BASE` | `0x0098C000` (qupv3_hub_i2c3, hub SE3) |
| Secondary IC #1 bus | `PIANO_BOARD_BUS_SE8_I2C_BASE` | `0x00880000` (qupv3_se8_i2c, QUP2 SE8) |
| SE window size | `PIANO_BOARD_BUS_QUP_SE_SIZE` | `0x4000` (16 KiB, minimum accepted mapping) |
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

## Stage ladder (`FeatureSwitches.def`)

| Stage | Behaviour | KTZ8866 writes | Setters |
| --- | --- | --- | --- |
| 0 `INERT` (default) | `piano_backlight_init()` returns TRUE immediately; XNU `probe()` declines without mapping | 0 | FALSE |
| 1 `SURVEY` | read-only survey of both ICs + GPIO100 panel strap | 0 | FALSE |
| 2 `INIT` | survey + dual-IC takeover check, caches found code/lit | 0 | FALSE |
| 3 `ACTIVE` | takeover + runtime `set_percent` / `set_code` / `set_power` | enabled | TRUE when taken over |

Stage 0 performs **zero** I2C reads/writes, **zero** GPIO reads, **zero**
`mapDeviceMemoryWithIndex` calls and **zero** GENI register accesses. The XNU wrapper's
`start()` also refuses at stage 0 if called directly. Parameters:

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

`BacklightDriver.h` also carries the XNU runtime contract names:
`PIANO_PFN_BACKLIGHT_SET_PERCENT` / `_SET_CODE` / `_SET_POWER` and the IORegistry property
keys `PIANO_PROP_BACKLIGHT_CODE` / `PIANO_PROP_BACKLIGHT_PANEL` (plus the shared
`PIANO_PROP_DISPLAY_POWER` from `CrossDriverContract.h`).

## Hardware adapter (`BacklightHwAdapter.{h,cpp}`, production `SRCS`)

- Two `QcomGeniI2c` instances initialized with `qcom_geni_i2c_init` at
  `PIANO_BOARD_I2C_ADDR_KTZ8866`; `BacklightBusOps::readReg/writeReg` call
  `qcom_geni_i2c_read_reg` / `qcom_geni_i2c_write_reg` (10 ms per-transaction budget,
  optional delay callback). `done` is a no-op (single-shot transactions release the bus).
  `writeReg` repeats the `{0x04, 0x05, 0x08}` whitelist as defense in depth: any other
  register is refused before a GENI transaction is issued.
- `bind(HwAdapterConfig)`: each mapped SE window must be non-null and at least
  `PIANO_BOARD_BUS_QUP_SE_SIZE` (0x4000), else binding fails and the adapter is reset.
  All SE access goes through 32-bit volatile MMIO callbacks (`SeMmioRead` / `SeMmioWrite`)
  that reject unaligned, past-the-end, sub-word and wrapping offsets **before** touching
  memory and count them (`outOfRangeReads` / `outOfRangeWrites`).
- Optional TLMM (`tlmmBase`/`tlmmSize`, GPIO-0 register block at `0x0F100000`): the adapter
  runs `qcomTlmmInit` (gpio count = min(size/0x1000, 216)), marks every
  `kPianoReservedGpios` entry reserved with `qcomTlmmReserve`, and then reads **only**
  `PIANO_BOARD_PIN_LCD_ID_GPIO` (100) through `qcomTlmmGetInput`. The TLMM write callback
  is an inert counter: the adapter never writes any TLMM register, so GPIO 2 (BL_HWEN) is
  unreachable. A missing/too-small TLMM window simply leaves `readGpio100` returning -1
  (panel unknown).
- `bindIo(HwAdapterIo)` is the same core wiring with caller-provided register I/O; the
  host tests use it with the fake GENI SE responder (`tests/FakeGeniSe.h`).
- Zero heap, zero static constructors, no IOKit includes.

## XNU IOService wrapper (`xnu/BacklightXnu.{h,cpp}`, `KERNEL_SRCS`)

`class PianoBacklightService : public IOService` (`OSDeclareDefaultStructors` /
`OSDefineMetaClassAndStructors(PianoBacklightService, IOService)`):

- `probe(provider, score)`: if `pianoFeatureGetStage(PIANO_SW_BACKLIGHT) ==
  PIANO_DRV_STAGE_INERT`, return `nullptr` immediately — **zero**
  `mapDeviceMemoryWithIndex` calls. Otherwise score 1000 and return `this`.
- `start(provider)`: stage 0 refuses without mapping. Otherwise maps provider device
  memory index 0 (`0x0098C000`, >= 0x4000) and index 1 (`0x00880000`, >= 0x4000); index 2
  (TLMM, optional) is mapped when present. A full Board TLMM window at `0x0F000000`
  (`>= 0x100000 + 101 * 0x1000` bytes) is shifted to the GPIO control block at
  `0x0F100000`; a GPIO-only window already at `0x0F100000` (>= `101 * 0x1000`) is
  accepted as-is. It builds `HwAdapterConfig`, calls `HwAdapter::bind`, binds the ops, calls
  `piano_backlight_init()`, publishes properties and calls `registerService()`. If any
  mandatory step fails it calls `stop(provider)` and returns `false` (no registration).
- Properties (`setProperty` with a 32-bit `OSNumber`): `PIANO_PROP_DISPLAY_POWER`
  (1 when both ICs are lit, else 0), `PIANO_PROP_BACKLIGHT_CODE` (current 11-bit code),
  `PIANO_PROP_BACKLIGHT_PANEL` (`PianoPanelVariant` value). They are refreshed after every
  successful runtime change.
- `callPlatformFunction(const OSSymbol *, ...)` and the `const char *` overload:
  `PIANO_PFN_BACKLIGHT_SET_PERCENT`, `_SET_CODE`, `_SET_POWER` take `param1` = pointer to a
  `UINT32` value (percent 0..100, 11-bit code, or power 0/1). Returns
  `kIOReturnSuccess`, `kIOReturnBadArgument` (null `param1`), `kIOReturnNotReady` (not
  started or stage != ACTIVE), `kIOReturnError` (setter refused, e.g. fault latch).
  Unknown names fall through to `IOService::callPlatformFunction`
  (`kIOReturnUnsupported`).
- `stop(provider)` / `free()`: `piano_backlight_reset()`, unbind ops, reset the adapter,
  release every `IOMemoryMap` (and zero the pointers), then call the superclass method.

## Build / tests

- `build.mk`: `DEPS := Common Contracts Qcom Board`; `SRCS := BacklightDriver.cpp
  BacklightHwAdapter.cpp`; `KERNEL_SRCS := xnu/BacklightXnu.cpp`; `EXPORTS` lists all 10 C
  symbols. No host-only / debug / bring-up source lists.
- `tests/run-host-tests.sh` (not in `SRCS`): C11 + C++20 header probes, production compile
  of `BacklightDriver.cpp` + `BacklightHwAdapter.cpp` with `-Wframe-larger-than=2048` (and
  `-mgeneral-regs-only` when host clang supports it), static-constructor / `weak_import`
  gates on both objects, archive gate on `libBacklight.a` (0 ctors + exact `EXPORTS`), then
  ASan/UBSan tests linking `Qcom/geni/QcomGeniSe.c`, `Qcom/geni/QcomGeniI2c.c` and
  `Qcom/pinctrl/QcomTlmm.cpp`.
- `tests/backlight_test.cpp` (driver + adapter): the existing KTZ8866 register model
  hard-traps on any write outside `{0x04, 0x05, 0x08}`, on `BL_EN` bit 7, on changing
  `BL_EN` bits 5:0, and on a `0x05` write not immediately preceded on the same IC by a
  `0x04` write. Adapter tests cover MMIO bounds checking (past-the-end, unaligned,
  wrapping), rejecting < 0x4000 windows, the 9 reserved GPIOs, GPIO 100 read-only with
  GPIO 2 untouched and zero TLMM writes, and the full `qcom_geni_i2c_init` /
  `read_reg` / `write_reg` path against the fake GENI SE responder, including a stage 1
  survey and a stage 3 boot=50 sequence through the adapter; direct `writeReg` attempts
  on `0x09..0x0E` / `0x02` / `0x0F` are refused without issuing a GENI command.
- `tests/backlight_xnu_test.cpp` (XNU wrapper, compiled with
  `-DPIANO_KERNEL_BUILD=1 -I"$DEVICE/scripts/piano/mock_xnu"`): stage 0 `probe()` returns
  `nullptr` with `provider.mockMapCount() == 0` (and a direct `start()` refuses without
  mapping); stage 1/2/3 `start()` maps both GENI SE windows (plus a full TLMM controller
  window or a GPIO-only window when present),
  verifies the properties and `callPlatformFunction` (stage errors, success, argument
  errors, OSSymbol overload), and `stop()` resets/unbinds. The mapped SE windows are a
  static always-done GENI responder (`M_IRQ_STATUS = DONE`, `RX_FIFO = 0x21`), so the
  production volatile-MMIO adapter runs the dual-IC survey/takeover end to end.
