#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline plan validator and arm64e late-archive builder for UniXNU GopFramebuffer.

Consumes the pinned macOS 27.3 (26C5035r) fixture at
package/core/OsProfile/profiles/macos-27.3-26C5035r/abi/legacy-display.json and
read-only <tree>/drivers/GopFramebuffer/ sources.

Modes:
  --check-plan --tree <UniXNU>
      Offline verification (no XNU object tree, no writes into <tree>):
      validates kernelcache SHA-256 against OsAbiOffsets.h, checks all required
      GopFramebuffer sources exist, re-verifies SipHash-2-4 arm64e PAC
      discriminators for every declared and opaque vtable slot, verifies pure
      slot coverage and instruction-checked field offsets, and prints a JSON
      plan report.

  (default build mode, requires XNU .cpo.json compile records under --tree)
      Replays XNU's arm64e compile flags, emits OriginalLegacyFramebufferABI.h
      and slid .S bindings, audits NativeLegacyDisplay.o vtable PAC
      relocations, strips __mod_init_func / __init_offsets via llvm-objcopy,
      archives build/native-legacy-display/libNativeLegacyDisplay.late.a, and
      writes build-report.json.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

EXPECTED_SLIDE = 0x1F000000000
EXPECTED_BASE_SLOTS = 272
EXPECTED_INSTANCE_SIZE = 0x23A0
EXPECTED_DISPLAY_WIDTH_OFF = 0x21B0
EXPECTED_DISPLAY_HEIGHT_OFF = 0x21B4
EXPECTED_REQUEST_RECT0_OFF = 0x11
EXPECTED_REQUEST_RECT1_OFF = 0x51
EXPECTED_REQUEST_MASKS_OFF = 0x478
LEGACY_CLASS = "IOMobileFramebufferLegacy"
DEFAULT_PROFILE = "macos-27.3-26C5035r"
CXX_RECORD_REL = Path("build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")

REQUIRED_GOP_FILES = (
    "NativeLegacyDisplay.cpp",
    "NativeLegacyRequest.h",
    "NativeGOPWire.h",
    "NativeHalfCodes.h",
    "NativeLatchSchedule.h",
    "NativeScanReturn.h",
    "NativeSnapshotPin.h",
    "NativeTimedPresent.h",
    "NativeDpuBackend.h",
    "NativeGpuTrace.h",
)

PLANAR_BINDINGS = frozenset({
    "_native_legacy_surface_plane_offset",
    "_native_legacy_surface_plane_stride",
    "_native_legacy_surface_plane_width",
    "_native_legacy_surface_plane_height",
    "_native_legacy_surface_plane_element",
    "_native_legacy_surface_plane_size",
    "_native_legacy_surface_copy_value",
})

DATA_BINDINGS = frozenset({
    "__ZN25IOMobileFramebufferLegacy10gMetaClassE",
    "__ZTV25IOMobileFramebufferLegacy",
})

SIPHASH_KEY = bytes([
    0xB5, 0xD4, 0xC9, 0xEB, 0x79, 0x10, 0x4A, 0x79,
    0x6F, 0xEC, 0x8B, 0x1B, 0x42, 0x87, 0x81, 0xD4,
])


def _rotl64(value: int, shift: int) -> int:
    mask = 0xFFFFFFFFFFFFFFFF
    return ((value << shift) | (value >> (64 - shift))) & mask


def ptrauth_string_discriminator(name: str) -> int:
    """Compute clang ptrauth_string_discriminator (SipHash-2-4 % 0xffff + 1)."""
    mask = 0xFFFFFFFFFFFFFFFF
    k0, k1 = struct.unpack("<2Q", SIPHASH_KEY)
    v0 = 0x736F6D6570736575 ^ k0
    v1 = 0x646F72616E646F6D ^ k1
    v2 = 0x6C7967656E657261 ^ k0
    v3 = 0x7465646279746573 ^ k1

    def sipround() -> None:
        nonlocal v0, v1, v2, v3
        v0 = (v0 + v1) & mask
        v1 = _rotl64(v1, 13) ^ v0
        v0 = _rotl64(v0, 32)
        v2 = (v2 + v3) & mask
        v3 = _rotl64(v3, 16) ^ v2
        v0 = (v0 + v3) & mask
        v3 = _rotl64(v3, 21) ^ v0
        v2 = (v2 + v1) & mask
        v1 = _rotl64(v1, 17) ^ v2
        v2 = _rotl64(v2, 32)

    data = name.encode("utf-8")
    full = len(data) & ~7
    for idx in range(0, full, 8):
        word = struct.unpack_from("<Q", data, idx)[0]
        v3 ^= word
        sipround()
        sipround()
        v0 ^= word
    tail = (len(data) << 56) & mask
    for idx, byte in enumerate(data[full:]):
        tail |= byte << (8 * idx)
    v3 ^= tail
    sipround()
    sipround()
    v0 ^= tail
    v2 ^= 0xFF
    for _ in range(4):
        sipround()
    return ((v0 ^ v1 ^ v2 ^ v3) % 0xFFFF) + 1


def _sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _parse_hex_int(value: object, label: str) -> int:
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        return int(value, 0)
    raise ValueError(f"{label}: expected int or hex string, got {type(value).__name__}")


