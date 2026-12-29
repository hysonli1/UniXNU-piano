# UniXNU-piano agent guide

Xiaomi Pad 8 Pro (`piano`, 12G+256G, SM8750 / Adreno 830), target **macOS 27.3**
(`macos-27.3-26C5035r`, hardware model `Mac17,11`, SoC `T6050`, chip id `6050`).
This repository owns the board DTS, peripheral wiring, component selection, firmware inputs,
partition layout, packaging, and the piano package/scripts (`package/`, `scripts/piano/`).

## Four iron rules

1. **Upstream is read-only.** `../UniXNU/`, `../uefi-piano/` and `../refs/` are never edited,
   formatted, generated into, or committed from here. UEFI changes belong in
   `../uefi-piano/`; they never land in this repository. Keep
   `git -C ../UniXNU status --porcelain` empty.
2. **Device changes live here; no unapproved history/remote changes.** Never `git push`, create
   or modify a remote, rewrite history, or commit without the user's/parent agent's review and
   an explicit instruction. Boards/code live under `UniXNU-piano/`; a subagent may only write
   its assigned paths.
3. **Code discipline.** Every `.c`/`.cpp`/`.h` under `package/core/` and `package/soc/`
   except `types.h` includes `types.h` directly and uses only
   `UINT8/16/32/64`, `INT8/16/32/64`, `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`, `OFFSET`,
   `BIT()`, `MASK()`, `ARRAY_SIZE()` — never raw fixed-width names (`uint8_t`..`int64_t`).
   L3 `package/drivers/` and L4 `package/services/` may use standard `<stdint.h>` types to
   reduce porting friction. L0/L0.5/L1/L2/L2.5 have **zero static constructors**, **zero heap
   allocation**, pure C11/C++20, and compile with `-Wall -Wextra -Werror -Wframe-larger-than=2048`.
   Static `SYSCTL_*` macros, L3/L4 cross-layer/cross-module `#include`, private identity files,
   and proprietary firmware blobs are banned by `scripts/piano/check-modules.py`. No
   retired-board identifiers or comments; use `piano` / `UniXNU-piano`.
4. **Quote every path; use relative make paths.** The workspace root is `unixnu-piano` (no trailing
   space). Keep bash expansions double-quoted (`"$WS/..."`) for path safety, and invoke GNU make
   from the repository root with a relative `-f` (`make -f scripts/piano/piano.mk <Module>`, never
   an absolute `-f`) so paths with spaces never break make variables.

## Architecture (five layers + L5 userland)

| Layer | Path | Module(s) | Depends on |
| --- | --- | --- | --- |
| L0 | `package/core/Common/` | `Common` (`libCommon.a`) | none |
| L0.5 | `package/core/OsProfile/` | `OsProfile` (`libOsProfile.a`) | `Common` |
| L1 | `package/soc/Qcom/` | `Qcom` (`libQcom.a`) | `Common` |
| L2 | `package/core/Board/` | `Board` (`libBoard.a`) | `Common`, `Contracts`, `Qcom` |
| L2.5 | `package/core/Contracts/` | `Contracts` (`libContracts.a`) | `Common` |
| L3 | `package/drivers/<Mod>/` | `drivers/*` | subset of L0..L2.5 only; never another driver/service |
| L4 | `package/services/<Mod>/` | `services/*` | subset of L0..L2.5 only; never another driver/service |
| L5 | `userland/<Mod>/` | `piano-top`, etc. | consumes `Contracts/` / sysctl in userland |

`package/core/Common/bootlog/` holds `BootLog.{h,cpp}` and `PrevLog.{h,cpp}` (**NO framebuffer
OSD HUD**); `Common/hwmonitor/` is retired. Live telemetry uses the `< 192` B `.bss`
fixed-struct lock-free SeqLock slot in L2.5 `package/core/Contracts/`
(`PowerTelemetryContract.h` + `Contracts.c`), consumed by L5 `userland/piano-top/`.
`package/services/Bootstrap/` wires `PE_boot_args()` + `/chosen/piano-boot-args`, `DebugUtil`,
`BootLog`, Board early/storage/late hooks, and L3 DT personalities (`gIOCatalogue->addDrivers`),
matched statically via `patches/xnu/piano-bootstrap-personality.patch` (`gIOKernelConfigTables`).
Official `UniXNU` kernel archive builds run through `scripts/build-piano-core.py` (supporting
`STAGE=kernel|late` with `llvm-objcopy` ctor stripping for Apple-parent subclasses and
auto-generated weak defaults).
Every active module directory (`package/{core,soc,drivers,services}/<Mod>/`) must carry both
`ARCHITECTURE.md` and `build.mk`.

## `types.h` and naming

- `package/core/Common/types.h` is the single source of base types and bit macros; **do not
  overwrite it**. It already defines fixed-width aliases, `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`,
  `OFFSET`, `BIT/BIT64/MASK/MASK64/ARRAY_SIZE`, alignment and unit helpers.
- Do not introduce another base-types header; include `types.h` (or
  `core/Common/types.h`).
