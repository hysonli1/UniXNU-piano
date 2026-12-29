# package/services/Policy (L4)

L4 system policy, Android/macOS dual-boot PMK8550 SDAM2 `BootMailbox`, and root-only
read-only `machdep.piano.observe` snapshot formatter for Xiaomi Pad 8 Pro (`piano`,
SM8750 "sun", macOS 27.3).

## Layer boundary

- `build.mk`: `DEPS := Common Contracts Qcom Board`, `PROBE_TYPES := cxx,c`,
  `STAGE := kernel`, `INCS := . core/Common core/Contracts core/Board soc/Qcom`,
  `SRCS := PolicyService.cpp PolicyHwAdapter.cpp`, `KERNEL_SRCS := xnu/PolicyXnu.cpp`,
  17 explicit `EXPORTS`.
- Zero `#include` of any `drivers/*` or sibling `services/*` file. Cross-driver input
  arrives only via L2.5 `Contracts/`, IORegistry properties (`CROSS_PROP_*`),
  `telemetryReadSnapshot()`, and `IOService::callPlatformFunction` names (`CROSS_PFN_*`).
- Zero static `SYSCTL_*` macros, zero `weak_import`, zero static constructors, zero heap
  allocation in `SRCS`, and `-Wframe-larger-than=2048` clean.

## Dual feature switches & SPMI0 EE0 ownership gate

Two independent switches in `FeatureSwitches.def` govern this module:

| Switch | Boot-arg | Controls |
| --- | --- | --- |
| `FEATURE_SW_POLICY` | `"piano-policy"` | `PolicyEngine`, `PianoPolicyService`, observe reads |
| `FEATURE_SW_MAILBOX` | `"piano-mailbox"` | `BootMailbox` SPMI0 `CHNLS` writes |

**Zero SPMI `CHNLS` reads or writes occur unless BOTH switches equal `DRV_STAGE_ACTIVE`
AND `qcomSpmiFindPpid()` confirms EE0 (`QCOM_SPMI_EE_AP`) owns PMK8550 SDAM2 PPID
`0x071`.** Even when `FEATURE_SW_POLICY == DRV_STAGE_ACTIVE`, setting
`FEATURE_SW_MAILBOX < DRV_STAGE_ACTIVE` leaves `BootMailbox` strictly read-only and skips
mapping window `[3]` (`CHNLS`).

`PolicyHwAdapter` enforces defense-in-depth under `QcomBusArbiter::spmiLock` with owner
tag `QCOM_ARBITER_TAG('M','B','O','X')`:

- `CORE`, `CNFG`, `INTR`: writes unconditionally blocked and counted.
- `OBSRVR`: only `EXT_READL` command words on observer `+0x00` offsets (stride `0x20`).
- `CHNLS`: blocked unless `writesEnabled_`, `chnlsBound_`, `sdam2Found_`,
  `sdam2Ee0Owned_`, channel page equals `sdam2Apid_`, and `CH_CMD` is a 1-byte
  `EXT_WRITEL` targeting exclusively the validated 2-byte slot `[offset, offset + 1]`.

## Dual-reference findings

### 1. `pmk8550.dtsi` (`sdam@7100`, PPID `0x071`)

Verified read-only against `refs/kernel/kernel_devicetree/qcom/pmk8550.dtsi`:

- `pmk8550_sdam_2: sdam@7100` sits under `qcom,pmk8550@0` (USID `0x0` -> PPID `0x071`).
- Occupied stock cells inside the `0x40..0x7F` nvmem window:
  - `0x48` (1 B, `bits = <1 7>`): `restart_reason` (2-byte slot rejects `0x47` and `0x48`).
  - `0x58` (1 B): `wr_thermal_flag`.
  - `0x59` (1 B): `xo_calib_data`.
  - `0x76..0x7B` (6 B): `alarm_log`.
- Default offset `0x50` (bytes `0x50..0x51`) is collision-free in `pmk8550_sdam_2`.
  (`usb_mode@50` resides in `pmk8550_sdam_71` at `0xB600`, not `sdam@7100`.)
- `isSdam2OffsetValid()` enforces `[0x40, 0x7E]` and rejects every byte overlapping
  `0x48`, `0x58`, `0x59`, or `0x76..0x7B`.

### 2. Clean-room BSD policy & Android/macOS dual-boot mailbox

Informed by the BSD-2-Clause-Patent `Sm8750Policy/Policy.h`, `ErhaiBootMailbox.cpp`,
`BootInventory.h`, and `handoff.h` references (no GPL/PolyForm code copied):

- **Android + macOS dual-boot only**: valid targets are `NONE` (0, clear), `ANDROID` (1),
  `MACOS` (2), `MENU` (4), and `FASTBOOT` (5). Target value `3` and any other OS names are
  explicitly rejected; `decodeInstalledOsMask()` strips all bits outside
  `PIANO_BOOT_OS_DUAL_MASK` (`BIT(1) | BIT(2)`).
- **Paired-byte invariant**: active requests encode `[target, ~target]` (writing `~target`
  first so a torn write never decodes as valid); clear writes `[0x00, 0x00]` (value byte
  first). Any unpaired bytes or unsupported targets decode truthfully as `NONE` with
  `corrupted = TRUE`.
- **Privilege & power-off safety**: `requestNext` / `clearPending` require
  `callerPrivAllowed(&creds, CALLER_PRIV_CONSOLE)`. `handleSystemWillPowerOff()` clears
  pending `FASTBOOT` only when writable & EE0-owned so cold boot does not trap in
  fastboot.

