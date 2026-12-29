#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Fetch, extract, and verify macOS 27.3 (26C5035r) KernelCache ABI fixtures.

Clean-room extractor built on ../UniXNU/kits/XnuPrelink/kc_image.py and
../UniXNU/scripts/unixnu/ipsw.py. Never writes into ../UniXNU; caches
downloaded/decompressed KernelCache artifacts only under out/ipsw/26C5035r/ and
emits JSON-only fixtures under package/core/OsProfile/profiles/macos-27.3-26C5035r/abi/.

CLI modes:
  --fetch
      HTTP Range fetch of BuildManifest.plist, Mac17,11 (k114cap) KernelCache,
      and VirtualMac (vma2macosap) oracle KernelCache into out/ipsw/26C5035r/.
      Fail closed unless target SHA-256 equals OS_ABI_KC_SHA256.
  --extract --kernelcache <path> [--oracle <path>] [--out-dir <dir>]
      Extracts all 9 base-class ABI records (kc-abi-summary.json) and the full
      arm64e PAC-verified IOMobileFramebufferLegacy fixture (legacy-display.json).
  --verify-fixtures [--device <repo>] [--tree <../UniXNU>] [--out-dir <dir>] [--json]
      Fully offline validation of JSON schemas, pinned SHA-256, SipHash-2-4
      PAC discriminators, IOAccelerator cross-check, and OsAbiOffsets.h match.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import plistlib
import re
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

sys.dont_write_bytecode = True

DEFAULT_PROFILE = "macos-27.3-26C5035r"
EXPECTED_BUILD = "26C5035r"
EXPECTED_KC_SHA256 = "d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9"
IPSW_URL = (
    "https://updates.cdn-apple.com/2026FallSeed/"
    "53df7654-4865-4259-8dae-30177b76f104/"
    "UniversalMac_27.3_26C5035r_Restore.ipsw"
)
NATIVE_LINK_ADDRESS = 0xFFFFFFF007004000
EXPECTED_SLIDE = 0x1F000000000
EXPECTED_IOSERVICE_SLOTS = 272

# The 9 core Apple base classes extracted into kc-abi-summary.json and kOsAbiFixtures[].
TARGET_CLASSES: tuple[tuple[str, str], ...] = (
    ("com.apple.iokit.IOMobileGraphicsFamily", "IOMobileFramebufferLegacy"),
    ("com.apple.iokit.IOGraphicsFamily", "IOAccelerator"),
    ("com.apple.iokit.IOHIDFamily", "IOHIDDevice"),
    ("com.apple.iokit.IOHIDFamily", "IOHIDEventService"),
    ("com.apple.iokit.IONetworkingFamily", "IOEthernetController"),
    ("com.apple.iokit.IONetworkingFamily", "IOEthernetInterface"),
    ("com.apple.iokit.IOCryptoAcceleratorFamily", "IOAESAccelerator"),
    ("com.apple.driver.AppleUSBXDCI", "AppleUSBXDCI"),
    ("com.apple.driver.usb.AppleUSBXHCI", "AppleUSBXHCI"),
)

LEGACY_ENTRY = "com.apple.iokit.IOMobileGraphicsFamily"
LEGACY_CLASS = "IOMobileFramebufferLegacy"
ORACLE_ENTRY = "com.apple.driver.AppleParavirtGPUIOGPUFamily"
ORACLE_CLASS = "AppleParavirtDisplay"

# Method label -> (source: "target"|"oracle", mangled substring, C++ prototype).
LEGACY_METHODS: dict[str, tuple[str, str, str]] = {
    "setDisplayDevice": ("target", "25IOMobileFramebufferLegacy18set_display_deviceEj", "IOReturn setDisplayDevice(uint32_t)"),
    "isMainDisplay": ("target", "25IOMobileFramebufferLegacy15is_main_displayEv", "bool isMainDisplay()"),
    "setDigitalOutMode": ("target", "25IOMobileFramebufferLegacy20set_digital_out_modeEjj", "IOReturn setDigitalOutMode(uint32_t,uint32_t)"),
    "getDotPitch": ("target", "25IOMobileFramebufferLegacy13get_dot_pitchEPj", "IOReturn getDotPitch(uint32_t *)"),
    "setGammaTable": ("target", "25IOMobileFramebufferLegacy15set_gamma_tableE", "IOReturn setGammaTable(void *)"),
    "setColorRemapMode": ("target", "25IOMobileFramebufferLegacy20set_color_remap_modeE", "IOReturn setColorRemapMode(uint32_t)"),
    "getColorRemapMode": ("target", "25IOMobileFramebufferLegacy20get_color_remap_modeE", "IOReturn getColorRemapMode(uint32_t *)"),
    "setNotifyTagMaskGated": ("oracle", "25set_notify_tag_mask_gatedE", "IOReturn setNotifyTagMaskGated(uint32_t,void *,uint32_t)=0"),
    "supportedFrameInfo": ("oracle", "20supported_frame_infoE", "IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0"),
    "swapSetColorMatrix": ("target", "25IOMobileFramebufferLegacy21swap_set_color_matrixE", "IOReturn swapSetColorMatrix(void *,uint32_t,uint32_t)"),
    "factoryPortal": ("oracle", "14factory_portalE", "IOReturn factoryPortal(void *,task_t)=0"),
    "executeFactoryConfigurations": ("oracle", "34executeFactoryConfigurations_gatedEv", "IOReturn executeFactoryConfigurations()=0"),
    "getDisplayDimensions": ("target", "25IOMobileFramebufferLegacy16get_display_sizeEPjS0_", "void getDisplayDimensions(uint32_t *,uint32_t *)"),
    "protectionBits": ("target", "19IOMobileFramebuffer15protection_bitsEv", "uint64_t protectionBits()"),
    "startHardware": ("target", "25IOMobileFramebufferLegacy14start_hardwareEv", "bool startHardware()"),
    "kickSwapQueue": ("target", "25IOMobileFramebufferLegacy16swap_begin_gatedEv", "void kickSwapQueue()"),
    "completeCurrentSwap": ("target", "25IOMobileFramebufferLegacy19swap_complete_gatedEv", "void completeCurrentSwap()"),
    "validateSwap": ("target", "25IOMobileFramebufferLegacy11verify_swapE", "bool validateSwap(const OriginalLegacySwapRequest *)"),
    "create_default_fb_surface": ("target", "25IOMobileFramebufferLegacy25create_default_fb_surfaceEv", "void create_default_fb_surface()"),
    "getRefreshAttributes": ("target", "25IOMobileFramebufferLegacy27get_timing_attributes_gatedE", "bool getRefreshAttributes(uint64_t *,bool)"),
    "setFrameInfoNotificationState": ("oracle", "39set_frame_info_notification_state_gatedE", "IOReturn setFrameInfoNotificationState(void *,bool)=0"),
    "doSwapInfoNotify": ("oracle", "25do_swap_info_notify_gatedE", "IOReturn doSwapInfoNotify(void *,const void *)=0"),
    "finfoSupportIOSharedQueue": ("target", "25IOMobileFramebufferLegacy29finfo_support_io_shared_queueEv", "bool finfoSupportIOSharedQueue()"),
    "collectCompletionReports": ("oracle", "22notify_swap_done_gatedE", "IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0"),
    "notifyCrcReady": ("oracle", "22notify_crc_ready_gatedE", "IOReturn notifyCrcReady(uint32_t)=0"),
    "cancelSwapsAfterTimeout": ("oracle", "19are_timings_enabledEv", "bool cancelSwapsAfterTimeout()"),
    "applyStateRequest": ("target", "25IOMobileFramebufferLegacy34do_power_state_change_action_gatedE", "int applyStateRequest(OriginalLegacyStateRequest *,bool)"),
}

