# UniXNU-piano

UniXNU device/driver repository for **Xiaomi Pad 8 Pro** (codename `piano`, 12 GB RAM + 256 GB storage, Qualcomm SM8750, Adreno 830).

- Target OS: **macOS 27.3**, profile `macos-27.3-26C5035r` (Mac17,11 identity, `chip_id = 6050`).
- Kernel page tables: 16 KiB CPU + 4 KiB GPU SMMU hybrid (`[arch] page_size = 16384`).
- Shared SoC support: `soc:sm8750` pinned in `feeds.toml` to `IssacL04/UniXNU-sm8750-common` @ `feaa135df4763e3c19a155402e6b17b124a12e13`.
- Upstream checkout: `../UniXNU` (read-only; never modified from here).

Live per-area progress, evidence, and open gaps live in [`porting.toml`](porting.toml) — the single progress record. Rules and gate commands are in [`AGENTS.md`](AGENTS.md); working conventions are in [`work-rules.md`](work-rules.md).

## Repository layout

| Path | Purpose |
| --- | --- |
| `board.toml` | Board identity, component selection, kernel lists, firmware/payload settings |
| `feeds.toml` | Pinned SM8750 SoC source |
| `configs/piano_macos_defconfig` | Default macOS 27.3 kernel defconfig (16 KiB CPU pages); `piano_macos_4k_defconfig` is the optional 4 KiB variant |
| `dts/piano.dts` | Board DTS entry; includes `sm8750.dtsi` from `soc:dts` |
| `package/core`, `package/soc` | L0 `Common`, L0.5 `OsProfile`, L1 `Qcom`, L2 `Board`, L2.5 `Contracts` |
| `package/drivers/<Mod>` | L3 drivers (flat layout; each with `ARCHITECTURE.md` + `build.mk`) |
| `package/services/<Mod>` | L4 services (flat layout) |
| `userland/<Mod>` | L5 userland programs and host tests |
| `scripts/build-piano-core.py`, `scripts/piano/` | Mainline archive builder, `piano.mk`/`module.mk`, `check-modules.py`, `archive-gate.sh`, host-only `mock_xnu/` shim |
| `scripts/safety/piano-safety.py` | Android (HyperOS) + macOS dual-boot safety verifier (rescue images, 4K GPT CRC32, boot preflight) |
| `scripts/check-device.sh` | Offline pre-commit gate (structure, `../UniXNU` cleanliness, plan tests, all host suites) |
| `patches/xnu/series` | Board XNU patch order (`piano-bootstrap-personality.patch`) |
| `porting.toml` | Structured per-area porting record (live progress, evidence, open gaps) |
| `scripts/package.sh` | Shared packaging wrapper (from the template; do not edit) |
| `.github/workflows/` | Template CI workflows (not yet adapted to piano) |
| `local.toml.example` | Example local source checkout overrides (`local.toml` is ignored) |
| `proprietary-files.txt` | Firmware input list (pending) |

## macOS 27.3 baseline

`board.toml` (schema 2) targets `macos-27.3-26C5035r` directly with `[payload]` volume `PIANO` (`size_mib = 200`), `[payload.adt] chip_id = "6050"`, `unique_chip_id = "required"`, and `[payload.runtime] target = "macos27"`, `build = "26C5035r"`, `data_seed_tool = "scripts/make-macos-data-seed.py"`.

`[components]` selects the macOS 27.3-capable baseline: `ArmDTPlatform`, `ArmCpu`, `SoftwareAES`, `XnuPrelink`, `DarwinBoot`, `GopFramebuffer`, `AppleKeyStoreState`. The template is SM8550 + iPadOS 27.0.1; piano is SM8750 + macOS 27.3, so all iPadOS-only payload/runtime/override fields were dropped and macOS values are set at board level (no `[os_overrides]`).

Differences from `UniXNU/examples/device`:

- `NativeIOA2Audio` is **not selected**: the catalog entry declares iPadOS 27 ABI only, and macOS audio needs a HAL bundle (pending).
- `Adreno740` / `NativeMetal` are **not selected**: the catalog driver targets Adreno 740 / SM8550 (and pulls in `Sm8550Platform`), while piano is Adreno 830 / SM8750 and the SM8750 common repository has no A830 backend yet. `CONFIG_XNU_NATIVE_ADRENO=n`, `[payload.runtime] gpu_addon = false`, `gpu_backend = "native"` records the intended backend for when an A830 driver exists. No GPU kernel arguments are claimed.
- `kernel_args` are the macOS 27.3 console/AKS baseline (`-v serial=3 vc-text=1 aks=1 aks-sls=3 aks-data-identity=2`); hardware display/storage/touch/Wi-Fi/audio/power switches are added after bring-up.
- `piano_macos_defconfig` mirrors `example_defconfig`: 16 KiB pages, `CONFIG_XNU_BUILD_ARCHIVES=y`, source crypto bootstrap and `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`. These explicit values override `os:configs/macos.config` (`prelinked` / `y`), matching the reference sheng macOS defconfig; revisit when prelink/macOS ABI fixtures exist. `CONFIG_XNU_UBSAN_MINIMAL_RUNTIME="DEBUG"` from `macos.config` stays effective.
- `[kernel].archives` is the full arch-profile recipe list plus `component:AppleKeyStoreState`.
- `[firmware]` points at the planned `../uefi-piano` Mu-Silicium layout (`Platforms/Xiaomi/pianoPkg/piano.dsc`, `Build/pianoPkg/{target}_CLANGPDB/FV/SILICIUM_UEFI.fd`).

## Known gaps

- Bootloader unlock is pending; on-device zero-flash `fastboot boot Mu-piano-fastboot.img` and `UNIXNU=1` FVMAIN integration in `../uefi-piano` wait on it.
- `UfsStorage` DMA GPT reader (`read4k`) is unbound (`windowOk == FALSE`, fail-closed) in the XNU wrapper until bring-up.
- QUPv3 SE physical bases (`0x00880000`..`0x00A88000`) lie below 16 MiB and cannot be exported directly via `unixnu,adt-name` under `/arm-io`; software nub publication is required at bring-up. `package/services/Bootstrap/` is the intended publisher of the `< 16 MiB` `PianoBoardNub` devices and driver personalities (from `BootstrapDevices.def`, no hardcoded count).
- No board build recipe for the embedded `GopFramebuffer` archive yet; `CONFIG_XNU_NATIVE_LEGACY_DISPLAY=y` will need it before linking.
- `[bootimg] dtb` is commented out (no boot DTB yet).
- `[payload.runtime] data_gib = 64` is a conservative initial value; align it with the piano `userdata` geometry.
- `proprietary-files.txt` and `[firmware.image]` are empty.
- `.github/workflows/package.yml` is still the template workflow (`example*` cfg dirs, `REPLACE/uefi-example`, multiple OS profiles). Adapt it before enabling CI.

Driver/service status, evidence, and remaining modules (Wi-Fi/BT, Audio, power/thermal, GPU, etc.) are tracked in `porting.toml`, not here.

## Quickstart

```sh
# from this repository; UniXNU at ../UniXNU, UEFI at ../uefi-piano
make -f scripts/piano/piano.mk list
make -f scripts/piano/piano.mk all
bash scripts/check-device.sh
scripts/package.sh --dry-run --os macos-27
scripts/package.sh --check --os macos-27
scripts/package.sh --os macos-27 --uefi ../uefi-piano
```

macOS 27.3 also requires an IPSW-derived kernelcache, a Data seed made with `scripts/make-macos-data-seed.py` (or `--data-ramdisk`), and a root/IPSW setup per `UniXNU/docs/zh/porting/macos.md`. Record commands, revisions, results and open inputs in `porting.toml`.

## References

- `../UniXNU/docs/zh/porting/steps.md` — porting steps
- `../UniXNU/docs/zh/porting/macos.md` — macOS 27.3 configuration
- `../UniXNU/docs/zh/porting/device-repository.md` — device repository requirements
- `../UniXNU/docs/zh/reference/configuration.md` — board.toml field reference
- `../UniXNU/profiles/os/macos-27.3-26C5035r/` — macOS profile, `macos.config`, patch series
- `../refs/` — read-only reference material (stock FDT/DTB, documentation)