### 3. `userland/piano-top/piano-top.c` observe schema match

`piano_observe_read()` formats snapshots via `telemetryFormatObserveKv()` (L2.5
`Contracts.c`) into a static `.bss` 64 KiB buffer (`gObserveBuf[OBSERVE_TEXT_MAX_BYTES]`,
never placed on the 2048 B stack). All 19 keys match `userland/piano-top/piano-top.c`
byte-for-byte:

`board`, `soc`, `temp.eacc_mc`, `temp.pacc_mc`, `temp.gpu_mc`, `temp.batt_mc`,
`freq.gpu_khz`, `dark_idle.mask`, `batt.source_known`, `batt.online`, `batt.pack0_mv`,
`batt.pack0_ma`, `batt.pack1_mv`, `batt.pack1_ma`, `power.input_measured`,
`power.input_mv`, `power.input_ma`, `power.contract_mv`, `power.contract_ma`.

Access is gated by `observeTextAccessAllowed(isRoot, isWrite)` (strictly root-only,
read-only). Passing `outBuf == NULL` returns the required byte length including NUL,
matching `sysctlbyname("machdep.piano.observe", NULL, &sz, NULL, 0)`.

## PolicyEngine state machine

- **Inputs**: `lidClosed` (`CROSS_PROP_KEYBOARD_HALL`, `0` = closed / `1` = open),
  `keyboardAttached` (`CROSS_PROP_KEYBOARD_ATTACHED`), `displayOn`
  (`CROSS_PROP_DISPLAY_POWER`), `acKnown`/`acOnline` (from `telemetryReadSnapshot()`),
  `lpmEnabled`, `thermalPressure` (`CROSS_PROP_THERMAL_STATE`), `powerKeyPressed`/held
  duration, `sleeping`, `sleepCapable`, `wakeMask`, `externalDisplay`, and optional
  thermal / battery-guard GPU ceilings.
- **Outputs**: `clamshellSleepAllowed`, `requestSleepNow`, `requestDisplayWake`,
  `thermalProfile` (`0 = balanced`, `1 = power_saver`, `2 = performance`),
  `gpuCeilingKhz` (min-wins `CeilingArbiter` using `CEILING_SLOT_POLICY_LPM`),
  `darkIdleMask` (`DARK_IDLE_*`, published at Stage 3 via `telemetryPublishDarkIdle()`).
- **Platform functions**: handles `CROSS_PFN_SLEEP_CANCEL`, `CROSS_PFN_PERF_INPUT`,
  `PIANO_PFN_POLICY_POWER_KEY`, and `PIANO_PFN_POLICY_OBSERVE`.

## Stage ladder & `BootstrapDevices.def` nub contract

Matches `PianoBoardNub` `"xiaomi,piano-policy"` (property `"sdam-mailbox" = "pmk8550-sdam2"`):

- `[0]` `QCOM_SOC_SPMI_CORE_BASE` (`QCOM_SOC_SPMI_CORE_SIZE`) — mandatory
- `[1]` `QCOM_SOC_SPMI0_CNFG_BASE` (`QCOM_SOC_SPMI_CNFG_SIZE`) — mandatory
- `[2]` `QCOM_SOC_SPMI_OBSRVR_BASE` (`QCOM_SOC_SPMI_OBSRVR_SIZE`) — mandatory
- `[3]` `QCOM_SOC_SPMI_CHNLS_BASE` (`QCOM_SOC_SPMI_CHNLS_SIZE`) — optional, mapped only
  when both switches are `DRV_STAGE_ACTIVE`

| Stage (`piano-policy`) | Behaviour |
| --- | --- |
| 0 `INERT` (default) | `probe()` returns `nullptr`, `start()` returns `false`, ZERO `mapDeviceMemoryWithIndex()` calls |
| 1 `SURVEY` | Maps `[0..2]` only; read-only PPID `0x071` discovery + pending read; no telemetry mutation |
| 2 `INIT` | `PolicyEngine` initialized; `BootMailbox` strictly read-only; no telemetry mutation |
| 3 `ACTIVE` | Full policy coordination + dark-idle publish + observe reads; mailbox writes only when `piano-mailbox=3` AND EE0 owns PPID `0x071` |

`stop()` and `free()` disable writes, reset state, unbind ops, reset `HwAdapter`, and
release every `IOMemoryMap`.

## Files

| File | Role |
| --- | --- |
| `build.mk` | Module build manifest (17 exports, no optional/weak sources) |
| `PolicyService.h` | C11/C++20 C ABI, constants, enums, structs, ops table |
| `PolicyEngine.h` | Pure portable policy state machine (`CeilingArbiter`, `DARK_IDLE_*`) |
| `BootMailbox.h` | Pure Android/macOS dual-boot PMK8550 SDAM2 paired codec |
| `PolicyService.cpp` | Static `.bss` service state + 64 KiB observe buffer + C ABI |
| `PolicyHwAdapter.h/.cpp` | SPMI0 v7 + `QcomBusArbiter` (`'MBOX'`) defense-in-depth adapter |
| `xnu/PolicyXnu.h/.cpp` | `PianoPolicyService : IOService` wrapper |
| `tests/policy_test.cpp` | Host ASan/UBSan suite for engine, mailbox, adapter, observe schema |
| `tests/policy_xnu_test.cpp` | Host ASan/UBSan suite for `PianoPolicyService` (`mock_xnu`) |
| `tests/run-host-tests.sh` | Host test entry point via `scripts/piano/host-test-common.sh` |
