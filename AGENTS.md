# UniXNU-piano agent guide

Xiaomi Pad 8 Pro (`piano`, 12G+256G, SM8750 / Adreno 830), target **macOS 27.3** (`macos-27.3-26C5035r`, hardware model `Mac17,11`, SoC `T6050`, chip id `6050`).
This repository owns the board DTS, peripheral wiring, component selection, firmware inputs, partition layout, packaging, and `package/` + `scripts/piano/`.

## Four iron rules

1. **Upstream is read-only.** `../UniXNU/`, `../uefi-piano/` and `../refs/` are never edited, formatted, generated into, or committed from here;
   UEFI changes belong in `../uefi-piano/` and never land here. Keep `git -C ../UniXNU status --porcelain` empty.
2. **Device changes live here; no unapproved history/remote changes.** Never `git push`, create or modify a remote, rewrite history, or commit
   without the user's/parent agent's review and an explicit instruction. Boards/code live under `UniXNU-piano/`; a subagent writes only its assigned paths.
3. **Code discipline.** Every `.c`/`.cpp`/`.h` under `package/core/` and `package/soc/` except `types.h` includes `types.h` directly and uses only
   `UINT8/16/32/64`, `INT8/16/32/64`, `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`, `OFFSET`, `BIT()`, `MASK()`, `ARRAY_SIZE()` — never raw fixed-width names.
   L3 `package/drivers/` and L4 `package/services/` may use `<stdint.h>`. L0–L2.5 have **zero static constructors**, **zero heap allocation**, pure
   C11/C++20, and compile with `-Wall -Wextra -Werror -Wframe-larger-than=2048`. Static `SYSCTL_*` macros, L3/L4 cross-layer or cross-module `#include`,
   private identity files, proprietary firmware blobs, and retired-board identifiers/comments are banned by `scripts/piano/check-modules.py`; use `piano` / `UniXNU-piano`.
4. **Quote every path; use relative make paths.** The workspace root is `unixnu-piano` (no trailing space). Keep bash expansions double-quoted
   (`"$WS/..."`), and invoke GNU make from the repository root with a relative `-f` (`make -f scripts/piano/piano.mk <Module>`, never an absolute `-f`).

## Architecture (five layers + L5 userland)

| Layer | Path | Module(s) | Depends on |
| --- | --- | --- | --- |
| L0 | `package/core/Common/` | `Common` (`libCommon.a`) | none |
| L0.5 | `package/core/OsProfile/` | `OsProfile` (`libOsProfile.a`) | `Common` |
| L1 | `package/soc/Qcom/` | `Qcom` (`libQcom.a`) | `Common` |
| L2 | `package/core/Board/` | `Board` (`libBoard.a`) | `Common`, `Contracts`, `Qcom` |
| L2.5 | `package/core/Contracts/` | `Contracts` (`libContracts.a`) | `Common` |
| L3 | `package/drivers/<Mod>/` | `drivers/*` | subset of L0–L2.5 only; never another driver/service |
| L4 | `package/services/<Mod>/` | `services/*` | subset of L0–L2.5 only; never another driver/service |
| L5 | `userland/<Mod>/` | `piano-top`, etc. | consumes `Contracts/` / sysctl in userland |

`drivers/` and `services/` are flat (`package/drivers/<Mod>/`, `package/services/<Mod>/`); every active module directory carries `ARCHITECTURE.md` + `build.mk`.
Reusable drivers/kits belong in their component repositories; shared SM8750 resources belong in the pinned `soc:sm8750` repository (`feeds.toml`) — do not duplicate them here.

## `types.h` and Scheme B naming

- `package/core/Common/types.h` is the single source of base types and bit macros; **do not overwrite it**. It defines the fixed-width aliases,
  `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`, `OFFSET`, `BIT/BIT64/MASK/MASK64/ARRAY_SIZE` and helpers. Do not add another base-types header; include `types.h`.
