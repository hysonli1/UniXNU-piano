#!/usr/bin/env bash
# run-host-tests.sh — host tests for scripts/safety/piano-safety.py (no repo writes).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
SAFETY="$(cd "$HERE/.." && pwd -P)/piano-safety.py"
PYTHON="${PYTHON:-python3}"

"$PYTHON" - "$SAFETY" <<'PY'
import json
import pathlib
import struct
import subprocess
import sys
import tempfile
import zlib

SAFETY = pathlib.Path(sys.argv[1])
checks = 0
failures = 0

def run_cli(*args):
    return subprocess.run(
        [sys.executable, str(SAFETY), *args],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )

def expect(cond, msg):
    global checks, failures
    checks += 1
    if not cond:
        failures += 1
        print(f"FAIL: {msg}", file=sys.stderr)

def build_gpt(entries_spec, sector_size=4096):
    num_parts = 128
    part_sz = 128
    arr = bytearray(num_parts * part_sz)
    for idx, (name, s_lba, e_lba) in enumerate(entries_spec):
        off = idx * part_sz
        arr[off : off + 16] = bytes(range(1, 17))
        arr[off + 16 : off + 32] = struct.pack("<QQ", idx + 1, 0x1234)
        struct.pack_into("<QQQ", arr, off + 32, s_lba, e_lba, 0)
        enc = name.encode("utf-16-le")
        arr[off + 56 : off + 56 + len(enc)] = enc
    part_crc = zlib.crc32(arr) & 0xFFFFFFFF
    hdr = bytearray(92)
    hdr[0:8] = b"EFI PART"
    struct.pack_into("<II", hdr, 8, 0x00010000, 92)
    struct.pack_into("<QQQQ", hdr, 24, 1, 100000, 6, 99990)
    struct.pack_into("<QIII", hdr, 72, 2, num_parts, part_sz, part_crc)
    hdr_crc = zlib.crc32(hdr) & 0xFFFFFFFF
    struct.pack_into("<I", hdr, 16, hdr_crc)
    buf = bytearray(2 * sector_size + len(arr))
    buf[sector_size : sector_size + 92] = hdr
    buf[2 * sector_size : 2 * sector_size + len(arr)] = arr
    return bytes(buf)

def build_boot_v4(kernel_bytes, hdr_ver=4, magic=b"ANDROID!"):
    hdr = bytearray(4096)
    hdr[0:8] = magic
    struct.pack_into("<IIII", hdr, 8, len(kernel_bytes), 0, 0, 1580)
    struct.pack_into("<I", hdr, 40, hdr_ver)
    return bytes(hdr) + kernel_bytes

with tempfile.TemporaryDirectory() as tmp:
    t = pathlib.Path(tmp)

    # 1. Clean dual-boot GPT
    clean_gpt = t / "clean.bin"
    clean_gpt.write_bytes(build_gpt([
        ("super", 10, 100),
        ("userdata", 101, 500),
        ("macos_esp", 501, 600),
        ("macos", 601, 1000),
    ]))
    r = run_cli("check-gpt", "--gpt", str(clean_gpt), "--lun", "0")
    expect(r.returncode == 0 and "macos_esp" in r.stdout, "clean dual-boot GPT PASS")

    # 2. Overlapping GPT
    ovl_gpt = t / "overlap.bin"
    ovl_gpt.write_bytes(build_gpt([
        ("super", 10, 100),
        ("userdata", 95, 200),
    ]))
    r = run_cli("check-gpt", "--gpt", str(ovl_gpt), "--lun", "0")
    expect(r.returncode != 0 and "overlapping" in r.stderr, "overlapping GPT FAIL")

    # 3. Forbidden Windows partition
    win_gpt = t / "win.bin"
    win_gpt.write_bytes(build_gpt([
        ("super", 10, 100),
        ("msr", 101, 120),
    ]))
    r = run_cli("check-gpt", "--gpt", str(win_gpt), "--lun", "0")
    expect(r.returncode != 0 and "Windows" in r.stderr, "Windows msr GPT FAIL")

    # 4. Whitelist policy checks
    allow_cases = [
        (0, "macos_esp", "write"),
        (0, "macos", "write"),
        (0, "macos_nvram", "write"),
        (5, "persist", "read"),
    ]
    for lun, name, op in allow_cases:
        r = run_cli("whitelist-check", "--lun", str(lun), "--name", name, "--op", op)
        expect(r.returncode == 0, f"allow ({lun}, {name}, {op})")

    deny_cases = [
        (0, "userdata", "write"),
        (0, "super", "write"),
        (4, "boot_a", "write"),
        (4, "boot_b", "write"),
        (5, "persist", "write"),
        (5, "modemst1", "write"),
        (1, "xbl_a", "write"),
        (0, "esp", "write"),
    ]
    for lun, name, op in deny_cases:
        r = run_cli("whitelist-check", "--lun", str(lun), "--name", name, "--op", op)
        expect(r.returncode != 0, f"deny ({lun}, {name}, {op})")

    # 5. preflight-fastboot-boot checks
    arm_hdr = bytearray(64)
    arm_hdr[56:60] = b"ARM\x64"
    good_img = t / "good.img"
    good_img.write_bytes(build_boot_v4(bytes(arm_hdr)))
    r = run_cli("preflight-fastboot-boot", "--image", str(good_img))
    expect(r.returncode == 0 and "fastboot boot" in r.stdout, "valid v4 boot img PASS")

    bad_magic = t / "badmagic.img"
    bad_magic.write_bytes(build_boot_v4(bytes(arm_hdr), magic=b"BADMAGIC"))
    expect(run_cli("preflight-fastboot-boot", "--image", str(bad_magic)).returncode != 0, "bad magic FAIL")

    bad_ver = t / "badver.img"
    bad_ver.write_bytes(build_boot_v4(bytes(arm_hdr), hdr_ver=2))
    expect(run_cli("preflight-fastboot-boot", "--image", str(bad_ver)).returncode != 0, "wrong hdr ver FAIL")

    zero_kern = t / "zerokern.img"
    zero_kern.write_bytes(build_boot_v4(b""))
    expect(run_cli("preflight-fastboot-boot", "--image", str(zero_kern)).returncode != 0, "zero kernel FAIL")

    # 6. plan-rescue
    manifest = t / "manifest.json"
    manifest.write_text(json.dumps({
        "firmware_dir": str(t),
        "files": {
            n: {"size": 100, "sha256": "0" * 64}
            for n in ("boot.img", "init_boot.img", "vendor_boot.img", "vbmeta.img", "dtbo.img")
        },
    }), encoding="utf-8")
    r = run_cli("plan-rescue", "--manifest", str(manifest))
    expect(r.returncode == 0 and "fastboot flash boot_a" in r.stdout, "plan-rescue PASS")

if failures:
    print(f"piano-safety: FAIL ({failures} of {checks})", file=sys.stderr)
    sys.exit(1)
print(f"piano-safety: PASS: {checks} checks")
PY