REQUIRED_BINDING_SPECS: dict[str, tuple[str, str]] = {
    "_native_legacy_surface_descriptor": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface19getMemoryDescriptorEv"),
    "_native_legacy_surface_width": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface8getWidthEv"),
    "_native_legacy_surface_height": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface9getHeightEv"),
    "_native_legacy_surface_stride": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface14getBytesPerRowEv"),
    "_native_legacy_surface_format": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface14getPixelFormatEv"),
    "_native_legacy_surface_planes": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface13getPlaneCountEv"),
    "_native_legacy_surface_plane_offset": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface14getPlaneOffsetEj"),
    "_native_legacy_surface_plane_size": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface12getPlaneSizeEj"),
    "_native_legacy_surface_plane_width": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface13getPlaneWidthEj"),
    "_native_legacy_surface_plane_height": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface14getPlaneHeightEj"),
    "_native_legacy_surface_plane_stride": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface19getPlaneBytesPerRowEj"),
    "_native_legacy_surface_plane_element": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface23getPlaneBytesPerElementEj"),
    "_native_legacy_surface_copy_value": ("com.apple.iokit.IOSurface", "__ZNK9IOSurface9copyValueEPKcPj"),
    "_native_legacy_surface_create": ("com.apple.iokit.IOSurface", "__ZN13IOSurfaceRoot13createSurfaceEP4taskP12OSDictionary"),
    "_native_legacy_surface_allocate": ("com.apple.iokit.IOSurface", "__ZN9IOSurface8allocateEv"),
    "_native_legacy_vsync_notify": (LEGACY_ENTRY, "__ZN25IOMobileFramebufferLegacy26swap_notify_dispatch_gatedEyyy"),
    "_native_legacy_set_refresh_properties": (LEGACY_ENTRY, "__ZN25IOMobileFramebufferLegacy27setDisplayRefreshPropertiesEv"),
    "_native_legacy_swap_info_dispatch": (LEGACY_ENTRY, "__ZN25IOMobileFramebufferLegacy31swap_info_notify_dispatch_gatedEPNS_12SwapInfoBlobE"),
    "_native_legacy_relbufinfo_notify_dispatch": (LEGACY_ENTRY, "__ZN25IOMobileFramebufferLegacy26relbufinfo_notify_dispatchEjyy"),
    "_native_legacy_hotplug_notify": (LEGACY_ENTRY, "__ZN25IOMobileFramebufferLegacy14hotPlug_notifyEy"),
    "_native_legacy_ioav_timing": (
        "com.apple.iokit.IOAVFamily",
        "__ZN22IOAVVideoTimingElement8withDataEPK19IOAVVideoTimingData16IOAVStandardType23IOAVVideoTimingStandard",
    ),
    "_native_legacy_ioav_timing_colors": (
        "com.apple.iokit.IOAVFamily",
        "__ZN22IOAVVideoTimingElement16setColorElementsEP7OSArray",
    ),
    "_native_legacy_ioav_color": (
        "com.apple.iokit.IOAVFamily",
        "__ZN21IOAVVideoColorElement16withCapabilitiesE16IOAVStandardTypej22IOAVVideoPixelEncoding"
        "26IOAVVideoColorDynamicRange18IOAVVideoColorEOTF20IOAVVideoColorimetrybPK12OSDictionaryS7_S7_PK5OSSet",
    ),
}

ACCESSOR_CHECK_NAMES = (
    "_native_legacy_surface_descriptor",
    "_native_legacy_surface_width",
    "_native_legacy_surface_height",
    "_native_legacy_surface_stride",
    "_native_legacy_surface_format",
    "_native_legacy_surface_planes",
)

SIPHASH_KEY = bytes([
    0xB5, 0xD4, 0xC9, 0xEB, 0x79, 0x10, 0x4A, 0x79,
    0x6F, 0xEC, 0x8B, 0x1B, 0x42, 0x87, 0x81, 0xD4,
])

