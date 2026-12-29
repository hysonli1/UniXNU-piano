# package/core/Contracts architecture (L2.5)

Pure header-only cross-driver "Lego socket" contracts shared by L3 `drivers/<Mod>` and
L4 `services/<Mod>` without introducing compile-time dependencies between them.

- `DEPS := Common` (zero hardware, zero IOKit/XNU, zero heap, zero static constructors).
- Strictly follows `core/Common/types.h` discipline (`UINT*`/`INT*`/`BOOL`/`CHAR8`/`VOID`).
- Exports `piano_contracts_abi_version()`.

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
| `PowerTelemetryContract.h` | Truthful dual-pack battery/input/load accounting & cross-publisher consistency guard |
