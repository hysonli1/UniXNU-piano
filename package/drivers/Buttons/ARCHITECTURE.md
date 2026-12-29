# package/drivers/Buttons (L3)

Strictly read-only SPMI0 observer driver for the three physical buttons on Xiaomi Pad 8 Pro
(`piano`, SM8750 "sun", macOS 27.3). `ButtonsDriver.cpp` exports the C ABI;
`ButtonsProtocol.h` contains the portable hardware constants, key decoder, per-key
debounce state machine, adaptive poll scheduler, HID Consumer Control descriptor/codec,
and `Controller`. `ButtonsHwAdapter.{h,cpp}` binds that ABI to L1 `QcomSpmiV7` and
`QcomBusArbiter` (zero IOKit), and `xnu/ButtonsXnu.{h,cpp}` provides the XNU `IOService`
wrapper (`PianoButtonsService`).

## Hardware wiring (SM8750 SPMI0, read-only)

| Button | PMIC peripheral | SPMI0 SID / Base | PPID | Register | Bit / Polarity | HID Usage (`0x0C`) |
| --- | --- | --- | --- | --- | --- | --- |
| Power (`KPDPWR`) | PMK8550 `pon_hlos` | SID 0 / `0x1300` | `0x013` | `INT_RT_STS` (`0x10`) | Bit 7 (`0x80`), active high | Power (`0x30`), report bit 0 |
| Vol- (`RESIN`) | PMK8550 `pon_hlos` | SID 0 / `0x1300` | `0x013` | `INT_RT_STS` (`0x10`) | Bit 6 (`0x40`), active high | Volume Decrement (`0xEA`), report bit 2 |
| Vol+ (`GPIO6`) | PM8550 `pm8550_gpios` gpio6 | SID 1 / `0x8D00` | `0x18D` | `INT_RT_STS` (`0x10`) | Bit 0 (`0x01`), active low | Volume Increment (`0xE9`), report bit 1 |

Startup survey reads the following side-effect-free registers (all strictly read-only):

- PMK8550 PON (`0x013`): `TYPE` (`0x04`), `SUBTYPE` (`0x05`), `INT_RT_STS` (`0x10`)
- PM8550 GPIO6 (`0x18D`): `TYPE` (`0x04`), `SUBTYPE` (`0x05`), `INT_RT_STS` (`0x10`),
  `MODE_CTL` (`0x40`), `EN_CTL` (`0x46`)

`ButtonsSurvey.readMask` records which of those 8 reads succeeded (`0xFF` when all eight
responded). Survey validity requires an SPMI v7 arbiter, both PPIDs discovered (preferring
EE 0 ownership), and both `INT_RT_STS` reads succeeding.

## Strictly read-only SPMI0 & `QcomBusArbiter` contract

- `ButtonsBusOps` exposes no write callbacks (`probeArbiter`, `findPpid`, `readReg` only).
- `ButtonsHwAdapter` serializes discovery (`qcomSpmiProbe`, `qcomSpmiFindPpid`) and stable
  reads (`qcomArbiterSpmiReadStable`) under `QcomBusArbiter::spmiLock` with owner tag
  `QCOM_ARBITER_TAG('B','T','N','S')`. When no test arbiter is injected, it defaults to
  `qcomBusArbiterGlobal()`.
- The internal `QcomSpmiIo` wrapper blocks every write except an `EXT_READL` command word
  written to an EE 0 `OBSRVR` channel command register (`+0x00`, stride `0x20`). Writes to
  `CORE`, `CNFG`, `CHNLS`, `INTR`, non-command `OBSRVR` offsets, bus `!= 0`, or non-read
  opcodes are rejected and counted in `blockedWrites()`.
- `spmiIo_.ctx` is always the `HwAdapter *` in both `bind()` and `bindIo()` modes so
  `qcomArbiterSpmiReadStable` passes the right context pointer to the clock and delay
  callbacks.
- Production `bind()` requires `CORE >= 0x3000`, `CNFG >= 0x4000`, `OBSRVR >= 0x80000`,
  and optionally binds `INTR >= 0x10000`. Every MMIO read/command store is 4-byte aligned
  and bounds-checked before dereferencing memory.

## Debounce, first-release arming, and adaptive polling

- **Per-key debounce (`32 ms`)**: `Power`, `Vol+`, and `Vol-` each maintain independent
  `candidate`, `stable`, `armed`, `primed`, `settled`, and `sinceMs` state so bouncing or
  chording one key never resets another key's timer.
- **First-release arming**: a key held down at boot (or in its first settled state) is not
  reported until it has settled released at least once.
- **Bus-fault release**: an unreadable sample (`busValid == FALSE`) counts as all keys up;
  transient faults shorter than `32 ms` preserve held keys, while faults lasting `>= 32 ms`
  release them cleanly instead of leaving keys stuck down.
- **Backwards timestamp safety**: if `nowMs < sinceMs`, the candidate timer restarts at
  `nowMs` without unsigned underflow.
- **Adaptive polling**: `10 ms` active interval while any key is down, debouncing, or
  unsettled, and for `1000 ms` hold after the last busy sample; otherwise the idle period
  from `FEATURE_PARAM_BUTTONS_IDLE_MS` (`"piano-buttons-idle"`, default `40 ms`, clamped
  and validated `10..200 ms`).

## HID Consumer Control report

27-byte HID 1.11 Consumer Control descriptor (`kButtonsHidDescriptor`, page `0x0C`,
usage `0x01`, no report ID) and 1-byte report:

- Bit 0: Power (`0x30`)
- Bit 1: Volume Increment (`0xE9`)
- Bit 2: Volume Decrement (`0xEA`)
- Bits 3..7: constant padding