ALIAS_SEARCH_C = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ROTL(x, b) (uint64_t)(((x) << (b)) | ((x) >> (64 - (b))))
#define SIPROUND do { \
  v0 += v1; v1 = ROTL(v1, 13) ^ v0; v0 = ROTL(v0, 32); \
  v2 += v3; v3 = ROTL(v3, 16) ^ v2; \
  v0 += v3; v3 = ROTL(v3, 21) ^ v0; \
  v2 += v1; v1 = ROTL(v1, 17) ^ v2; v2 = ROTL(v2, 32); \
} while (0)
static const uint8_t K[16] = {
  0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79,
  0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4
};
static uint64_t le64(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
  return v;
}
static unsigned disc(const char *s) {
  size_t n = strlen(s);
  const uint8_t *in = (const uint8_t *)s;
  uint64_t k0 = le64(K), k1 = le64(K + 8);
  uint64_t v0 = 0x736f6d6570736575ULL ^ k0;
  uint64_t v1 = 0x646f72616e646f6dULL ^ k1;
  uint64_t v2 = 0x6c7967656e657261ULL ^ k0;
  uint64_t v3 = 0x7465646279746573ULL ^ k1;
  size_t full = n & ~(size_t)7;
  for (size_t i = 0; i < full; i += 8) {
    uint64_t m = le64(in + i);
    v3 ^= m; SIPROUND; SIPROUND; v0 ^= m;
  }
  uint64_t b = (uint64_t)n << 56;
  for (size_t i = 0; i < (n & 7); i++) b |= (uint64_t)in[full + i] << (8 * i);
  v3 ^= b; SIPROUND; SIPROUND; v0 ^= b;
  v2 ^= 0xff; SIPROUND; SIPROUND; SIPROUND; SIPROUND;
  return (unsigned)((v0 ^ v1 ^ v2 ^ v3) % 0xffff + 1);
}
int main(void) {
  char prefix[256], ident[256], suffix[256], want_text[32], name[300], mangled[700];
  while (scanf("%255s %255s %255s %31s", prefix, ident, suffix, want_text) == 4) {
    unsigned want = (unsigned)strtoul(want_text, 0, 0), n;
    for (n = 100000; n < 1000000; n++) {
      snprintf(name, sizeof name, "%s_%u", ident, n);
      snprintf(mangled, sizeof mangled, "%s%zu%s%s", prefix, strlen(name), name, suffix);
      if (disc(mangled) == want) break;
    }
    if (n == 1000000) return 1;
    printf("%s\n", name);
  }
  return 0;
}
"""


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


def _ensure_tls_env() -> None:
    if sys.platform == "darwin" and Path("/etc/ssl/cert.pem").is_file():
        os.environ.setdefault("SSL_CERT_FILE", "/etc/ssl/cert.pem")


def _extract_im4p_arm64(zf: zipfile.ZipFile, member: str, dest: Path, im4p_payload) -> tuple[str, int]:
    """Decode one IM4P LZFSE member and extract its single arm64 Mach-O slice."""
    cache_dir = dest.parent
    cache_dir.mkdir(parents=True, exist_ok=True)
    payload = im4p_payload(zf.read(member))
    packed = cache_dir / (dest.name + ".lzfse")
    raw_out = cache_dir / (dest.name + ".fat")
    packed.write_bytes(payload)
    try:
        res = subprocess.run(
            ["/usr/bin/compression_tool", "-decode", "-a", "lzfse", "-i", str(packed), "-o", str(raw_out)],
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            raise RuntimeError(f"compression_tool failed for {member}: {res.stderr.strip()}")
        data = raw_out.read_bytes()
    finally:
        packed.unlink(missing_ok=True)
        raw_out.unlink(missing_ok=True)

    if data[:4] == b"\xca\xfe\xba\xbe":
        count, = struct.unpack(">I", data[4:8])
        slices = [struct.unpack(">5I", data[8 + 20 * i:28 + 20 * i]) for i in range(count)]
        arm64 = [s for s in slices if s[0] == 0x0100000C]
        if len(arm64) != 1:
            raise RuntimeError(f"expected exactly one arm64 slice in {member}, got {len(arm64)}")
        _, _, offset, size, _ = arm64[0]
        data = data[offset:offset + size]
    if data[:4] != b"\xcf\xfa\xed\xfe":
        raise RuntimeError(f"{member} did not decode to a 64-bit little-endian Mach-O")

    partial = dest.with_suffix(dest.suffix + ".partial")
    partial.write_bytes(data)
    partial.replace(dest)
    return _sha256_file(dest), len(data)


def fetch_kernelcaches(device: Path, tree: Path, expected_sha256: str) -> tuple[Path, Path | None, dict[str, object]]:
    """Fetch 26C5035r target and oracle KernelCaches via HTTP Range into out/ipsw/26C5035r/."""
    _ensure_tls_env()
    sys.path.insert(0, str(tree / "scripts"))
    from unixnu.ipsw import RangeFile, im4p_payload  # type: ignore[import-not-found]

    cache_dir = device / "out/ipsw" / EXPECTED_BUILD
    cache_dir.mkdir(parents=True, exist_ok=True)
    target_path = cache_dir / "kernelcache.decompressed"
    oracle_path = cache_dir / "kernelcache.oracle.decompressed"
    manifest_path = cache_dir / "BuildManifest.plist"

    need_target = not (target_path.is_file() and _sha256_file(target_path) == expected_sha256)
    need_oracle = not oracle_path.is_file()

    if need_target or need_oracle or not manifest_path.is_file():
        with RangeFile(IPSW_URL) as rf:
            with zipfile.ZipFile(rf) as zf:
                manifest_bytes = zf.read("BuildManifest.plist")
                manifest_path.write_bytes(manifest_bytes)
                manifest = plistlib.loads(manifest_bytes)

                if need_target:
                    target_id = next(
                        item for item in manifest["BuildIdentities"]
                        if item["Info"]["DeviceClass"] == "k114cap"
                        and item["Info"]["RestoreBehavior"] == "Erase"
                        and int(item["ApChipID"], 16) == 0x6050
                        and int(item["ApBoardID"], 16) == 0x04
                    )
                    member = target_id["Manifest"]["KernelCache"]["Info"]["Path"]
                    sha, _sz = _extract_im4p_arm64(zf, member, target_path, im4p_payload)
                    if sha != expected_sha256:
                        target_path.unlink(missing_ok=True)
                        raise RuntimeError(f"target KC SHA-256 mismatch: got {sha}, expected {expected_sha256}")

                if need_oracle:
                    oracle_id = next(
                        (
                            item for item in manifest["BuildIdentities"]
                            if item["Info"]["DeviceClass"] == "vma2macosap"
                            and item["Info"]["RestoreBehavior"] == "Erase"
                        ),
                        None,
                    )
                    if oracle_id is not None:
                        member = oracle_id["Manifest"]["KernelCache"]["Info"]["Path"]
                        _extract_im4p_arm64(zf, member, oracle_path, im4p_payload)

    target_sha = _sha256_file(target_path)
    if target_sha != expected_sha256:
        raise RuntimeError(f"cached target KC SHA-256 mismatch: got {target_sha}, expected {expected_sha256}")
    oracle_present = oracle_path.is_file()
    info = {
        "ipsw_url": IPSW_URL,
        "build": EXPECTED_BUILD,
        "target_path": str(target_path),
        "target_sha256": target_sha,
        "target_size": target_path.stat().st_size,
        "oracle_path": str(oracle_path) if oracle_present else None,
        "oracle_sha256": _sha256_file(oracle_path) if oracle_present else None,
        "oracle_size": oracle_path.stat().st_size if oracle_present else 0,
    }
    return target_path, (oracle_path if oracle_present else None), info


class KcImage:
    """Thin symbol/vtable/instruction reader over a decompressed arm64e kernel collection."""

    def __init__(self, path: Path, tree: Path) -> None:
        sys.path.insert(0, str(tree / "kits/XnuPrelink"))
        from kc_image import Image  # type: ignore[import-not-found]

        self.Image = Image
        self.path = path
        self.raw = path.read_bytes()
        self.sha256 = hashlib.sha256(self.raw).hexdigest()
        self.size = len(self.raw)
        self.cache = Image(self.raw)
        self.fixups = self.cache.fixups()
        self.names: dict[int, list[str]] = {}
        self.by_entry: dict[str, dict[str, int]] = {}
        for entry, (_va, at) in self.cache.entries.items():
            table: dict[str, int] = {}
            for addr, syms in Image(self.raw, at).symbols().items():
                self.names.setdefault(addr, []).extend(syms)
                for sym in syms:
                    table[sym] = addr
            self.by_entry[entry] = table
        self.symbol_sites = set(self.names)

    def symbol(self, entry: str, name: str) -> int:
        return self.by_entry[entry][name]

    def read_code(self, addr: int, length: int) -> bytes:
        for _va, at in self.cache.entries.values():
            try:
                return self.Image(self.raw, at).read(addr, length)
            except ValueError:
                pass
        raise ValueError(f"address {addr:#x} not backed in any fileset entry")

    def entry_text_range(self, entry: str) -> tuple[int, int]:
        img = self.Image(self.raw, self.cache.entries[entry][1])
        seg = next(s for s in img.segments if s["name"] == "__TEXT_EXEC")
        return int(seg["va"]), int(seg["va"]) + int(seg["size"])

    def vtable(self, entry: str, cls: str) -> tuple[int, list[tuple[int, int, int, int, int]]]:
        """Return (vtable_first_slot_va, [(target, auth, key, diversity, addr_div), ...])."""
        sym_va = self.symbol(entry, f"__ZTV{len(cls)}{cls}")
        start = sym_va + 16
        slots: list[tuple[int, int, int, int, int]] = []
        while True:
            site = start + 8 * len(slots)
            ptr = self.fixups.get(site)
            if not ptr or not ptr[1] or (slots and site in self.symbol_sites):
                break
            target, auth, key, div, addr_div = ptr
            slots.append((int(target), int(auth), int(key), int(div), int(addr_div)))
        return start, slots

    def instance_size(self, entry: str, cls: str) -> int:
        """Decode movz w3, #imm from <cls>::MetaClass::MetaClass()."""
        mc_ctor = self.symbol(entry, f"__ZN{len(cls)}{cls}9MetaClassC2Ev")
        code = self.read_code(mc_ctor, 128)
        for off in range(0, len(code), 4):
            word, = struct.unpack_from("<I", code, off)
            if (word & 0xFFE0001F) == 0x52800003:
                return (word >> 5) & 0xFFFF
        raise RuntimeError(f"{cls}: failed to decode instance size from MetaClassC2Ev")

    def class_bindings(self, entry: str, cls: str) -> dict[str, str]:
        prefix = f"{len(cls)}{cls}"
        return {
            name: hex(self.symbol(entry, name))
            for name in (
                f"__ZN{prefix}C2EPK11OSMetaClass",
                f"__ZN{prefix}D2Ev",
                f"__ZN{prefix}10gMetaClassE",
                f"__ZTV{prefix}",
            )
        }


