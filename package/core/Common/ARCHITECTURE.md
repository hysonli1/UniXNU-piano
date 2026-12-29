# package/core/Common architecture (L0)

## 1. Responsibility and boundaries

`package/core/Common` is the repository's **Layer 0** base library (`libCommon.a`).  It depends
on no other piano module and never includes headers from `OsProfile` (L0.5), `Qcom` (L1),
`Board` (L2) or `drivers/*` (L3+).  It has **no IOKit/XNU headers** on the host: kernel
seams are weak symbols (`piano_bootarg_u64`, `piano_console_log_write`, `piano_panic_hook`)
or callbacks installed by upper layers (`DebugUtil::SetOutput`).

L0 is intentionally slim.  The former `mmio/`, `debug/DebugTrace.*`, `hwmonitor/` and
`PianoCoreBootArgs.h` units were retired in the R1–R2 foundation refactor.  End-user
telemetry now lives in the L2.5 fixed-struct SeqLock slot in
`package/core/Contracts/PowerTelemetryContract.h` (no string-table bus, no framebuffer OSD
HUD), and `userland/piano-top/` consumes its `key=value` schema.

## 2. Directory and compilation units

`build.mk` produces `libCommon.a` through `scripts/piano/piano.mk` and
`scripts/piano/module.mk`.  `PROBE_TYPES := cxx,c` checks that `types.h` resolves and
compiles as both C11 and C++20 before any object is built.  Include paths are
directory-prefixed (`#include "time/ArchTimer.h"`) so case-insensitive host filesystems
cannot collide with flat `-I` search paths.

| Path | Responsibility |
|---|---|
| `types.h` | Existing single source of fixed-width types (`UINT8..64`, `INT8..64`, `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`, `OFFSET`, `BIT()`, `MASK()`, `ARRAY_SIZE()` and alignment helpers). Do not overwrite it. |
| `debug/DebugUtil.{h,cpp}` | `DebugUtil` logging framework: per-module/level 64-bit submodule masks, boot-arg override, output callback, `log.*` commands. Also owns the boot-arg format constants (`PIANO_BOOTARG_LEGACY_TEXT_MAX` = 1023, `PIANO_BOOTARG_LEGACY_BUFFER_MAX` = 1024, `PIANO_BOOTARG_KEY_MAX` = 40, `PIANO_BOOTARG_LOG_PREFIX`, `PIANO_BOOTARG_LOG_LEVEL_{V,D,I,W,E}`). |
| `debug/DebugTags.def` | X-Macro truth for module/submodule tags. |
| `debug/DebugConsole.{h,cpp}` | Line router: `log.*` to `DebugUtil`, everything else to the command-family registry. |
| `debug/CmdRegistry.{h,cpp}` | Fixed-capacity, heap-free command-family registry (`piano_cmd_*`): longest prefix wins, fallback matchers, lock released before callbacks. |
| `time/ArchTimer.{h,cpp}` | CNTVCT_EL0/CNTFRQ_EL0 (19.2 MHz) reads and split-arithmetic ns/us/ms conversions; deterministic host mock (`pianoTime*` symbol names are unchanged). |
| `init/InitTable.{h,cpp}` | 64-slot, 7-level (`PIANO_INIT_L0_CORE`..`PIANO_INIT_L6_LATE_GPU`) boot hook registry; mandatory/optional entries, each runs once in `(level, priority, reg_order)`. |
| `fs/FatFs.{h,c}` | Read-only FAT32 and FAT16 volume reader driven by a 4 KiB block callback: mount, path lookup, file read, directory walk. No heap, no globals, 4 KiB scratch buffer lives in `PianoFatVolume`. |
| `fs/Sha256.{h,c}` | Freestanding FIPS 180-4 SHA-256 implementation with constant-time digest compare (`piano_sha256_*`). |
| `fs/FirmwareLoader.h` | Header-only firmware descriptor contract (`PianoFirmwareReader`) with FAT/in-memory adapters, source-kind enum, `PIANO_FW_ESP_DIR` (`"firmware/piano"`, the canonical `macos_esp` FAT32 external firmware directory), split-image helpers, and streaming `pianoFirmwareVerifySha256()`. |
| `bootlog/BootLog.{h,cpp}` | 4 KiB byte ring buffer + 16 checkpoint records; no I/O, no heap; `boot_log_*` C ABI for a later UFS writer. |
| `bootlog/PrevLog.{h,cpp}` | Cross-boot `SHPREV01` snapshot encoder/validator over `BootLog` with IEEE 802.3 CRC32. Independent of every other L0 unit except `BootLog`. |
| `tests/common_test.cpp`, `tests/run-host-tests.sh` | Host test suite and its self-contained build script (`-Wall -Wextra -Werror`, non-ASan production compile with `-Wframe-larger-than=2048`, and an archive gate for 0 static constructors + the 10 exported symbols). |

`build.mk` export gate (`EXPORTS`): `piano_fat_mount`, `piano_sha256_buffer`,
`piano_init_register`, `piano_cmd_register`, `piano_console_handle_command`,
`pianoTimeNowTicks`, `boot_log_init`, `boot_log_checkpoint`, `piano_prev_log_pack`,
`piano_prev_log_validate`.  `DEBUG_SHELL_SRCS` (`DebugConsole.cpp`, `CmdRegistry.cpp`) is
optional in lean kernel builds.

## 3. Data flow and concurrency

- **Logging.** `DebugUtil::eff[MODULE_MAX][LVL_COUNT]` is an `alignas(64)` table of 64-bit
  submodule masks (zero by default).  `SetMask` also stores the configured value in
  `saved_`; `Enable(false)` clears `eff` and `Enable(true)` restores it.  `ApplyBootArgs`
  queries `piano-log-<argName>-<v|d|i|w|e>`; on the host a lookup table is installed with
  `DebugUtil::SetBootArgLookup`.  `LogPrint` formats into a fixed 512-byte stack buffer and
  hands the text to the installed `OutFn` (default: weak `piano_console_log_write`, or
  `stderr` on a host build).