def find_llvm_objcopy() -> Path | None:
    """Locate llvm-objcopy via PATH, MacPorts llvm-*, and Homebrew fixed paths."""
    direct = shutil.which("llvm-objcopy")
    if direct:
        return Path(direct)

    macports = sorted(
        Path("/opt/local/libexec").glob("llvm-*/bin/llvm-objcopy"),
        key=lambda p: [int(x) for x in re.findall(r"\d+", p.parent.parent.name)] or [0],
        reverse=True,
    )
    for candidate in macports:
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate

    for fixed in (
        Path("/opt/homebrew/opt/llvm/bin/llvm-objcopy"),
        Path("/usr/local/opt/llvm/bin/llvm-objcopy"),
    ):
        if fixed.is_file() and os.access(fixed, os.X_OK):
            return fixed
    return None


def parse_pinned_kc_sha256(os_abi_header: Path) -> str:
    text = os_abi_header.read_text(encoding="utf-8")
    m = re.search(r'^\s*#define\s+OS_ABI_KC_SHA256\s+"([0-9a-fA-F]{64})"', text, re.M)
    if not m:
        raise ValueError(f"OS_ABI_KC_SHA256 not found in {os_abi_header}")
    return m.group(1).lower()


def validate_abi_fixture(abi: dict[str, object], pinned_sha256: str) -> dict[str, object]:
    """Verify legacy-display.json schema, SHA-256, offsets, and PAC discriminators."""
    kc_sha = str(abi.get("kernelcache_sha256", "")).lower()
    if kc_sha != pinned_sha256.lower():
        raise ValueError(f"kernelcache_sha256 mismatch: fixture={kc_sha!r} != OsAbiOffsets.h={pinned_sha256!r}")

    slide = _parse_hex_int(abi.get("collection_slide"), "collection_slide")
    if slide != EXPECTED_SLIDE:
        raise ValueError(f"collection_slide mismatch: {slide:#x} != {EXPECTED_SLIDE:#x}")

    base_slots = int(abi.get("base_slots", -1))  # type: ignore[arg-type]
    if base_slots != EXPECTED_BASE_SLOTS:
        raise ValueError(f"base_slots mismatch: {base_slots} != {EXPECTED_BASE_SLOTS}")

    instance_size = _parse_hex_int(abi.get("instance_size"), "instance_size")
    if instance_size != EXPECTED_INSTANCE_SIZE:
        raise ValueError(f"instance_size mismatch: {instance_size:#x} != {EXPECTED_INSTANCE_SIZE:#x}")

    vtable_va = _parse_hex_int(abi.get("vtable"), "vtable")
    pure_target = _parse_hex_int(abi.get("pure_target"), "pure_target")

    raw_slots = abi.get("slots")
    if not isinstance(raw_slots, list) or len(raw_slots) <= base_slots:
        raise ValueError("slots list missing or shorter than base_slots")
    slots = [(_parse_hex_int(pair[0], f"slots[{idx}][0]"), _parse_hex_int(pair[1], f"slots[{idx}][1]"))
             for idx, pair in enumerate(raw_slots)]

    methods = abi.get("methods")
    prototypes = abi.get("prototypes")
    names = abi.get("names")
    bindings = abi.get("bindings")
    display = abi.get("display")
    request = abi.get("request")
    notify = abi.get("notify", {})
    if not all(isinstance(x, dict) for x in (methods, prototypes, names, bindings, display, request, notify)):
        raise ValueError("methods/prototypes/names/bindings/display/request/notify must be JSON objects")

    assert isinstance(methods, dict)
    assert isinstance(prototypes, dict)
    assert isinstance(names, dict)
    assert isinstance(bindings, dict)
    assert isinstance(display, dict)
    assert isinstance(request, dict)
    assert isinstance(notify, dict)

    if int(display.get("width", -1)) != EXPECTED_DISPLAY_WIDTH_OFF:
        raise ValueError(f"display.width mismatch: {display.get('width')} != {EXPECTED_DISPLAY_WIDTH_OFF:#x}")
    if int(display.get("height", -1)) != EXPECTED_DISPLAY_HEIGHT_OFF:
        raise ValueError(f"display.height mismatch: {display.get('height')} != {EXPECTED_DISPLAY_HEIGHT_OFF:#x}")
    if int(request.get("masks", -1)) != EXPECTED_REQUEST_MASKS_OFF:
        raise ValueError(f"request.masks mismatch: {request.get('masks')} != {EXPECTED_REQUEST_MASKS_OFF:#x}")
    if int(request.get("rect0", -1)) != EXPECTED_REQUEST_RECT0_OFF:
        raise ValueError(f"request.rect0 mismatch: {request.get('rect0')} != {EXPECTED_REQUEST_RECT0_OFF:#x}")
    if int(request.get("rect1", -1)) != EXPECTED_REQUEST_RECT1_OFF:
        raise ValueError(f"request.rect1 mismatch: {request.get('rect1')} != {EXPECTED_REQUEST_RECT1_OFF:#x}")

    pure_slots = {idx for idx, (target, _) in enumerate(slots) if target == pure_target}
    method_slots = {label: int(slot) for label, slot in methods.items()}
    if len(set(method_slots.values())) != len(method_slots):
        raise ValueError("duplicate slot assignment in methods")
    uncovered_pure = sorted(pure_slots - set(method_slots.values()))
    if uncovered_pure:
        raise ValueError(f"pure virtual slots missing method overrides: {uncovered_pure}")

    missing_protos = sorted(set(method_slots) - set(prototypes))
    if missing_protos:
        raise ValueError(f"methods missing prototypes: {missing_protos}")

    covered_slots: set[int] = set()
    verified_discriminators = 0
    for key, pair in names.items():
        if not isinstance(pair, list) or len(pair) != 2:
            raise ValueError(f"names[{key!r}] must be [alias, suffix]")
        alias, suffix = str(pair[0]), str(pair[1])
        if key in method_slots:
            slot = method_slots[key]
        elif key.startswith("opaque") and key[6:].isdigit():
            slot = int(key[6:])
        else:
            raise ValueError(f"unexpected names key {key!r}")
        if not (base_slots <= slot < len(slots)):
            raise ValueError(f"slot {slot} for {key!r} out of range [{base_slots}, {len(slots)})")
        if slot in covered_slots:
            raise ValueError(f"duplicate names entry for slot {slot}")
        covered_slots.add(slot)
        mangled = f"_ZN{len(LEGACY_CLASS)}{LEGACY_CLASS}{len(alias)}{alias}{suffix}"
        got = ptrauth_string_discriminator(mangled)
        want = slots[slot][1]
        if got != want:
            raise ValueError(f"PAC discriminator mismatch for {key} (slot {slot}, {mangled}): got {got:#x} != want {want:#x}")
        verified_discriminators += 1

    expected_slots = set(range(base_slots, len(slots)))
    missing_names = sorted(expected_slots - covered_slots)
    if missing_names:
        raise ValueError(f"slots missing PAC-verified names entries: {missing_names[:10]}")

    planar_present = [sym for sym in sorted(PLANAR_BINDINGS) if sym in bindings and _parse_hex_int(bindings[sym], sym) != 0]
    if planar_present and len(planar_present) != len(PLANAR_BINDINGS):
        raise ValueError(f"incomplete planar IOSurface bindings: {len(planar_present)} of {len(PLANAR_BINDINGS)}")
    has_planar = len(planar_present) == len(PLANAR_BINDINGS)

    slid_bindings = {sym: _parse_hex_int(va, sym) + slide for sym, va in bindings.items()}
    return {
        "kernelcache_sha256": kc_sha,
        "collection_slide": slide,
        "vtable_va": vtable_va,
        "instance_size": instance_size,
        "base_slots": base_slots,
        "slot_count": len(slots),
        "pure_target": pure_target,
        "pure_slots": sorted(pure_slots),
        "slots": slots,
        "methods": method_slots,
        "prototypes": prototypes,
        "names": names,
        "bindings_raw": {sym: _parse_hex_int(va, sym) for sym, va in bindings.items()},
        "bindings_slid": slid_bindings,
        "has_planar_iosurface": has_planar,
        "verified_discriminators": verified_discriminators,
        "display": display,
        "request": request,
        "notify": notify,
        "leaves": list(abi.get("leaves", [])),
        "family_text": [_parse_hex_int(x, "family_text") for x in abi.get("family_text", [])],
    }


