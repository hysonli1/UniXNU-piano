# package/drivers/PowerBattery (L3, Phase 1)

Direct-hardware `PowerBattery` driver for Xiaomi Pad 8 Pro (`piano`, SM8750 `"sun"`,
macOS 27.3). Phase 1 has **zero ADSP / `pmic_glink` dependency** and is **strictly
read-only** toward every fuel gauge, charge-pump, and PMIC peripheral.

- `PowerBatteryDriver.{h,cpp}` — portable C++20 controller and 12-symbol C ABI (`power_battery_*`).
- `Bq27z561Protocol.h` — header-only SMBus command map, decode helpers, credibility checks,
  single-word reread + full-snapshot retry, and dual-pack truthful aggregation.
- `Sc8541Safety.h` — header-only read-only SC8541 register/status/ADC monitor, thermal guard
  (`<15.0°C` / `>=45.0°C` / unknown fail-safe), charge-limit policy (`50..100%`, `0` disables,
  `5%` resume hysteresis), and Phase 1 pump-disabled invariant.
- `PowerBatteryHwAdapter.{h,cpp}` — binds L1 `QcomBitI2c` + `QcomTlmm` (`qcomBitI2cBindTlmm`)
  and `QcomSpmiV7` + `QcomBusArbiter` (`QCOM_ARBITER_TAG('P','W','R','B')`), with
  defense-in-depth read-only SPMI0 and open-drain TLMM write gates. Zero IOKit.
- `xnu/PowerBatteryXnu.{h,cpp}` — `PowerBatteryService : IOService` matching
  `PianoBoardNub` `"xiaomi,piano-power"`, compiled against real IOKit or `scripts/piano/mock_xnu`.

## Board wiring (`Board/BusMap.h`, `Board/PinMap.h`, `Board/PowerMap.h`)

| Device | Bus / Window | 7-bit Addr / PPID | Pins / Role | Notes |
| --- | --- | --- | --- | --- |
| `BQ27Z561` Pack 0 (master) | SE5 `0x00A94000` (bit-bang) | `0x55` | SDA 52, SCL 53, CTL 112 | 4620 mAh design |
| `BQ27Z561` Pack 1 (slave) | SE11 `0x0088C000` (bit-bang) | `0x55` | SDA 12, SCL 13, CTL 113 | 4620 mAh design (9240 mAh combined) |
| `SC8541` (2:1 charge pump) | SE5 (shared with Pack 0) | `0x6A` | INT 68 (active low) | Read-only in Phase 1; pump never enabled |
| `PMK8550` RTC_RW | SPMI0 SID 0 | PPID `0x061` | read-only observer | `+0x46` EN_CTL, `+0x48..+0x4B` RDATA |
| `PMK8550` SDAM2 | SPMI0 SID 0 | PPID `0x071` | read-only observer | `+0x48` restart reason (`raw >> 1`), `+0x72..+0x75` RTC offset |
| `PMK8550` PON_HLOS | SPMI0 SID 0 | PPID `0x013` | read-only observer | `+0x04/+0x05` type/subtype, `+0x10` RT_STS |
| `PMK8550` PON history | SPMI0 SID 0 | PPID `0x074` / `0x075` | read-only presence | SDAM5/SDAM6 |
| `PMIH010x` REVID / Type-C | SPMI0 SID 7 | PPID `0x701` + charger+`0x600` | read-only observer | TYPE `0x51`, model `0x47`/`0x56` |

## `BootstrapDevices.def` windows (`piano-power`)

| Index | Region | Mapped by `PowerBatteryXnu`? | Reason |
| --- | --- | --- | --- |
| `[0]` | `QCOM_SOC_SPMI_CORE_BASE` (`0x3000`) | Yes | APID map & arbiter version |
| `[1]` | `QCOM_SOC_SPMI0_CNFG_BASE` (`0x4000`) | Yes | EE ownership lookup |
| `[2]` | `QCOM_SOC_SPMI_OBSRVR_BASE` (`0x80000`) | Yes | EE0 read-only observer (`EXT_READL`) |
| `[3]` | `QCOM_SOC_SPMI_CHNLS_BASE` (`0x400000`) | **No** | Enforces zero SPMI writes at MMU level |
| `[4]` | `BOARD_BUS_SE5_I2C_BASE` (`0x4000`) | **No** | Uses L1 `QcomBitI2c` on TLMM 52/53 |
| `[5]` | `BOARD_BUS_SE11_I2C_BASE` (`0x4000`) | **No** | Uses L1 `QcomBitI2c` on TLMM 12/13 |
| `[6]` | `QCOM_SOC_TLMM_BASE` (`0x202000`) | Yes | Shifted by `+0x100000` to GPIO block `0x0F100000` (GPIO-only windows also accepted) |

## Dual-reference verification & deltas

Verified read-only against Linux open-source kernel/DT (`bq27xxx_battery.c`,
`piano-charger-common.dtsi`, `sun-pinctrl.dtsi`, `pmk8550.dtsi`, `pmih010x.dtsi`) and
BSD-2-Clause-Patent macOS references (`mccding/PianoPower`, `onepluspad-2pro-macos/drivers/soc/power`):

