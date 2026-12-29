# package/drivers/Thermal (L3)

Thermal monitoring, protection, and CPU/GPU ceiling controller for Xiaomi Pad 8 Pro
(`piano`, SM8750 Sun v2). `ThermalDriver.cpp` exports the C ABI (`piano_thermal_*`),
`ThermalPolicy.h` holds the portable SM8750 zone map, ADC5 helpers, hysteresis ladder,
`CeilingArbiter` math, and `pianothermal::Controller`, `ThermalHwAdapter.{h,cpp}` binds
the L1 `Qcom` primitives (zero IOKit), and `xnu/ThermalXnu.{h,cpp}` is the XNU
`IOService` wrapper (`PianoThermalService`).

- Layer: L3 (`DEPS := Common Contracts Qcom Board`)
- Match: `PianoBoardNub` `"xiaomi,piano-thermal"` (`BootstrapDevices.def`)
- Feature switches: `FEATURE_SW_THERMAL` (`"piano-thermal"`, default `0`),
  `FEATURE_PARAM_THERMAL_POLL_MS` (`"piano-thermal-poll"`, default `1000`, `250..5000`)

## Nub Window Contract (14 windows, `BootstrapDevices.def`)

| Index | Window | Base / Size | Required |
| --- | --- | --- | --- |
| `0..3` | `TSENS0..3 TM` | `0x0C228000 + i*0x1000` (`0x1000`, min `0x1FF`) | Yes |
| `4..7` | `TSENS0..3 SROT` | `0x0C222000 + i*0x1000` (`0x1000`, min `0x1FF`) | Yes |
| `8` | `SPMI0 CORE` | `QCOM_SOC_SPMI_CORE_BASE` (`0x3000`) | Optional |
| `9` | `SPMI0 CNFG0` | `QCOM_SOC_SPMI0_CNFG_BASE` (`0x4000`, min `0x1000`) | Optional |
| `10` | `SPMI0 OBSRVR` | `QCOM_SOC_SPMI_OBSRVR_BASE` (`0x80000`, min `0x20`) | Optional |
| `11` | `SPMI0 CHNLS` | `QCOM_SOC_SPMI_CHNLS_BASE` (`0x400000`, min `0x1000`) | Optional |
| `12` | `SCMI shmem TX` | `0x17B4E000` (`0x200`) | Optional |
| `13` | `CPUCP TX mbox` | `0x17830000` (`0x300`) | Optional |

Note that `BootstrapDevices.def` orders `OBSRVR` at index `10` and `CHNLS` at index `11`;
`PianoThermalService` and `HwAdapter` bind them by name so `QcomSpmiWindow` dispatch is
never confused.

## 1. 4× TSENS v2 (`qcom,tsens-v2`, strictly read-only)

Verified across `sun-thermal.dtsi` + `sun-v2.dtsi`, `drivers/thermal/qcom/tsens-v2.c`,
`mccding/PianoThermal/Tsens.h`, and `onepluspad-2pro-macos/drivers/soc/thermal/ErhaiThermalBoard.h`:

| Controller | TM | SROT | Sensors | Zone mapping |
| --- | --- | --- | --- | --- |
| `TSENS0` | `0x0C228000` | `0x0C222000` | 15 | `0` `aoss-0`, **`1..12` eACC (`cpu-0-0-0..cpu-0-5-1`)**, `13..14` `cpuss-0-*` |
| `TSENS1` | `0x0C229000` | `0x0C223000` | 7 (`sun-v2.dtsi`) | `0` `aoss-1`, **`1..4` pACC (`cpu-1-0-0..cpu-1-1-1`)**, `5..6` `cpuss-1-*` |
| `TSENS2` | `0x0C22A000` | `0x0C224000` | 16 | `0` `aoss-2`, **`1..8` GPU (`gpuss-0..7`)**, `9..15` modem/camera/video |
| `TSENS3` | `0x0C22B000` | `0x0C225000` | 9 (`sun-v2.dtsi`) | `0` `aoss-3`, `1..3` `nsphvx0..2`, `4..7` `nsphmx0..3`, `8` `ddr` |

