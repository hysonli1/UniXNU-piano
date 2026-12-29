# UniXNU-piano

UniXNU device/driver repository for **Xiaomi Pad 8 Pro** (codename `piano`,
12 GB RAM + 256 GB storage, Qualcomm SM8750, Adreno 830).

- Target OS: **macOS 27.3**, profile `macos-27.3-26C5035r` (Mac17,11 identity, `chip_id = 6050`).
- Kernel page tables: 16 KiB CPU + 4 KiB GPU SMMU hybrid (`[arch] page_size = 16384`).
- Shared SoC support: `soc:sm8750` pinned in `feeds.toml` to
  `IssacL04/UniXNU-sm8750-common` @ `feaa135df4763e3c19a155402e6b17b124a12e13`.
- Upstream checkout: `../UniXNU` (read-only; never modified from here).

## Repository layout

| Path | Purpose |
| --- | --- |
| `board.toml` | Board identity, component selection, kernel lists, firmware/payload settings |
| `feeds.toml` | Pinned SM8750 SoC source |
| `configs/piano_macos_defconfig` | Default macOS 27.3 kernel defconfig (16 KiB CPU pages); `piano_macos_4k_defconfig` is the optional 4 KiB variant |
| `dts/piano.dts` | Board DTS entry; includes `sm8750.dtsi` from `soc:dts` |
| `package/core`, `package/soc` | L0 `Common`, L0.5 `OsProfile`, L1 `Qcom`, L2 `Board`, L2.5 `Contracts` |
| `package/drivers/<Mod>` | L3 drivers (`UfsStorage`, `Backlight`, `Touch`) with `*HwAdapter` + `xnu/*Xnu.cpp` |
| `package/services/<Mod>` | L4 services (`Bootstrap`: boot-args/DebugUtil/BootLog/Board glue + DT personalities) |
| `userland/piano-top` | L5 Plan C+ userland telemetry CLI (`PowerTelemetryContract` consumer) |
| `scripts/build-piano-core.py`, `scripts/piano/` | Mainline archive builder, `piano.mk`/`module.mk`, `check-modules.py`, `archive-gate.sh`, host-only `mock_xnu/` shim |
| `scripts/safety/piano-safety.py` | Android (HyperOS) + macOS dual-boot safety verifier (rescue images, 4K GPT CRC32, boot preflight) |
| `scripts/check-device.sh` | Offline pre-commit gate (9 structural rules, `../UniXNU` cleanliness, plan tests, all host suites) |
| `patches/xnu/series` | Board XNU patch order (`piano-bootstrap-personality.patch`) |
| `porting.toml` | Structured per-area porting record |
| `scripts/package.sh` | Shared packaging wrapper (from the template; do not edit) |
| `.github/workflows/` | Template CI workflows (not yet adapted to piano; see below) |
| `local.toml.example` | Example local source checkout overrides (`local.toml` is ignored) |
| `proprietary-files.txt` | Firmware input list (pending) |

## Current state (offline R1–R5 foundation complete)

Offline foundation, modular build/gate infrastructure, and host-verified driver/service XNU
wrappers are complete. The device bootloader is not unlocked yet, so on-device boot, display,
storage, touch, Wi-Fi, audio, and GPU behavior remain pending hardware verification.

Offline deliverables currently in place:

- 9 kernel modules in the 5-layer DAG (`Common`, `OsProfile`, `Qcom`, `Board`, `Contracts`,
  `UfsStorage`, `Backlight`, `Touch`, `Bootstrap`), all default `stage=0`
  (INERT) with zero heap, zero static constructors in `core`/`soc`, and 11 host test suites
  (including ASan/UBSan XNU wrapper tests against `scripts/piano/mock_xnu/`).
- Calibrated 12 GiB SKU `dts/piano.dts` (`memory@8c0000000`, 4 `reserved-memory` nodes,
  Oryon 6E+2P CPUs, `chosen { unixnu,firmware-esp-dir = "firmware/piano"; }`, and disabled
  `&ufs`, `backlight@98c000`, `touch@a88000` nodes).
- Static XNU bootstrap matching via `patches/xnu/piano-bootstrap-personality.patch`
  (`gIOKernelConfigTables` → `IOPlatformExpert`, `IOMatchCategory = PianoBootstrapService`).
- `../uefi-piano` native macOS CLANGPDB builds (`SILICIUM_UEFI.fd` + header-v4
  `Mu-piano-fastboot.img`) and `scripts/safety/piano-safety.py` Android+macOS dual-boot guard.

Already configured:

- `board.toml` (schema 2) targets `macos-27.3-26C5035r` directly: `[payload]` volume `PIANO`,
  `size_mib = 200`, `[payload.adt] chip_id = "6050"`, `unique_chip_id = "required"`,
  `[payload.runtime] target = "macos27"`, `build = "26C5035r"`, `data_seed_tool = "scripts/make-macos-data-seed.py"`.
