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
        self.assertIn("Sha256.c", common_src_names)
        self.assertNotIn("HwMonitor.cpp", common_src_names)
        self.assertIn("PrevLog.cpp", common_src_names)
        os_mod = next(m for m in modules if m["name"] == "OsProfile")
        src_names = {p.name for p in os_mod["sources"]}
        self.assertIn("OsProfileImpl.cpp", src_names)
        self.assertIn("MacGlue.c", src_names)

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
        board_init = REPO / "package/core/Board/BoardInit.cpp"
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
        # Invariants that survive core slimming: a few weak hooks always remain, and
        # the default plan excludes at least one optional source group.
        self.assertGreaterEqual(data["weak_stub_count"], 3)
        self.assertGreaterEqual(data["excluded_optional_count"], 1)
        # Verify opt-in flags pull back every optional source group.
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

    def test_two_level_modules_and_internal_subdirs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo = (Path(tmp) / "repo").resolve()
            (repo / "package").mkdir(parents=True)
            (repo / "board.toml").write_text(
                '[board]\nname = "piano"\nos_profile = "mock-profile"\n', encoding="utf-8"
            )

            ufs = repo / "package/drivers/storage/MockUfs"
            for sub in ("core", "xnu", "shell", "bringup"):
                (ufs / sub).mkdir(parents=True)
            (ufs / "build.mk").write_text(
                "\n".join([
                    "DEPS :=",
                    "DEBUG_SHELL_SRCS := shell/shell.c",
                    "BRINGUP_SRCS := bringup/bringup.c",
                    "SRCS := core/eng.c $(DEBUG_SHELL_SRCS) $(BRINGUP_SRCS)",
                    "KERNEL_SRCS := xnu/glue.cpp",
                    "# parse_build_mk() must find board.toml on its own from this 4-level path.",
                    "ifeq ($(wildcard $(DEVICE)/package/drivers/input/MockTouch/build.mk),)",
                    "$(error DEVICE was not resolved to the repository root)",
                    "endif",
                    "",
                ]),
                encoding="utf-8",
            )
            (ufs / "core/eng.c").write_text(
                '#include "types.h"\n'
                'extern int piano_mock_weak_c(void) __attribute__((weak_import));\n'
                'int piano_mock_eng(void) { return 1; }\n',
                encoding="utf-8",
            )
            (ufs / "xnu/glue.cpp").write_text(
                '#include "types.h"\n'
                'extern "C" {\n'
                'extern int piano_mock_weak_a(void) __attribute__((weak_import));\n'
                'extern int piano_mock_weak_b(void) __attribute__((weak_import));\n'
                '}\n'
                'int piano_mock_glue(void) { return 2; }\n',
                encoding="utf-8",
            )
            (ufs / "shell/shell.c").write_text("int piano_mock_shell(void) { return 3; }\n", encoding="utf-8")
            (ufs / "bringup/bringup.c").write_text("int piano_mock_bringup(void) { return 4; }\n", encoding="utf-8")

            touch = repo / "package/drivers/input/MockTouch"
            (touch / "core").mkdir(parents=True)
            (touch / "xnu").mkdir(parents=True)
            (touch / "build.mk").write_text(
                "DEPS :=\nSRCS := core/eng.c\nKERNEL_SRCS := xnu/glue.cpp\n", encoding="utf-8"
            )
            (touch / "core/eng.c").write_text("int piano_mock_eng2(void) { return 5; }\n", encoding="utf-8")
            (touch / "xnu/glue.cpp").write_text("int piano_mock_glue2(void) { return 6; }\n", encoding="utf-8")

            # parse_build_mk() resolves DEVICE from board.toml when no explicit DEVICE is given.
            parsed = builder.parse_build_mk(ufs / "build.mk", {"OS_PROFILE": "mock-profile"})
            self.assertEqual(parsed["SRCS"], ["core/eng.c", "shell/shell.c", "bringup/bringup.c"])
            self.assertEqual(parsed["KERNEL_SRCS"], ["xnu/glue.cpp"])

            modules = builder.discover_modules(repo, "mock-profile")
            by_name = {m["name"]: m for m in modules}
            self.assertEqual(set(by_name), {"MockUfs", "MockTouch"})
            self.assertEqual(by_name["MockUfs"]["rel"], "drivers/storage/MockUfs")
            self.assertEqual(by_name["MockUfs"]["category"], "storage")
            self.assertEqual(by_name["MockTouch"]["rel"], "drivers/input/MockTouch")
            self.assertEqual(by_name["MockTouch"]["category"], "input")

            ufs_srcs = [Path(p) for p in by_name["MockUfs"]["sources"]]
            touch_srcs = [Path(p) for p in by_name["MockTouch"]["sources"]]
            self.assertIn(ufs / "core/eng.c", ufs_srcs)
            self.assertIn(touch / "core/eng.c", touch_srcs)
            self.assertEqual([Path(p) for p in by_name["MockUfs"]["kernel_srcs"]], [ufs / "xnu/glue.cpp"])
            self.assertEqual([Path(p) for p in by_name["MockTouch"]["kernel_srcs"]], [touch / "xnu/glue.cpp"])

            # Same source basename in two modules (and in two internal subdirs) must not collide.
            ufs_obj = builder._object_path_for_source(Path("/out/MockUfs"), ufs, ufs / "core/eng.c")
            touch_obj = builder._object_path_for_source(Path("/out/MockTouch"), touch, touch / "core/eng.c")
            self.assertEqual(ufs_obj, Path("/out/MockUfs/core/eng.o"))
            self.assertEqual(touch_obj, Path("/out/MockTouch/core/eng.o"))
            self.assertNotEqual(ufs_obj, touch_obj)
            self.assertEqual(
                builder._object_path_for_source(Path("/out/MockUfs"), ufs, ufs / "xnu/glue.cpp"),
                Path("/out/MockUfs/xnu/glue.o"),
            )
            self.assertNotEqual(
                builder._object_path_for_source(Path("/out/MockUfs"), ufs, ufs / "core/eng.c"),
                builder._object_path_for_source(Path("/out/MockUfs"), ufs, ufs / "xnu/glue.cpp"),
            )
            # Absolute sources outside the module directory fall back to the basename.
            outside = repo / "elsewhere" / "outside.c"
            outside.parent.mkdir(parents=True)
            outside.write_text("int piano_mock_outside(void) { return 7; }\n", encoding="utf-8")
            self.assertEqual(
                builder._object_path_for_source(Path("/out/MockUfs"), ufs, outside),
                Path("/out/MockUfs/outside.o"),
            )

            # Default plan: DEBUG_SHELL_SRCS and BRINGUP_SRCS excluded, KERNEL_SRCS kept.
            plan = subprocess.run(
                [sys.executable, str(BUILDER_PATH), "--device", str(repo), "--check-plan", "--json"],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True,
            )
            data = json.loads(plan.stdout)
            self.assertEqual(data["weak_stub_count"], 3)
            self.assertEqual(data["excluded_optional_count"], 2)
            plan_modules = {m["name"]: m for m in data["modules"]}
            self.assertEqual(plan_modules["MockUfs"]["source_count"], 2)
            self.assertEqual(plan_modules["MockUfs"]["sources"], [
                "package/drivers/storage/MockUfs/core/eng.c",
                "package/drivers/storage/MockUfs/xnu/glue.cpp",
            ])
            self.assertEqual(plan_modules["MockUfs"]["kernel_srcs"], [
                "package/drivers/storage/MockUfs/xnu/glue.cpp",
            ])
            self.assertIn("package/drivers/storage/MockUfs/xnu/glue.cpp", data["kernel_srcs"])
            self.assertEqual(plan_modules["MockTouch"]["sources"], [
                "package/drivers/input/MockTouch/core/eng.c",
                "package/drivers/input/MockTouch/xnu/glue.cpp",
            ])

            # Each opt-in flag pulls back exactly its own source group.
            for flags, expected_excluded, expected_sources in (
                (["--with-debug-shell"], 1, 3),
                (["--with-bringup-soc"], 1, 3),
                (["--with-debug-shell", "--with-bringup-soc"], 0, 4),
            ):
                proc = subprocess.run(
                    [sys.executable, str(BUILDER_PATH), "--device", str(repo),
                     "--check-plan", "--json", *flags],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True,
                )
                out = json.loads(proc.stdout)
                self.assertEqual(out["excluded_optional_count"], expected_excluded, flags)
                self.assertEqual(out["weak_stub_count"], 3, flags)
                ufs_plan = next(m for m in out["modules"] if m["name"] == "MockUfs")
                self.assertEqual(ufs_plan["source_count"], expected_sources, flags)

if __name__ == "__main__":
    unittest.main(verbosity=2)