- `package/core/` is codename-free (Scheme B): no `Piano`/`piano_`/`PIANO_` on filenames, types, functions, or macros (keep `piano` only in runtime/wire
  strings such as `"piano"`, `"piano-log-"`, `"piano-boot-args"`, `"firmware/piano"`). Types have no prefix; C functions and macros use module-role prefixes
  (`archTimer*`, `init_table_*`, `cmd_reg_*`, `fatfs_*`, `sha256_*`, `fwLoader*`, `boot_log_*`, `prev_log_*`, `os_profile_*`, `pacCompat*`, `board_*`/`BOARD_*`,
  `bootArgs*`, `feature*`, `telemetry*`, `dmaContract*`).
- Include with subdirectory-prefixed paths (`"bootlog/BootLog.h"`, `"time/ArchTimer.h"`, `"fs/FatFs.h"`, `"init/InitTable.h"`, `"debug/CmdRegistry.h"`, `"debug/DebugUtil.h"`, ...).
  Debug macros are `LOG_VERBOSE/DEBUG/INFO/WARN/ERROR/ALWAYS`.

## Single source of truth routing

| Document | Single source for |
| --- | --- |
| `AGENTS.md` | rules, layer boundaries, commands |
| `work-rules.md` | working conventions and `_work/` rules (§8) |
| `porting.toml` | live per-area progress, evidence, and open gaps |
| `README.md` | repository overview and quickstart |
| `package/.../<Mod>/ARCHITECTURE.md` | authoritative module design |
| `_work/` | gitignored local bring-up logs and scratch (never committed) |

Never duplicate a fact in two documents: update the owning document and point to it. After an implementation change, update `porting.toml` (affected areas,
findings, evidence) and keep all TOML valid.

## Build and gate

```sh
# from the repository root
make -f scripts/piano/piano.mk list        # modules, archives, deps, SM8750 kit
make -f scripts/piano/piano.mk all         # build every module archive
make -f scripts/piano/piano.mk clean
bash scripts/check-device.sh               # REQUIRED full offline gate before every commit
bash scripts/check-device.sh --only <Mod>  # host test suites filtered by module substring
bash scripts/check-device.sh -j <N>        # run host test suites in parallel
scripts/package.sh --dry-run --os macos-27
# after an implementation change, from ../UniXNU
python3 scripts/porting-record.py check --device ../UniXNU-piano
```

The gate covers the 5-layer DAG, `types.h`/raw-type discipline, retired-marker/privacy/blob scans, TOML syntax, `piano.mk` registration, the `../UniXNU`
zero-modification check (when present), archive plan/build tests, and every host test suite. Never weaken or skip a gate to make a change pass; fix the
cause or report the blocking condition.

## Board facts and constraints

- Target selection is the macOS 27.3 baseline: `ArmDTPlatform`, `ArmCpu`, `SoftwareAES`, `XnuPrelink`, `DarwinBoot`, `GopFramebuffer`, `AppleKeyStoreState`.
  `Adreno740`/`NativeMetal` (Adreno 740 / SM8550 only) and `NativeIOA2Audio` (iPadOS 27 only) are intentionally **not** selected; no Adreno 830 backend exists yet. Do not claim GPU support.
- Board arrays (`components.include`, `kernel.archives`, `kernel.config_fragments`, `kernel.patch_series`, `payload.kernel_args`) replace inherited values: keep the full lists.
- Hardware values (12 GiB RAM map, CPU enablement, reserved memory, UFS, panel, touch, PMIC, firmware hashes) must come from the piano stock FDT/DTB and on-device
  evidence; `dts/piano.dts` uses the verified 12 GiB SKU map (`memory@8c0000000`, 9 GiB window).
- Read `README.md`, `porting.toml`, `board.toml`, `configs/`, `dts/`, and the upstream docs (`docs/zh/porting/steps.md`, `macos.md`, `device-repository.md`, `reference/configuration.md`) before changing board wiring.
- Do not add scripts or paths that do not exist; `[firmware]` paths describe the planned `../uefi-piano` layout; CI workflows are still templates.
- macOS 27.3 needs an IPSW-derived kernelcache, a Data seed (`scripts/make-macos-data-seed.py` or `--data-ramdisk`) and the `docs/zh/porting/macos.md` workflow.
  Report hardware boot, storage, display, input and GPU results separately, recording the last confirmed stage and logs.
