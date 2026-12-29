# package/core/Common architecture (L0)

## 1. Responsibility and boundaries

`package/core/Common` is the repository's **Layer 0** base library (`libCommon.a`).  It depends
on no other piano module and never includes headers from `OsProfile` (L0.5), `Qcom` (L1),
`Board` (L2) or `drivers/*` (L3+).  It has **no IOKit/XNU headers** on the host: kernel
seams are weak symbols (`piano_bootarg_u64`, `piano_console_log_write`, `piano_panic_hook`)
or callbacks installed by upper layers (`pianoMmioSetMapper`, `DebugUtil::SetOutput`).

**Plan C+ `hwmonitor/` (out-of-band diagnostic track).**  `package/core/Common/hwmonitor/`
is active in `libCommon.a` as the lightweight lock-free SeqLock telemetry table
(`HwMonitor.{h,cpp}`) and cross-boot `SHPREV01` snapshot encoder (`PrevLog.{h,cpp}`).
It deliberately has **NO framebuffer OSD HUD** (to avoid competing with DPU, UBWC, and
WindowServer scanout); end-user telemetry uses L2.5 `Contracts/` and L5 `userland/piano-top/`.

## 2. Directory and compilation units

`build.mk` produces `libCommon.a` through `scripts/piano/piano.mk` and
`scripts/piano/module.mk`.  `PROBE_TYPES := cxx,c` checks that `types.h` resolves and
compiles as both C11 and C++20 before any object is built.

| Path | Responsibility |
|---|---|
| `types.h` | Existing single source of fixed-width types (`UINT8..64`, `INT8..64`, `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`, `OFFSET`, `BIT()`, `MASK()`, `ARRAY_SIZE()` and alignment helpers). Do not overwrite it. |
| `PianoCoreBootArgs.h` | `piano-*` boot-arg keys, core feature bits, log-level key format, and the 1023-byte legacy `kern.bootargs` truncation boundary. |
| `mmio/PianoMmio.{h,cpp}` | Callback-based MMIO windows: cache-mode defaults, bounds/alignment checks, 32/64-bit accessors, TAS RMW lock, masked polling, three-state idempotent mapping, host binding. |
| `time/PianoTime.{h,cpp}` | CNTVCT_EL0/CNTFRQ_EL0 (19.2 MHz) reads and split-arithmetic ns/us/ms conversions; deterministic host mock. |
| `debug/DebugTags.def`, `debug/TraceEvents.def` | X-Macro truth for module/submodule tags and trace event ids. |
| `debug/DebugUtil.{h,cpp}` | `DebugUtil` logging framework: per-module/level 64-bit submodule masks, boot-arg override, output callback, `log.*` commands. |
| `debug/DebugTrace.{h,cpp}` | 4096 x 40 B static trace ring, RELEASE/ACQUIRE publication, snapshot/dump, `TRACE_*` macros. |
| `debug/DebugConsole.{h,cpp}` | Line router: `log.*`, then `trace.*`, then the command-family registry. |
| `debug/PianoCmdRegistry.{h,cpp}` | Fixed-capacity, heap-free command-family registry (`piano_cmd_*`): longest prefix wins, fallback matchers, lock released before callbacks. |
| `init/PianoInitTable.{h,cpp}` | 64-slot, 7-level (`PIANO_INIT_L0_CORE`..`PIANO_INIT_L6_LATE_GPU`) boot hook registry; mandatory/optional entries, each runs once in `(level, priority, reg_order)`. |
| `fs/PianoFatFs.{h,c}` | Read-only FAT32 (and FAT16) volume reader driven by a 4 KiB block callback: mount, path lookup, file read, directory walk. No heap, no globals, 4 KiB scratch buffer lives in `PianoFatVolume`. |
| `fs/PianoSha256.{h,c}` | Freestanding FIPS 180-4 SHA-256 implementation with constant-time digest compare (`piano_sha256_*`). |
| `fs/PianoFirmware.h` | Header-only firmware descriptor contract (`PianoFirmwareReader`) with FAT/in-memory adapters, source-kind enum, split-image helpers, and streaming `pianoFirmwareVerifySha256()`. |
| `bootlog/BootLog.{h,cpp}` | 4 KiB byte ring buffer + 16 checkpoint records; no I/O, no heap; `boot_log_*` C ABI for a later UFS writer. |
| `hwmonitor/HwMonitor.{h,cpp}` | Plan C+ 32-slot SeqLock telemetry bus (TAS writer spinlock, lock-free readers, `hwmon.*` console handler; **NO framebuffer OSD HUD**). |
| `hwmonitor/PrevLog.{h,cpp}` | Cross-boot `SHPREV01` snapshot encoder/validator over `BootLog` with IEEE 802.3 CRC32. |
| `tests/common_test.cpp`, `tests/run-host-tests.sh` | Host test suite and its self-contained build script (`-Wall -Wextra -Werror`, plus non-ASan `-Wframe-larger-than=2048` production probe). |

