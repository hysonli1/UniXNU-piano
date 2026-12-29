#!/usr/bin/env python3
"""Offline structural gate for the UniXNU-piano package tree.

Checks (no build, no network, no device):
  1. package/{core,soc,drivers}/<Mod> active modules each carry ARCHITECTURE.md and build.mk;
  2. the layer DAG encoded in each module's build.mk DEPS:
       Common -> (none)
       OsProfile -> Common
       Qcom -> Common
       Board -> Common, Qcom
       drivers/* -> a subset of L0..L2 (Common, OsProfile, Qcom, Board); no driver -> driver
     and no reverse dependency is allowed;
  3. every .c/.cpp/.h under package/ (except types.h itself, tests included) includes
     types.h directly and never names a raw fixed-width type (uint8_t ... int64_t);
  4. the retired board marker (case-insensitive) does not appear in package/ or
     scripts/piano/ (this script assembles the marker at runtime on purpose);
  5. board.toml, feeds.toml and porting.toml parse with tomllib;
  6. scripts/piano/piano.mk registers Common, OsProfile, Qcom and Board.

Usage:
    python3 scripts/piano/check-modules.py [--device <repo-root>]
Exit status: 0 = PASS, 1 = one or more checks failed, 2 = usage/environment error.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
DEVICE_DEFAULT = SCRIPT_DIR.parent.parent
LAYERS = ("core", "soc", "drivers")
REGISTERED_MODULES = ("core/Common", "core/OsProfile", "soc/Qcom", "core/Board")
SOURCE_SUFFIXES = (".c", ".cpp", ".h")
RAW_TYPE_RE = re.compile(r"\b(?:u?int(?:8|16|32|64)_t)\b")
TYPES_INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"](?:[^>"]*/)?types\.h[>"]', re.M)
# Built at runtime so this file does not itself trip check 4.
LEGACY_MARKER = "da" + "gu"


class GateError(RuntimeError):
    """Environment-level failure (can't run the checks at all)."""


class Results:
    def __init__(self) -> None:
        self.failures: list[str] = []
        self.checks = 0

    def ok(self, message: str) -> None:
        self.checks += 1
        print(f"   ok   {message}")

    def fail(self, message: str) -> None:
        self.checks += 1
        self.failures.append(message)
        print(f"   FAIL {message}")

    def note(self, message: str) -> None:
        print(f"   --   {message}")


def section(title: str) -> None:
    print(f"\n== {title}")


def discover_modules(device: Path) -> dict[str, Path]:
    modules: dict[str, Path] = {}
    for layer in LAYERS:
        layer_dir = device / "package" / layer
        if not layer_dir.is_dir():
            continue
        for entry in sorted(layer_dir.iterdir()):
            if entry.is_dir() and not entry.name.startswith("."):
                modules[f"{layer}/{entry.name}"] = entry
    return modules


def parse_make_var(text: str, name: str) -> list[str] | None:
    """Return the tokens assigned to a simple make variable, joining \\ continuations."""
    logical: list[str] = []
    pending = ""
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].rstrip()
        if line.endswith("\\"):
            pending += line[:-1].rstrip() + " "
            continue
        logical.append(pending + line)
        pending = ""
    if pending:
        logical.append(pending)
    pattern = re.compile(rf"^\s*{re.escape(name)}\s*(?:\+=|:=|\?=|=)\s*(.*)$")
    for line in logical:
        match = pattern.match(line)
        if match:
            return match.group(1).split()
    return None


def allowed_deps(rel: str) -> set[str]:
    layer, _name = rel.split("/", 1)
    if rel == "core/Common":
        return set()
    if rel in ("core/OsProfile", "soc/Qcom"):
        return {"Common"}
    if rel == "core/Board":
        return {"Common", "Qcom"}
    if layer == "drivers":
        return {"Common", "OsProfile", "Qcom", "Board"}
    if layer == "soc":
        return {"Common"}
    if layer == "core":
        return {"Common"}
    return set()


REQUIRED_DEPS = {
    "core/OsProfile": {"Common"},
    "soc/Qcom": {"Common"},
    "core/Board": {"Common", "Qcom"},
}