Identity: non-Apple vendor `0x1AF4`, product `0x5042` (`'PB'`), location `0x5042544E`
(`'PBTN'`), product string `"Piano Buttons"`, transport `"SPMI"`.

## Stage ladder (`FeatureSwitches.def`)

| Stage | Boot-arg (`piano-buttons`) | Behaviour | `poll()` |
| --- | --- | --- | --- |
| 0 `INERT` (default) | `0` | `piano_buttons_init()` returns `TRUE` immediately with zero bus accesses; XNU `probe()` returns `nullptr` without mapping | `FALSE` |
| 1 `SURVEY` | `1` | Runs read-only arbiter probe, PPID discovery, and 8-register survey; returns `TRUE` if `ops->readReg` is bound | `FALSE` |
| 2 `INIT` | `2` | Requires valid survey (v7 arbiter, both PPIDs, both `INT_RT_STS`); reverts to `INERT` on failure | `FALSE` |
| 3 `ACTIVE` | `3` | Validated survey + debounced polling and HID report publication | `TRUE` |

## XNU `IOService` wrapper (`xnu/ButtonsXnu.{h,cpp}`, `KERNEL_SRCS`)

Matches `PianoBoardNub` `"xiaomi,piano-buttons"` (`package/services/Bootstrap/BootstrapDevices.def`):

- Window 0: `QCOM_SOC_SPMI_CORE_BASE` (`0x3000`, required)
- Window 1: `QCOM_SOC_SPMI0_CNFG_BASE` (`0x4000`, required)
- Window 2: `QCOM_SOC_SPMI_OBSRVR_BASE` (`0x80000`, required)
- Window 3: `QCOM_SOC_SPMI0_INTR_BASE` (`0x10000`, optional)

`probe()` returns `nullptr` at Stage 0 with zero `mapDeviceMemoryWithIndex()` calls.
`start()` refuses Stage 0, verifies window lengths before mapping, binds `HwAdapter`
(defaulting to `qcomBusArbiterGlobal()`, with `setArbiter()` available for host tests),
runs `piano_buttons_init()`, publishes `HIDDescriptor`, HID identity, survey metadata, and
initial report/key-mask/next-poll properties, and calls `registerService()`. `pollOnce()`
executes one Stage 3 poll cycle and refreshes dynamic properties. `stop()`/`free()` reset
the driver, unbind ops, reset the adapter, and release every `IOMemoryMap`.

## Reference comparison & observed discrepancies

Facts were cross-checked against open-source Linux kernel/DT sources
(`pm8941-pwrkey.c`, `pinctrl-spmi-gpio.c`, `pmk8550.dtsi`, `pm8550.dtsi`,
`sm8750-xiaomi-common.dtsi`, `sun-pmic-overlay.dtsi`) and BSD-2-Clause-Patent macOS
references (`ErhaiButtons`, `mccding/PianoInput`). No GPL or PolyForm code was copied.

1. **Volume Up / Volume Down assignment**: `sm8750-xiaomi-common.dtsi` and `pmk8550.dtsi`
   wire PON bit 6 (`RESIN`) to `KEY_VOLUMEDOWN` and PM8550 GPIO6 (active low) to
   `KEY_VOLUMEUP`. `ErhaiButtons` (a different board) swaps them (`pon_vol_up_bit = 0x40`,
   `gpio_vol_down_bit = 0x01`). `mccding/PianoInput` matches `piano`'s DT, as does this
   driver.
2. **PON register generation & write policy**: `pm8941-pwrkey.c` uses `PON_GEN3_KPDPWR_N_SET`
   (`BIT(7)`) / `PON_GEN3_RESIN_N_SET` (`BIT(6)`) for `qcom,pmk8350-pwrkey` / `-resin`
   (legacy gen1/gen2 used bits 0/1), disables `PS_HOLD` and HW debounce writes, and reads
   HW debounce from `pon_pbs@0x800`. `ErhaiButtons` writes PMIC interrupt registers over
   `CHNLS`. This driver stays strictly read-only on `OBSRVR` with `32 ms` software debounce
   (matching `debounce-interval = <32>` in `sm8750-xiaomi-common.dtsi`).
3. **Boot-held key handling**: `pm8941-pwrkey.c` synthesizes a press if a release IRQ
   arrives without a prior press (`!last_status && !sts`). Both macOS references and this
   driver instead apply first-release arming and treat bus faults as all-keys-up.
4. **Debounce isolation**: `ErhaiButtons` uses a single combined byte debounce state across
   all three keys; `mccding/PianoInput` and this driver track each key independently.
5. **Service boundary**: unlike the standalone `IOHIDDevice`-embedding references, this L3
   module stays a minimal `IOService` wrapper matching `PianoBoardNub` (same pattern as
   `Backlight` and `Touch`), with zero `SYSCTL_*` macros and `pollOnce(nowMs)` for the
   timer/HID consumer.

## Build & tests

- `build.mk`: `DEPS := Common Contracts Qcom Board`, `PROBE_TYPES := cxx,c`,
  `SRCS := ButtonsDriver.cpp ButtonsHwAdapter.cpp`, `KERNEL_SRCS := xnu/ButtonsXnu.cpp`,
  12 explicit `EXPORTS`.
- `tests/run-host-tests.sh` (via `scripts/piano/host-test-common.sh`): C11/C++20 probes,
  freestanding `-O2` compile + zero-ctor + zero-`weak_import` + `archive-gate.sh` check,
  and ASan/UBSan execution of `buttons_test` (driver + adapter + `QcomSpmiV7` +
  `QcomBusArbiter`) and `buttons_xnu_test` (`PianoButtonsService` against
  `scripts/piano/mock_xnu`).