`build.mk` export gate (`EXPORTS`): `piano_fat_mount`, `piano_sha256_buffer`,
`piano_init_register`, `piano_cmd_register`, `piano_console_handle_command`,
`pianoMmioMapOnce`, `pianoTimeNowTicks`, `boot_log_init`, `boot_log_checkpoint`,
`hw_mon_init`, `hw_mon_publish`, `hw_mon_read`, `piano_prev_log_pack`,
`piano_prev_log_validate`.  `DEBUG_SHELL_SRCS` (`DebugTrace.cpp`, `DebugConsole.cpp`,
`PianoCmdRegistry.cpp`) is optional in lean kernel builds; `DebugConsole` routes `hwmon.*`
one-way into always-present `HwMonitor`.

## 3. Data flow and concurrency

- **Logging.** `DebugUtil::eff[MODULE_MAX][LVL_COUNT]` is an `alignas(64)` table of 64-bit
  submodule masks (zero by default).  `SetMask` also stores the configured value in
  `saved_`; `Enable(false)` clears `eff` and `Enable(true)` restores it.  `ApplyBootArgs`
  queries `piano-log-<argName>-<v|d|i|w|e>`; on the host a lookup table is installed with
  `DebugUtil::SetBootArgLookup`.  `LogPrint` formats into a fixed 512-byte stack buffer and
  hands the text to the installed `OutFn` (default: weak `piano_console_log_write`, or
  `stderr` on a host build).
- **Tracing.** `DebugTrace::Record` allocates a sequence with `__atomic_add_fetch`, clears
  the target slot's `seq` to 0, fills the 40-byte record and publishes `seq` with a RELEASE
  store.  `Snapshot`/`LoadSlot` re-read `seq` with ACQUIRE after copying; a torn record is
  skipped.  `Enable(false)` never clears the ring; `Clear()` is for a stopped tracer.
- **Command path.** `DebugConsole::HandleCommand` routes `log.*` to `DebugUtil`,
  `trace.*` to `DebugTrace` and everything else to `piano_cmd_dispatch`.  The registry uses a
  one-byte TAS spinlock; it snapshots candidates under the lock and always releases the lock
  before invoking a handler or emit callback (handlers may register/unregister).
- **Init table.** The 64-slot `.bss` table is guarded by a one-byte TAS lock; `run_level`
  marks the chosen slot running, **drops the lock**, calls the hook, then reacquires it to
  mark the slot ran.  Hooks may register new entries or query the table.  An entry runs at
  most once; `OPTIONAL` allows a NULL hook to be skipped cleanly at registration.
- **MMIO.** `pianoMmioMapOnce` uses an `UNMAPPED -> MAPPING -> READY` atomic CAS with a
  bounded spin.  A window maps one `(phys, bytes)` range for its lifetime; a failed map
  returns to `UNMAPPED` and may be retried.  Accessors validate width and bounds (subtraction,
  not addition) and alignment; RMW helpers take an optional caller-owned `PianoMmioLock`
  held across the read-modify-write and the barrier.
- **FAT32 / firmware.** The reader is reentrant and stateless: all state is in
  `PianoFatVolume` (caller-owned) and each read goes through `PianoFatReadBlocks`.  Directory
  scanning uses a 512-byte stack window, so nesting a firmware load stays modest on a 16 KiB
  kernel stack.  Long names are decoded from LFN entries (ASCII subset); names are
  case-insensitive.
