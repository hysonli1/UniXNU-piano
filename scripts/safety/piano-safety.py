#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Android (HyperOS) + macOS dual-boot anti-brick safety kit for Xiaomi Pad 8 Pro (piano).

Pure Python 3 standard library. Enforces the OS4.0.5.0.XPYCNXM LUN 0..5 protection table:
  - NO Windows / triple-boot partition assumptions (esp/msr/win/windows/os rejected);
  - NO B-slot writes (all *_b partitions protected);
  - NO LUN 1..5 writes from macOS runtime (xbl/abl/uefi/modem/persist/calibration locked);
  - macOS runtime writes allowed ONLY on LUN 0 partitions: macos_esp, macos, macos_nvram;
  - NEVER implements fastboot flash or erase; preflight-fastboot-boot is dry-run by default.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import subprocess
import sys
import zlib
from pathlib import Path

BOOT_A_MAX_BYTES = 96 * 1024 * 1024
SECTOR_SIZE_4K = 4096

FORBIDDEN_LUNS_WRITE = {1, 2, 3, 4, 5}
FORBIDDEN_WINDOWS_NAMES = {"esp", "msr", "win", "windows", "os"}
ALLOWED_MACOS_WRITE_LUN0 = {"macos_esp", "macos", "macos_nvram"}
PROTECTED_LUN0_NAMES = {
    "switch", "ssd", "dbg", "bk01", "secinfo", "bk03", "bk04", "keystore", "frp",
    "countrycode_a", "countrycode_b", "misc", "bk05", "logfs", "ffu", "vm-persist",
    "vm-bootsys_a", "vm-bootsys_b", "metadata", "vbmeta_system_a", "vbmeta_system_b",
    "super", "userdata",
}

STOCK_RESCUE_FILES = (
    "boot.img",
    "init_boot.img",
    "vendor_boot.img",
    "dtbo.img",
    "vbmeta.img",
    "uefi.elf",
    "xbl_config.elf",
    *(f"gpt_main{i}.bin" for i in range(6)),
    *(f"gpt_backup{i}.bin" for i in range(6)),
)