- `package/core/` is codename-free (Scheme B): no `Piano`/`piano_`/`PIANO_` on filenames,
  types, functions, or macros (keep `piano` only in runtime/wire strings such as `"piano"`,
  `"piano-log-"`, `"piano-boot-args"`, `"firmware/piano"`). Types have no prefix; C functions
  and macros use module-role prefixes (`archTimer*`, `init_table_*`, `cmd_reg_*`, `fatfs_*`,
  `sha256_*`, `fwLoader*`, `boot_log_*`, `prev_log_*`, `os_profile_*`, `pacCompat*`,
  `board_*`/`BOARD_*`, `bootArgs*`, `feature*`, `telemetry*`, `dmaContract*`).
  Use subdirectory-prefixed `#include`s (`"bootlog/BootLog.h"`, `"bootlog/PrevLog.h"`,
  `"time/ArchTimer.h"`, `"fs/FatFs.h"`, `"fs/Sha256.h"`, `"fs/FirmwareLoader.h"`,
  `"init/InitTable.h"`, `"debug/CmdRegistry.h"`, `"debug/DebugUtil.h"`).
  Debug macros are `LOG_VERBOSE/DEBUG/INFO/WARN/ERROR/ALWAYS`.

## Build and pre-commit gate

```sh
# from the repository root
make -f scripts/piano/piano.mk list        # modules, archives, deps, SM8750 kit
make -f scripts/piano/piano.mk Common      # host smoke build (PIANO_CFLAGS/PIANO_DEFINES for kernel)
make -f scripts/piano/piano.mk OsProfile
make -f scripts/piano/piano.mk clean

bash scripts/check-device.sh               # REQUIRED before every commit
```

`scripts/check-device.sh` is the offline gate and runs from any directory with quoted paths:
(1) `python3 scripts/piano/check-modules.py --device <repo>` (9 rules: module layout, 5-layer
DAG, `core/`/`soc/` `types.h` + raw-type ban with L3/L4 `<stdint.h>` allowed, retired-marker
scan, TOML syntax, `piano.mk` registration, static `SYSCTL_*` ban, L3/L4 cross-include ban, and
privacy/proprietary-blob scan), (2) the `../UniXNU` zero-modification check (when present),
(3) `build-piano-core.py --check-plan` + `test-build-piano-core.py` + `test-check-modules.py`,
and (4) every `package/**` and `userland/**/tests/run-host-tests.sh` suite. Never weaken or
skip a gate to make a change pass; fix the cause or report the blocking condition.

## Board facts and constraints

- Target selection is the macOS 27.3 baseline: `ArmDTPlatform`, `ArmCpu`, `SoftwareAES`,
  `XnuPrelink`, `DarwinBoot`, `GopFramebuffer`, `AppleKeyStoreState`. `Adreno740`/`NativeMetal`
  (Adreno 740 / SM8550 only) and `NativeIOA2Audio` (iPadOS 27 only) are intentionally **not**
  selected; no Adreno 830 backend exists yet. Do not claim GPU support.
- Board arrays (`components.include`, `kernel.archives`, `kernel.config_fragments`,
  `kernel.patch_series`, `payload.kernel_args`) replace inherited values: keep the full lists.
- Hardware values (12 GiB RAM map, CPU enablement, reserved memory, UFS, panel, touch, PMIC,
  firmware hashes) must come from the piano stock FDT/DTB and on-device evidence;
  `dts/piano.dts` uses the verified 12 GiB SKU map (`memory@8c0000000`, 9 GiB window) from stock
  `OS4.0.5.0.XPYCNXM` firmware; on-device verification is still required.
- Reusable drivers/kits belong in their component repositories; shared SM8750 resources belong
  in the pinned `soc:sm8750` repository (`feeds.toml`). Do not duplicate them here.
- Keep `board.toml`, `feeds.toml` and `porting.toml` valid TOML. After an implementation
  change, update `porting.toml` (affected areas, findings, evidence) and run
  `python3 scripts/porting-record.py check --device ../UniXNU-piano` from `../UniXNU`
  when the change is in your write scope.
- Read `README.md`, `porting.toml`, `board.toml`, `configs/`, `dts/`, and the upstream docs
  (`docs/zh/porting/steps.md`, `macos.md`, `device-repository.md`,
  `reference/configuration.md`) before changing board wiring.
- Do not add scripts or paths that do not exist; `[firmware]` paths describe the planned
  `../uefi-piano` layout. CI workflows are template files and are not yet adapted.

## Packaging (once inputs exist)

```sh
scripts/package.sh --dry-run --os macos-27
scripts/package.sh --check --os macos-27
scripts/package.sh --os macos-27 --uefi ../uefi-piano
```

macOS 27.3 needs an IPSW-derived kernelcache, a Data seed (`scripts/make-macos-data-seed.py`
or `--data-ramdisk`) and the `docs/zh/porting/macos.md` workflow. Report hardware boot, storage,
display, input and GPU results separately, recording the last confirmed stage and logs.

Working conventions (evidence, one change at a time, write domains, definition of done) are in
`work-rules.md`.

This repository is 100% self-contained without `_work/`; rules for the gitignored `_work/`
bring-up debugging workspace live in `work-rules.md` §8.