def render_abi_header(info: dict[str, object], abi_filename: str) -> str:
    """Render OriginalLegacyFramebufferABI.h with arm64e PAC-matched slot renames."""
    display: dict[str, int] = info["display"]  # type: ignore[assignment]
    request: dict[str, int] = info["request"]  # type: ignore[assignment]
    notify: dict[str, int] = info["notify"]  # type: ignore[assignment]
    methods: dict[str, int] = info["methods"]  # type: ignore[assignment]
    prototypes: dict[str, str] = info["prototypes"]  # type: ignore[assignment]
    names: dict[str, list[str]] = info["names"]  # type: ignore[assignment]
    slots: list[tuple[int, int]] = info["slots"]  # type: ignore[assignment]
    base_slots: int = info["base_slots"]  # type: ignore[assignment]
    instance_size: int = info["instance_size"]  # type: ignore[assignment]
    pure_slots = set(info["pure_slots"])  # type: ignore[arg-type]
    has_planar: bool = bool(info["has_planar_iosurface"])
    leaves = " ".join(f"LEAF({idx})" for idx in info["leaves"])  # type: ignore[union-attr]
    by_slot = {slot: label for label, slot in methods.items()}
    renames = "".join(f"#define {label} {alias}\n" for label, (alias, _suffix) in names.items())
    protection_def = "#define NATIVE_LEGACY_PROTECTION_BITS 1\n" if "protectionBits" in methods else ""

    lines = [
        "// SPDX-License-Identifier: BSD-2-Clause-Patent",
        f"// Generated by build-gop-framebuffer.py from {abi_filename}.",
        f"// kernelcache_sha256: {info['kernelcache_sha256']}",
        f"// collection_slide: {info['collection_slide']:#x}",
        "// Every virtual slot carries a name whose SipHash-2-4 ptrauth discriminator",
        "// matches the live 26C5035r IOMobileFramebufferLegacy vtable.",
        "#pragma once",
        "#include <IOKit/IOService.h>",
        "#include <libkern/libkern.h>",
        'extern "C" OSObject *native_legacy_default_surface_create(OSObject *, uint32_t, uint32_t);',
        "struct OriginalLegacySwapRequest;",
        "struct OriginalLegacyStateRequest {",
        "    uint32_t skipRequested, requested, skipPowered, powered;",
        "    uint8_t changed;",
        "    uint8_t pad[11];",
        "};",
        f"static constexpr unsigned kLegacyVsyncClients = {display['vsync_clients']};",
        (
            f"static constexpr unsigned kRequestRect0 = {request['rect0']}, "
            f"kRequestRect1 = {request['rect1']}, kRequestMasks = {request['masks']}, "
            f"kRequestOptions = {request['options']}, kRequestDims = {request['dims']}, "
            f"kRequestSurfaces = {request['surfaces']}, kRequestNext = {request['next']};"
        ),
        f"#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}",
        "#define NATIVE_LEGACY_DEFAULT_SURFACE 1",
        f"#define NATIVE_LEGACY_HAS_PLANAR_IOSURFACE {int(has_planar)}",
        "#define NATIVE_LEGACY_CANCEL_SWAPS 1",
    ]
    if protection_def:
        lines.append(protection_def.rstrip("\n"))
    lines.extend([
        "#define NATIVE_LEGACY_MACOS 1",
        f"static constexpr unsigned kLegacyCurrentSwap = {display['current']};",
        (
            f"static constexpr unsigned kRequestDropReasons = {request.get('drop_reasons', 0)}, "
            f"kRequestSwapInfoA = {request.get('swap_info_a', 0)}, "
            f"kRequestSwapInfoB = {request.get('swap_info_b', 0)};"
        ),
        (
            f"static constexpr unsigned kLegacySwapInfoTime = {display.get('swap_info_time', 0)}, "
            f"kLegacySwapInfoHeld = {display.get('swap_info_held', 0)};"
        ),
        (
            f"static constexpr unsigned kNotifyAsyncReference = {notify.get('async_reference', 0)}, "
            f"kNotifyMask = {notify.get('mask', 0)}, "
            f"kNotifyLastTime = {notify.get('last_time', 0)};"
        ),
        f"static constexpr unsigned kLegacyDefaultSurface = {display['default_surface']};",
        renames.rstrip("\n"),
        f"class {LEGACY_CLASS} : public IOService {{",
        f"    OSDeclareAbstractStructors({LEGACY_CLASS})",
        f"    unsigned char originalPrivate[{instance_size:#x} - sizeof(IOService)];",
        "public:",
        "    bool installDefaultSurface(uint32_t width, uint32_t height) {",
        "        auto self = reinterpret_cast<unsigned char *>(this);",
        "        OSObject *root = nullptr, *surface = nullptr;",
        "        memcpy(&surface, self + kLegacyDefaultSurface, sizeof(surface));",
        "        if (surface) return true;",
        f"        memcpy(&root, self + {display['surface_root']}, sizeof(root));",
        "        if (!root) return false;",
        "        surface = native_legacy_default_surface_create(root, width, height);",
        "        if (!surface) return false;",
        "        memcpy(self + kLegacyDefaultSurface, &surface, sizeof(surface));",
        "        return true;",
        "    }",
        "    void installBootDimensions(uint32_t width, uint32_t height) {",
        f"        memcpy(reinterpret_cast<unsigned char *>(this) + {display['width']}, &width, 4);",
        f"        memcpy(reinterpret_cast<unsigned char *>(this) + {display['height']}, &height, 4);",
        "    }",
        "    const OriginalLegacySwapRequest *pendingSwapRequest() const {",
        "        const OriginalLegacySwapRequest *request = nullptr;",
        f"        memcpy(&request, reinterpret_cast<const unsigned char *>(this) + {display['head']}, sizeof(request));",
        "        return request;",
        "    }",
        "    const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {",
        "        if (!request) return nullptr;",
        "        const OriginalLegacySwapRequest *next = nullptr;",
        "        memcpy(&next, reinterpret_cast<const unsigned char *>(request) + kRequestNext, sizeof(next));",
        "        return next;",
        "    }",
        "    bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {",
        "        auto self = reinterpret_cast<unsigned char *>(this);",
        "        auto bytes = reinterpret_cast<const unsigned char *>(request);",
        "        const void *current = nullptr, *head = nullptr, *tail = nullptr, *next = nullptr, *previous = nullptr;",
        f"        memcpy(&current, self + {display['current']}, 8);",
        f"        memcpy(&head, self + {display['head']}, 8);",
        f"        memcpy(&tail, self + {display['tail']}, 8);",
        "        if (!request || current || head != request) return false;",
        f"        memcpy(&next, bytes + {request['next']}, 8);",
        f"        memcpy(&previous, bytes + {request['prev']}, 8);",
        f"        if (previous != self + {display['head']}) return false;",
        "        if (next) {",
        f"            const void *link = self + {display['head']};",
        f"            memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next)) + {request['prev']}, &link, 8);",
        f"        }} else if (tail != bytes + {request['next']}) return false;",
        f"        memcpy(self + {display['current']}, &request, 8);",
        f"        if (next) {{ memcpy(self + {display['head']}, &next, 8); }}",
        f"        else {{ const void *empty = nullptr, *emptyTail = self + {display['head']}; memcpy(self + {display['head']}, &empty, 8); memcpy(self + {display['tail']}, &emptyTail, 8); }}",
        "        return true;",
        "    }",
        "    void free() override;",
        "    bool init(OSDictionary *properties = nullptr) override;",
        "    IOReturn setProperties(OSObject *) override;",
        "    void systemWillShutdown(IOOptionBits) override;",
        "    IOService *probe(IOService *, SInt32 *) override;",
        "    bool start(IOService *) override;",
        "    void stop(IOService *) override;",
        "    IOWorkLoop *getWorkLoop() const override;",
        "    IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **) override;",
        "    IOReturn setPowerState(unsigned long, IOService *) override;",
    ])
    for idx in range(base_slots, len(slots)):
        if idx in by_slot:
            lines.append(f"    virtual {prototypes[by_slot[idx]]};")
        elif idx in pure_slots:
            lines.append(f"    virtual __attribute__((noreturn)) void opaque{idx}() = 0;")
        else:
            lines.append(f'    virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{idx}();')
    lines.append("};")
    lines.append(f'static_assert(sizeof({LEGACY_CLASS}) == {instance_size:#x}, "Actual original instance extent");')
    return "\n".join(lines) + "\n"


