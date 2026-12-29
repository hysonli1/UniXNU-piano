#!/usr/bin/env python3
"""Unit tests (positive + negative) for scripts/piano/check-modules.py."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
REPO = SCRIPT_DIR.parent.parent
CHECK_SCRIPT = SCRIPT_DIR / "check-modules.py"


def _run_gate(device: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(CHECK_SCRIPT), "--device", str(device)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def _make_minimal_repo(root: Path) -> None:
    root.mkdir(parents=True, exist_ok=True)
    (root / "board.toml").write_text('[board]\nname = "piano"\nos_profile = "macos-27.3-26C5035r"\n', encoding="utf-8")
    (root / "feeds.toml").write_text("", encoding="utf-8")
    (root / "porting.toml").write_text("schema_version = 1\n", encoding="utf-8")
    scripts = root / "scripts/piano"
    scripts.mkdir(parents=True)
    (scripts / "module.mk").write_text("# mock\n", encoding="utf-8")
    (scripts / "piano.mk").write_text(
        "\n".join([
            "package/core/Common/build.mk",
            "package/core/OsProfile/build.mk",
            "package/soc/Qcom/build.mk",
            "package/core/Board/build.mk",
        ]) + "\n",
        encoding="utf-8",
    )

    for rel, deps in (
        ("core/Common", ""),
        ("core/OsProfile", "Common"),
        ("soc/Qcom", "Common"),
        ("core/Board", "Common Qcom"),
    ):
        d = root / "package" / rel
        d.mkdir(parents=True)
        (d / "ARCHITECTURE.md").write_text(f"# {rel}\n", encoding="utf-8")
        (d / "build.mk").write_text(f"DEPS := {deps}\nSRCS := mod.c\n", encoding="utf-8")
        if rel == "core/Common":
            (d / "types.h").write_text("#ifndef TYPES_H\n#define TYPES_H\ntypedef unsigned int UINT32;\n#endif\n", encoding="utf-8")
        (d / "mod.c").write_text('#include "types.h"\nUINT32 dummy_val(void) { return 0u; }\n', encoding="utf-8")


class CheckModulesTests(unittest.TestCase):
    def test_real_repo_passes(self) -> None:
        proc = _run_gate(REPO)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_mock_l3_driver_and_l4_service_with_stdint_pass(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            drv = root / "package/drivers/MockTouch"
            drv.mkdir(parents=True)
            (drv / "ARCHITECTURE.md").write_text("# MockTouch\n", encoding="utf-8")
            (drv / "build.mk").write_text("DEPS := Common\nSRCS := touch.c\n", encoding="utf-8")
            (drv / "touch.c").write_text("#include <stdint.h>\nuint32_t mock_touch(void) { return 1u; }\n", encoding="utf-8")

            svc = root / "package/services/MockPolicy"
            svc.mkdir(parents=True)
            (svc / "ARCHITECTURE.md").write_text("# MockPolicy\n", encoding="utf-8")
            (svc / "build.mk").write_text("DEPS := Common\nSRCS := policy.c\n", encoding="utf-8")
            (svc / "policy.c").write_text("#include <stdint.h>\nuint32_t mock_policy(void) { return 2u; }\n", encoding="utf-8")

            proc = _run_gate(root)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_static_sysctl_macro_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            drv = root / "package/drivers/BadSysctl"
            drv.mkdir(parents=True)
            (drv / "ARCHITECTURE.md").write_text("# BadSysctl\n", encoding="utf-8")
            (drv / "build.mk").write_text("DEPS := Common\nSRCS := bad.c\n", encoding="utf-8")
            (drv / "bad.c").write_text(
                "#include <stdint.h>\nSYSCTL_INT(_machdep, OID_AUTO, bad, 0, 0, 0, \"bad\");\n",
                encoding="utf-8",
            )
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("SYSCTL_INT", proc.stdout)

    def test_l4_cross_include_and_cross_dep_fail(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            drv = root / "package/drivers/MockTouch"
            drv.mkdir(parents=True)
            (drv / "ARCHITECTURE.md").write_text("# MockTouch\n", encoding="utf-8")
            (drv / "build.mk").write_text("DEPS := Common\nSRCS := touch.c\n", encoding="utf-8")
            (drv / "touch.c").write_text("#include <stdint.h>\n", encoding="utf-8")

            svc = root / "package/services/MockPolicy"
            svc.mkdir(parents=True)
            (svc / "ARCHITECTURE.md").write_text("# MockPolicy\n", encoding="utf-8")
            (svc / "build.mk").write_text("DEPS := Common MockTouch\nSRCS := policy.c\n", encoding="utf-8")
            (svc / "policy.c").write_text('#include "drivers/MockTouch/Touch.h"\n', encoding="utf-8")

            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("violates the layer DAG", proc.stdout)
            self.assertIn("cross-layer include", proc.stdout)

    def test_l0_raw_stdint_still_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            (root / "package/core/Common/mod.c").write_text(
                '#include "types.h"\nuint32_t bad_l0(void) { return 0u; }\n',
                encoding="utf-8",
            )
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("raw fixed-width type", proc.stdout)

    def test_forbidden_blob_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            (root / "mipps-keys.bin").write_bytes(b"secret")
            (root / "gen80000_zap.mbn").write_bytes(b"fw")
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("mipps-keys.bin", proc.stdout)
            self.assertIn("gen80000_zap.mbn", proc.stdout)


def _add_module(
    root: Path,
    rel: str,
    *,
    deps: str = "Common",
    srcs: str = "mod.c",
    files: dict[str, str] | None = None,
) -> Path:
    mod = root / "package" / rel
    mod.mkdir(parents=True, exist_ok=True)
    (mod / "ARCHITECTURE.md").write_text(f"# {rel}\n", encoding="utf-8")
    (mod / "build.mk").write_text(f"DEPS := {deps}\nSRCS := {srcs}\n", encoding="utf-8")
    for name, content in (files or {}).items():
        path = mod / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
    return mod


class TwoLevelModuleTests(unittest.TestCase):
    def test_two_level_driver_modules_with_internal_include_pass(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            _add_module(root, "drivers/input/MockTouch", srcs="touch.c xnu/glue.cpp", files={
                "Touch.h": "#pragma once\n#include <stdint.h>\nuint32_t mock_touch_id(void);\n",
                "touch.c": '#include <stdint.h>\n#include "Touch.h"\nuint32_t mock_touch_id(void) { return 1u; }\n',
                # ../Touch.h stays inside the module directory and must be allowed.
                "xnu/glue.cpp": '#include "../Touch.h"\nint mock_glue(void) { return (int)mock_touch_id(); }\n',
            })
            _add_module(root, "drivers/storage/MockUfs", files={
                "Ufs.h": "#pragma once\n#include <stdint.h>\nuint32_t mock_ufs_id(void);\n",
                "mod.c": '#include <stdint.h>\n#include "Ufs.h"\nuint32_t mock_ufs_id(void) { return 2u; }\n',
            })
            proc = _run_gate(root)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            # Both 2-level modules are discovered under their category path.
            self.assertIn("package/drivers/input/MockTouch/ARCHITECTURE.md", proc.stdout)
            self.assertIn("package/drivers/storage/MockUfs/ARCHITECTURE.md", proc.stdout)
            self.assertIn("package/drivers/input/MockTouch/build.mk", proc.stdout)
            self.assertIn("package/drivers/storage/MockUfs/build.mk", proc.stdout)

    def test_two_level_cross_category_include_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            _add_module(root, "drivers/input/MockTouch", files={
                "touch.c": '#include <stdint.h>\n#include "drivers/storage/MockUfs/Ufs.h"\n',
            })
            _add_module(root, "drivers/storage/MockUfs", files={
                "Ufs.h": "#pragma once\n#include <stdint.h>\n",
                "mod.c": '#include <stdint.h>\n#include "Ufs.h"\n',
            })
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("cross-module include", proc.stdout)
            self.assertIn("drivers/storage/MockUfs/Ufs.h", proc.stdout)

    def test_include_path_traversal_outside_module_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            _add_module(root, "drivers/input/MockTouch", files={
                "touch.c": '#include <stdint.h>\n#include "../../storage/MockUfs/Ufs.h"\n',
            })
            _add_module(root, "drivers/storage/MockUfs", files={
                "Ufs.h": "#pragma once\n#include <stdint.h>\n",
                "mod.c": '#include <stdint.h>\n#include "Ufs.h"\n',
            })
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("path traversal", proc.stdout)
            self.assertIn("../../storage/MockUfs/Ufs.h", proc.stdout)

    def test_duplicate_module_leaf_name_across_categories_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            for category in ("input", "storage"):
                _add_module(root, f"drivers/{category}/MockSame", files={
                    "mod.c": "#include <stdint.h>\n",
                })
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("duplicate module leaf name 'MockSame'", proc.stdout)

    def test_codename_identifier_in_driver_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            _add_module(root, "drivers/MockDrv", files={
                "mod.c": "#include <stdint.h>\nint piano_helper(void) { return 0; }\n",
            })
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("codename identifier", proc.stdout)
            self.assertIn("piano_helper", proc.stdout)

    def test_codename_in_string_or_comment_allowed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            _add_module(root, "drivers/MockDrv", files={
                "mod.c": '#include <stdint.h>\n/* piano note */\nconst char *s = "xiaomi,piano-mock";\n',
            })
            proc = _run_gate(root)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_codename_identifier_in_service_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            _add_module(root, "services/MockSvc", files={
                "svc.c": "#include <stdint.h>\nint piano_svc_helper(void) { return 0; }\n",
            })
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("codename identifier", proc.stdout)
            self.assertIn("piano_svc_helper", proc.stdout)

    def test_codename_identifier_in_def_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            _add_module(root, "services/MockSvc", files={
                "Items.def": "PIANO_ITEM(\"xiaomi,piano-mock\")\n",
            })
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("codename identifier", proc.stdout)
            self.assertIn("PIANO_ITEM", proc.stdout)

    def test_codename_in_build_mk_exports_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            _make_minimal_repo(root)
            _add_module(root, "services/MockSvc", files={
                "build.mk": "DEPS := Common\nSRCS := mod.c\nEXPORTS := ok_sym piano_bad_sym\n",
                "mod.c": "#include <stdint.h>\n",
            })
            proc = _run_gate(root)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("codename EXPORTS token", proc.stdout)
            self.assertIn("piano_bad_sym", proc.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