def _find_mangled_suffixes(cls: str, prototypes: dict[str, str]) -> dict[str, str]:
    """Ask Xcode iphoneos clang++ (arm64e-apple-ios27.0) for Itanium parameter mangling."""
    lines = [
        "#include <stdint.h>",
        "typedef int IOReturn;",
        "typedef struct task *task_t;",
        "struct OriginalLegacySwapRequest;",
        "struct OriginalLegacyStateRequest;",
        f"struct {cls} {{",
    ]
    for label, proto in prototypes.items():
        decl = proto.split("=")[0].strip().replace(f"{label}(", f"P{label}X(")
        lines.append(f"    {decl};")
    lines.append("};")
    for label, proto in prototypes.items():
        decl = proto.split("=")[0].strip()
        ret, rest = decl.split(f"{label}(", 1)
        params = rest.rsplit(")", 1)[0]
        named = ",".join(f"{p} a{i}" for i, p in enumerate(params.split(",")) if p.strip())
        body = "" if ret.strip() == "void" else "return {};"
        lines.append(f"{ret}{cls}::P{label}X({named}) {{ {body} }}")

    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "mangle_probe.cpp"
        obj = Path(tmp) / "mangle_probe.o"
        src.write_text("\n".join(lines) + "\n", encoding="utf-8")
        subprocess.run(
            ["xcrun", "--sdk", "iphoneos", "clang++", "-target", "arm64e-apple-ios27.0",
             "-std=c++17", "-c", str(src), "-o", str(obj)],
            check=True,
        )
        syms = subprocess.check_output(["xcrun", "nm", "-gj", str(obj)], text=True).split()

    out: dict[str, str] = {}
    for label in prototypes:
        marker = f"{len('P' + label + 'X')}P{label}X"
        hits = [s for s in syms if marker in s]
        if len(hits) != 1:
            raise RuntimeError(f"failed to mangle prototype {label}: {hits}")
        out[label] = hits[0][hits[0].index(marker) + len(marker):]
    return out


def _solve_opaque_aliases(requests: list[tuple[str, int, str, int]]) -> list[str]:
    """Find smallest opaque<slot>_<6digits> alias whose mangled name hits target PAC diversity."""
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "alias_search.c"
        exe = Path(tmp) / "alias_search"
        src.write_text(ALIAS_SEARCH_C, encoding="utf-8")
        subprocess.run(["xcrun", "clang", "-O2", "-o", str(exe), str(src)], check=True)
        stdin_data = "".join(f"{prefix} opaque{slot} {suffix} {want:#x}\n" for prefix, slot, suffix, want in requests)
        res = subprocess.run([str(exe)], input=stdin_data, capture_output=True, text=True, check=True)
    aliases = res.stdout.split()
    if len(aliases) != len(requests):
        raise RuntimeError(f"alias solver returned {len(aliases)} names, expected {len(requests)}")
    for (prefix, slot, suffix, want), alias in zip(requests, aliases):
        got = ptrauth_string_discriminator(f"{prefix}{len(alias)}{alias}{suffix}")
        if got != want:
            raise RuntimeError(f"alias verification failed for slot {slot} ({alias}): {got:#x} != {want:#x}")
    return aliases


def _decode_imm_offsets(words: tuple[int, ...]) -> dict[str, set[int]]:
    """Decode straight-line ARM64 unsigned-immediate ldr/str/ldrh and add offsets."""
    found: dict[str, set[int]] = {"ldr_x": set(), "str_x": set(), "ldr_w": set(), "ldrh_w": set(), "add": set()}
    for w in words:
        if (w & 0xFFC00000) == 0xF9400000:
            found["ldr_x"].add(((w >> 10) & 0xFFF) * 8)
        elif (w & 0xFFC00000) == 0xF9000000:
            found["str_x"].add(((w >> 10) & 0xFFF) * 8)
        elif (w & 0xFFC00000) == 0xB9400000:
            found["ldr_w"].add(((w >> 10) & 0xFFF) * 4)
        elif (w & 0xFFC00000) == 0x79400000:
            found["ldrh_w"].add(((w >> 10) & 0xFFF) * 2)
        elif (w & 0xFF800000) == 0x91000000 and not ((w >> 22) & 1):
            found["add"].add((w >> 10) & 0xFFF)
    return found