- **Command path.** `DebugConsole::HandleCommand` routes `log.*` to `DebugUtil` and
  everything else to `piano_cmd_dispatch`.  The registry uses a one-byte TAS spinlock; it
  snapshots candidates under the lock and always releases the lock before invoking a
  handler or emit callback (handlers may register/unregister).  The `trace.*` and
  `hwmon.*` built-ins were removed with `DebugTrace` and `HwMonitor`.
- **Init table.** The 64-slot `.bss` table is guarded by a one-byte TAS lock; `run_level`
  marks the chosen slot running, **drops the lock**, calls the hook, then reacquires it to
  mark the slot ran.  Hooks may register new entries or query the table.  An entry runs at
  most once; `OPTIONAL` allows a NULL hook to be skipped cleanly at registration.
- **FAT / firmware.** The reader is reentrant and stateless: all state is in
  `PianoFatVolume` (caller-owned) and each read goes through `PianoFatReadBlocks`.
  Directory scanning uses a 512-byte stack window, so nesting a firmware load stays
  modest on a 16 KiB kernel stack.  Long names are decoded from LFN entries (ASCII
  subset); names are case-insensitive.  The FAT adapter joins a directory prefix (for
  example `PIANO_FW_ESP_DIR`) without truncation.
- **Bootlog / PrevLog.** `boot_log_append` writes bytes into the caller's `BootLog`
  storage; when the ring is full it overwrites the oldest byte and bumps `dropped`.
  `boot_log_peek` always exposes the retained bytes oldest-first.  `boot_log_checkpoint`
  stores `(tag, value, ring position, totals, tick)` in a 16-entry ring;
  `boot_log_get_checkpoint(seq == 0)` returns the newest.  Both paths are single-writer by
  contract.  `piano_prev_log_pack` serialises checkpoints plus retained bytes under a
  `SHPREV01` header; `piano_prev_log_validate` checks magic, version, bounds and CRC32.

## 4. Boot arguments and logging switches

| Boot argument | Default | Meaning |
|---|---|---|
| `piano-log-<mod>-<v\|d\|i\|w\|e>=<hex64>` | absent | Per-module, per-level submodule mask; `<mod>` is the short arg name in `DebugTags.def`. |

The format constants live in `debug/DebugUtil.h`; the old `PianoCoreBootArgs.h` feature-bit,
HUD and bootlog-writer macros are retired.  macOS 27's legacy `kern.bootargs` sysctl
interface truncates the command line to a 1024-byte buffer (1023 usable bytes + NUL).  Keep
the total command line under `PIANO_BOOTARG_LEGACY_TEXT_MAX` (1023) with headroom;
arguments past the boundary are silently lost.

## 5. Invariants and red lines

- **No heap, no static constructors** in L0: all file-scope state is zero/constant
  initialised (`.bss` / `.data`), no `new`/`malloc`, no `__GLOBAL__sub_I_*` or
  `__mod_init_func` entries.  `scripts/piano/module.mk` gates every object with `nm`/`otool`.
- **No raw fixed-width types** other than the typedefs in `types.h`: use `UINT*`, `INT*`,
  `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`, `OFFSET`.  Every `.c`/`.cpp`/`.h` (except `types.h`)
  includes `types.h` directly.
- **Filenames carry no `Piano` prefix** under `package/core/Common/`; exported C symbols
  keep their `piano_*` / `boot_log_*` names.
- **No retired-board identifiers or comments** anywhere under `package/` or `scripts/piano/`.
- **`types.h` is not owned by this change**; do not overwrite it.  It remains the single
  definition of the base types and bit macros.
- **No new `weak_import` declarations**: only the 3 platform seams in `debug/DebugUtil.cpp`
  and the 2 UFS partition seams in `fs/FirmwareLoader.h` remain.
- `DebugTags.def` module order and existing submodule bit numbers are ABI; append only.

## 6. Verification and troubleshooting

- **Host suite** (Apple clang 17, x86_64 or arm64):
  `bash package/core/Common/tests/run-host-tests.sh`
  builds `common_test.cpp` with `-std=c++20 -Wall -Wextra -Werror` (plus C11/C++20 header
  probes), covering `ArchTimer`, `DebugUtil` + `ApplyAllBootArgs`, the command registry,
  `DebugConsole` routing, the init table, the FAT32 reader, `BootLog`, `Sha256` +
  firmware verification (including `PIANO_FW_ESP_DIR`), and `PrevLog`.  The script also
  compiles all 9 production objects at `-O2 -Wframe-larger-than=2048` and runs
  `archive-gate.sh` (0 static constructors, the 10 exported symbols).
- **Whole-device gate**: `bash scripts/check-device.sh` runs `check-modules.py`, the
  `../UniXNU` cleanliness check, builder/gate unit tests, and every `package/**` and
  `userland/**/tests/run-host-tests.sh` suite.
- **Kernel build (once a compiler config exists)**: `make -f scripts/piano/piano.mk Common`
  (or `OsProfile`, `Qcom`, `Board`, `Contracts`, `list`, `clean-Common`).  A kernel build
  passes its SDK flags through `PIANO_CFLAGS`/`PIANO_CXXFLAGS`/`PIANO_DEFINES`; the default
  is a host smoke build.
- **Console**: `log.list`, `log.status`, `log.level <mod> <v|d|i|w|e> <hex64>`,
  `log.enable <0|1>`, `log.screen`, `log.help`, plus command families registered through
  `piano_cmd_register`.
