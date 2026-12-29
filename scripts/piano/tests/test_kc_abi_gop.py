#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline unit and negative-control tests for extract-kc-abi.py and build-gop-framebuffer.py."""
from __future__ import annotations

import copy
import importlib.util
import json
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
UNIXNU_TREE = REPO.parent / "UniXNU"
ABI_DIR = REPO / "package/core/OsProfile/profiles/macos-27.3-26C5035r/abi"
HEADER_PATH = REPO / "package/core/OsProfile/profiles/macos-27.3-26C5035r/OsAbiOffsets.h"
EXTRACT_SCRIPT = REPO / "scripts/extract-kc-abi.py"
GOP_SCRIPT = REPO / "scripts/build-gop-framebuffer.py"


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


extractor = _load_module("extract_kc_abi", EXTRACT_SCRIPT)
gop = _load_module("build_gop_framebuffer", GOP_SCRIPT)

g_checks = 0
g_failures = 0


def check(cond: bool, msg: str) -> None:
    global g_checks, g_failures
    g_checks += 1
    if not cond:
        g_failures += 1
        print(f"FAIL: {msg}", file=sys.stderr)


def run_cli(script: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(script), *args],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def main() -> int:
    # 1. SipHash-2-4 ptrauth_string_discriminator consistency across both scripts + edge lengths.
    for sample in ("", "a", "1234567", "12345678", "_ZN25IOMobileFramebufferLegacy14opaque272_100000Ev"):
        d1 = extractor.ptrauth_string_discriminator(sample)
        d2 = gop.ptrauth_string_discriminator(sample)
        check(d1 == d2 and 1 <= d1 <= 0xFFFF, f"discriminator match/range for {sample!r}")

    # 2. Valid baseline JSON fixtures and OsAbiOffsets.h consistency.
    summary = json.loads((ABI_DIR / "kc-abi-summary.json").read_text(encoding="utf-8"))
    legacy = json.loads((ABI_DIR / "legacy-display.json").read_text(encoding="utf-8"))
    check(summary["class_count"] == 9 and len(summary["classes"]) == 9, "9 classes in kc-abi-summary.json")
    check(summary["kernelcache_sha256"] == extractor.EXPECTED_KC_SHA256, "pinned KC SHA-256 in summary")
    check(legacy["kernelcache_sha256"] == extractor.EXPECTED_KC_SHA256, "pinned KC SHA-256 in legacy fixture")
    check(int(legacy["instance_size"], 16) == 0x23A0, "legacy instance_size == 0x23a0")
    check(int(legacy["base_slots"]) == 272, "legacy base_slots == 272")
    check(len(legacy["slots"]) == 483, "legacy slot count == 483")
    check(legacy["display"]["width"] == 0x21B0, "display.width == 0x21b0")
    check(legacy["request"]["masks"] == 0x478, "request.masks == 0x478")
    check(legacy["request"]["rect0"] == 0x11 and legacy["request"]["rect1"] == 0x51, "rect0/rect1 offsets")
    check(len(legacy["methods"]) == 27 and len(legacy["names"]) == 211, "27 methods and 211 slot names")

    # Cross-check IOAccelerator against UniXNU reference JSON when present.
    ioa_ref_path = UNIXNU_TREE / "scripts/data/ioaccelerator-base-abi-26C5035r.json"
    if ioa_ref_path.is_file():
        ioa_ref = json.loads(ioa_ref_path.read_text(encoding="utf-8"))
        ioa = next(c for c in summary["classes"] if c["class_name"] == "IOAccelerator")
        check(ioa["instance_size"] == ioa_ref["instance_bytes"], "IOAccelerator instance_bytes matches UniXNU ref")
        check(ioa["vtable_slot_count"] == ioa_ref["virtual_entries"], "IOAccelerator virtual_entries matches UniXNU ref")
        check(ioa["metaclass_va"] == ioa_ref["metaclass"], "IOAccelerator metaclass matches UniXNU ref")
        check(ioa["dtor_va"] == ioa_ref["nondeleting_destructor"], "IOAccelerator dtor matches UniXNU ref")

    # 3. board.toml remains valid TOML and keeps CONFIG_XNU_NATIVE_LEGACY_DISPLAY disabled.
    board = tomllib.loads((REPO / "board.toml").read_text(encoding="utf-8"))
    check(board["board"]["os_profile"] == "macos-27.3-26C5035r", "board.toml os_profile preserved")
    defconfig = (REPO / "configs/piano_macos_defconfig").read_text(encoding="utf-8")
    check("CONFIG_XNU_NATIVE_LEGACY_DISPLAY=n" in defconfig, "defconfig keeps NATIVE_LEGACY_DISPLAY=n")

    # 4. --verify-fixtures negative tamper tests.
    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        bad_dir = t / "abi_bad_sha"
        bad_dir.mkdir()
        s_bad = copy.deepcopy(summary)
        s_bad["kernelcache_sha256"] = "0" * 64
        (bad_dir / "kc-abi-summary.json").write_text(json.dumps(s_bad), encoding="utf-8")
        (bad_dir / "legacy-display.json").write_text(json.dumps(legacy), encoding="utf-8")
        r = run_cli(EXTRACT_SCRIPT, "--verify-fixtures", "--device", str(REPO), "--tree", str(UNIXNU_TREE), "--out-dir", str(bad_dir))
        check(r.returncode != 0, "verify-fixtures rejects bad summary SHA-256")

        bad_div_dir = t / "abi_bad_div"
        bad_div_dir.mkdir()
        l_bad = copy.deepcopy(legacy)
        old_div = int(l_bad["slots"][272][1], 16)
        l_bad["slots"][272][1] = hex(old_div ^ 0x1234)
        (bad_div_dir / "kc-abi-summary.json").write_text(json.dumps(summary), encoding="utf-8")
        (bad_div_dir / "legacy-display.json").write_text(json.dumps(l_bad), encoding="utf-8")
        r = run_cli(EXTRACT_SCRIPT, "--verify-fixtures", "--device", str(REPO), "--tree", str(UNIXNU_TREE), "--out-dir", str(bad_div_dir))
        check(r.returncode != 0, "verify-fixtures rejects mutated slot PAC diversity")

        bad_width_dir = t / "abi_bad_width"
        bad_width_dir.mkdir()
        l_w = copy.deepcopy(legacy)
        l_w["display"]["width"] = 0x21B8
        (bad_width_dir / "kc-abi-summary.json").write_text(json.dumps(summary), encoding="utf-8")
        (bad_width_dir / "legacy-display.json").write_text(json.dumps(l_w), encoding="utf-8")
        r = run_cli(EXTRACT_SCRIPT, "--verify-fixtures", "--device", str(REPO), "--tree", str(UNIXNU_TREE), "--out-dir", str(bad_width_dir))
        check(r.returncode != 0, "verify-fixtures rejects mutated display.width")

        bad_pure_dir = t / "abi_missing_pure"
        bad_pure_dir.mkdir()
        l_p = copy.deepcopy(legacy)
        l_p["methods"].pop("factoryPortal")
        (bad_pure_dir / "kc-abi-summary.json").write_text(json.dumps(summary), encoding="utf-8")
        (bad_pure_dir / "legacy-display.json").write_text(json.dumps(l_p), encoding="utf-8")
        r = run_cli(EXTRACT_SCRIPT, "--verify-fixtures", "--device", str(REPO), "--tree", str(UNIXNU_TREE), "--out-dir", str(bad_pure_dir))
        check(r.returncode != 0, "verify-fixtures rejects missing pure virtual override")

        bad_hdr = t / "OsAbiOffsets.h"
        bad_hdr.write_text(HEADER_PATH.read_text(encoding="utf-8").replace("483u", "482u", 1), encoding="utf-8")
        r = run_cli(EXTRACT_SCRIPT, "--verify-fixtures", "--device", str(REPO), "--tree", str(UNIXNU_TREE), "--header", str(bad_hdr))
        check(r.returncode != 0, "verify-fixtures rejects OsAbiOffsets.h slot mismatch")

    # 5. build-gop-framebuffer.py --check-plan + --emit-preview-dir + negative tamper tests.
    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        preview = t / "preview"
        r = run_cli(
            GOP_SCRIPT, "--check-plan", "--device", str(REPO), "--tree", str(UNIXNU_TREE),
            "--emit-preview-dir", str(preview),
        )
        check(r.returncode == 0, "build-gop-framebuffer.py --check-plan exits 0")
        plan = json.loads(r.stdout)
        check(plan["status"] == "ok", "check-plan status == ok")
        check(plan["kernelcache_sha256"] == extractor.EXPECTED_KC_SHA256, "check-plan kernelcache_sha256 matches")
        check(plan["verified_discriminators"] == 211, "check-plan verifies all 211 slot discriminators")
        check(plan["display_width_off"] == "0x21b0" and plan["request_masks_off"] == "0x478", "check-plan offsets match")

        hdr_text = (preview / "OriginalLegacyFramebufferABI.h").read_text(encoding="utf-8")
        bindings_text = (preview / "original-bindings.S").read_text(encoding="utf-8")
        addresses_text = (preview / "original-addresses.S").read_text(encoding="utf-8")
        check("#define NATIVE_LEGACY_MACOS 1" in hdr_text, "preview header enables NATIVE_LEGACY_MACOS")
        check("static_assert(sizeof(IOMobileFramebufferLegacy) == 0x23a0" in hdr_text, "preview header asserts 0x23a0 size")
        check(all(f"#define {m} " in hdr_text for m in legacy["methods"]), "preview header renames all 27 methods")
        check("bti c" in bindings_text and "collection_slide = 0x1f000000000" in bindings_text, "preview bindings use bti c + slide")
        slid_ztv = hex(int(legacy["bindings"]["__ZTV25IOMobileFramebufferLegacy"], 16) + 0x1F000000000)
        check(f".set __ZTV25IOMobileFramebufferLegacy, {slid_ztv}" in addresses_text, "exact slid __ZTV25IOMobileFramebufferLegacy address")

        # Tampered SHA-256
        bad_abi = t / "bad_sha.json"
        l_sha = copy.deepcopy(legacy)
        l_sha["kernelcache_sha256"] = "f" * 64
        bad_abi.write_text(json.dumps(l_sha), encoding="utf-8")
        r = run_cli(GOP_SCRIPT, "--check-plan", "--device", str(REPO), "--tree", str(UNIXNU_TREE), "--abi", str(bad_abi))
        check(r.returncode != 0, "check-plan rejects mismatched SHA-256")

        # Tampered request.masks
        bad_mask = t / "bad_mask.json"
        l_m = copy.deepcopy(legacy)
        l_m["request"]["masks"] = 0x480
        bad_mask.write_text(json.dumps(l_m), encoding="utf-8")
        r = run_cli(GOP_SCRIPT, "--check-plan", "--device", str(REPO), "--tree", str(UNIXNU_TREE), "--abi", str(bad_mask))
        check(r.returncode != 0, "check-plan rejects mutated request.masks")

        # Tampered PAC diversity
        bad_pac = t / "bad_pac.json"
        l_pac = copy.deepcopy(legacy)
        l_pac["slots"][289][1] = hex(int(l_pac["slots"][289][1], 16) ^ 1)
        bad_pac.write_text(json.dumps(l_pac), encoding="utf-8")
        r = run_cli(GOP_SCRIPT, "--check-plan", "--device", str(REPO), "--tree", str(UNIXNU_TREE), "--abi", str(bad_pac))
        check(r.returncode != 0, "check-plan rejects mutated PAC diversity")

        # Missing GopFramebuffer dir & invalid pagesize
        r = run_cli(GOP_SCRIPT, "--check-plan", "--device", str(REPO), "--tree", str(t))
        check(r.returncode != 0, "check-plan rejects missing GopFramebuffer dir")
        r = run_cli(GOP_SCRIPT, "--check-plan", "--device", str(REPO), "--tree", str(UNIXNU_TREE), "--pagesize", "8192")
        check(r.returncode != 0, "check-plan rejects invalid --pagesize")

    if g_failures:
        print(f"test_kc_abi_gop: FAIL ({g_failures} of {g_checks})", file=sys.stderr)
        return 1
    print(f"test_kc_abi_gop: PASS: {g_checks} checks")
    return 0


if __name__ == "__main__":
    sys.exit(main())