def render_bindings_asm(bindings_slid: dict[str, int], slide: int) -> tuple[str, str]:
    """Render BTI/B trampolines and slid absolute symbol definitions."""
    stub_lines = [
        "// SPDX-License-Identifier: BSD-2-Clause-Patent",
        f"// Generated by build-gop-framebuffer.py (collection_slide = {slide:#x}).",
        ".text",
        ".p2align 2",
    ]
    addr_lines = [
        "// SPDX-License-Identifier: BSD-2-Clause-Patent",
        f"// Generated by build-gop-framebuffer.py (collection_slide = {slide:#x}).",
    ]
    for name, va in sorted(bindings_slid.items()):
        if name in DATA_BINDINGS:
            addr_lines.append(f".globl {name}")
            addr_lines.append(f".set {name}, {va:#x}")
        else:
            addr_lines.append(f".globl {name}.original")
            addr_lines.append(f".set {name}.original, {va:#x}")
            stub_lines.append(f".globl {name}")
            stub_lines.append(f"{name}:")
            stub_lines.append("    bti c")
            stub_lines.append(f"    b {name}.original")
    return "\n".join(stub_lines) + "\n", "\n".join(addr_lines) + "\n"


def render_support_cpp(has_planar: bool) -> str:
    """Render minimal support glue for NativeLegacyDisplay default surface creation."""
    parts = [
        "// SPDX-License-Identifier: BSD-2-Clause-Patent",
        "// Generated by build-gop-framebuffer.py.",
        "#include <IOKit/IOMemoryDescriptor.h>",
        "#include <libkern/c++/OSDictionary.h>",
        "#include <libkern/c++/OSNumber.h>",
        'extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);',
        'extern "C" OSObject *native_legacy_surface_create(OSObject *, void *, OSDictionary *);',
        'extern "C" IOReturn native_legacy_surface_allocate(OSObject *);',
        'extern "C" uint64_t native_legacy_surface_width(OSObject *);',
        'extern "C" uint64_t native_legacy_surface_height(OSObject *);',
        'extern "C" uint64_t native_legacy_surface_stride(OSObject *);',
        'extern "C" uint32_t native_legacy_surface_format(OSObject *);',
        'extern "C" uint32_t native_legacy_surface_planes(OSObject *);',
        'extern "C" OSObject *native_legacy_default_surface_create(OSObject *root, uint32_t width, uint32_t height) {',
        "    if (!root || !width || !height || width > 16384 || height > 16384) return nullptr;",
        "    const uint64_t stride = (uint64_t(width) * 4u + 127u) & ~uint64_t(127u);",
        "    const uint64_t bytes = (stride * height + 16383u) & ~uint64_t(16383u);",
        "    OSDictionary *props = OSDictionary::withCapacity(6);",
        "    if (!props) return nullptr;",
        '    const char *keys[6] = {"IOSurfaceWidth", "IOSurfaceHeight", "IOSurfaceBytesPerRow",',
        '                           "IOSurfaceBytesPerElement", "IOSurfacePixelFormat", "IOSurfaceAllocSize"};',
        "    const uint64_t vals[6] = {width, height, stride, 4u, 0x42475241u, bytes};",
        "    bool ok = true;",
        "    for (unsigned i = 0; i < 6 && ok; ++i) {",
        "        OSNumber *num = OSNumber::withNumber(vals[i], 64);",
        "        ok = num && props->setObject(keys[i], num);",
        "        if (num) num->release();",
        "    }",
        "    OSObject *surface = ok ? native_legacy_surface_create(root, nullptr, props) : nullptr;",
        "    props->release();",
        "    if (!surface) return nullptr;",
        "    const IOReturn st = native_legacy_surface_allocate(surface);",
        "    IOMemoryDescriptor *mem = native_legacy_surface_descriptor(surface);",
        "    ok = st == kIOReturnSuccess && mem && mem->getLength() >= bytes &&",
        "         native_legacy_surface_width(surface) == width &&",
        "         native_legacy_surface_height(surface) == height &&",
        "         native_legacy_surface_stride(surface) == stride &&",
        "         native_legacy_surface_format(surface) == 0x42475241u &&",
        "         native_legacy_surface_planes(surface) == 0u;",
        "    if (!ok) { surface->release(); return nullptr; }",
        "    return surface;",
        "}",
        'extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {',
        "    IOMemoryDescriptor *mem = native_legacy_surface_descriptor(surface);",
        "    return mem ? mem->getLength() : 0u;",
        "}",
    ]
    if not has_planar:
        parts.extend([
            'extern "C" uint64_t native_legacy_surface_plane_offset(OSObject *, uint32_t) { return 0; }',
            'extern "C" uint64_t native_legacy_surface_plane_stride(OSObject *, uint32_t) { return 0; }',
            'extern "C" uint64_t native_legacy_surface_plane_width(OSObject *, uint32_t) { return 0; }',
            'extern "C" uint64_t native_legacy_surface_plane_height(OSObject *, uint32_t) { return 0; }',
            'extern "C" uint64_t native_legacy_surface_plane_element(OSObject *, uint32_t) { return 0; }',
            'extern "C" uint64_t native_legacy_surface_plane_size(OSObject *, uint32_t) { return 0; }',
            'extern "C" OSObject *native_legacy_surface_copy_value(OSObject *, const char *, uint32_t *) { return nullptr; }',
        ])
    return "\n".join(parts) + "\n"


