# piano-top (L5 Userland Telemetry CLI)

Lightweight Plan C+ userland diagnostic CLI for **Xiaomi Pad 8 Pro (`piano`)**.
Under Plan C+ there is **no kernel framebuffer OSD HUD** (which would contend with DPU,
UBWC, and WindowServer scanout). Live telemetry is served from the L2.5 `Contracts`
fixed-struct lock-free SeqLock telemetry slot (`PowerTelemetryContract.h` + `Contracts.c`,
`< 192` B `.bss`, replacing the retired L0 `HwMonitor`) / L4 `ObserveSysctlContract` and
formatted truthfully here in userland via `PowerTelemetryContract.h`.

## Build & Test

```sh
make -C userland/piano-top clean all test
```

Build output lands in `out/userland/piano-top` (gitignored); `userland/piano-top/` never
contains compiled binaries.

## CLI Options

- `--input <file>` — read `key=value` telemetry snapshot from a file.
- `--stdin` — read `key=value` telemetry snapshot from standard input.
- `--sysctl <name>` — read snapshot from a macOS sysctl string (default: `machdep.piano.observe`).
- `--json` — emit valid JSON with `null` for unknown/unmeasured fields.
- `--self-test` — run built-in truthfulness and parsing self-tests.

## Supported `key=value` Schema

- Identity: `board`, `soc`
- Thermal & clocks: `temp.eacc_mc`, `temp.pacc_mc`, `temp.gpu_mc`, `temp.batt_mc`,
  `freq.gpu_khz`, `dark_idle.mask`
- Dual-pack power: `batt.source_known`, `batt.online`, `batt.pack0_mv`, `batt.pack0_ma`,
  `batt.pack1_mv`, `batt.pack1_ma`, `power.input_measured`, `power.input_mv`,
  `power.input_ma`, `power.contract_mv`, `power.contract_ma`

Truthfulness rules match `package/core/Contracts/PowerTelemetryContract.h`: negotiated PD
contracts are never substituted for measured IBUS input power, `system_load_mw` is hidden
when online without measured input, and unknown state never fabricates `0 W`.