def check_module_dirs(device: Path, modules: dict[str, Path], res: Results) -> None:
    section("1. package/{core,soc,drivers}/<Mod> layout")
    for layer in LAYERS:
        if not (device / "package" / layer).is_dir():
            res.note(f"package/{layer}/ is not present yet (no modules in this layer)")
    if not modules:
        res.fail("no module directories found under package/{core,soc,drivers}/")
        return
    for rel, mod_dir in modules.items():
        arch = mod_dir / "ARCHITECTURE.md"
        build = mod_dir / "build.mk"
        if arch.is_file():
            res.ok(f"package/{rel}/ARCHITECTURE.md")
        else:
            res.fail(f"package/{rel}/ARCHITECTURE.md is missing")
        if build.is_file():
            res.ok(f"package/{rel}/build.mk")
        else:
            res.fail(f"package/{rel}/build.mk is missing")
    for rel in REGISTERED_MODULES:
        if rel not in modules:
            res.note(f"registered module package/{rel}/ is not created yet (parallel work?)")


def check_dag(device: Path, modules: dict[str, Path], res: Results) -> None:
    section("2. layer DAG (build.mk DEPS)")
    names = {rel.split("/", 1)[1] for rel in modules}
    for rel, mod_dir in sorted(modules.items()):
        build = mod_dir / "build.mk"
        if not build.is_file():
            continue  # already reported by check_module_dirs
        text = build.read_text(encoding="utf-8", errors="replace")
        deps = parse_make_var(text, "DEPS")
        deps = deps or []
        resolved: list[str] = []
        for token in deps:
            if token.startswith("$"):
                res.note(f"package/{rel}/build.mk: DEPS token {token!r} is a make variable; please use literal module names")
                continue
            resolved.append(token)
        unknown = [d for d in resolved if d not in names]
        for dep in unknown:
            res.fail(f"package/{rel}/build.mk: DEPS names unknown module '{dep}'")
        allowed = allowed_deps(rel)
        for dep in resolved:
            if dep in unknown:
                continue
            if dep not in allowed:
                res.fail(
                    f"package/{rel}/build.mk: DEPS '{dep}' violates the layer DAG "
                    f"(allowed: {', '.join(sorted(allowed)) or 'none'})"
                )
        required = REQUIRED_DEPS.get(rel, set())
        for dep in sorted(required - set(resolved)):
            res.fail(f"package/{rel}/build.mk: DEPS is missing required '{dep}'")
        if not unknown and not (set(resolved) - allowed) and required <= set(resolved):
            res.ok(f"package/{rel}: deps=[{' '.join(resolved)}]")
        # explicit reverse-dependency notes for the classic mistakes
        if rel == "core/Common" and resolved:
            res.fail("core/Common must not depend on any module (reverse dependency)")
        if rel == "core/OsProfile" and any(d in ("Qcom", "Board") for d in resolved):
            res.fail("core/OsProfile must not depend on Qcom/Board (reverse dependency)")
        if rel == "soc/Qcom" and any(d in ("OsProfile", "Board") for d in resolved):
            res.fail("soc/Qcom must not depend on OsProfile/Board (reverse dependency)")
        if rel.startswith("drivers/") and any(d in names and d not in ("Common", "OsProfile", "Qcom", "Board") for d in resolved):
            res.fail(f"package/{rel}: driver must not depend on another driver")


def check_sources(device: Path, res: Results) -> None:
    section("3. package/ sources: types.h include + no raw fixed-width types")
    package_dir = device / "package"
    files = []
    for suffix in SOURCE_SUFFIXES:
        files.extend(package_dir.rglob(f"*{suffix}"))
    files = sorted(
        p for p in files
        if p.is_file() and p.name != "types.h" and ".git" not in p.parts and "__pycache__" not in p.parts
    )
    if not files:
        res.note("no .c/.cpp/.h files under package/ yet")
        return
    bad_includes = 0
    bad_types = 0
    for path in files:
        rel = path.relative_to(device)
        text = path.read_text(encoding="utf-8", errors="replace")
        if not TYPES_INCLUDE_RE.search(text):
            bad_includes += 1
            res.fail(f"{rel}: does not include types.h directly")
        matches = []
        for i, line in enumerate(text.splitlines(), 1):
            for m in RAW_TYPE_RE.finditer(line):
                matches.append((i, m.group(0)))
        if matches:
            bad_types += 1
            sample = ", ".join(f"{name}@{line}" for line, name in matches[:6])
            res.fail(f"{rel}: raw fixed-width type(s) {sample}")
    if bad_includes == 0 and bad_types == 0:
        res.ok(f"{len(files)} source/header file(s) include types.h directly and use no raw fixed-width types")