| Item | Stock Linux / DT | macOS ref / Phase 1 choice |
| --- | --- | --- |
| BQ27Z561 temperature offset | `bq27xxx_battery.c` subtracts `2731` (0.1 K -> 0.1 C) | Subtracts `2732` (273.15 K rounded to 0.1 K, matches `Gauge.h`; 0.1 C delta) |
| SC8541 `BUSOVP` | `piano-charger-common.dtsi`: `13000 mV` (`0x78`) | Safe target reference `11000 mV` (`0x50`) recorded alongside DT value |
| SC8541 thermal envelope | `piano-charger-common.dtsi`: `ffc_temp_low = 18`, `ffc_temp_high = 48` (JEITA allows up to `55°C` non-FFC / `-9°C` cold cutoff) | Conservative macOS guard `<15.0°C` / `>=45.0°C` (`150` / `450` deci-C), fail-safe inhibit on unknown temp |
| SC8541 `BATOVP` / `ALM` / `BUSOCP` / `USBOVP` | `4800 mV` / `4600 mV` / `7000 mA` / `14000 mV` | Decoded verbatim; read-only in Phase 1 |
| Charge-limit policy | N/A in Phase 1 hardware | `50..100%` (`0` disables cap), `5%` resume hysteresis, sets `NotChargingReason` bit 24 (`1ULL << 24`) |
| `PMK8550` SDAM2 restart reason | `pmk8550.dtsi`: `sdam@7100` `+0x48`, `bits = <1 7>` | Stores both `restartReasonRaw` and `restartReasonCode = raw >> 1` |
| `PMK8550` RTC offset | Android `persist/time/ats_2` / Ubuntu DT SDAM2 `+0x72..+0x75` | Read-only `SDAM2 +0x72..+0x75`; plausible range `[2026-01-01, 2100-01-01)` |

## Hard safety invariants

- **Zero SPMI writes**: `SPMI_CHNLS` is never mapped; `HwAdapter::SpmiGateWrite()` blocks any
  write outside `bus == 0`, `OBSRVR`, `OBS_CMD`, `QCOM_SPMI_OP_EXT_READL`.
- **Zero gauge / SC8541 writes**: `PowerBatteryBusOps` exposes no write callbacks;
  `HwAdapter` calls only `qcomBitI2cWriteRead()` with `txLen == 1` and never calls
  `qcomBitI2cWrite()`.
- **Strict open-drain TLMM gate**: all TLMM writes are blocked while bit-bang I2C is disabled
  (Stage 0/1); in Stage 2/3, only `CFG` and `IO` with `IO_OUT == 0` are permitted on
  GPIOs `{12, 13, 52, 53}`. Pins `68, 112, 113` and all 9 `kBoardReservedGpios` are untouched.
- **Phase 1 pump-disabled**: `PowerSafetyState.phase1ReadOnly == TRUE` and `pumpAllowed == FALSE`
  always; if `CHG_EN` or `EN_BYPASS` reads set from firmware, `pumpUnexpectedlyActive` faults
  and inhibits charging.
- **Truthful telemetry**: `telemetryPublishPower()` always sets `inputMeasured = FALSE`,
  `inputMv = 0`, `inputMa = 0`, `contractMv = 0`, `contractMa = 0`. `sourceKnown` and `online`
  reflect only verified SPMI0 Type-C Rp detection. Invalid packs are omitted from observe KV.
- **Freestanding**: zero static constructors, zero heap allocation in `SRCS`, zero floating
  point, zero `weak_import`, `-Wall -Wextra -Werror -fno-exceptions -fno-rtti -Wframe-larger-than=2048`.

## Stage ladder (`FeatureSwitches.def`)

| Stage | Boot arg (`piano-power`) | SPMI0 / TLMM | Bit-bang I2C | Timer | `CROSS_PFN_POWER_CHARGE_LIMIT` |
| --- | --- | --- | --- | --- | --- |
| 0 `INERT` | default / `0` | None (`probe()` declines, 0 maps) | Disabled | Off | `kIOReturnNotReady` |
| 1 `SURVEY` | `1` | Read-only survey | Disabled (0 writes) | Off | `kIOReturnNotReady` |
| 2 `INIT` | `2` | Read-only survey | Read-only poll | Off (one-shot) | Active (`50..100` or `0`) |
| 3 `ACTIVE` | `3` | Read-only survey | Read-only poll | 5000 ms periodic | Active (`50..100` or `0`) |

Parameter switch: `FEATURE_PARAM_POWER_CHARGE_LIMIT` (`"piano-charge-limit"`, default `100u`,
range `50..100u`).

## Exported C ABI (`EXPORTS`)

`power_battery_init`, `power_battery_reset`, `power_battery_bind_ops`, `power_battery_stage`,
`power_battery_poll`, `power_battery_get_battery`, `power_battery_get_safety`,
`power_battery_get_spmi_survey`, `power_battery_get_gpio_survey`, `power_battery_get_telemetry`,
`power_battery_set_charge_limit`, `power_battery_get_charge_limit`.

## Build and host tests

```sh
make -f scripts/piano/piano.mk PowerBattery
bash scripts/check-device.sh --only PowerBattery --full
```

Host suites (via `scripts/piano/host-test-common.sh`):
- `tests/power_battery_test.cpp`: open-drain bit-bang I2C slave simulator (dual BQ27Z561 +
  SC8541 with write trap, glitch/sentinel retry, single-pack degradation, ADC decode, high
  TDIE re-read, pump-active fault), fake SPMI0 v7 arbiter (write trap, RTC carry rollover,
  SDAM2, PON_HLOS/history, PMIH010x Type-C, `QcomBusArbiter` stale takeover), safety policy,
  charge-limit hysteresis, truthful `PowerSample` + KV format, Stage 0..3 ladder, MMIO bounds.
- `tests/power_battery_xnu_test.cpp`: `PowerBatteryService` against `scripts/piano/mock_xnu`
  covering Stage 0 decline (0 maps), Stage 1..3 window selection (never maps `[3] CHNLS`),
  full & GPIO-only TLMM shift, properties, `CROSS_PFN_POWER_CHARGE_LIMIT` (`const char *` and
  `OSSymbol *`), Stage 3 `IOTimerEventSource` re-arm, `stop()` cleanup, and start failure paths.