def _parse_macho_object(data: bytes) -> dict[str, object]:
    magic, cpu, _, _, count = struct.unpack_from("<5I", data, 0)
    if (magic, cpu) != (0xFEEDFACF, 0x100000C):
        raise ValueError("expected 64-bit arm64 Mach-O relocatable object")
    commands: list[tuple[int, int, int]] = []
    segments: list[dict[str, object]] = []
    offset = 32
    for _ in range(count):
        cmd, size = struct.unpack_from("<2I", data, offset)
        commands.append((cmd, offset, size))
        if cmd == 0x19:
            nsects, = struct.unpack_from("<I", data, offset + 64)
            sections: list[dict[str, object]] = []
            for idx in range(nsects):
                at = offset + 72 + 80 * idx
                va, length, fileoff = struct.unpack_from("<QQI", data, at + 32)
                sections.append({
                    "name": data[at:at + 16].rstrip(b"\0").decode("utf-8", errors="replace"),
                    "va": va,
                    "size": length,
                    "fileoff": fileoff,
                    "command_offset": at,
                })
            segments.append({"sections": sections})
        offset += size
    return {"commands": commands, "segments": segments}


def _macho_text_bytes(data: bytes, parsed: dict[str, object]) -> bytes:
    for seg in parsed["segments"]:  # type: ignore[union-attr]
        for sec in seg["sections"]:
            if sec["name"] == "__text":
                off = int(sec["fileoff"])
                sz = int(sec["size"])
                return data[off:off + sz]
    raise ValueError("missing __text section in object")