def check_legacy_marker(device: Path, res: Results) -> None:
    section("4. no retired board marker in package/ or scripts/piano/")
    marker_re = re.compile(re.escape(LEGACY_MARKER), re.IGNORECASE)
    roots = [device / "package", device / "scripts" / "piano"]
    scanned = 0
    hits = 0
    for root in roots:
        if not root.is_dir():
            continue
        for path in sorted(root.rglob("*")):
            if not path.is_file() or ".git" in path.parts or "__pycache__" in path.parts:
                continue
            try:
                raw = path.read_bytes()
            except OSError as error:
                res.fail(f"cannot read {path.relative_to(device)}: {error}")
                continue
            if b"\x00" in raw[:4096]:
                continue
            scanned += 1
            text = raw.decode("utf-8", errors="replace")
            for i, line in enumerate(text.splitlines(), 1):
                if marker_re.search(line):
                    hits += 1
                    res.fail(f"{path.relative_to(device)}:{i}: retired board marker found")
    if hits == 0:
        res.ok(f"scanned {scanned} file(s); no retired board marker found")
    else:
        res.fail(f"{hits} legacy marker occurrence(s) found")


def check_toml(device: Path, res: Results) -> int:
    section("5. TOML syntax (tomllib)")
    try:
        import tomllib  # noqa: PLC0415
    except ModuleNotFoundError as error:  # pragma: no cover - Python < 3.11
        raise GateError("python3 is older than 3.11; tomllib is unavailable") from error
    for name in ("board.toml", "feeds.toml", "porting.toml"):
        path = device / name
        if not path.is_file():
            res.fail(f"{name} is missing")
            continue
        try:
            with path.open("rb") as handle:
                data = tomllib.load(handle)
        except (tomllib.TOMLDecodeError, OSError) as error:
            res.fail(f"{name}: invalid TOML: {error}")
            continue
        res.ok(f"{name}: valid TOML ({len(data)} top-level key(s))")
    try:
        with (device / "board.toml").open("rb") as handle:
            board = tomllib.load(handle)
        res.note(f"target profile: {board.get('board', {}).get('os_profile', '?')}")
        return 0
    except Exception:
        return 0


def check_registration(device: Path, res: Results) -> None:
    section("6. scripts/piano/piano.mk registration")
    piano_mk = device / "scripts" / "piano" / "piano.mk"
    module_mk = device / "scripts" / "piano" / "module.mk"
    if not piano_mk.is_file():
        res.fail("scripts/piano/piano.mk is missing")
        return
    if not module_mk.is_file():
        res.fail("scripts/piano/module.mk is missing")
    else:
        res.ok("scripts/piano/module.mk present")
    text = piano_mk.read_text(encoding="utf-8", errors="replace")
    for rel in REGISTERED_MODULES:
        needle = f"package/{rel}/build.mk"
        if needle in text:
            res.ok(f"piano.mk references {needle}")
        else:
            res.fail(f"piano.mk does not reference {needle}")


def run(device: Path) -> int:
    device = device.resolve()
    if not (device / "board.toml").is_file():
        raise GateError(f"{device}/board.toml not found; pass --device <board repo>")
    print(f"check-modules: device {device}")
    res = Results()
    modules = discover_modules(device)
    check_module_dirs(device, modules, res)
    check_dag(device, modules, res)
    check_sources(device, res)
    check_legacy_marker(device, res)
    check_toml(device, res)
    check_registration(device, res)

    print("\n== summary")
    print(f"   checks: {res.checks}, failures: {len(res.failures)}")
    if res.failures:
        print("check-modules: FAIL")
        return 1
    print("check-modules: PASS")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Offline gate for the UniXNU-piano package tree")
    parser.add_argument("--device", type=Path, default=DEVICE_DEFAULT,
                        help="device repository root (default: parent of scripts/)")
    args = parser.parse_args(argv)
    try:
        return run(args.device)
    except GateError as error:
        print(f"check-modules: ERROR: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
