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
3. **Code discipline (L0/L0.5 and all new package code).** Every `.c`/`.cpp`/`.h` under
   `package/` except `types.h` includes `types.h` directly and uses only
   `UINT8/16/32/64`, `INT8/16/32/64`, `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`, `OFFSET`,
   `BIT()`, `MASK()`, `ARRAY_SIZE()` — never raw fixed-width names. L0/L0.5 have **zero static
   constructors** and **zero heap allocation**, are pure C11/C++20, and compile on the macOS
   host with `-Wall -Wextra -Werror`. No retired-board identifiers or comments; use `piano` /
   `UniXNU-piano`.
4. **Quote every path; use relative make paths.** The workspace root is `unixnu-piano` (no trailing
   space). Keep bash expansions double-quoted (`"$WS/..."`) for path safety, and invoke GNU make
   from the repository root with a relative `-f` (`make -f scripts/piano/piano.mk <Module>`, never
   an absolute `-f`) so paths with spaces never break make variables.

## Architecture (four layers)

| Layer | Path | Module(s) | Depends on |
| --- | --- | --- | --- |
| L0 | `package/core/Common/` | `Common` (`libCommon.a`) | none |
| L0.5 | `package/core/OsProfile/` | `OsProfile` (`libOsProfile.a`) | `Common` |
| L1 | `package/soc/Qcom/` | `Qcom` | `Common` |
| L2 | `package/core/Board/` | `Board` | `Common`, `Qcom` |
| L3 | `package/drivers/<Mod>/` | `drivers/*` | subset of L0..L2 only; never another driver |

`package/core/Common/hwmonitor/` is a **reserved slot**: do not create it until task 3 decides
whether to adopt the hardware-monitor subsystem. `package/core/Common/ARCHITECTURE.md` and
`package/core/OsProfile/ARCHITECTURE.md` describe the L0/L0.5 contracts (MMIO, time, debug,
init table, FAT32, bootlog, PAC, ABI offsets). Every active module directory
(`package/{core,soc,drivers}/<Mod>/`) must carry both `ARCHITECTURE.md` and `build.mk`.

## `types.h` and naming

- `package/core/Common/types.h` is the single source of base types and bit macros; **do not
  overwrite it**. It already defines fixed-width aliases, `BOOL`, `CHAR8`, `ADDRESS`, `BYTES`,
  `OFFSET`, `BIT/BIT64/MASK/MASK64/ARRAY_SIZE`, alignment and unit helpers.
- Do not introduce another base-types header; include `types.h` (or
  `core/Common/types.h`).
- L0/L0.5 modules expose `piano*` names (`pianoMmio*`, `pianoTime*`,
  `piano_init_*`, `piano_cmd_*`, `piano_fat_*`, `boot_log_*`, `piano_os_*`).
  Debug macros are `LOG_VERBOSE/DEBUG/INFO/WARN/ERROR/ALWAYS` and `TRACE_*`.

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
`python3 scripts/piano/check-modules.py --device <repo>` (module layout, layer DAG,
`types.h` include and raw-type ban, retired-marker scan, TOML syntax for `board.toml` /
`feeds.toml` / `porting.toml`, piano.mk registration), the `../UniXNU` zero-modification check
(when present), and every `package/**/tests/run-host-tests.sh`. Never weaken or skip a gate to
make a change pass; fix the cause or report the blocking condition.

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
