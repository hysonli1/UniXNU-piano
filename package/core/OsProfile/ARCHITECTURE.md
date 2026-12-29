# package/core/OsProfile architecture (L0.5)

## 1. Responsibility and boundaries

`package/core/OsProfile` is **Layer 0.5** (`libOsProfile.a`): the isolation seam between the
piano base library and the target OS identity/ABI.  It depends only on `core/Common` (L0)
and must not include `soc/Qcom` (L1), `core/Board` (L2) or `drivers/*` headers.

The active target is **macOS 27.3**, build **26C5035r**, hardware model **Mac17,11**,
SoC **T6050** (SM8750, chip id `0x6050`), CPU page size 16 KiB.  The profile owns:

- the OS identity contract (`PianoOsIdentity`, linked from exactly one profile TU);
- pointer-authentication compatibility helpers for arm64e (identity on arm64/x86_64);
- the ABI fixture dispatcher and per-profile KC-generated fixture contract
  (`PianoKcAbiFixture`, pinned `OS_ABI_KC_SHA256`, `OS_ABI_CPU_PAGE_SIZE = 16384`,
  `OS_ABI_DEV_PAGE_SIZE = 4096`, fail-closed `pianoOsAbiFixtureReady()`);
- mandatory macOS 27.3 kernel patch glue (`PianoMacGlue.c`).

## 2. Directory and compilation units

`build.mk` selects `profiles/$(OS_PROFILE)/OsProfileImpl.cpp` from
`board.toml [board].os_profile`; a missing profile directory is a hard `$(error ...)`, never
a silent fallback.  `PROBE_TYPES := cxx,c` runs the shared `types.h` probe first.

| Path | Responsibility | Artifact |
|---|---|---|
| `PacCompat.h` | `PIANO_PAC_ENABLED`, `PIANO_PAC_AVAILABLE`, strip/sign/auth of code and data pointers, vtable slot helpers, `pianoPacLoadPtr`/`StorePtr`. | header-only |
| `OsIdentity.h` | `PianoOsIdentity` + `PIANO_OS_*` constants, `piano_os_identity()`, `piano_os_identity_matches()`, id/build/model accessors. | public C ABI |
| `OsAbiOffsets.h` | Active-profile dispatcher; includes `profiles/macos-27.3-26C5035r/OsAbiOffsets.h` by default. | header-only |
| `profiles/macos-27.3-26C5035r/OsAbiOffsets.h` | `26C5035r` metadata, pinned `OS_ABI_KC_SHA256`, `PianoKcAbiFixture` contract & `pianoOsAbiFixtureReady()`. | header-only |
| `profiles/macos-27.3-26C5035r/OsProfileImpl.cpp` | Constant-initialised identity record and its C ABI functions (the only linked profile). | `.o` in `libOsProfile.a` |
| `PianoMacGlue.c` | Mandatory macOS 27.3 patch symbols (`native_owner_root_accepted`, `native_owner_root_mount_device`, `native_exit_trace`). | `.o` in `libOsProfile.a` |
| `tests/test_os_profile.cpp`, `tests/run-host-tests.sh` | Host identity/PAC/ABI-dispatcher tests. | host-only |

`build.mk` export gate: `piano_os_identity`, `piano_os_identity_matches`,
`piano_os_profile_id`, `piano_os_build`, `piano_os_hw_model`,
`native_owner_root_accepted`, `native_owner_root_mount_device`, `native_exit_trace`.

## 3. Data flow and state machine

- **Identity selection.** The build reads `[board].os_profile` from `board.toml`
  (`macos-27.3-26C5035r`).  `OsAbiOffsets.h` routes to the matching
  `profiles/<id>/OsAbiOffsets.h`; the profile's `OsProfileImpl.cpp` defines the identity
  record.  Host tests include `OsAbiOffsets.h` and check the macros; the x86_64 host sees
  `PIANO_PAC_ENABLED == 0` (all PAC helpers are identities) while arm64e sees
  `PIANO_PAC_ENABLED == 1` from `__has_feature(ptrauth_calls)`.
- **PAC helpers.** Code pointers stored in vtable slots are signed with
  `ptrauth_key_process_independent_code` and a slot-address discriminator
  (`pianoPacSignVtableSlot`), authenticated the same way before a call
  (`pianoPacAuthVtableSlot`); data/vtable pointers use `ptrauth_key_asda`
  (`pianoPacStripDataPtr`, `pianoPacSignDataPtr`).  `pianoPacPublishBarrier()` emits
  `dmb ish` on ARM and a release fence on the host.  In a kernel, the compiler defines
  `KERNEL` and the same helpers work under arm64e.
- **ABI offsets.** Every not-yet-measured value is `OS_ABI_OFFSET_UNSET` (`0xFFFFFFFF`)
  with a `TODO(26C5035r)` comment and `OS_ABI_OFFSETS_VERIFIED == 0`.  Consumers must treat
  the sentinel as "unavailable" and fail closed; replacing a sentinel requires recorded
  kernelcache evidence (symbol, build, hash) in the commit and here.

## 4. Boot arguments and logging

This layer adds no boot arguments of its own.  Identity strings and the profile id are
compile-time; consumers log through `DebugUtil` (e.g. `TAG_CORE::CORE_PROBE`).  The host
build uses `PIANO_OS_*` from `OsIdentity.h`; the kernel build must define
`OS_PROFILE_SELECT_MACOS_27_3_26C5035R` (or leave the default) and exactly one profile TU
must be linked.

## 5. Invariants and red lines

- **No fabricated ABI**: never replace `OS_ABI_OFFSET_UNSET` with a number unless it was
  verified against the 26C5035r kernelcache on piano.  All slots are TODO.
- **One profile TU per archive**: adding a second `OsProfileImpl.cpp` to `SRCS` would
  duplicate `piano_os_identity`; build.mk compiles exactly the selected profile.
- **C11/C++20 compatible headers**; no IOKit/XNU headers in OsProfile.  The `arm64e`
  without ptrauth compile-time error in `PacCompat.h` is deliberate.
- **No raw fixed-width types** other than `types.h`; always include `types.h`.
- **No retired-board identifiers or comments**; `package/` and `scripts/piano/` are gated.
- Zero heap, zero static constructors: the identity record is constant-initialised.
- On non-PAC builds the helpers must stay bit-identical (identity) so host unit tests
  exercise the same call sites; never cast function pointers to data pointers without the
  helpers.

## 6. Verification and troubleshooting

- **Host suite**: `bash package/core/OsProfile/tests/run-host-tests.sh` — verifies the
  profile id/build/model/chip-id/page-size/arm64e flag, `piano_os_identity_matches`, the
  dispatcher constants (`OS_ABI_OFFSETS_VERIFIED`, all TODO sentinels), PAC helper
  identities, and the `pianoPacLoadPtr`/`StorePtr` round trip with `-Wall -Wextra -Werror`.
- **Whole-device gate**: `bash scripts/check-device.sh`.
- **Kernel build (once the toolchain config exists)**: `make -f scripts/piano/piano.mk
  OsProfile` (requires `Common` first; the module dependency wiring handles that).
- **Updating a slot**: replace the sentinel, set `OS_ABI_OFFSETS_VERIFIED` only after all
  needed slots are measured, and add the evidence path/hash to the commit description.
