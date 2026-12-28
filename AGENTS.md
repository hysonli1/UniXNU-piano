# UniXNU-piano agent guide

Xiaomi Pad 8 Pro (`piano`, 12G+256G, SM8750, Adreno 830), target macOS 27.3
(`macos-27.3-26C5035r`). This repository owns the board DTS, peripheral wiring,
component selection, firmware inputs, partition layout and packaging.

## Hard rules (repository boundaries)

- `../UniXNU/` is the upstream checkout: **read-only**. Never edit, format, generate
  into, or commit anything inside it; keep `git -C ../UniXNU status --short` empty.
- Device, config, package and driver changes go in **this repository** (`UniXNU-piano/`).
- UEFI / Mu-Silicium firmware changes go in **`../uefi-piano/`**; never place them here.
- `../refs/` is **read-only** reference material (stock FDT/DTB, documents): never modify it.
- **No pushes, no remote creation, no remote changes without the user's explicit permission.**
- Paths contain a trailing space in the workspace root (`unixnu-piano `); always quote
  every path/variable that expands under it.

## Read first

- `README.md` and `porting.toml` in this repository; `board.toml`, `feeds.toml`, `configs/`, `dts/`.
- `../UniXNU/docs/zh/porting/steps.md`, `../UniXNU/docs/zh/porting/macos.md`,
  `../UniXNU/docs/zh/porting/device-repository.md`, `../UniXNU/docs/zh/reference/configuration.md`.
- `../UniXNU/profiles/os/macos-27.3-26C5035r/` (`profile.toml`, `configs/macos.config`, `patches/xnu/series`).
- `../UniXNU/components.toml` (component IDs, ABI, dependencies), `soc:sm8750` sources
  (`soc.toml`, `configs/sm8750.config`, `dts/sm8750.dtsi`, `patches/xnu/series`).

## Work

- `UniXNU/` zero-modification is checked in verification; do not run commands there that
  write (no `unixnu defconfig/fetch/tree/build` from the upstream checkout without `--out`
  pointing inside a writable repo, and never `git add`/commit there).
- Board arrays (`components.include`, `kernel.archives`, `kernel.config_fragments`,
  `kernel.patch_series`, `payload.kernel_args`) replace inherited values: keep the full
  required lists.
- Current selection is macOS 27.3 baseline: `ArmDTPlatform`, `ArmCpu`, `SoftwareAES`,
  `XnuPrelink`, `DarwinBoot`, `GopFramebuffer`, `AppleKeyStoreState`.
  `Adreno740`/`NativeMetal` (Adreno 740 / SM8550 only) and `NativeIOA2Audio` (iPadOS 27
  only) are intentionally **not** selected; no Adreno 830 backend exists yet.
  Re-evaluate only with A830 evidence; do not claim GPU support.
- Hardware values (12 GiB RAM map, CPU enablement, reserved memory, UFS, panel, touch,
  PMIC, firmware hashes) must come from the piano stock FDT/DTB and on-device evidence.
  `dts/piano.dts` `memory@0` is a zero placeholder until then.
- Reusable drivers/kits belong in their component repositories; shared SM8750 resources
  belong in the pinned `soc:sm8750` repository. Do not duplicate them here.
- Update `porting.toml` (affected areas, findings, evidence) with every implementation
  change; run the validator from `../UniXNU`:
  `python3 scripts/porting-record.py check --device ../UniXNU-piano`.
- Keep `board.toml`, `feeds.toml` and `porting.toml` valid TOML (`python3 -c 'import tomllib; ...'`).
- Do not add scripts or paths that do not exist; `[firmware]` paths are planned `uefi-piano` layout.
- CI workflows (`.github/workflows/*`) are still the template ones and are not adapted to piano.

## Build (once inputs exist)

```sh
scripts/package.sh --dry-run --os macos-27
scripts/package.sh --check --os macos-27
scripts/package.sh --os macos-27 --uefi ../uefi-piano
```

macOS 27.3 requires an IPSW-derived kernelcache, a Data seed (`scripts/make-macos-data-seed.py`
or `--data-ramdisk`) and the `docs/zh/porting/macos.md` workflow. Report hardware boot, storage,
display, input and GPU results separately. Record the last confirmed stage and logs.
