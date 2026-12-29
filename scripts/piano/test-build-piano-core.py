#!/usr/bin/env python3
"""Host unit tests for scripts/build-piano-core.py."""
from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
REPO = SCRIPT_DIR.parent.parent
BUILDER_PATH = REPO / "scripts/build-piano-core.py"


def _load_builder():
    spec = importlib.util.spec_from_file_location("build_piano_core", BUILDER_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


builder = _load_builder()


class BuildPianoCoreTests(unittest.TestCase):
    def test_discover_real_repo_modules(self) -> None:
        os_profile = builder._read_os_profile(REPO)
        modules = builder.discover_modules(REPO, os_profile)
        names = [m["name"] for m in modules]
        self.assertIn("Common", names)
        self.assertIn("OsProfile", names)
        self.assertIn("Qcom", names)
        self.assertIn("Board", names)
        self.assertIn("Contracts", names)
        self.assertLess(names.index("Common"), names.index("OsProfile"))
        self.assertLess(names.index("Common"), names.index("Qcom"))
        self.assertLess(names.index("Common"), names.index("Contracts"))
        self.assertLess(names.index("Qcom"), names.index("Board"))
        common_mod = next(m for m in modules if m["name"] == "Common")
        common_src_names = {p.name for p in common_mod["sources"]}
        self.assertIn("PianoSha256.c", common_src_names)
        self.assertIn("HwMonitor.cpp", common_src_names)
        self.assertIn("PrevLog.cpp", common_src_names)
        os_mod = next(m for m in modules if m["name"] == "OsProfile")
        src_names = {p.name for p in os_mod["sources"]}
        self.assertIn("OsProfileImpl.cpp", src_names)
        self.assertIn("PianoMacGlue.c", src_names)

    def test_build_compile_command_replays_flags(self) -> None:
        record = {
            "file": "/xnu/iokit/Kernel/IOPlatformExpert.cpp",
            "directory": "/xnu/build",
            "arguments": [
                "/usr/bin/clang++",
                "-target", "arm64e-apple-ios27.0",
                "-mkernel",
                "-fptrauth-calls",
                "-Wall",
                "-Xclang", "-Wno-foo",
                "-MF", "/xnu/old.d",
                "-MT", "/xnu/old.o",
                "-DDEBUGUTIL_HOSTED",
                "-D", "DEBUGUTIL_HOSTED=1",
                "-c", "/xnu/iokit/Kernel/IOPlatformExpert.cpp",
                "-o", "/xnu/old.o",
            ],
        }
        cmd = builder.build_compile_command(
            record,
            Path("/repo/Mod.cpp"),
            Path("/out/Mod.o"),
            [Path("/repo/inc")],
            [Path("/repo/q")],
            ["FOO=1", "DEBUGUTIL_HOSTED"],
            True,
        )
        self.assertIn("-target", cmd)
        self.assertIn("arm64e-apple-ios27.0", cmd)
        self.assertIn("-mkernel", cmd)
        self.assertIn("-fptrauth-calls", cmd)
        self.assertIn("/repo/Mod.cpp", cmd)
        self.assertIn("/out/Mod.o", cmd)
        self.assertNotIn("/xnu/old.d", cmd)
        self.assertNotIn("-MF", cmd)
        self.assertNotIn("-MT", cmd)
        self.assertNotIn("-Wno-foo", cmd)
        self.assertNotIn("-DDEBUGUTIL_HOSTED", cmd)
        self.assertNotIn("DEBUGUTIL_HOSTED=1", cmd)
        self.assertIn("-Wframe-larger-than=2048", cmd)
        self.assertIn("-mgeneral-regs-only", cmd)
        self.assertIn("-Werror", cmd)
        self.assertIn("-DFOO=1", cmd)
        self.assertIn("-DPIANO_KERNEL_BUILD=1", cmd)

    def test_weak_defaults_generates_and_compiles_slim_hooks(self) -> None:
        board_init = REPO / "package/core/Board/PianoBoardInit.cpp"
        code = builder.generate_weak_defaults([board_init])
        for hook in ("piano_apps_smmu_adopt", "piano_ufs_storage_start", "piano_late_init_run"):
            self.assertIn(hook, code)
        self.assertEqual(code.count('__attribute__((weak, visibility("hidden")))'), 3)
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "weak_defaults.c"
            obj = Path(tmp) / "weak_defaults.o"
            src.write_text(code, encoding="utf-8")
            subprocess.run(
                ["clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(REPO / "package/core/Common"), "-c", str(src), "-o", str(obj)],
                check=True,
            )
            self.assertTrue(obj.is_file())

    def test_late_init_table_empty_and_mock_compile(self) -> None:
        cases = [
            [],
            [("MockDisp", "com.apple.iokit.IOMobileGraphicsFamily", "__GLOBAL__sub_I_MockDisp.cpp")],
        ]
        with tempfile.TemporaryDirectory() as tmp:
            for idx, entries in enumerate(cases):
                code = builder.generate_late_init_table(entries)
                src = Path(tmp) / f"late_{idx}.c"
                obj = Path(tmp) / f"late_{idx}.o"
                src.write_text(code, encoding="utf-8")
                subprocess.run(
                    ["clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                     "-I", str(REPO / "package/core/Common"), "-c", str(src), "-o", str(obj)],
                    check=True,
                )
                self.assertTrue(obj.is_file())
                self.assertIn(f"piano_late_init_count = {len(entries)}u;", code)

    def test_topo_sort_rejects_cycle_and_unknown_dep(self) -> None:
        with self.assertRaises(ValueError):
            builder._topo_sort({
                "A": {"name": "A", "deps": ["B"]},
                "B": {"name": "B", "deps": ["A"]},
            })
        with self.assertRaises(ValueError):
            builder._topo_sort({
                "A": {"name": "A", "deps": ["Missing"]},
            })

    def test_cli_check_plan_json(self) -> None:
        proc = subprocess.run(
            [sys.executable, str(BUILDER_PATH), "--device", str(REPO), "--check-plan", "--json"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        )
        data = json.loads(proc.stdout)
        self.assertEqual(data["mode"], "check-plan")
        self.assertEqual(data["weak_stub_count"], 6)
        self.assertEqual(data["excluded_optional_count"], 10)
        # Verify opt-in flags pull back DEBUG_SHELL_SRCS (4) and BRINGUP_SRCS (6).
        full_proc = subprocess.run(
            [sys.executable, str(BUILDER_PATH), "--device", str(REPO), "--check-plan", "--json",
             "--with-debug-shell", "--with-bringup-soc"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        )
        full_data = json.loads(full_proc.stdout)
        self.assertEqual(full_data["excluded_optional_count"], 0)
        names = [m["name"] for m in data["modules"]]
        self.assertIn("Common", names)
        self.assertIn("OsProfile", names)
        self.assertIn("Qcom", names)
        self.assertIn("Board", names)
        # Compile generated weak defaults for the entire real repo to catch syntax/type bugs.
        mods = builder.discover_modules(REPO, builder._read_os_profile(REPO))
        srcs = [s for m in mods for s in m["sources"]]
        code = builder.generate_weak_defaults(srcs)
        self.assertNotIn('"C"', code)
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "all_weak_defaults.c"
            obj = Path(tmp) / "all_weak_defaults.o"
            src.write_text(code, encoding="utf-8")
            subprocess.run(
                ["clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(REPO / "package/core/Common"), "-c", str(src), "-o", str(obj)],
                check=True,
            )
            self.assertTrue(obj.is_file())


if __name__ == "__main__":
    unittest.main(verbosity=2)