- `[components]` selects the macOS 27.3-capable baseline:
  `ArmDTPlatform`, `ArmCpu`, `SoftwareAES`, `XnuPrelink`, `DarwinBoot`, `GopFramebuffer`, `AppleKeyStoreState`.
- `[kernel].archives` is the full arch-profile recipe list plus `component:AppleKeyStoreState`.
- `[firmware]` points at the planned `../uefi-piano` Mu-Silicium layout
  (`Platforms/Xiaomi/pianoPkg/piano.dsc`, `Build/pianoPkg/{target}_CLANGPDB/FV/SILICIUM_UEFI.fd`).

Differences from `UniXNU/examples/device` and why:

- The template is SM8550 + iPadOS 27.0.1; piano is SM8750 + macOS 27.3. All iPadOS-only payload/runtime/override
  fields were dropped; macOS values are set at board level (no `[os_overrides]` needed for a macOS-only board).
- `NativeIOA2Audio` is **not selected**: the catalog entry declares iPadOS 27 ABI only, and macOS audio needs a
  HAL bundle (pending).
- `Adreno740` / `NativeMetal` are **not selected**: the catalog driver targets Adreno 740 / SM8550 (and pulls in
  `Sm8550Platform`), while piano is Adreno 830 / SM8750 and the SM8750 common repository has no A830 backend yet.
  `CONFIG_XNU_NATIVE_ADRENO=n`, `[payload.runtime] gpu_addon = false`, `gpu_backend = "native"` records the intended
  backend for when an A830 driver exists. No GPU kernel arguments are claimed.
- `kernel_args` are the macOS 27.3 console/AKS baseline (`-v serial=3 vc-text=1 aks=1 aks-sls=3 aks-data-identity=2`);
  hardware display/storage/touch/Wi-Fi/audio/power switches are added after bring-up.
- `piano_macos_defconfig` mirrors `example_defconfig`: 16 KiB pages, `CONFIG_XNU_BUILD_ARCHIVES=y`,
  source crypto bootstrap and `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`. These explicit values override
  `os:configs/macos.config` (`prelinked` / `y`), matching the reference sheng macOS defconfig; revisit when
  prelink/macOS ABI fixtures exist. `CONFIG_XNU_UBSAN_MINIMAL_RUNTIME="DEBUG"` from `macos.config` stays effective.

## Placeholders / known gaps

- On-device zero-flash `fastboot boot Mu-piano-fastboot.img` test and `UNIXNU=1` FVMAIN
  integration in `../uefi-piano` wait on bootloader unlock.
- QUPv3 SE physical bases (`0x00880000`..`0x00A88000`) lie below 16 MiB and cannot be exported
  directly via `unixnu,adt-name` under `/arm-io`; software nub publication is required at bring-up.
- `UfsStorage` DMA GPT reader (`read4k`) is unbound (`windowOk == FALSE`, fail-closed) in the
  XNU wrapper until bring-up; `PowerBattery`/`Thermal`, Wi-Fi/BT, Audio, and Adreno 830 drivers
  remain planned.
- No board build recipe for the embedded `GopFramebuffer` archive yet; `CONFIG_XNU_NATIVE_LEGACY_DISPLAY=y`
  will need it before linking.
- `[bootimg] dtb` is commented out (no boot DTB yet).
- `[payload.runtime] data_gib = 64` is a conservative initial value; align it with the piano `userdata` geometry.
- `proprietary-files.txt` and `[firmware.image]` are empty.
- `.github/workflows/package.yml` is still the template workflow (`example*` cfg dirs, `REPLACE/uefi-example`,
  multiple OS profiles). Adapt it (single macOS profile, piano paths, real UEFI repository) before enabling CI.

## Build (after the gaps above are closed)

```sh
# from this repository; UniXNU must be at ../UniXNU and UEFI at ../uefi-piano
scripts/package.sh --dry-run --os macos-27
scripts/package.sh --check --os macos-27
scripts/package.sh --os macos-27 --uefi ../uefi-piano
```

macOS 27.3 also requires an IPSW-derived kernelcache, a Data seed made with
`scripts/make-macos-data-seed.py` (or `--data-ramdisk`), and a root/IPSW setup per
`UniXNU/docs/zh/porting/macos.md`. Record commands, revisions, results and open inputs in `porting.toml`.

## References

- `../UniXNU/docs/zh/porting/steps.md` — porting steps
- `../UniXNU/docs/zh/porting/macos.md` — macOS 27.3 configuration
- `../UniXNU/docs/zh/porting/device-repository.md` — device repository requirements
- `../UniXNU/docs/zh/reference/configuration.md` — board.toml field reference
- `../UniXNU/profiles/os/macos-27.3-26C5035r/` — macOS profile, `macos.config`, patch series
- `../refs/` — read-only reference material (stock FDT/DTB, documentation)