def _audit_compiled_vtable(obj_bytes: bytes, info: dict[str, object]) -> tuple[list[int], list[int], dict[str, int]]:
    parsed = _parse_macho_object(obj_bytes)
    symtab_off = next(pos for cmd, pos, _ in parsed["commands"] if cmd == 2)  # type: ignore[union-attr]
    symoff, nsyms, stroff, _ = struct.unpack_from("<4I", obj_bytes, symtab_off + 8)
    symbols: list[tuple[str, int, int]] = []
    for idx in range(nsyms):
        strx, kind, _sect, _desc, va = struct.unpack_from("<IBBHQ", obj_bytes, symoff + 16 * idx)
        end = obj_bytes.index(b"\0", stroff + strx)
        symbols.append((obj_bytes[stroff + strx:end].decode("utf-8"), va, kind))

    vtable_va = next(va for name, va, _ in symbols if name == "__ZTV19NativeLegacyDisplay")
    entries: dict[int, tuple[str, int]] = {}
    for seg in parsed["segments"]:  # type: ignore[union-attr]
        for sec in seg["sections"]:
            if sec["va"] <= vtable_va < sec["va"] + sec["size"]:
                reloff, nreloc = struct.unpack_from("<2I", obj_bytes, int(sec["command_offset"]) + 56)
                for ridx in range(nreloc):
                    r_addr, r_bits = struct.unpack_from("<2I", obj_bytes, reloff + 8 * ridx)
                    # extern=1, length=3 (8B), type=11 (ARM64_RELOC_AUTHENTICATED_POINTER)
                    if ((r_bits >> 27) & 1) and ((r_bits >> 25) & 3) == 3 and (r_bits >> 28) == 11:
                        word, = struct.unpack_from("<Q", obj_bytes, int(sec["fileoff"]) + r_addr)
                        entries[int(sec["va"]) + r_addr] = (symbols[r_bits & 0xFFFFFF][0], word)

    slots: list[tuple[int, int]] = info["slots"]  # type: ignore[assignment]
    compiled = [entries.get(vtable_va + 16 + idx * 8) for idx in range(len(slots))]
    if not all(compiled) or (vtable_va + 16 + len(slots) * 8) in entries:
        raise RuntimeError(f"expected exact {len(slots)}-entry __ZTV19NativeLegacyDisplay vtable")

    base_slots: int = info["base_slots"]  # type: ignore[assignment]
    pure_slots = set(info["pure_slots"])  # type: ignore[arg-type]
    slide: int = info["collection_slide"]  # type: ignore[assignment]
    family_rng = range(info["family_text"][0], info["family_text"][1]) if info["family_text"] else range(0)  # type: ignore[index]
    bindings: dict[str, int] = dict(info["bindings_slid"])  # type: ignore[arg-type]
    owned: list[int] = []
    native: list[int] = []

    for idx, entry in enumerate(compiled):
        assert entry is not None
        name, word = entry
        if not ((word >> 63) and ((word >> 48) & 1) and (((word >> 49) & 3) == 0) and (((word >> 32) & 0xFFFF) == slots[idx][1])):
            raise RuntimeError(f"slot {idx} ({name}): invalid PAC signature or diversity (expected {slots[idx][1]:#x})")
        if name.startswith(("__ZN19NativeLegacyDisplay", "__ZNK19NativeLegacyDisplay")):
            owned.append(idx)
        elif f"{len(LEGACY_CLASS)}{LEGACY_CLASS}" in name:
            if idx in pure_slots:
                raise RuntimeError(f"slot {idx}: unresolved pure virtual target")
            want = slots[idx][0] + slide
            if bindings.get(name, want) != want:
                raise RuntimeError(f"conflicting original address for {name}")
            bindings[name] = want
        else:
            if idx >= base_slots or (family_rng and slots[idx][0] in family_rng):
                raise RuntimeError(f"slot {idx} ({name}): unexpected native target outside IOService")
            native.append(idx)

    if not (pure_slots <= set(owned)):
        raise RuntimeError(f"pure virtual slots not implemented by NativeLegacyDisplay: {sorted(pure_slots - set(owned))}")
    undefined = {name for name, _va, kind in symbols if kind == 1 and LEGACY_CLASS in name}
    missing = sorted(undefined - set(bindings))
    if missing:
        raise RuntimeError(f"unbound {LEGACY_CLASS} imports: {missing}")
    return owned, native, bindings