- **Bootlog.** `boot_log_append` writes bytes into the caller's `BootLog` storage; when the
  ring is full it overwrites the oldest byte and bumps `dropped`.  `boot_log_peek` always
  exposes the retained bytes oldest-first.  `boot_log_checkpoint` stores `(tag, value, ring
  position, totals, tick)` in a 16-entry ring; `boot_log_get_checkpoint(seq == 0)` returns
  the newest.  Both paths are single-writer by contract.

## 4. Boot arguments and logging switches

| Boot argument | Default | Meaning |
|---|---|---|
| `piano-core=<hex>` | `0` | Core feature bits: `BIT(0)` bootlog heartbeat, `BIT(1)` HUD (deprecated/unused under Plan C+). |
| `piano-log-<mod>-<v\|d\|i\|w\|e>=<hex64>` | absent | Per-module, per-level submodule mask; `<mod>` is the short arg name in `DebugTags.def`. |
| `piano-fb-console=<0\|1>` | platform choice | Early video-console mirror flag (stored by `DebugUtil::SetVideoConsole`). |
| `piano-hud-pos=<0..3>` | `0` | Deprecated/unused under Plan C+ (no kernel framebuffer OSD HUD). |
| `piano-bootlog=<0\|1>` | `0` | Enable the persistent bootlog writer (once wired). |
| `piano-bootlog-period-ms=<50..5000>` | `400` | Bootlog commit period. |

macOS 27's legacy `kern.bootargs` sysctl interface truncates the command line to a 1024-byte
buffer (1023 usable bytes + NUL).  Keep the total command line under
`PIANO_BOOTARG_LEGACY_TEXT_MAX` (1023) with headroom; arguments past the boundary are
silently lost.

## 5. Invariants and red lines

- **No heap, no static constructors** in L0: all file-scope state is zero/constant
  initialised (`.bss` / `.data`), no `new`/`malloc`, no `__GLOBAL__sub_I_*` or
  `__mod_init_func` entries.  `scripts/piano/module.mk` gates every object with `nm`/`otool`.
- **No raw fixed-width types** other than the typedefs in `types.h`: use `UINT*`, `INT*`,
  `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`, `OFFSET`; `uint8_t`/`size_t` etc. are forbidden in
  package sources (the gate in `scripts/piano/check-modules.py` enforces this).
- **No retired-board identifiers or comments** anywhere under `package/` or `scripts/piano/`.
- **`types.h` is not owned by this change**; do not overwrite it.  It remains the single
  definition of the base types and bit macros.
- **No framebuffer OSD HUD** in `hwmonitor/`: end-user telemetry goes through L2.5
  `Contracts/` and L5 `userland/piano-top/`.
- MMIO windows default to cache-inhibit; out-of-range cache modes also fall back to it.
  `pianoMmioRd32*` returns 0 for rejected accesses — call `pianoMmioAccessOk()` first when
  zero is ambiguous.
- `DebugTags.def` module order and existing submodule bit numbers are ABI; append only.
- `TraceEvent` is exactly 40 bytes with `seq` at +36; the layout is a host-decoder contract.

## 6. Verification and troubleshooting

- **Host suite** (Apple clang 17, x86_64 or arm64):
  `bash package/core/Common/tests/run-host-tests.sh`
  builds `common_test.cpp` with `-std=c++20 -Wall -Wextra -Werror` (and the C11 `types.h`
  probe), covering MMIO, time, DebugUtil, DebugTrace, the command registry, the init table,
  the FAT32 reader, BootLog, SHA-256 + firmware verification, Plan C+ HwMonitor, and PrevLog.
- **Whole-device gate**: `bash scripts/check-device.sh` runs `check-modules.py`, the
  `../UniXNU` cleanliness check, builder/gate unit tests, and every `package/**` and
  `userland/**/tests/run-host-tests.sh` suite.
- **Kernel build (once a compiler config exists)**: `make -f scripts/piano/piano.mk Common`
  (or `OsProfile`, `Qcom`, `Board`, `Contracts`, `list`, `clean-Common`).  A kernel build
  passes its SDK flags through `PIANO_CFLAGS`/`PIANO_CXXFLAGS`/`PIANO_DEFINES`; the default
  is a host smoke build.
- **Console**: `log.list`, `log.status`, `log.level <mod> <v|d|i|w|e> <hex64>`,
  `log.enable <0|1>`, `trace.on|off|clear|status|dump [N]`, `hwmon.status|dump|help`.