- Total sensors: `15 + 7 + 16 + 9 = 47`.
- Register layout: `TM_Sn_STATUS = TM + 0xA0 + 4*n`, signed 12-bit deci-°C in `[11:0]`,
  `VALID` at bit `21`; `SROT_HW_VER = SROT + 0x00`, `SROT_CTRL = SROT + 0x04`.
- **Bus-error guard**: every raw status word passes `hidTsensRawValid()` before
  `qcomTsensDecode()` / `qcomTsensPlausible()`, rejecting `0xFFFFFFFF` words whose bit 21
  and `-0.1 °C` code would otherwise appear valid.
- **Staleness tracking**: per-sensor `QcomTsensTracker` with `maxAge = 3 * pollPeriodMs`
  (plus a backwards-timestamp check via `timeContractIsFresh()`). Expired/invalid zones
  publish `has* = FALSE` and value `0`.
- **Read-only guarantee**: `HwAdapter::TsensMmioWrite` never touches MMIO and increments
  `refusedWrites` (`tsensWriteAttempts()`).

## 2. PMK8550 ADC5-Gen3 SDAM (PPID `0x090`)

Verified across `Board/PowerMap.h`, `piano-sm8750.dtsi`, `pmk8550.dtsi`,
`drivers/iio/adc/qcom-spmi-adc5-gen3.c`, `mccding/PianoThermal/{AdcChannels,PmicAdc}.h`,
and `onepluspad-2pro-macos/drivers/soc/thermal/PmicAdc.h`:

- 11 core board thermistors (`kBoardAdcChannels[0..10]`, `BOARD_ADC_CORE_THERM_COUNT == 11`):
  - `[0..3]` PMIH010x (SID `7`: `0x744` batt, `0x747` conn, `0x74A` quiet, `0x74D` charger1):
    **ADC5-Gen4** (`gen4 = TRUE`, `fullScale = 0xFFFF`, decimation `340`, settle `15 us`;
    `0x8000` is a valid mid-scale reading).
  - `[4..10]` PM8550 (SID `1`: `0x144..0x14B`) and PMK8550 (SID `0`: `0x044` xo):
    **ADC5-Gen3** (`gen4 = FALSE`, `fullScale = 0x4000`, decimation `1360`, settle `200 us`;
    `0x8000` is invalid/no-data).
- Index `0` (`0x744`, `pmih010x_batt_therm`) feeds `tempBattMc` / `hasBatt`.
- Index `10` (`0x044`, `pmk8550_xo_therm`) feeds the XO passive thermal floor.
- **Bus arbitration**: every SDAM survey and conversion sequence holds
  `QcomBusArbiter::spmiLock` under `QCOM_ARBITER_TAG('T','H','R','M')` (10 ms acquire
  timeout, 20 ms stale-owner takeover).
- **Stage 1 (`SURVEY`)**: observer reads only (`TYPE == 0x04`, `SUBTYPE == 0x05`, status);
  zero SPMI `CHNLS` writes.
- **Stage >= 2**: checks EE0 ownership via `qcomSpmiFindPpid()` (and presence of `CHNLS`
  window). If EE0 does not own PPID `0x090`, gracefully falls back to read-only without
  faulting.
- **SDAM write allowlist**: defense-in-depth `adcWriteOffsetAllowed()` permits writes
  only to `{0x4B EOC_CLR, 0x4E CONV_ERR_CLR, 0x4F..0x55 config, 0xE5 CONV_REQ}`.

## 3. CPUCP SCMI PERF (`0x13`) & Stepped Hysteresis Ladder

Verified across `sun.dtsi`, `QcomScmiPerf.h`, `mccding/PianoThermal/Scmi.h`, and
`onepluspad-2pro-macos/drivers/soc/thermal/Scmi.h`:

- Shared memory TX at `0x17B4E000` (`0x200`), CPUCP TX mailbox at `0x17830000` (`0x300`),
  doorbell offset `0x100 + 8 * 0 + 4 = 0x104`.
- Domains: `0` = eACC (CPU0..5), `1` = pACC (CPU6..7).
- Stage gating:
  - Stage 0 (`INERT`): zero ops callbacks, zero `mapDeviceMemoryWithIndex()`.
  - Stage 1 (`SURVEY`): reads channel status word only; zero shmem writes, zero doorbells.
  - Stage 2 (`INIT`): discovers OPP levels via `DESCRIBE_LEVELS`; zero `LEVEL_SET` writes.
  - Stage 3 (`ACTIVE`): applies stepped hysteresis pressure ladder and `LEVEL_SET` caps
    (redundant `LEVEL_SET` calls are suppressed when unchanged).

### Pressure Ladder & Ceilings

| Pressure | SoC Enter | SoC Release | XO Enter / Release | GPU (`Bal` / `Sav` / `Perf`) | CPU Permille (`Bal` / `Sav` / `Perf`) |
| --- | --- | --- | --- | --- | --- |
| `NORMAL` (0) | `< 80 °C` | — | `< 88 °C` | `1100 / 650 / 1100 MHz` | `1000 / 600 / 1000` |
| `MODERATE` (1) | `>= 80 °C` | `< 74 °C` | `>= 88 °C` / `< 80 °C` | `734 / 650 / 900 MHz` | `800 / 500 / 900` |
| `HEAVY` (2) | `>= 90 °C` | `< 83 °C` | `>= 90 °C` / `< 80 °C` | `450 / 350 / 550 MHz` | `550 / 350 / 650` |
| `CRITICAL` (3) | `>= 100 °C` | `< 92 °C` | — | `160 / 160 / 160 MHz` | `0` (min OPP) |

GPU ceilings are resolved through `CeilingArbiter` using `CEILING_SLOT_THERMAL` and
`CEILING_SLOT_POLICY_LPM` (`650 MHz` cap when `THERMAL_PROFILE_POWER_SAVER`). When both
SoC and XO sensors are invalid/stale, the controller holds its previous pressure
(fail-safe: never relaxes while blind).

## 4. Truthful Telemetry & XNU Service Contract

- Every Stage 1..3 `init()` and `poll()` calls `telemetryPublishThermal()`, setting
  `hasEacc`/`hasPacc`/`hasGpu`/`hasBatt = FALSE` and value `0` whenever the backing
  reading is invalid, `0xFFFFFFFF`, or stale. Zero °C is never fabricated.
- `PianoThermalService` publishes `CROSS_PROP_THERMAL_STATE`,
  `PIANO_PROP_THERMAL_PROFILE`, `PIANO_PROP_THERMAL_GPU_CEILING`,
  `PIANO_PROP_THERMAL_POLL_MS`, and `PIANO_PROP_THERMAL_VALID_MASK`, plus
  `PIANO_PROP_THERMAL_TEMP_{EACC,PACC,GPU,BATT}` only when the corresponding `has*` flag
  is `TRUE`.
- `callPlatformFunction(CROSS_PFN_THERMAL_PROFILE, ...)` accepts a pointer to a `UINT32`
  `ThermalProfile` (`0..2`) in Stage 3 (`ACTIVE`), recomputes the GPU ceiling, applies
  CPU SCMI ceilings, and refreshes published properties.

## Build & Host Tests

- `make -f scripts/piano/piano.mk Thermal`
- `bash scripts/check-device.sh --only Thermal --full`
- Exports (11): `piano_thermal_init`, `piano_thermal_reset`, `piano_thermal_bind_ops`,
  `piano_thermal_stage`, `piano_thermal_poll`, `piano_thermal_pressure`,
  `piano_thermal_profile`, `piano_thermal_set_profile`, `piano_thermal_gpu_ceiling_khz`,
  `piano_thermal_poll_period_ms`, `piano_thermal_snapshot`.