def _replay_cpp_cmd(record: dict[str, object], src: Path, dst: Path, extra_flags: list[str]) -> list[str]:
    args = [str(a) for a in record["arguments"]]  # type: ignore[union-attr]
    rec_file = str(record["file"])
    cmd: list[str] = []
    idx = 0
    while idx < len(args):
        tok = args[idx]
        if tok == rec_file:
            cmd.append(str(src))
        elif tok == "-o":
            cmd.extend(["-o", str(dst)])
            idx += 1
        elif tok in ("-MF", "-MT", "-MJ"):
            idx += 1
        elif tok == "-Xclang" and idx + 1 < len(args) and args[idx + 1].startswith("-W"):
            idx += 1
        elif not tok.startswith("-W"):
            cmd.append(tok)
        idx += 1
    cmd.extend(extra_flags)
    return cmd


def _run_build(
    tree: Path,
    out_dir: Path,
    gop_dir: Path,
    info: dict[str, object],
    abi_path: Path,
    page_size: int,
    objcopy: Path | None,
) -> dict[str, object]:
    recipe = tree / CXX_RECORD_REL
    if not recipe.is_file():
        raise RuntimeError(f"missing XNU compile record: {recipe}")
    if objcopy is None:
        raise RuntimeError("build mode requires llvm-objcopy (not found on host)")

    record = json.loads(recipe.read_text(encoding="utf-8").strip().rstrip(","))
    out_dir.mkdir(parents=True, exist_ok=True)

    header_path = out_dir / "OriginalLegacyFramebufferABI.h"
    header_path.write_text(render_abi_header(info, abi_path.name), encoding="utf-8")

    extra_flags = [
        "-Os",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wno-unused-parameter",
        "-Wno-unnecessary-virtual-specifier",
        "-Wno-c99-designator",
        "-Wno-reorder-init-list",
        "-Wno-deprecated-enum-enum-conversion",
        "-I", str(out_dir),
        "-I", str(gop_dir),
        "-I", str(tree / ".cache/xnu-work/osfmk"),
    ]

    display_obj = out_dir / "NativeLegacyDisplay.o"
    display_src = gop_dir / "NativeLegacyDisplay.cpp"
    subprocess.run(_replay_cpp_cmd(record, display_src, display_obj, extra_flags), cwd=str(record["directory"]), check=True)

    raw_obj = display_obj.read_bytes()
    owned, native, bindings = _audit_compiled_vtable(raw_obj, info)

    late_obj = out_dir / "NativeLegacyDisplay.late.o"
    subprocess.run(
        [
            str(objcopy),
            "--remove-section=__DATA,__mod_init_func",
            "--remove-section=__TEXT,__init_offsets",
            "--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp",
            str(display_obj),
            str(late_obj),
        ],
        check=True,
    )
    late_bytes = late_obj.read_bytes()
    if _macho_text_bytes(raw_obj, _parse_macho_object(raw_obj)) != _macho_text_bytes(late_bytes, _parse_macho_object(late_bytes)):
        raise RuntimeError("llvm-objcopy altered __text bytes of NativeLegacyDisplay.late.o")

    support_src = out_dir / "LegacyDisplaySupport.cpp"
    support_src.write_text(render_support_cpp(bool(info["has_planar_iosurface"])), encoding="utf-8")
    support_obj = out_dir / "LegacyDisplaySupport.o"
    subprocess.run(_replay_cpp_cmd(record, support_src, support_obj, extra_flags), cwd=str(record["directory"]), check=True)

    bindings_s, addresses_s = render_bindings_asm(bindings, int(info["collection_slide"]))  # type: ignore[arg-type]
    bindings_asm = out_dir / "original-bindings.S"
    addresses_asm = out_dir / "original-addresses.S"
    bindings_asm.write_text(bindings_s, encoding="utf-8")
    addresses_asm.write_text(addresses_s, encoding="utf-8")

    sdk = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True).strip()
    target_triple = os.environ.get("UNIXNU_XNU_ARCH", "arm64e") + "-apple-ios" + os.environ.get("UNIXNU_IOS_VERSION", "27.0")
    bindings_obj = out_dir / "original-bindings.o"
    addresses_obj = out_dir / "original-addresses.o"
    for src_s, dst_o in ((bindings_asm, bindings_obj), (addresses_asm, addresses_obj)):
        subprocess.run(["xcrun", "clang", "-target", target_triple, "-isysroot", sdk, "-Werror", "-c", str(src_s), "-o", str(dst_o)], check=True)

    archive = out_dir / "libNativeLegacyDisplay.late.a"
    archive.unlink(missing_ok=True)
    ar_env = dict(os.environ, ZERO_AR_DATE="1")
    subprocess.run(
        ["xcrun", "ar", "rcs", str(archive), str(late_obj), str(bindings_obj), str(addresses_obj), str(support_obj)],
        env=ar_env,
        check=True,
    )

    report = {
        "mode": "build",
        "page_size": page_size,
        "kernelcache_sha256": info["kernelcache_sha256"],
        "collection_slide": hex(int(info["collection_slide"])),  # type: ignore[arg-type]
        "archive": str(archive),
        "archive_sha256": _sha256_file(archive),
        "generated_abi_sha256": _sha256_file(header_path),
        "compiled_object_sha256": _sha256_file(display_obj),
        "late_object_sha256": _sha256_file(late_obj),
        "virtual_entries": info["slot_count"],
        "base_slots": info["base_slots"],
        "owned_entries": owned,
        "inherited_native_entries": native,
        "bindings": {name: hex(va) for name, va in sorted(bindings.items())},
        "source_sha256": {name: _sha256_file(gop_dir / name) for name in REQUIRED_GOP_FILES},
        "original_instructions_modified": False,
    }
    (out_dir / "build-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report


def run(args: argparse.Namespace) -> int:
    device = args.device.resolve()
    tree = args.tree.resolve()
    abi_path = (args.abi or (device / f"package/core/OsProfile/profiles/{DEFAULT_PROFILE}/abi/legacy-display.json")).resolve()
    os_abi_header = device / f"package/core/OsProfile/profiles/{DEFAULT_PROFILE}/OsAbiOffsets.h"
    gop_dir = tree / "drivers/GopFramebuffer"
    out_dir = (args.out or (tree / "build/native-legacy-display")).resolve()

    if args.pagesize not in (4096, 16384):
        raise ValueError(f"unsupported --pagesize {args.pagesize} (expected 4096 or 16384)")
    if not os_abi_header.is_file():
        raise FileNotFoundError(f"missing {os_abi_header}")
    if not abi_path.is_file():
        raise FileNotFoundError(f"missing {abi_path}")
    if not gop_dir.is_dir():
        raise FileNotFoundError(f"missing GopFramebuffer directory: {gop_dir}")

    missing_sources = [name for name in REQUIRED_GOP_FILES if not (gop_dir / name).is_file()]
    if missing_sources:
        raise FileNotFoundError(f"missing required GopFramebuffer source(s) in {gop_dir}: {', '.join(missing_sources)}")

    pinned_sha = parse_pinned_kc_sha256(os_abi_header)
    abi_raw = json.loads(abi_path.read_text(encoding="utf-8"))
    info = validate_abi_fixture(abi_raw, pinned_sha)
    objcopy = find_llvm_objcopy()

    if args.emit_preview_dir is not None:
        preview = args.emit_preview_dir.resolve()
        preview.mkdir(parents=True, exist_ok=True)
        (preview / "OriginalLegacyFramebufferABI.h").write_text(render_abi_header(info, abi_path.name), encoding="utf-8")
        bindings_s, addresses_s = render_bindings_asm(info["bindings_slid"], int(info["collection_slide"]))  # type: ignore[arg-type]
        (preview / "original-bindings.S").write_text(bindings_s, encoding="utf-8")
        (preview / "original-addresses.S").write_text(addresses_s, encoding="utf-8")

    if args.check_plan:
        recipe = tree / CXX_RECORD_REL
        report = {
            "mode": "check-plan",
            "status": "ok",
            "profile": DEFAULT_PROFILE,
            "page_size": args.pagesize,
            "abi_fixture": str(abi_path),
            "abi_fixture_sha256": _sha256_file(abi_path),
            "kernelcache_sha256": info["kernelcache_sha256"],
            "collection_slide": hex(int(info["collection_slide"])),  # type: ignore[arg-type]
            "vtable_va": hex(int(info["vtable_va"])),  # type: ignore[arg-type]
            "instance_size": hex(int(info["instance_size"])),  # type: ignore[arg-type]
            "base_slots": info["base_slots"],
            "slot_count": info["slot_count"],
            "pure_slot_count": len(info["pure_slots"]),  # type: ignore[arg-type]
            "method_override_count": len(info["methods"]),  # type: ignore[arg-type]
            "verified_discriminators": info["verified_discriminators"],
            "binding_count": len(info["bindings_slid"]),  # type: ignore[arg-type]
            "has_planar_iosurface": info["has_planar_iosurface"],
            "display_width_off": hex(int(info["display"]["width"])),  # type: ignore[index]
            "display_height_off": hex(int(info["display"]["height"])),  # type: ignore[index]
            "request_masks_off": hex(int(info["request"]["masks"])),  # type: ignore[index]
            "request_rect0_off": hex(int(info["request"]["rect0"])),  # type: ignore[index]
            "request_rect1_off": hex(int(info["request"]["rect1"])),  # type: ignore[index]
            "gop_dir": str(gop_dir),
            "required_sources": list(REQUIRED_GOP_FILES),
            "source_sha256": {name: _sha256_file(gop_dir / name) for name in REQUIRED_GOP_FILES},
            "xnu_recipe_present": recipe.is_file(),
            "llvm_objcopy": str(objcopy) if objcopy else None,
            "original_instructions_modified": False,
        }
        print(json.dumps(report, indent=2))
        return 0

    report = _run_build(tree, out_dir, gop_dir, info, abi_path, args.pagesize, objcopy)
    print(json.dumps(report, indent=2))
    return 0


def main(argv: list[str] | None = None) -> int:
    default_device = Path(os.environ["UNIXNU_DEVICE"]) if os.environ.get("UNIXNU_DEVICE") else Path(__file__).resolve().parents[1]
    default_page_size = int(os.environ.get("UNIXNU_PAGE_SIZE") or "16384")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--device", type=Path, default=default_device, help="UniXNU-piano repository root")
    parser.add_argument("--tree", type=Path, default=Path.cwd(), help="assembled UniXNU build tree (read-only in --check-plan)")
    parser.add_argument("--abi", type=Path, default=None, help="override path to legacy-display.json")
    parser.add_argument("--out", type=Path, default=None, help="override output directory (default: <tree>/build/native-legacy-display)")
    parser.add_argument("--pagesize", type=int, default=default_page_size, help="CPU page size (4096 or 16384)")
    parser.add_argument("--check-plan", action="store_true", help="validate ABI fixture, PAC discriminators, and sources offline")
    parser.add_argument("--emit-preview-dir", type=Path, default=None, help="write generated ABI header and .S files here for inspection")
    parser.add_argument("--json", action="store_true", help="accepted for symmetry; output is always JSON")
    args = parser.parse_args(argv)
    try:
        return run(args)
    except Exception as exc:  # noqa: BLE001
        print(f"build-gop-framebuffer: ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
