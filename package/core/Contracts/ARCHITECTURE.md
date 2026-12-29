# package/core/Contracts architecture (L2.5)

Pure header-only cross-driver "Lego socket" contracts shared by L3 `drivers/<Mod>` and
L4 `services/<Mod>` without introducing compile-time dependencies between them.

- `DEPS := Common` (zero hardware, zero IOKit/XNU, zero heap, zero static constructors).
- Strictly follows `core/Common/types.h` discipline (`UINT*`/`INT*`/`BOOL`/`CHAR8`/`VOID`).
- `SRCS := Contracts.c`; exports `contracts_abi_version()` plus the boot-args store
  and the fixed-struct telemetry slot.
- `FeatureSwitches.def` is the single source of truth for the stage/param switch enums,
  boot-arg keys, module names and defaults/ranges (`BootArgsContract.h` includes it).

| Header | Purpose |
| --- | --- |
| `DmaContract.h` | 16 KiB CPU vs 4 KiB device/SMMU page distinction & alignment helpers |
| `TimeContract.h` | Awake vs continuous sleep-safe clock domains, freshness & exec-context rules |
| `BootArgsContract.h` | 896/1023 B legacy vs 4 KiB ADT tail boot-args merge & L3 `0/1/2/3` stage ladder |
| `CallerPrivilegeContract.h` | Unified `ANY` / `CONSOLE` / `ROOT` / `PLATFORM_ENTITLED` caller gating |
| `CrossDriverContract.h` | Standard property/PFN names, min-wins ceiling arbiter, dark-idle, panel variant & storage mode |
| `ObserveSysctlContract.h` | Root-only read-only 64 KiB bounded diagnostic snapshot formatter |
| `HidSensorContract.h` | 6 Apple Silicon IOHID sensor descriptors, TSENS `0xFFFFFFFF` rejection & 16.16 fixed encoding |
| `SmcBridgeContract.h` | Fail-closed `AppleSMC` contract (`MSHP`/`CHLS`/`BSCL`/`BSEC`/`BSEI`, `usb-c-smc-pwr` guard) |
| `PowerTelemetryContract.h` | Truthful dual-pack battery/input/load accounting, cross-publisher consistency guard, and the lightweight fixed-struct SeqLock telemetry slot |
| `AdspContract.h` | Fixed-size ADSP/QRTR/USB-C health, server, port-event and connector-snapshot contract (`adspHealthIsUsable`) |
| `FeatureSwitches.def` | X-Macro truth for 21 stage switches and 14 bounded param switches |

## Lightweight fixed-struct telemetry slot

The retired L0 `HwMonitor` string-table bus is replaced by one statically allocated
`TelemetrySnapshot` in `Contracts.c` (zero heap, zero static constructors, fixed
fields only, no string-table matching).  The slot plus its 1-byte TAS spinlock stay under
192 bytes of `.bss`.

- **Writer protocol.** Acquire the 1-byte TAS spinlock (`__atomic_test_and_set`,
  ACQUIRE) → increment `seq` to odd with a RELEASE store plus a RELEASE fence → update
  the fixed fields → increment `seq` to even with a RELEASE store → release the lock
  (`__atomic_clear`, RELEASE).
- **Reader protocol.** `telemetryReadSnapshot()` retries at most 64 times: ACQUIRE
  load `s1`; if odd, retry; copy the struct; ACQUIRE fence; ACQUIRE load `s2`; accept when
  `s1 == s2`.  `out == NULL` or a snapshot that never stabilises returns FALSE (with `*out`
  zeroed), never a torn snapshot.
- **Writers.** `telemetryReset`, `telemetryInitIdentity` (bounded 15-char
  board/soc strings, `identityValid` only for two non-empty strings),
  `telemetryPublishThermal` (all four channels; `has* == FALSE` clears the value),
  `telemetryPublishGpuFreq` (invalid clears the value), `telemetryPublishDarkIdle`,
  and `telemetryPublishPower` (NULL clears the sample).  Each publish stamps
  `updatedContinuousUs`.
- **Observe formatter.** `telemetryFormatObserveKv()` reads a snapshot and emits the
  exact `key=value\n` schema parsed by `userland/piano-top/piano-top.c`: `board`, `soc`,
  `temp.eacc_mc`, `temp.pacc_mc`, `temp.gpu_mc`, `temp.batt_mc`, `freq.gpu_khz`,
  `dark_idle.mask`, `batt.source_known`, `batt.online`, `batt.pack0_mv`,
  `batt.pack0_ma`, `batt.pack1_mv`, `batt.pack1_ma`, `power.input_measured`,
  `power.input_mv`, `power.input_ma`, `power.contract_mv`, `power.contract_ma`.
  It returns the bytes written (excluding NUL) and sets `*outOverflow` when the buffer is
  too small (or NULL/zero capacity); the output is always NUL-terminated when `cap > 0`.
- **Truthfulness.** `board`/`soc` are omitted unless `identityValid`; `temp.*` is omitted
  when its `has*Temp` flag is FALSE; `freq.gpu_khz` is omitted when `!hasGpuFreq`;
  `batt.pack0_*` / `batt.pack1_*` are omitted when the pack is invalid;
  `power.input_{mv,ma}` are omitted when `!inputMeasured`.  Unknown power state never
  fabricates measured input power.

## Verification

- Host suite: `bash package/core/Contracts/tests/run-host-tests.sh` — C11/C++20 header
  probes, `contracts_test` (including telemetry layout, bounded identity copy, sequence
  increments, truthfulness omissions, exact `piano-top` schema, overflow boundaries and a
  concurrent writer/reader tear check), plus the production `-O2 -Wframe-larger-than=2048`
  compile and archive gate (sole member `prod_Contracts.o`, 0 static constructors, 13
  exports: `contracts_abi_version`, `bootArgsStoreInit`,
  `bootArgsLookupU64`, `featureGetStage`, `featureGetParam`,
  `telemetryReset`, `telemetryInitIdentity`, `telemetryPublishThermal`,
  `telemetryPublishGpuFreq`, `telemetryPublishDarkIdle`,
  `telemetryPublishPower`, `telemetryReadSnapshot`,
  `telemetryFormatObserveKv`).
- The test also compiles `Common/debug/DebugUtil.cpp` without the deleted
  legacy core boot-args header, proving the boot-arg format constants now live in `DebugUtil.h`.
