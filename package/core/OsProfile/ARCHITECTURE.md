# package/core/OsProfile architecture (L0.5)

## 1. Responsibility and boundaries

`package/core/OsProfile` is **Layer 0.5** (`libOsProfile.a`): the isolation seam between the
Common base library and the target OS identity/ABI.  It depends only on `core/Common` (L0)
and must not include `soc/Qcom` (L1), `core/Board` (L2) or `drivers/*` headers.

The active target is **macOS 27.3**, build **26C5035r**, hardware model **Mac17,11**,
SoC **T6050** (SM8750, chip id `0x6050`), CPU page size 16 KiB, device/SMMU page size
4 KiB.  The profile owns:

- the OS identity contract (`OsIdentity`, linked from exactly one profile TU);
- pointer-authentication compatibility helpers for arm64e (identity on arm64/x86_64);
- the ABI fixture dispatcher and per-profile KC-verified fixture table
  (`KcAbiFixture`, `kOsAbiFixtures[]`, `osAbiFixtureFind()`, pinned `OS_ABI_KC_SHA256`,
  `OS_ABI_ORACLE_KC_SHA256`, `OS_ABI_OFFSETS_VERIFIED = 1`, fail-closed `osAbiFixtureReady()`);
- mandatory macOS 27.3 kernel patch glue (`MacGlue.c`).

## 2. Directory and compilation units

`build.mk` selects `profiles/$(OS_PROFILE)/OsProfileImpl.cpp` from
`board.toml [board].os_profile`; a missing profile directory is a hard `$(error ...)`, never
a silent fallback.  `PROBE_TYPES := cxx,c` runs the shared `types.h` probe first.

| Path | Responsibility | Artifact |
|---|---|---|
| `PacCompat.h` | `PAC_COMPAT_ENABLED`, `PAC_COMPAT_AVAILABLE`, strip/sign/auth of code and data pointers, vtable slot helpers, `pacCompatLoadPtr`/`pacCompatStorePtr`. | header-only |
| `OsIdentity.h` | `OsIdentity` + `OS_PROF_*` constants, `os_profile_identity()`, `os_profile_identity_matches()`, id/build/model accessors. | public C ABI |
| `OsAbiOffsets.h` | Active-profile dispatcher; includes `profiles/macos-27.3-26C5035r/OsAbiOffsets.h` by default. | header-only |
| `profiles/macos-27.3-26C5035r/OsAbiOffsets.h` | `26C5035r` metadata, verified collection/display/request offsets, 9-class `kOsAbiFixtures[]`, `osAbiFixtureReady()`, `osAbiFixtureFind()`. | header-only |
| `profiles/macos-27.3-26C5035r/abi/kc-abi-summary.json` | Machine-readable extraction summary for all 9 base classes, KC hashes, and instruction-verified offsets (JSON only). | fixture JSON |
| `profiles/macos-27.3-26C5035r/abi/legacy-display.json` | Full 483-slot arm64e PAC-verified `IOMobileFramebufferLegacy` fixture consumed by `scripts/build-gop-framebuffer.py`. | fixture JSON |
| `profiles/macos-27.3-26C5035r/OsProfileImpl.cpp` | Constant-initialised identity record and its C ABI functions (the only linked profile). | `.o` in `libOsProfile.a` |
| `MacGlue.c` | Mandatory macOS 27.3 patch symbols (`native_owner_root_accepted`, `native_owner_root_mount_device`, `native_exit_trace`). | `.o` in `libOsProfile.a` |
| `tests/test_os_profile.cpp`, `tests/run-host-tests.sh` | Host identity/PAC/ABI-fixture tests. | host-only |

`build.mk` export gate: `os_profile_identity`, `os_profile_identity_matches`,
`os_profile_id`, `os_profile_build`, `os_profile_hw_model`,
`native_owner_root_accepted`, `native_owner_root_mount_device`, `native_exit_trace`.

## 3. Verified `26C5035r` KernelCache evidence

All values in `OsAbiOffsets.h` and `abi/*.json` were extracted directly by
`scripts/extract-kc-abi.py` from the Apple `UniversalMac_27.3_26C5035r_Restore.ipsw`
KernelCaches fetched via HTTP Range into gitignored `out/ipsw/26C5035r/`:

- **Target KC** (`k114cap` / `Mac17,11`, `kernelcache.release.mac17j`, 124,518,400 bytes):
  `d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9`
- **Oracle KC** (`vma2macosap`, `kernelcache.release.vma2`, 82,116,608 bytes):
  `afaf59fa53f9345e092511e5e9f07b7a6c53a17ca29c596525f3837d9baa52a8`
- **Collection slide**: `0x1f000000000` (base `0xfffffe0007004000`, native link `0xfffffff007004000`)
- **`IOService` base slots**: `272`
- **`___cxa_pure_virtual`**: `0xfffffe000c494f84`
- **`IOAccelerator` cross-check**: exact match with `../UniXNU/scripts/data/ioaccelerator-base-abi-26C5035r.json`