REQUIRED_PARTITIONS = {
    0: ("super", "userdata"),
    1: ("xbl_a", "xbl_config_a"),
    4: ("uefi_a", "abl_a", "boot_a", "vendor_boot_a", "init_boot_a", "vbmeta_a", "dtbo_a"),
    5: ("modemst1", "modemst2", "fsg", "fsc", "persist"),
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_gpt(data: bytes) -> dict[str, object]:
    if len(data) >= SECTOR_SIZE_4K + 92 and data[SECTOR_SIZE_4K : SECTOR_SIZE_4K + 8] == b"EFI PART":
        bs = SECTOR_SIZE_4K
        hdr_off = SECTOR_SIZE_4K
    elif len(data) >= 512 + 92 and data[512:520] == b"EFI PART":
        bs = 512
        hdr_off = 512
    else:
        raise ValueError("GPT header ('EFI PART') not found at 4 KiB or 512 B LBA 1")

    hdr_size, hdr_crc = struct.unpack_from("<II", data, hdr_off + 12)
    if hdr_size < 92 or hdr_off + hdr_size > len(data):
        raise ValueError(f"invalid GPT header size: {hdr_size}")
    hdr_copy = bytearray(data[hdr_off : hdr_off + hdr_size])
    hdr_copy[16:20] = b"\x00\x00\x00\x00"
    calc_hdr_crc = zlib.crc32(hdr_copy) & 0xFFFFFFFF
    if calc_hdr_crc != hdr_crc:
        raise ValueError(f"GPT header CRC32 mismatch: got {calc_hdr_crc:#010x}, expected {hdr_crc:#010x}")

    my_lba, alt_lba, first_lba, last_lba = struct.unpack_from("<QQQQ", data, hdr_off + 24)
    part_lba, num_parts, part_sz, part_crc = struct.unpack_from("<QIII", data, hdr_off + 72)
    array_off = part_lba * bs
    array_len = num_parts * part_sz
    if part_sz < 128 or array_off + array_len > len(data):
        raise ValueError("GPT partition entry array out of bounds")
    calc_part_crc = zlib.crc32(data[array_off : array_off + array_len]) & 0xFFFFFFFF
    if calc_part_crc != part_crc:
        raise ValueError(f"GPT entry array CRC32 mismatch: got {calc_part_crc:#010x}, expected {part_crc:#010x}")

    parts: list[dict[str, object]] = []
    for i in range(num_parts):
        off = array_off + i * part_sz
        if data[off : off + 16] == b"\x00" * 16:
            continue
        start_lba, end_lba, attrs = struct.unpack_from("<QQQ", data, off + 32)
        name = data[off + 56 : off + 128].decode("utf-16-le", errors="ignore").rstrip("\x00")
        parts.append(
            {
                "index": i + 1,
                "name": name,
                "start_lba": start_lba,
                "end_lba": end_lba,
                "size_bytes": (end_lba - start_lba + 1) * bs if end_lba >= start_lba else 0,
                "attrs": attrs,
            }
        )

    return {
        "sector_size": bs,
        "my_lba": my_lba,
        "alt_lba": alt_lba,
        "first_lba": first_lba,
        "last_lba": last_lba,
        "partitions": parts,
    }


def check_gpt_invariants(gpt: dict[str, object], lun: int) -> list[str]:
    errors: list[str] = []
    parts: list[dict[str, object]] = gpt["partitions"]  # type: ignore[assignment]
    bs = int(gpt["sector_size"])  # type: ignore[arg-type]
    if bs != SECTOR_SIZE_4K:
        errors.append(f"LUN {lun}: expected 4096-byte UFS sectors, got {bs}")

    real_ranges: list[tuple[int, int, str]] = []
    for p in parts:
        name = str(p["name"])
        s = int(p["start_lba"])  # type: ignore[arg-type]
        e = int(p["end_lba"])  # type: ignore[arg-type]
        if name.lower() in FORBIDDEN_WINDOWS_NAMES:
            errors.append(f"LUN {lun}: forbidden Windows/triple-boot partition name '{name}'")
        # Stock template userdata has end_lba == start_lba - 1 (0 bytes, grown on flash).
        if e < s:
            if name != "userdata":
                errors.append(f"LUN {lun}: partition '{name}' has inverted LBA range {s}..{e}")
            continue
        real_ranges.append((s, e, name))

    real_ranges.sort()
    for (s1, e1, n1), (s2, e2, n2) in zip(real_ranges, real_ranges[1:]):
        if s2 <= e1:
            errors.append(f"LUN {lun}: overlapping partitions '{n1}' ({s1:#x}..{e1:#x}) and '{n2}' ({s2:#x}..{e2:#x})")
    return errors


def check_whitelist(lun: int, name: str, op: str) -> tuple[bool, str]:
    lname = name.lower()
    if op == "read":
        return True, f"read allowed on LUN {lun} '{name}'"
    if lname in FORBIDDEN_WINDOWS_NAMES:
        return False, f"denied: '{name}' is a forbidden Windows/triple-boot partition name"
    if lname.endswith("_b"):
        return False, f"denied: '{name}' is a B-slot partition (never modify B-slot)"
    if lun in FORBIDDEN_LUNS_WRITE:
        return False, f"denied: LUN {lun} is write-locked (bootloaders/firmware/calibration)"
    if lun != 0:
        return False, f"denied: unknown LUN {lun}"
    if lname in PROTECTED_LUN0_NAMES:
        return False, f"denied: LUN 0 '{name}' is a protected Android/system partition"
    if lname in ALLOWED_MACOS_WRITE_LUN0:
        return True, f"allowed: LUN 0 '{name}' is in the macOS runtime write whitelist"
    return False, f"denied: LUN 0 '{name}' is not in the macOS runtime write whitelist"


def cmd_verify_stock_firmware(args: argparse.Namespace) -> int:
    fw_dir = args.firmware_dir.resolve()
    if not fw_dir.is_dir():
        print(f"piano-safety: ERROR: directory not found: {fw_dir}", file=sys.stderr)
        return 1

    files_info: dict[str, dict[str, object]] = {}
    errors: list[str] = []
    for rel in STOCK_RESCUE_FILES:
        p = fw_dir / rel
        if not p.is_file():
            errors.append(f"missing stock rescue file: {rel}")
            continue
        files_info[rel] = {"size": p.stat().st_size, "sha256": sha256_file(p)}

    gpt_summary: dict[str, object] = {}
    for lun in range(6):
        gp = fw_dir / f"gpt_main{lun}.bin"
        if not gp.is_file():
            continue
        try:
            gpt = parse_gpt(gp.read_bytes())
        except ValueError as exc:
            errors.append(f"gpt_main{lun}.bin: {exc}")
            continue
        errors.extend(check_gpt_invariants(gpt, lun))
        names = {str(p["name"]) for p in gpt["partitions"]}  # type: ignore[union-attr]
        for req in REQUIRED_PARTITIONS.get(lun, ()):
            if req not in names:
                errors.append(f"LUN {lun}: missing required partition '{req}'")
        gpt_summary[f"lun{lun}"] = {
            "sector_size": gpt["sector_size"],
            "partition_count": len(gpt["partitions"]),  # type: ignore[arg-type]
        }

    if errors:
        for e in errors:
            print(f"piano-safety: FAIL: {e}", file=sys.stderr)
        return 1

    manifest = {
        "schema_version": 1,
        "mode": "android+macos-dual-boot-only",
        "firmware_dir": str(fw_dir),
        "files": files_info,
        "gpt_summary": gpt_summary,
    }
    if args.out_manifest:
        out_p = args.out_manifest.resolve()
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        print(f"piano-safety: wrote rescue manifest -> {out_p}")

    print(f"piano-safety: verify-stock-firmware PASS ({len(files_info)} files, 6 GPTs)")
    return 0


def cmd_check_gpt(args: argparse.Namespace) -> int:
    gp = args.gpt.resolve()
    if not gp.is_file():
        print(f"piano-safety: ERROR: file not found: {gp}", file=sys.stderr)
        return 1
    try:
        gpt = parse_gpt(gp.read_bytes())
    except ValueError as exc:
        print(f"piano-safety: FAIL: {exc}", file=sys.stderr)
        return 1
    errors = check_gpt_invariants(gpt, args.lun)
    if errors:
        for e in errors:
            print(f"piano-safety: FAIL: {e}", file=sys.stderr)
        return 1
    parts: list[dict[str, object]] = gpt["partitions"]  # type: ignore[assignment]
    names = {str(p["name"]).lower() for p in parts}
    protected_present = sorted(names & PROTECTED_LUN0_NAMES) if args.lun == 0 else []
    macos_present = sorted(names & ALLOWED_MACOS_WRITE_LUN0) if args.lun == 0 else []
    print(
        f"piano-safety: check-gpt PASS (LUN {args.lun}, {len(parts)} partitions, "
        f"sector={gpt['sector_size']}B)"
    )
    if args.lun == 0:
        print(f"   protected Android/system: {', '.join(protected_present) or '(none)'}")
        print(f"   macOS writable present:   {', '.join(macos_present) or '(not provisioned yet)'}")
    return 0


def cmd_whitelist_check(args: argparse.Namespace) -> int:
    ok, reason = check_whitelist(args.lun, args.name, args.op)
    print(f"piano-safety: {'ALLOW' if ok else 'DENY'}: {reason}")
    return 0 if ok else 1


def cmd_preflight_fastboot_boot(args: argparse.Namespace) -> int:
    img = args.image.resolve()
    if not img.is_file():
        print(f"piano-safety: ERROR: image not found: {img}", file=sys.stderr)
        return 1
    size = img.stat().st_size
    if size > BOOT_A_MAX_BYTES:
        print(
            f"piano-safety: FAIL: image size {size} exceeds 96 MiB boot_a limit ({BOOT_A_MAX_BYTES})",
            file=sys.stderr,
        )
        return 1
    data = img.read_bytes()
    if len(data) < 64 or data[:8] != b"ANDROID!":
        print("piano-safety: FAIL: missing ANDROID! boot image magic", file=sys.stderr)
        return 1
    kernel_size, _ramdisk_size, _os_ver, header_size = struct.unpack_from("<IIII", data, 8)
    header_version = struct.unpack_from("<I", data, 40)[0]
    if header_version != 4:
        print(f"piano-safety: FAIL: expected boot header version 4, got {header_version}", file=sys.stderr)
        return 1
    if kernel_size == 0 or 4096 + kernel_size > len(data):
        print(f"piano-safety: FAIL: invalid kernel_size {kernel_size}", file=sys.stderr)
        return 1
    kernel = data[4096 : 4096 + kernel_size]
    has_arm64_magic = len(kernel) >= 60 and kernel[56:60] == b"ARM\x64"
    has_fvh = b"_FVH" in kernel
    if not (has_arm64_magic or has_fvh):
        print("piano-safety: FAIL: kernel payload lacks ARM64 Image magic and _FVH signature", file=sys.stderr)
        return 1

    cmd = ["fastboot"]
    if args.serial:
        cmd += ["-s", args.serial]
    cmd += ["boot", str(img)]

    print("piano-safety: preflight-fastboot-boot PASS")
    print(f"   image:  {img} ({size} bytes, sha256={sha256_file(img)})")
    print(f"   header: v{header_version} (hdr_size={header_size}), kernel={kernel_size} bytes, arm64={has_arm64_magic}, fvh={has_fvh}")
    print("   safety: temporary RAM boot ONLY (zero flash writes; power-cycle returns 100% to stock HyperOS)")
    print(f"   cmd:    {' '.join(cmd)}")

    if args.execute:
        return subprocess.run(cmd).returncode
    return 0


def cmd_plan_rescue(args: argparse.Namespace) -> int:
    mp = args.manifest.resolve()
    if not mp.is_file():
        print(f"piano-safety: ERROR: manifest not found: {mp}", file=sys.stderr)
        return 1
    manifest = json.loads(mp.read_text(encoding="utf-8"))
    fw_dir = Path(manifest["firmware_dir"])
    files = manifest["files"]
    mapping = (
        ("boot_a", "boot.img"),
        ("init_boot_a", "init_boot.img"),
        ("vendor_boot_a", "vendor_boot.img"),
        ("vbmeta_a", "vbmeta.img"),
        ("dtbo_a", "dtbo.img"),
    )
    print("piano-safety: non-destructive stock HyperOS A-slot recovery plan (NOT executed):")
    for part, fname in mapping:
        info = files.get(fname)
        if not info:
            print(f"piano-safety: FAIL: manifest missing {fname}", file=sys.stderr)
            return 1
        print(f"  # expected sha256={info['sha256']}  ({info['size']} bytes)")
        print(f"  fastboot flash {part} {fw_dir / fname}")
    print("  fastboot reboot")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_ver = sub.add_parser("verify-stock-firmware", help="Verify stock OS4.0.5.0 rescue images and GPTs")
    p_ver.add_argument("--firmware-dir", type=Path, required=True)
    p_ver.add_argument("--out-manifest", type=Path, default=None)
    p_ver.set_defaults(func=cmd_verify_stock_firmware)

    p_gpt = sub.add_parser("check-gpt", help="Validate 4 KiB GPT invariants and dual-boot boundaries")
    p_gpt.add_argument("--gpt", type=Path, required=True)
    p_gpt.add_argument("--lun", type=int, default=0)
    p_gpt.set_defaults(func=cmd_check_gpt)

    p_wl = sub.add_parser("whitelist-check", help="Check whether a partition op is permitted")
    p_wl.add_argument("--lun", type=int, required=True)
    p_wl.add_argument("--name", type=str, required=True)
    p_wl.add_argument("--op", choices=("read", "write"), required=True)
    p_wl.set_defaults(func=cmd_whitelist_check)

    p_fb = sub.add_parser("preflight-fastboot-boot", help="Validate v4 image for zero-flash fastboot boot")
    p_fb.add_argument("--image", type=Path, required=True)
    p_fb.add_argument("--serial", type=str, default=None)
    p_fb.add_argument("--execute", action="store_true", help="Actually invoke `fastboot boot` (never flash)")
    p_fb.set_defaults(func=cmd_preflight_fastboot_boot)

    p_res = sub.add_parser("plan-rescue", help="Print stock HyperOS A-slot recovery commands from manifest")
    p_res.add_argument("--manifest", type=Path, required=True)
    p_res.set_defaults(func=cmd_plan_rescue)

    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