def _verify_legacy_offsets(kc: KcImage, oracle: KcImage) -> tuple[dict[str, int], dict[str, int], dict[str, int], list[str]]:
    """Instruction-verify IOMobileFramebufferLegacy / swap-request / notify offsets."""
    display = {
        "current": 0x2000,
        "head": 0x2008,
        "tail": 0x2010,
        "vsync_clients": 0x2078,
        "width": 0x21B0,
        "height": 0x21B4,
        "default_surface": 0x2118,
        "surface_root": 0x2100,
        "swap_info_time": 0x108,
        "swap_info_held": 0x239A,
    }
    request = {
        "rect0": 0x11,
        "rect1": 0x51,
        "masks": 0x478,
        "options": 0x484,
        "dims": 0x490,
        "surfaces": 0xD08,
        "next": 0xFC8,
        "prev": 0xFD0,
        "drop_reasons": 0x48C,
        "swap_info_a": 0x430,
        "swap_info_b": 0x470,
    }
    notify = {
        "async_reference": 0x18,
        "mask": 0x78,
        "last_time": 0x80,
    }
    verified: list[str] = []

    # Target KC: display_width() -> ldr w0, [x0, #0x21b0]
    w_va = kc.symbol(LEGACY_ENTRY, "__ZNK25IOMobileFramebufferLegacy13display_widthEv")
    w_insns = struct.unpack("<3I", kc.read_code(w_va, 12))
    if w_insns[1] != (0xB9400000 | (display["width"] // 4) << 10):
        raise RuntimeError(f"display_width() instruction mismatch: {w_insns[1]:#x}")
    verified.append("display.width")

    # Target KC: display_height() -> ldr w0, [x0, #0x21b4]
    h_va = kc.symbol(LEGACY_ENTRY, "__ZNK25IOMobileFramebufferLegacy14display_heightEv")
    h_insns = struct.unpack("<3I", kc.read_code(h_va, 12))
    if h_insns[1] != (0xB9400000 | (display["height"] // 4) << 10):
        raise RuntimeError(f"display_height() instruction mismatch: {h_insns[1]:#x}")
    verified.append("display.height")

    # Target KC: getCurrentSrcRect_gated / getCurrentDstRect_gated -> current, masks, rect0, rect1
    for rect_key, sym in (
        ("rect0", "__ZN25IOMobileFramebufferLegacy23getCurrentSrcRect_gatedEj"),
        ("rect1", "__ZN25IOMobileFramebufferLegacy23getCurrentDstRect_gatedEj"),
    ):
        words = struct.unpack("<16I", kc.read_code(kc.symbol(LEGACY_ENTRY, sym), 64))
        if (0xF9400000 | (display["current"] // 8) << 10 | 0 << 5 | 9) not in words:
            raise RuntimeError(f"{sym}: missing ldr x9, [x0, #{display['current']:#x}]")
        if (0xB9400000 | (request["masks"] // 4) << 10 | 9 << 5 | 10) not in words:
            raise RuntimeError(f"{sym}: missing ldr w10, [x9, #{request['masks']:#x}]")
        if (0x91000000 | request[rect_key] << 10 | 9 << 5 | 9) not in words:
            raise RuntimeError(f"{sym}: missing add x9, x9, #{request[rect_key]:#x}")
        verified.append(f"request.{rect_key}")
    verified.extend(["display.current", "request.masks"])

    # Target KC: create_default_fb_surface -> surface_root (0x2100) and swap_notify_dispatch_gated -> vsync_clients (0x2078)
    cdf_off = _decode_imm_offsets(struct.unpack("<64I", kc.read_code(kc.symbol(LEGACY_ENTRY, "__ZN25IOMobileFramebufferLegacy25create_default_fb_surfaceEv"), 256)))
    if display["surface_root"] not in cdf_off["ldr_x"]:
        raise RuntimeError(f"create_default_fb_surface: missing ldr of surface_root {display['surface_root']:#x}")
    verified.append("display.surface_root")
    if display["default_surface"] in cdf_off["ldr_x"] | cdf_off["str_x"]:
        verified.append("display.default_surface")

    vsync_off = _decode_imm_offsets(struct.unpack("<32I", kc.read_code(kc.symbol(LEGACY_ENTRY, "__ZN25IOMobileFramebufferLegacy26swap_notify_dispatch_gatedEyyy"), 128)))
    if display["vsync_clients"] not in vsync_off["ldr_x"]:
        raise RuntimeError(f"swap_notify_dispatch_gated: missing ldr of vsync_clients {display['vsync_clients']:#x}")
    verified.append("display.vsync_clients")

    # Oracle KC: AppleParavirtDisplay swap queue / surface / swap-info / notify offsets
    sb_off = _decode_imm_offsets(struct.unpack("<64I", oracle.read_code(oracle.symbol(ORACLE_ENTRY, "__ZN20AppleParavirtDisplay16swap_begin_gatedEv"), 256)))
    for field, bucket in (
        ("head", "ldr_x"), ("tail", "str_x"),
    ):
        if display[field] not in sb_off[bucket]:
            raise RuntimeError(f"oracle swap_begin_gated: missing display.{field} {display[field]:#x}")
        verified.append(f"display.{field}")
    for field, bucket in (("next", "ldr_x"), ("prev", "str_x"), ("drop_reasons", "ldr_w")):
        if request[field] not in sb_off[bucket]:
            raise RuntimeError(f"oracle swap_begin_gated: missing request.{field} {request[field]:#x}")
        verified.append(f"request.{field}")

    ph_off = _decode_imm_offsets(struct.unpack("<64I", oracle.read_code(oracle.symbol(ORACLE_ENTRY, "__ZN20AppleParavirtDisplay22program_hardware_gatedEb"), 256)))
    if request["surfaces"] not in ph_off["ldr_x"]:
        raise RuntimeError(f"oracle program_hardware_gated: missing request.surfaces {request['surfaces']:#x}")
    verified.append("request.surfaces")

    nsd_off = _decode_imm_offsets(struct.unpack("<64I", oracle.read_code(oracle.symbol(ORACLE_ENTRY, "__ZN20AppleParavirtDisplay22notify_swap_done_gatedEjP12SwapInfoBlobPjj"), 256)))
    if display["swap_info_time"] not in nsd_off["ldr_x"]:
        raise RuntimeError(f"oracle notify_swap_done_gated: missing display.swap_info_time {display['swap_info_time']:#x}")
    verified.append("display.swap_info_time")
    if request["swap_info_a"] not in nsd_off["ldr_x"] or request["swap_info_b"] not in nsd_off["ldr_w"]:
        raise RuntimeError("oracle notify_swap_done_gated: missing swap_info_a/b")
    verified.extend(["request.swap_info_a", "request.swap_info_b"])

    sin_sym = "__ZN20AppleParavirtDisplay25do_swap_info_notify_gatedEP18IOMFBNotifyRequestPKN25IOMobileFramebufferLegacy12SwapInfoBlobE"
    sin_off = _decode_imm_offsets(struct.unpack("<64I", oracle.read_code(oracle.symbol(ORACLE_ENTRY, sin_sym), 256)))
    if notify["mask"] not in sin_off["ldr_w"] or notify["last_time"] not in sin_off["ldr_x"] or notify["async_reference"] not in sin_off["add"]:
        raise RuntimeError("oracle do_swap_info_notify_gated: missing notify mask/last_time/async_reference")
    verified.extend(["notify.mask", "notify.last_time", "notify.async_reference"])

    return display, request, notify, sorted(set(verified))


def extract_legacy_fixture(kc: KcImage, oracle: KcImage, slide: int, base_slots: int, pure_va: int) -> tuple[dict[str, object], list[str]]:
    """Extract full arm64e PAC-verified IOMobileFramebufferLegacy fixture."""
    vt_va, raw_slots = kc.vtable(LEGACY_ENTRY, LEGACY_CLASS)
    _, oracle_legacy = oracle.vtable(LEGACY_ENTRY, LEGACY_CLASS)
    if [s[3] for s in oracle_legacy] != [s[3] for s in raw_slots]:
        raise RuntimeError("oracle KC IOMobileFramebufferLegacy vtable diversities do not match target KC")
    _, apd_slots = oracle.vtable(ORACLE_ENTRY, ORACLE_CLASS)

    required_divs: list[int] = []
    pure_slots: list[int] = []
    for idx, (target, auth, key, div, addr_div) in enumerate(raw_slots):
        if auth != 1 or key != 0 or addr_div != 1:
            raise RuntimeError(f"IOMobileFramebufferLegacy slot {idx}: unexpected PAC metadata {(auth, key, addr_div)}")
        if target == pure_va:
            div = apd_slots[idx][3]
            pure_slots.append(idx)
        required_divs.append(div)

    oracle_slot_names: dict[int, list[str]] = {}
    for idx, (target, _a, _k, _d, _ad) in enumerate(apd_slots[:len(raw_slots)]):
        oracle_slot_names[idx] = oracle.names.get(target, [])

    methods: dict[str, int] = {}
    prototypes: dict[str, str] = {}
    for label, (source, marker, proto) in LEGACY_METHODS.items():
        if source == "target":
            hits = [idx for idx, (target, *_rest) in enumerate(raw_slots) if any(marker in n for n in kc.names.get(target, []))]
        else:
            hits = [idx for idx, names in oracle_slot_names.items() if any(marker in n for n in names)]
        if len(hits) != 1:
            raise RuntimeError(f"method {label} ({source}:{marker}): matched {len(hits)} slots ({hits})")
        methods[label] = hits[0]
        prototypes[label] = proto

    if len(set(methods.values())) != len(methods):
        raise RuntimeError("two IOMobileFramebufferLegacy methods mapped to the same slot")
    uncovered_pure = sorted(set(pure_slots) - set(methods.values()))
    if uncovered_pure:
        raise RuntimeError(f"pure virtual slots missing backend methods: {uncovered_pure}")

    suffixes = _find_mangled_suffixes(LEGACY_CLASS, prototypes)
    prefix = f"_ZN{len(LEGACY_CLASS)}{LEGACY_CLASS}"
    slot_to_label = {slot: label for label, slot in methods.items()}
    requests: list[tuple[str, int, str, int]] = []
    labels: list[str] = []
    for slot in range(base_slots, len(raw_slots)):
        label = slot_to_label.get(slot)
        suffix = suffixes[label] if label else "Ev"
        requests.append((prefix, slot, suffix, required_divs[slot]))
        labels.append(label or f"opaque{slot}")
    aliases = _solve_opaque_aliases(requests)
    names = {label: [alias, req[2]] for label, alias, req in zip(labels, aliases, requests)}

    bindings = kc.class_bindings(LEGACY_ENTRY, LEGACY_CLASS)
    for out_sym, (owner, kc_sym) in REQUIRED_BINDING_SPECS.items():
        bindings[out_sym] = hex(kc.symbol(owner, kc_sym))
    checks = [[bindings[sym], kc.read_code(int(bindings[sym], 16), 12).hex()] for sym in ACCESSOR_CHECK_NAMES]

    display, request, notify, verified_offsets = _verify_legacy_offsets(kc, oracle)
    fixture = {
        "kernelcache_sha256": kc.sha256,
        "oracle_kernelcache_sha256": oracle.sha256,
        "collection_slide": hex(slide),
        "vtable": hex(vt_va),
        "instance_size": hex(kc.instance_size(LEGACY_ENTRY, LEGACY_CLASS)),
        "slots": [[hex(target), hex(div)] for (target, *_rest), div in zip(raw_slots, required_divs)],
        "base_slots": base_slots,
        "pure_target": hex(pure_va),
        "family_text": [hex(a) for a in kc.entry_text_range(LEGACY_ENTRY)],
        "methods": methods,
        "leaves": [],
        "prototypes": prototypes,
        "bindings": bindings,
        "checks": checks,
        "display": display,
        "request": request,
        "notify": notify,
        "names": names,
        "caller_diversity": {},
        "abi": "macos",
        "build": EXPECTED_BUILD,
    }
    return fixture, verified_offsets


def extract_all(
    kc_path: Path,
    oracle_path: Path | None,
    tree: Path,
    out_dir: Path,
    expected_sha256: str,
) -> tuple[dict[str, object], dict[str, object]]:
    if not kc_path.is_file():
        raise FileNotFoundError(f"missing kernelcache: {kc_path}")
    actual_sha = _sha256_file(kc_path)
    if actual_sha != expected_sha256:
        raise RuntimeError(f"kernelcache SHA-256 mismatch: got {actual_sha}, expected {expected_sha256}")
    if oracle_path is None or not oracle_path.is_file():
        raise FileNotFoundError("oracle kernelcache (vma2) is required to verify pure virtual slots of IOMobileFramebufferLegacy")

    kc = KcImage(kc_path, tree)
    oracle = KcImage(oracle_path, tree)
    slide = NATIVE_LINK_ADDRESS - int(kc.cache.base)
    if slide != EXPECTED_SLIDE:
        raise RuntimeError(f"unexpected collection_slide: {slide:#x} != {EXPECTED_SLIDE:#x}")

    pure_va = kc.symbol("com.apple.kernel", "___cxa_pure_virtual")
    _, io_service_slots = kc.vtable("com.apple.kernel", "IOService")
    base_slots = len(io_service_slots)
    if base_slots != EXPECTED_IOSERVICE_SLOTS:
        raise RuntimeError(f"unexpected IOService slot count: {base_slots} != {EXPECTED_IOSERVICE_SLOTS}")

    legacy_fixture, verified_offsets = extract_legacy_fixture(kc, oracle, slide, base_slots, pure_va)

    classes_out: list[dict[str, object]] = []
    for entry, cls in TARGET_CLASSES:
        if entry not in kc.by_entry:
            raise RuntimeError(f"fileset entry missing from KC: {entry}")
        syms = kc.by_entry[entry]
        prefix = f"{len(cls)}{cls}"
        vt_va, raw_slots = kc.vtable(entry, cls)
        inst_size = kc.instance_size(entry, cls)
        meta_va = syms[f"__ZN{prefix}10gMetaClassE"]
        ctor_va = syms[f"__ZN{prefix}C2EPK11OSMetaClass"]
        dtor_va = syms[f"__ZN{prefix}D2Ev"]
        bad_pac = [idx for idx, (_t, auth, key, _d, addr_div) in enumerate(raw_slots) if not (auth == 1 and key == 0 and addr_div == 1)]
        pure_indices = [idx for idx, (target, *_rest) in enumerate(raw_slots) if target == pure_va]
        pac_ok = len(bad_pac) == 0
        classes_out.append({
            "class_name": cls,
            "base_kext": entry,
            "kc_sha256": kc.sha256,
            "vtable_sym_va": hex(vt_va - 16),
            "vtable_va": hex(vt_va),
            "vtable_slot_count": len(raw_slots),
            "instance_size": inst_size,
            "instance_size_hex": hex(inst_size),
            "metaclass_va": hex(meta_va),
            "ctor_va": hex(ctor_va),
            "dtor_va": hex(dtor_va),
            "pure_slot_count": len(pure_indices),
            "pure_slots": pure_indices,
            "oracle_verified_pure_slots": (cls == LEGACY_CLASS),
            "pac_bad_slots": bad_pac,
            "pac_verified": pac_ok,
        })

    # Cross-check IOAccelerator against UniXNU scripts/data/ioaccelerator-base-abi-26C5035r.json
    ioa_ref_path = tree / "scripts/data/ioaccelerator-base-abi-26C5035r.json"
    ioa_rec = next(c for c in classes_out if c["class_name"] == "IOAccelerator")
    ioa_ref_match = False
    if ioa_ref_path.is_file():
        ioa_ref = json.loads(ioa_ref_path.read_text(encoding="utf-8"))
        if (
            ioa_ref["kernelcache_sha256"] != kc.sha256
            or int(ioa_ref["collection_slide"], 16) != slide
            or ioa_ref["instance_bytes"] != ioa_rec["instance_size"]
            or ioa_ref["virtual_entries"] != ioa_rec["vtable_slot_count"]
            or ioa_ref["metaclass"].lower() != str(ioa_rec["metaclass_va"]).lower()
            or ioa_ref["nondeleting_destructor"].lower() != str(ioa_rec["dtor_va"]).lower()
            or str(ioa_rec["ctor_va"]).lower() not in [x.lower() for x in ioa_ref["protected_compatible_constructor_aliases"]]
        ):
            raise RuntimeError("IOAccelerator extraction does not match UniXNU scripts/data/ioaccelerator-base-abi-26C5035r.json")
        ioa_ref_match = True

    summary = {
        "schema_version": 1,
        "profile": DEFAULT_PROFILE,
        "build": EXPECTED_BUILD,
        "kernelcache_sha256": kc.sha256,
        "kernelcache_size": kc.size,
        "oracle_kernelcache_sha256": oracle.sha256,
        "oracle_kernelcache_size": oracle.size,
        "collection_slide": hex(slide),
        "base_slots": base_slots,
        "pure_target": hex(pure_va),
        "ioaccelerator_ref_matched": ioa_ref_match,
        "legacy_verified_offsets": verified_offsets,
        "display": legacy_fixture["display"],
        "request": legacy_fixture["request"],
        "notify": legacy_fixture["notify"],
        "class_count": len(classes_out),
        "classes": classes_out,
    }

    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "kc-abi-summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    (out_dir / "legacy-display.json").write_text(json.dumps(legacy_fixture, indent=1) + "\n", encoding="utf-8")
    return summary, legacy_fixture


def _parse_os_abi_header(header_path: Path) -> dict[str, object]:
    """Parse key macros and kOsAbiFixtures[] entries from OsAbiOffsets.h."""
    text = header_path.read_text(encoding="utf-8")
    def macro_int(name: str) -> int:
        m = re.search(rf"^\s*#define\s+{re.escape(name)}\s+((?:0[xX][0-9a-fA-F]+|\d+)[uUlL]*)", text, re.M)
        if not m:
            raise ValueError(f"missing macro {name} in {header_path}")
        return int(m.group(1).rstrip("uUlL"), 0)

    def macro_str(name: str) -> str:
        m = re.search(rf'^\s*#define\s+{re.escape(name)}\s+"([^"]*)"', text, re.M)
        if not m:
            raise ValueError(f"missing string macro {name} in {header_path}")
        return m.group(1)

    row_re = re.compile(
        r'\{\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*OS_ABI_KC_SHA256\s*,'
        r'\s*(\d+u?)\s*,\s*(0[xX][0-9a-fA-F]+u?|\d+u?)\s*,\s*\(BOOL\)(\d+)\s*,'
        r'\s*(0[xX][0-9a-fA-F]+ULL)\s*,\s*(0[xX][0-9a-fA-F]+ULL)\s*,'
        r'\s*(0[xX][0-9a-fA-F]+ULL)\s*,\s*(0[xX][0-9a-fA-F]+ULL)\s*\}'
    )
    fixtures = []
    for m in row_re.finditer(text):
        fixtures.append({
            "class_name": m.group(1),
            "base_kext": m.group(2),
            "kc_sha256": macro_str("OS_ABI_KC_SHA256").lower(),
            "vtable_slot_count": int(m.group(3).rstrip("u")),
            "instance_size": int(m.group(4).rstrip("u"), 0),
            "pac_verified": bool(int(m.group(5))),
            "vtable_va": int(m.group(6).rstrip("ULL"), 16),
            "metaclass_va": int(m.group(7).rstrip("ULL"), 16),
            "ctor_va": int(m.group(8).rstrip("ULL"), 16),
            "dtor_va": int(m.group(9).rstrip("ULL"), 16),
        })
    return {
        "kc_sha256": macro_str("OS_ABI_KC_SHA256").lower(),
        "offsets_verified": macro_int("OS_ABI_OFFSETS_VERIFIED"),
        "collection_slide": macro_int("OS_ABI_COLLECTION_SLIDE"),
        "ioservice_slots": macro_int("OS_ABI_IOSERVICE_SLOTS"),
        "display_width_off": macro_int("OS_ABI_DISPLAY_WIDTH_OFF"),
        "request_masks_off": macro_int("OS_ABI_REQUEST_MASKS_OFF"),
        "fixture_count": macro_int("OS_ABI_FIXTURE_COUNT"),
        "fixtures": fixtures,
    }


def verify_fixtures(device: Path, tree: Path, out_dir: Path, header_path: Path | None = None) -> dict[str, object]:
    """Offline verification of kc-abi-summary.json, legacy-display.json, and OsAbiOffsets.h."""
    checks = 0

    def require(cond: bool, msg: str) -> None:
        nonlocal checks
        checks += 1
        if not cond:
            raise ValueError(msg)

    hdr_path = header_path or (device / f"package/core/OsProfile/profiles/{DEFAULT_PROFILE}/OsAbiOffsets.h")
    summary_path = out_dir / "kc-abi-summary.json"
    legacy_path = out_dir / "legacy-display.json"
    require(hdr_path.is_file(), f"missing header {hdr_path}")
    require(summary_path.is_file(), f"missing {summary_path}")
    require(legacy_path.is_file(), f"missing {legacy_path}")

    hdr = _parse_os_abi_header(hdr_path)
    summary = json.loads(summary_path.read_text(encoding="utf-8"))
    legacy = json.loads(legacy_path.read_text(encoding="utf-8"))

    pin = str(hdr["kc_sha256"])
    require(pin == EXPECTED_KC_SHA256, f"OS_ABI_KC_SHA256 mismatch: {pin}")
    require(hdr["offsets_verified"] == 1, f"OS_ABI_OFFSETS_VERIFIED must be 1, got {hdr['offsets_verified']}")
    require(str(summary.get("kernelcache_sha256", "")).lower() == pin, "summary kernelcache_sha256 mismatch")
    require(str(legacy.get("kernelcache_sha256", "")).lower() == pin, "legacy kernelcache_sha256 mismatch")
    require(int(summary["collection_slide"], 16) == EXPECTED_SLIDE == hdr["collection_slide"], "collection_slide mismatch")
    require(int(legacy["collection_slide"], 16) == EXPECTED_SLIDE, "legacy collection_slide mismatch")
    require(int(summary["base_slots"]) == EXPECTED_IOSERVICE_SLOTS == hdr["ioservice_slots"], "base_slots mismatch")
    require(int(legacy["base_slots"]) == EXPECTED_IOSERVICE_SLOTS, "legacy base_slots mismatch")
    require(int(legacy["instance_size"], 16) == 0x23A0, "legacy instance_size != 0x23a0")
    require(int(legacy["display"]["width"]) == 0x21B0 == hdr["display_width_off"], "display.width != 0x21b0")
    require(int(legacy["display"]["height"]) == 0x21B4, "display.height != 0x21b4")
    require(int(legacy["request"]["masks"]) == 0x478 == hdr["request_masks_off"], "request.masks != 0x478")
    require(int(legacy["request"]["rect0"]) == 0x11, "request.rect0 != 0x11")
    require(int(legacy["request"]["rect1"]) == 0x51, "request.rect1 != 0x51")

    # Verify all slots and SipHash-2-4 PAC discriminators in legacy-display.json
    slots = [(int(t, 16), int(d, 16)) for t, d in legacy["slots"]]
    base_slots = int(legacy["base_slots"])
    pure_va = int(legacy["pure_target"], 16)
    pure_slots = {idx for idx, (t, _d) in enumerate(slots) if t == pure_va}
    methods = {k: int(v) for k, v in legacy["methods"].items()}
    require(len(methods) == len(LEGACY_METHODS), f"expected {len(LEGACY_METHODS)} methods, got {len(methods)}")
    require(pure_slots <= set(methods.values()), f"unimplemented pure slots: {sorted(pure_slots - set(methods.values()))}")

    names = legacy["names"]
    covered: set[int] = set()
    for label, pair in names.items():
        alias, suffix = pair
        slot = methods[label] if label in methods else int(label[6:])
        covered.add(slot)
        mangled = f"_ZN{len(LEGACY_CLASS)}{LEGACY_CLASS}{len(alias)}{alias}{suffix}"
        require(ptrauth_string_discriminator(mangled) == slots[slot][1],
                f"PAC discriminator mismatch for {label} slot {slot}")
    require(covered == set(range(base_slots, len(slots))), "legacy-display.json names do not cover all extension slots")

    # Verify all 9 classes in kc-abi-summary.json match OsAbiOffsets.h kOsAbiFixtures[]
    classes = summary["classes"]
    require(len(classes) == len(TARGET_CLASSES), f"expected {len(TARGET_CLASSES)} classes, got {len(classes)}")
    hdr_fixtures = hdr["fixtures"]
    require(hdr["fixture_count"] == len(classes) == len(hdr_fixtures), "OS_ABI_FIXTURE_COUNT mismatch")
    by_name = {f["class_name"]: f for f in hdr_fixtures}
    for cls in classes:
        cname = cls["class_name"]
        require(cname in by_name, f"OsAbiOffsets.h missing fixture for {cname}")
        hf = by_name[cname]
        require(hf["base_kext"] == cls["base_kext"], f"{cname}: base_kext mismatch")
        require(hf["kc_sha256"] == cls["kc_sha256"], f"{cname}: kc_sha256 mismatch")
        require(hf["vtable_slot_count"] == int(cls["vtable_slot_count"]), f"{cname}: vtable_slot_count mismatch")
        require(hf["instance_size"] == int(cls["instance_size"]), f"{cname}: instance_size mismatch")
        require(hf["pac_verified"] == bool(cls["pac_verified"]) and hf["pac_verified"], f"{cname}: pac_verified mismatch")
        require(hf["vtable_va"] == int(cls["vtable_va"], 16), f"{cname}: vtable_va mismatch")
        require(hf["metaclass_va"] == int(cls["metaclass_va"], 16), f"{cname}: metaclass_va mismatch")
        require(hf["ctor_va"] == int(cls["ctor_va"], 16), f"{cname}: ctor_va mismatch")
        require(hf["dtor_va"] == int(cls["dtor_va"], 16), f"{cname}: dtor_va mismatch")

    # Cross-check IOAccelerator against UniXNU scripts/data/ioaccelerator-base-abi-26C5035r.json if present
    ioa_ref_path = tree / "scripts/data/ioaccelerator-base-abi-26C5035r.json"
    ioa_checked = False
    if ioa_ref_path.is_file():
        ioa_ref = json.loads(ioa_ref_path.read_text(encoding="utf-8"))
        ioa = by_name["IOAccelerator"]
        require(ioa["instance_size"] == ioa_ref["instance_bytes"], "IOAccelerator instance_bytes mismatch")
        require(ioa["vtable_slot_count"] == ioa_ref["virtual_entries"], "IOAccelerator virtual_entries mismatch")
        require(ioa["metaclass_va"] == int(ioa_ref["metaclass"], 16), "IOAccelerator metaclass mismatch")
        require(ioa["dtor_va"] == int(ioa_ref["nondeleting_destructor"], 16), "IOAccelerator dtor mismatch")
        ioa_checked = True

    return {
        "mode": "verify-fixtures",
        "status": "ok",
        "kernelcache_sha256": pin,
        "oracle_kernelcache_sha256": summary.get("oracle_kernelcache_sha256"),
        "class_count": len(classes),
        "legacy_slot_count": len(slots),
        "legacy_method_count": len(methods),
        "verified_discriminators": len(names),
        "ioaccelerator_ref_checked": ioa_checked,
        "checks": checks,
    }


def main(argv: list[str] | None = None) -> int:
    default_device = Path(os.environ["UNIXNU_DEVICE"]) if os.environ.get("UNIXNU_DEVICE") else Path(__file__).resolve().parents[1]
    default_tree = default_device.parent / "UniXNU"
    default_out = default_device / f"package/core/OsProfile/profiles/{DEFAULT_PROFILE}/abi"

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--device", type=Path, default=default_device, help="UniXNU-piano repository root")
    parser.add_argument("--tree", type=Path, default=default_tree, help="read-only UniXNU framework checkout")
    parser.add_argument("--fetch", action="store_true", help="fetch target and oracle KCs via HTTP Range into out/ipsw/26C5035r/")
    parser.add_argument("--extract", action="store_true", help="extract JSON ABI fixtures from decompressed KCs")
    parser.add_argument("--verify-fixtures", action="store_true", help="offline verify JSON fixtures and OsAbiOffsets.h")
    parser.add_argument("--kernelcache", type=Path, default=None, help="decompressed target KC path")
    parser.add_argument("--oracle", type=Path, default=None, help="decompressed vma2 oracle KC path")
    parser.add_argument("--out-dir", type=Path, default=None, help="output directory for JSON fixtures")
    parser.add_argument("--header", type=Path, default=None, help="override OsAbiOffsets.h path for --verify-fixtures")
    parser.add_argument("--json", action="store_true", help="emit JSON output")
    args = parser.parse_args(argv)

    if not (args.fetch or args.extract or args.verify_fixtures):
        parser.error("select at least one of --fetch, --extract, or --verify-fixtures")

    device = args.device.resolve()
    tree = args.tree.resolve()
    out_dir = (args.out_dir or (device / f"package/core/OsProfile/profiles/{DEFAULT_PROFILE}/abi")).resolve()

    try:
        result: dict[str, object] = {}
        kc_path = (args.kernelcache or (device / "out/ipsw" / EXPECTED_BUILD / "kernelcache.decompressed")).resolve()
        oracle_path = (args.oracle or (device / "out/ipsw" / EXPECTED_BUILD / "kernelcache.oracle.decompressed")).resolve()

        if args.fetch:
            kc_path, fetched_oracle, fetch_info = fetch_kernelcaches(device, tree, EXPECTED_KC_SHA256)
            if fetched_oracle is not None:
                oracle_path = fetched_oracle
            result["fetch"] = fetch_info
            if not args.json and not args.extract and not args.verify_fixtures:
                print(f"fetched target={kc_path} ({fetch_info['target_sha256']}) oracle={fetch_info['oracle_sha256']}")

        if args.extract:
            summary, _legacy = extract_all(kc_path, oracle_path, tree, out_dir, EXPECTED_KC_SHA256)
            result["extract"] = {
                "out_dir": str(out_dir),
                "kernelcache_sha256": summary["kernelcache_sha256"],
                "oracle_kernelcache_sha256": summary["oracle_kernelcache_sha256"],
                "class_count": summary["class_count"],
                "ioaccelerator_ref_matched": summary["ioaccelerator_ref_matched"],
                "legacy_verified_offsets": summary["legacy_verified_offsets"],
            }
            if not args.json and not args.verify_fixtures:
                print(f"extracted {summary['class_count']} classes to {out_dir}")

        if args.verify_fixtures:
            ver = verify_fixtures(device, tree, out_dir, args.header.resolve() if args.header else None)
            if not args.fetch and not args.extract:
                result = ver
            else:
                result["verify"] = ver
            if not args.json:
                print(f"verify-fixtures: PASS: {ver['checks']} checks ({ver['class_count']} classes, {ver['verified_discriminators']} PAC discriminators)")

        if args.json:
            print(json.dumps(result, indent=2))
        return 0
    except Exception as exc:  # noqa: BLE001
        print(f"extract-kc-abi: ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