| Class | Base Kext | Vtable VA | Slots | Size | Pure | MetaClass VA | Ctor VA | Dtor VA |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| `IOMobileFramebufferLegacy` | `com.apple.iokit.IOMobileGraphicsFamily` | `0xfffffe00086232c8` | 483 | `0x23a0` | 9 (oracle) | `0xfffffe000cc2cdf0` | `0xfffffe000ac244b4` | `0xfffffe000ac244ec` |
| `IOAccelerator` | `com.apple.iokit.IOGraphicsFamily` | `0xfffffe00085c9220` | 272 | `0x88` | 0 | `0xfffffe000cc22b38` | `0xfffffe000aae62e0` | `0xfffffe000aae6350` |
| `IOHIDDevice` | `com.apple.iokit.IOHIDFamily` | `0xfffffe00085ef6e0` | 334 | `0xd0` | 1 | `0xfffffe000cc24958` | `0xfffffe000ab353f0` | `0xfffffe000ab35428` |
| `IOHIDEventService` | `com.apple.iokit.IOHIDFamily` | `0xfffffe00085f52c0` | 326 | `0xc8` | 0 | `0xfffffe000cc24c28` | `0xfffffe000ab54290` | `0xfffffe000ab54300` |
| `IOEthernetController` | `com.apple.iokit.IONetworkingFamily` | `0xfffffe000863d018` | 400 | `0x118` | 1 | `0xfffffe000cc45908` | `0xfffffe000ac95704` | `0xfffffe000ac9573c` |
| `IOEthernetInterface` | `com.apple.iokit.IONetworkingFamily` | `0xfffffe000863e2a8` | 346 | `0x148` | 0 | `0xfffffe000cc45980` | `0xfffffe000ac98f10` | `0xfffffe000ac98f80` |
| `IOAESAccelerator` | `com.apple.iokit.IOCryptoAcceleratorFamily` | `0xfffffe0008580958` | 285 | `0x120` | 0 | `0xfffffe000cc205c0` | `0xfffffe000a9d4024` | `0xfffffe000a9d4094` |
| `AppleUSBXDCI` | `com.apple.driver.AppleUSBXDCI` | `0xfffffe00089aaa70` | 384 | `0x2650` | 7 | `0xfffffe000cc792e0` | `0xfffffe000b1ca6a0` | `0xfffffe000b1ca6d8` |
| `AppleUSBXHCI` | `com.apple.driver.usb.AppleUSBXHCI` | `0xfffffe0008a0dc70` | 427 | `0xf88` | 0 | `0xfffffe000cc7c3f8` | `0xfffffe000b454978` | `0xfffffe000b4549e8` |

Every vtable slot across all 9 classes passed `auth=1, key=0 (IA), addr_div=1`.
For `IOMobileFramebufferLegacy`, the `vma2` oracle `IOMobileFramebufferLegacy` vtable
matched `mac17j` slot-for-slot across all 483 entries, and the 9 pure virtual slots
(`318, 320, 361, 362, 428, 429, 462, 463, 470`) take their concrete PAC diversities from
`AppleParavirtDisplay` (note: slot 470 maps to `cancelSwapsAfterTimeout` in the GOP ABI
while the oracle names it `are_timings_enabled`).  Instruction-verified offsets include:
`display.width = 0x21b0`, `display.height = 0x21b4`, `display.current = 0x2000`,
`display.head = 0x2008`, `display.tail = 0x2010`, `display.vsync_clients = 0x2078`,
`display.surface_root = 0x2100`, `request.rect0 = 0x11`, `request.rect1 = 0x51`,
`request.masks = 0x478`, `request.drop_reasons = 0x48c`, `request.surfaces = 0xd08`,
`request.next = 0xfc8`, `request.prev = 0xfd0`, `request.swap_info_a = 0x430`,
`request.swap_info_b = 0x470`, `display.swap_info_time = 0x108`,
`notify.async_reference = 0x18`, `notify.mask = 0x78`, `notify.last_time = 0x80`.

Classes with non-zero pure counts other than `IOMobileFramebufferLegacy` (`IOHIDDevice`,
`IOEthernetController`, `AppleUSBXDCI`) have verified base vtable entries in the target KC;
concrete subclass drivers must match pure-slot diversities against their own declarations
before linking.

## 4. Data flow, PAC helpers, and invariants

- **Identity selection.** The build reads `[board].os_profile` from `board.toml`
  (`macos-27.3-26C5035r`).  `OsAbiOffsets.h` routes to the matching
  `profiles/<id>/OsAbiOffsets.h`; the profile's `OsProfileImpl.cpp` defines the identity
  record.
- **PAC helpers.** Vtable code pointers use `ptrauth_key_process_independent_code` with a
  slot-address discriminator (`pacCompatSignVtableSlot` / `pacCompatAuthVtableSlot`); data
  pointers use `ptrauth_key_asda`.  On non-PAC builds the helpers are identities.
- **No fabricated ABI**: never hand-edit `kOsAbiFixtures[]` or `abi/*.json` without
  regenerating and verifying against the pinned KernelCache via `scripts/extract-kc-abi.py`.
- **One profile TU per archive**; **C11/C++20 compatible headers**; no IOKit/XNU headers in
  OsProfile; no raw fixed-width types other than `types.h`; zero heap, zero static ctors;
  zero binary blobs outside gitignored `out/`.

## 5. Verification and troubleshooting

- **Host suite**: `bash package/core/OsProfile/tests/run-host-tests.sh` — verifies C11 and
  C++20 header probes (`OS_ABI_OFFSETS_VERIFIED == 1`), profile identity, all 9 fixtures,
  `osAbiFixtureFind()`, fail-closed `osAbiFixtureReady()`, PAC identities, and `MacGlue.c`.
- **Offline fixture + GOP plan suite**: `bash scripts/piano/tests/run-host-tests.sh` — runs
  `scripts/extract-kc-abi.py --verify-fixtures`, `scripts/build-gop-framebuffer.py --check-plan`,
  and `scripts/piano/tests/test_kc_abi_gop.py`.
- **Kernel archive check**: `make -f scripts/piano/piano.mk OsProfile` (0 static ctors).
- **Whole-device gate**: `bash scripts/check-device.sh --only OsProfile --only scripts/piano --full`.
- **Re-extracting from IPSW**: `SSL_CERT_FILE=/etc/ssl/cert.pem python3 scripts/extract-kc-abi.py --fetch --extract`.
