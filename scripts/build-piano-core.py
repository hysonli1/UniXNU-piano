#!/usr/bin/env python3
"""Official UniXNU kernel archive builder for UniXNU-piano.

Discovers package/{core,soc,drivers,services}/<Mod>/build.mk modules, replays
XNU's own .cpo.json / .o.json compile records with strict kernel flags,
handles stage="kernel" and stage="late" (stripping __mod_init_func for
Apple-parent subclasses via llvm-objcopy), emits weak default stubs for
unresolved weak_import hooks so static XNU links cleanly, packs
build/piano/libPianoCore.a, and writes build/piano/build-report.json.

Use --check-plan for offline validation without an XNU object tree.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

LAYERS = ("core", "soc", "drivers", "services")
ALLOWED_STAGES = ("kernel", "late")
OBJ_REL_ROOT = Path("build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837")
CXX_RECORD_REL = OBJ_REL_ROOT / "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
C_RECORD_RELS = (
    OBJ_REL_ROOT / "bsd/DEVELOPMENT/kern_exec.o.json",
    OBJ_REL_ROOT / "osfmk/DEVELOPMENT/startup.o.json",
)
VAR_RE = re.compile(r"\$(?:\(([^()]+)\)|\{([^{}]+)\})")
ASSIGN_RE = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*(\+=|:=|\?=|=)\s*(.*)$")
IFEQ_RE = re.compile(r"^\s*ifeq\s*\((.*),(.*)\)\s*$")
FUNC_DECL_RE = re.compile(r"^(.*?[\s*])([A-Za-z_]\w*)\s*\((.*)\)$")
WEAK_ATTR_RE = re.compile(r"__attribute__\s*\(\(\s*weak_import\s*\)\)")
EXTERN_C_OPEN_RE = re.compile(r'\bextern\s+"C"\s*\{')
# Runtime-assembled to keep retired-board scanners quiet if needed; not used here.


def _strip_comment(line: str) -> str:
    return line.split("#", 1)[0].rstrip()


def _join_continuations(text: str) -> list[str]:
    logical: list[str] = []
    pending = ""
    for raw in text.splitlines():
        line = _strip_comment(raw)
        if line.endswith("\\"):
            pending += line[:-1].rstrip() + " "
            continue
        logical.append(pending + line)
        pending = ""
    if pending:
        logical.append(pending)
    return logical


def _expand_vars(value: str, env: dict[str, str]) -> str:
    for _ in range(8):
        def repl(match: re.Match[str]) -> str:
            key = match.group(1) or match.group(2)
            return env.get(key, "")

        expanded = VAR_RE.sub(repl, value)
        if expanded == value:
            return expanded
        value = expanded
    return value


def _eval_simple_wildcard_empty(arg1: str, arg2: str, env: dict[str, str]) -> bool | None:
    """Evaluate basic `ifeq ($(wildcard PATH),)` guards when parsing build.mk."""
    a = arg1.strip()
    b = arg2.strip()
    wc_re = re.compile(r"^\$\(wildcard\s+(.+)\)$")
    for wc_arg, other in ((a, b), (b, a)):
        if other == "" and (m := wc_re.match(wc_arg)):
            pat = _expand_vars(m.group(1), env).strip()
            if not pat:
                return True
            p = Path(pat)
            return not any(p.parent.glob(p.name))
    return None

def _find_device_root(mk_path: Path) -> Path:
    """Return the board repository root for a build.mk (nearest ancestor with board.toml).

    2-level modules live at package/drivers/<category>/<Mod>/build.mk, which is four
    levels below the board root, so parents[3] is not a valid default there.
    """
    resolved = Path(mk_path).resolve()
    for parent in resolved.parents:
        if (parent / "board.toml").is_file():
            return parent
    parents = resolved.parents
    return parents[3] if len(parents) > 3 else resolved.parent


def parse_build_mk(mk_path: Path, variables: dict[str, str] | None = None) -> dict[str, object]:
    """Parse a module build.mk into normalized dependency/source/flag fields."""
    mk_path = Path(mk_path)
    text = mk_path.read_text(encoding="utf-8")
    env: dict[str, str] = dict(variables or {})
    env.setdefault("DEVICE", str(_find_device_root(mk_path)))

    raw_vars: dict[str, list[str]] = {}
    cond_stack: list[bool] = [True]

    for line in _join_continuations(text):
        stripped = line.strip()
        if not stripped:
            continue
        if (m_if := IFEQ_RE.match(stripped)):
            parent_active = cond_stack[-1]
            if not parent_active:
                cond_stack.append(False)
                continue
            wc_res = _eval_simple_wildcard_empty(m_if.group(1), m_if.group(2), env)
            if wc_res is not None:
                cond_stack.append(wc_res)
            else:
                lhs = _expand_vars(m_if.group(1), env).strip()
                rhs = _expand_vars(m_if.group(2), env).strip()
                cond_stack.append(lhs == rhs)
            continue
        if stripped == "else":
            if len(cond_stack) > 1:
                parent_active = all(cond_stack[:-1])
                cond_stack[-1] = parent_active and (not cond_stack[-1])
            continue
        if stripped == "endif":
            if len(cond_stack) > 1:
                cond_stack.pop()
            continue
        if not all(cond_stack):
            continue
        if stripped.startswith("include ") or stripped.startswith("$(error "):
            if stripped.startswith("$(error "):
                inner = stripped[len("$(error "):].rstrip(")")
                raise ValueError(f"{mk_path}: {_expand_vars(inner, env)}")
            continue
        match = ASSIGN_RE.match(stripped)
        if not match:
            continue
        name, op, raw_val = match.group(1), match.group(2), match.group(3)
        expanded = _expand_vars(raw_val, env).strip()
        if op == "?=" and name in raw_vars:
            continue
        tokens = expanded.split()
        if op == "+=":
            existing = raw_vars.get(name, [])
            raw_vars[name] = existing + tokens
            env[name] = " ".join(raw_vars[name])
        else:
            raw_vars[name] = tokens
            env[name] = expanded

    stage_tokens = raw_vars.get("STAGE", ["kernel"])
    stage = stage_tokens[0] if stage_tokens else "kernel"
    late_parent_tokens = raw_vars.get("LATE_PARENT_KEXT", [])
    late_parent = late_parent_tokens[0] if late_parent_tokens else ""
    allow_ctors_tokens = raw_vars.get("ALLOW_CTORS", [])
    allow_ctors = bool(allow_ctors_tokens and allow_ctors_tokens[0] not in ("0", "n", "no", "false"))

    return {
        "DEPS": raw_vars.get("DEPS", []),
        "SRCS": raw_vars.get("SRCS", []),
        "KERNEL_SRCS": raw_vars.get("KERNEL_SRCS", []),
        "HOST_ONLY_SRCS": raw_vars.get("HOST_ONLY_SRCS", []),
        "DEBUG_SHELL_SRCS": raw_vars.get("DEBUG_SHELL_SRCS", []),
        "BRINGUP_SRCS": raw_vars.get("BRINGUP_SRCS", []),
        "INCS": raw_vars.get("INCS", []),
        "IQUOTES": raw_vars.get("IQUOTES", []),
        "DEFINES": raw_vars.get("DEFINES", []),
        "STAGE": stage,
        "LATE_PARENT_KEXT": late_parent,
        "EXPORTS": raw_vars.get("EXPORTS", []),
        "ALLOW_CTORS": allow_ctors,
    }


def _resolve_include_dir(token: str, mod_dir: Path, device_dir: Path) -> Path:
    p = Path(token)
    if p.is_absolute():
        return p
    # Module-local paths win (including "." and internal subdirectories).  The
    # drivers/ and services/ trees are never searched: L3/L4 modules must not pull
    # in another driver or service through a bare INCS token.
    for candidate in (
        mod_dir / token,
        device_dir / token,
        device_dir / "package" / token,
        device_dir / "package/core" / token,
        device_dir / "package/soc" / token,
    ):
        if candidate.is_dir():
            return candidate.resolve()
    return (mod_dir / token).resolve()


def _topo_sort(modules: dict[str, dict[str, object]]) -> list[dict[str, object]]:
    ordered: list[dict[str, object]] = []
    state: dict[str, int] = {}  # 0/absent=unvisited, 1=visiting, 2=done

    def visit(name: str, trail: list[str]) -> None:
        st = state.get(name, 0)
        if st == 2:
            return
        if st == 1:
            cycle = " -> ".join(trail + [name])
            raise ValueError(f"dependency cycle detected: {cycle}")
        if name not in modules:
            parent = trail[-1] if trail else "<root>"
            raise ValueError(f"module '{parent}' depends on unknown module '{name}'")
        state[name] = 1
        for dep in modules[name]["deps"]:  # type: ignore[index]
            visit(dep, trail + [name])
        state[name] = 2
        ordered.append(modules[name])

    for name in sorted(modules):
        visit(name, [])
    return ordered


def _iter_layer_module_dirs(layer: str, layer_dir: Path):
    """Yield (leaf_name, module_dir, category) for one package layer.

    core and soc are 1-level.  drivers and services may be 1-level
    (<layer>/<Mod>/build.mk) or 2-level (<layer>/<category>/<Mod>/build.mk); a directory
    with its own build.mk is a 1-level module, otherwise its non-hidden child
    directories are module candidates inside that category.
    """
    for entry in sorted(layer_dir.iterdir()):
        if not entry.is_dir() or entry.name.startswith("."):
            continue
        if layer not in ("drivers", "services"):
            yield entry.name, entry, ""
            continue
        if (entry / "build.mk").is_file():
            yield entry.name, entry, ""
            continue
        for child in sorted(entry.iterdir()):
            if child.is_dir() and not child.name.startswith(".") and (child / "build.mk").is_file():
                yield child.name, child, entry.name


def discover_modules(
    device_dir: Path,
    os_profile: str,
    with_debug_shell: bool = False,
    with_bringup_soc: bool = False,
) -> list[dict[str, object]]:
    """Discover and topologically sort all modules under package/{core,soc,drivers,services}."""
    device_dir = Path(device_dir).resolve()
    pkg_dir = device_dir / "package"
    discovered: dict[str, dict[str, object]] = {}

    for layer in LAYERS:
        layer_dir = pkg_dir / layer
        if not layer_dir.is_dir():
            continue
        for name, mod_dir, category in _iter_layer_module_dirs(layer, layer_dir):
            mk_path = mod_dir / "build.mk"
            if not mk_path.is_file():
                continue
            if name in discovered:
                raise ValueError(
                    f"duplicate module name '{name}' at {mod_dir} "
                    f"(already registered at {discovered[name]['dir']})"
                )
            parsed = parse_build_mk(mk_path, {"OS_PROFILE": os_profile, "DEVICE": str(device_dir)})
            stage = str(parsed["STAGE"])
            if stage not in ALLOWED_STAGES:
                raise ValueError(f"{mk_path}: invalid STAGE '{stage}' (expected one of {ALLOWED_STAGES})")
            late_parent = str(parsed["LATE_PARENT_KEXT"])
            if stage == "late" and not late_parent:
                raise ValueError(f"{mk_path}: STAGE=late requires LATE_PARENT_KEXT")

            excluded: set[str] = set(parsed["HOST_ONLY_SRCS"])  # type: ignore[arg-type]
            if not with_debug_shell:
                excluded.update(parsed["DEBUG_SHELL_SRCS"])  # type: ignore[arg-type]
            if not with_bringup_soc:
                excluded.update(parsed["BRINGUP_SRCS"])  # type: ignore[arg-type]
            kernel_declared = set(parsed["KERNEL_SRCS"])  # type: ignore[arg-type]
            raw_srcs: list[str] = []
            excluded_count = 0
            for s in list(parsed["SRCS"]) + list(parsed["KERNEL_SRCS"]):  # type: ignore[arg-type]
                if s in excluded:
                    excluded_count += 1
                    continue
                if s in raw_srcs:
                    continue
                raw_srcs.append(s)

            resolved_srcs: list[Path] = []
            kernel_srcs: list[Path] = []
            for s in raw_srcs:
                sp = Path(s) if Path(s).is_absolute() else (mod_dir / s)
                sp = sp.resolve()
                if not sp.is_file():
                    raise ValueError(f"{mk_path}: missing source file '{sp}'")
                resolved_srcs.append(sp)
                if s in kernel_declared:
                    kernel_srcs.append(sp)

            base_incs: list[Path] = [pkg_dir]
            for l in LAYERS:
                ld = pkg_dir / l
                if ld.is_dir():
                    base_incs.append(ld)
            inc_dirs: list[Path] = []
            for p in base_incs + [_resolve_include_dir(tok, mod_dir, device_dir) for tok in parsed["INCS"]]:  # type: ignore[attr-defined]
                if p not in inc_dirs:
                    inc_dirs.append(p)

            common_dir = pkg_dir / "core/Common"
            iquote_dirs: list[Path] = [common_dir] if common_dir.is_dir() else []
            for tok in parsed["IQUOTES"]:  # type: ignore[attr-defined]
                qd = _resolve_include_dir(tok, mod_dir, device_dir)
                if qd not in iquote_dirs:
                    iquote_dirs.append(qd)

            rel = f"{layer}/{category}/{name}" if category else f"{layer}/{name}"
            discovered[name] = {
                "name": name,
                "layer": layer,
                "category": category,
                "rel": rel,
                "dir": mod_dir,
                "build_mk": mk_path,
                "deps": list(parsed["DEPS"]),  # type: ignore[arg-type]
                "sources": resolved_srcs,
                "kernel_srcs": kernel_srcs,
                "inc_dirs": inc_dirs,
                "iquote_dirs": iquote_dirs,
                "defines": list(parsed["DEFINES"]),  # type: ignore[arg-type]
                "stage": stage,
                "late_parent_kext": late_parent,
                "excluded_optional_count": excluded_count,
                "exports": list(parsed["EXPORTS"]),  # type: ignore[arg-type]
                "allow_ctors": bool(parsed["ALLOW_CTORS"]),
            }

    return _topo_sort(discovered)

def _object_path_for_source(mod_obj_dir: Path, mod_dir: Path, src: Path) -> Path:
    """Object path that preserves a source's relative subdirectory inside the module.

    Internal subdirectories (e.g. gmu/Init.cpp vs power/Init.cpp) must never collide;
    sources outside the module directory fall back to their basename.
    """
    try:
        rel_src = Path(src).resolve().relative_to(Path(mod_dir).resolve())
    except ValueError:
        return mod_obj_dir / (Path(src).stem + ".o")
    return mod_obj_dir / rel_src.with_suffix(".o")


def _display_path(path: Path, base: Path) -> str:
    try:
        return str(Path(path).resolve().relative_to(Path(base).resolve()))
    except ValueError:
        return str(path)


def build_compile_command(
    record: dict[str, object],
    src: Path,
    obj: Path,
    inc_dirs: list[Path],
    iquote_dirs: list[Path],
    defines: list[str],
    is_cxx: bool,
) -> list[str]:
    """Replay XNU compile record flags for one piano kernel source file."""
    del is_cxx  # Record already matches language (C++ .cpo.json vs C .o.json).
    args: list[str] = list(record["arguments"])  # type: ignore[arg-type]
    rec_file = str(record["file"])
    cmd: list[str] = []
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == rec_file:
            cmd.append(str(src))
        elif arg == "-o" and i + 1 < len(args):
            cmd.extend(["-o", str(obj)])
            i += 1
        elif arg in ("-MF", "-MT", "-MJ") and i + 1 < len(args):
            i += 1
        elif arg == "-Xclang" and i + 1 < len(args) and args[i + 1].startswith("-W"):
            i += 1
        elif arg == "-D" and i + 1 < len(args) and (
            args[i + 1] == "DEBUGUTIL_HOSTED" or args[i + 1].startswith("DEBUGUTIL_HOSTED=")
        ):
            i += 1
        elif arg == "-DDEBUGUTIL_HOSTED" or arg.startswith("-DDEBUGUTIL_HOSTED="):
            pass
        elif arg.startswith("-W"):
            pass
        else:
            cmd.append(arg)
        i += 1

    cmd.extend([
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wframe-larger-than=2048",
        "-mgeneral-regs-only",
        "-DPIANO_KERNEL_BUILD=1",
    ])
    for q in iquote_dirs:
        cmd.extend(["-iquote", str(q)])
    for inc in inc_dirs:
        cmd.extend(["-I", str(inc)])
    for d in defines:
        if d == "DEBUGUTIL_HOSTED" or d.startswith("DEBUGUTIL_HOSTED="):
            continue
        cmd.append(f"-D{d}")
    return cmd


def _strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def _stub_body(ret_type: str) -> str:
    compact = re.sub(r"\s+", "", ret_type)
    if compact in ("void", "VOID"):
        return ""
    if compact in ("int", "INT32"):
        return " return -1;"
    if compact in ("constchar*", "char*", "constCHAR8*", "CHAR8*"):
        return ' return "";'
    return " return 0;"


def generate_weak_defaults(source_paths: list[Path]) -> str:
    """Emit weak hidden C11 stub definitions for weak_import declarations."""
    seen: set[str] = set()
    stubs: list[str] = []

    for path in source_paths:
        cleaned = _strip_c_comments(Path(path).read_text(encoding="utf-8", errors="replace"))
        extern_c_depth = 0
        brace_depth = 0
        extern_c_stack: list[int] = []
        pending_extern_c = False

        for raw in cleaned.splitlines():
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            if EXTERN_C_OPEN_RE.search(line):
                brace_depth += line.count("{")
                extern_c_stack.append(brace_depth)
                extern_c_depth += 1
                line_after = EXTERN_C_OPEN_RE.sub("", line).strip()
                if not line_after:
                    continue
                line = line_after
            elif line == 'extern "C"':
                pending_extern_c = True
                continue
            elif pending_extern_c and "{" in line:
                pending_extern_c = False
                brace_depth += line.count("{")
                extern_c_stack.append(brace_depth)
                extern_c_depth += 1
                continue
            else:
                opens = line.count("{")
                if opens:
                    brace_depth += opens

            if WEAK_ATTR_RE.search(line) and line.endswith(";"):
                in_extern_c = extern_c_depth > 0
                if line.startswith("extern ") or in_extern_c:
                    decl = re.sub(r'^extern\s+"C"\s+', "", line)
                    if decl.startswith("extern "):
                        decl = decl[len("extern "):]
                    decl = WEAK_ATTR_RE.sub("", decl).rstrip(";").strip()
                    decl = re.sub(r"\s+", " ", decl)
                    if not decl or decl in seen:
                        pass
                    else:
                        seen.add(decl)
                        call = FUNC_DECL_RE.match(decl)
                        if call and "(*" not in decl.split(call.group(2))[0]:
                            ret = call.group(1).strip()
                            stubs.append(f'__attribute__((weak, visibility("hidden"))) {decl} {{{_stub_body(ret)} }}')
                        else:
                            stubs.append(f'__attribute__((weak, visibility("hidden"))) {decl};')

            closes = line.count("}")
            for _ in range(closes):
                if extern_c_stack and brace_depth == extern_c_stack[-1]:
                    extern_c_stack.pop()
                    extern_c_depth -= 1
                if brace_depth > 0:
                    brace_depth -= 1

    lines = [
        "/* Auto-generated by scripts/build-piano-core.py — do not edit. */",
        '#include "types.h"',
        '#pragma clang diagnostic ignored "-Wc23-extensions"',
        '#pragma clang diagnostic ignored "-Wunused-parameter"',
        "",
    ]
    lines.extend(stubs)
    if not stubs:
        lines.append("/* No weak_import declarations discovered. */")
    lines.append("")
    return "\n".join(lines)


def generate_late_init_table(late_entries: list[tuple[str, str, str]]) -> str:
    """Emit C11 registry table for stage='late' Apple-parent subclass constructors."""
    lines = [
        "/* Auto-generated by scripts/build-piano-core.py — do not edit. */",
        '#include "types.h"',
        "",
        "typedef struct {",
        "    const CHAR8 *name;",
        "    const CHAR8 *parent_kext;",
        "    VOID (*init_fn)(VOID);",
        "} BoardLateInitEntry;",
        "",
    ]
    for idx, (_name, _parent, init_sym) in enumerate(late_entries):
        lines.append(f'extern VOID board_late_init_fn_{idx}(VOID) __asm__("{init_sym}");')
    if late_entries:
        lines.append("")
    lines.append("const BoardLateInitEntry board_late_init_entries[] = {")
    for idx, (name, parent, _init_sym) in enumerate(late_entries):
        lines.append(f'    {{ "{name}", "{parent}", board_late_init_fn_{idx} }},')
    lines.append("    { 0, 0, 0 },")
    lines.append("};")
    lines.append(f"const UINT32 board_late_init_count = {len(late_entries)}u;")
    lines.append("")
    return "\n".join(lines)


def find_llvm_objcopy() -> Path | None:
    """Locate llvm-objcopy across PATH, MacPorts llvm-*, and Homebrew."""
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


def _read_os_profile(device_dir: Path) -> str:
    board = tomllib.loads((device_dir / "board.toml").read_text(encoding="utf-8"))
    profile = board.get("board", {}).get("os_profile", "")
    if not profile:
        raise ValueError(f"{device_dir}/board.toml missing [board].os_profile")
    return str(profile)


def _load_compile_record(path: Path) -> dict[str, object]:
    return json.loads(path.read_text(encoding="utf-8").strip().rstrip(","))


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _check_no_ctors(obj: Path) -> None:
    otool = subprocess.run(["otool", "-l", str(obj)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True)
    if "sectname __mod_init_func" in otool.stdout or "sectname __init_offsets" in otool.stdout:
        raise RuntimeError(f"{obj}: unexpected static constructor section")
    nm = subprocess.run(["nm", "-m", str(obj)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True)
    for line in nm.stdout.splitlines():
        if "__GLOBAL__sub_I_" in line:
            raise RuntimeError(f"{obj}: unexpected constructor symbol: {line.strip()}")


def _strip_late_ctors(objcopy: Path, obj: Path, mod_name: str, parent_kext: str) -> list[tuple[str, str, str]]:
    nm = subprocess.run(["nm", "-j", str(obj)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True)
    syms = [s.strip() for s in nm.stdout.splitlines() if "__GLOBAL__sub_I_" in s]
    cmd = [str(objcopy), "--remove-section=__DATA,__mod_init_func", "--remove-section=__TEXT,__init_offsets"]
    entries: list[tuple[str, str, str]] = []
    for sym in syms:
        raw_sym = sym[1:] if sym.startswith("_") else sym
        cmd.extend(["--globalize-symbol", sym])
        entries.append((mod_name, parent_kext, raw_sym))
    cmd.append(str(obj))
    subprocess.run(cmd, check=True)
    return entries


def _maybe_load_kernel_target(tree: Path):
    kt_path = tree / "scripts/kernel_target.py"
    if not kt_path.is_file():
        return None
    import importlib.util
    sys.path.insert(0, str(kt_path.parent))
    spec = importlib.util.spec_from_file_location("kernel_target", kt_path)
    if spec is None or spec.loader is None:
        return None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def run_build(
    device_dir: Path,
    tree: Path,
    check_plan: bool,
    emit_json: bool,
    with_debug_shell: bool = False,
    with_bringup_soc: bool = False,
) -> int:
    device_dir = device_dir.resolve()
    tree = tree.resolve()
    os_profile = _read_os_profile(device_dir)
    modules = discover_modules(
        device_dir,
        os_profile,
        with_debug_shell=with_debug_shell,
        with_bringup_soc=with_bringup_soc,
    )

    all_sources: list[Path] = []
    for mod in modules:
        all_sources.extend(mod["sources"])  # type: ignore[arg-type]
    weak_src = generate_weak_defaults(all_sources)
    weak_count = weak_src.count('__attribute__((weak, visibility("hidden")))')
    late_mods = [m["name"] for m in modules if m["stage"] == "late"]
    late_preview = [(str(m["name"]), str(m["late_parent_kext"]), f"__GLOBAL__sub_I_{m['name']}.cpp")
                    for m in modules if m["stage"] == "late"]
    late_src = generate_late_init_table(late_preview)
    objcopy = find_llvm_objcopy()

    if check_plan:
        report = {
            "mode": "check-plan",
            "device": str(device_dir),
            "os_profile": os_profile,
            "modules": [
                {
                    "name": m["name"],
                    "layer": m["layer"],
                    "category": m["category"],
                    "rel": m["rel"],
                    "stage": m["stage"],
                    "deps": m["deps"],
                    "source_count": len(m["sources"]),  # type: ignore[arg-type]
                    "sources": [_display_path(p, device_dir) for p in m["sources"]],  # type: ignore[union-attr]
                    "kernel_srcs": [_display_path(p, device_dir) for p in m["kernel_srcs"]],  # type: ignore[union-attr]
                    "late_parent_kext": m["late_parent_kext"],
                }
                for m in modules
            ],
            "kernel_srcs": [
                _display_path(p, device_dir)
                for m in modules
                for p in m["kernel_srcs"]  # type: ignore[union-attr]
            ],
            "late_modules": late_mods,
            "weak_stub_count": weak_count,
            "excluded_optional_count": sum(int(m["excluded_optional_count"]) for m in modules),
            "late_table_bytes": len(late_src.encode("utf-8")),
            "llvm_objcopy": str(objcopy) if objcopy else None,
        }
        if emit_json:
            print(json.dumps(report, indent=2))
        else:
            excl = report["excluded_optional_count"]
            print(f"build-piano-core: plan ok ({len(modules)} modules, os={os_profile})")
            for m in modules:
                print(f"  - {m['rel']} [stage={m['stage']}, srcs={len(m['sources'])}, deps={m['deps']}]")
            print(f"  weak_stubs={weak_count}, excluded_optional={excl}, late_modules={late_mods}, llvm_objcopy={objcopy or 'none'}")
        return 0

    cxx_rec_path = tree / CXX_RECORD_REL
    if not cxx_rec_path.is_file():
        raise FileNotFoundError(f"missing XNU C++ compile record: {cxx_rec_path}")
    c_rec_path = next((tree / rel for rel in C_RECORD_RELS if (tree / rel).is_file()), None)
    if c_rec_path is None:
        raise FileNotFoundError(f"missing XNU C compile record under {tree / OBJ_REL_ROOT}")

    cxx_record = _load_compile_record(cxx_rec_path)
    c_record = _load_compile_record(c_rec_path)
    kernel_target = _maybe_load_kernel_target(tree)

    out_dir = tree / "build/piano"
    obj_root = out_dir / "obj"
    gen_dir = out_dir / "generated"
    obj_root.mkdir(parents=True, exist_ok=True)
    gen_dir.mkdir(parents=True, exist_ok=True)

    all_objs: list[Path] = []
    late_entries: list[tuple[str, str, str]] = []
    source_hashes: dict[str, str] = {}
    common_inc = device_dir / "package/core/Common"

    for mod in modules:
        mod_obj_dir = obj_root / str(mod["name"])
        mod_obj_dir.mkdir(parents=True, exist_ok=True)
        mod_dir = Path(mod["dir"]).resolve()
        for src in mod["sources"]:  # type: ignore[attr-defined]
            is_cxx = src.suffix in (".cpp", ".cc", ".cxx")
            rec = cxx_record if is_cxx else c_record
            obj = _object_path_for_source(mod_obj_dir, mod_dir, src)
            obj.parent.mkdir(parents=True, exist_ok=True)
            cmd = build_compile_command(
                rec,
                src,
                obj,
                mod["inc_dirs"],  # type: ignore[arg-type]
                mod["iquote_dirs"],  # type: ignore[arg-type]
                mod["defines"],  # type: ignore[arg-type]
                is_cxx,
            )
            subprocess.run(cmd, cwd=str(rec["directory"]), check=True)
            if mod["stage"] == "late":
                if objcopy is None:
                    raise RuntimeError("STAGE=late requires llvm-objcopy, not found on host")
                late_entries.extend(_strip_late_ctors(objcopy, obj, str(mod["name"]), str(mod["late_parent_kext"])))
            elif mod["layer"] in ("core", "soc") and not mod["allow_ctors"]:
                _check_no_ctors(obj)
            if kernel_target is not None:
                kernel_target.check_object(obj.read_bytes(), str(src.stem))
            all_objs.append(obj)
            source_hashes[str(src)] = _sha256(src)

    weak_c = gen_dir / "PianoWeakDefaults.c"
    weak_c.write_text(weak_src, encoding="utf-8")
    weak_o = gen_dir / "PianoWeakDefaults.o"
    subprocess.run(
        build_compile_command(c_record, weak_c, weak_o, [common_inc], [common_inc], [], False),
        cwd=str(c_record["directory"]),
        check=True,
    )
    if kernel_target is not None:
        kernel_target.check_object(weak_o.read_bytes(), "PianoWeakDefaults")
    all_objs.append(weak_o)

    late_c = gen_dir / "PianoLateInitTable.c"
    late_c.write_text(generate_late_init_table(late_entries), encoding="utf-8")
    late_o = gen_dir / "PianoLateInitTable.o"
    subprocess.run(
        build_compile_command(c_record, late_c, late_o, [common_inc], [common_inc], [], False),
        cwd=str(c_record["directory"]),
        check=True,
    )
    if kernel_target is not None:
        kernel_target.check_object(late_o.read_bytes(), "PianoLateInitTable")
    all_objs.append(late_o)

    archive = out_dir / "libPianoCore.a"
    archive.unlink(missing_ok=True)
    ar_env = dict(os.environ, ZERO_AR_DATE="1")
    subprocess.run(["xcrun", "ar", "rcs", str(archive), *[str(o) for o in all_objs]], env=ar_env, check=True)

    report = {
        "mode": "build",
        "device": str(device_dir),
        "os_profile": os_profile,
        "archive": str(archive),
        "archive_sha256": _sha256(archive),
        "modules": [m["name"] for m in modules],
        "late_modules": late_mods,
        "late_init_count": len(late_entries),
        "weak_stub_count": weak_count,
        "source_sha256": source_hashes,
    }
    (out_dir / "build-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if emit_json:
        print(json.dumps(report, indent=2))
    else:
        print(f"build-piano-core: built {archive} ({len(all_objs)} objects, {weak_count} weak stubs)")
    return 0


def main(argv: list[str] | None = None) -> int:
    default_device = Path(os.environ["UNIXNU_DEVICE"]) if os.environ.get("UNIXNU_DEVICE") else Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", type=Path, default=default_device, help="UniXNU-piano repository root")
    parser.add_argument("--tree", type=Path, default=Path.cwd(), help="assembled UniXNU build tree")
    parser.add_argument("--check-plan", action="store_true", help="validate modules and codegen offline without XNU records")
    parser.add_argument("--json", action="store_true", help="emit JSON output")
    parser.add_argument("--with-debug-shell", action="store_true", help="include optional DEBUG_SHELL_SRCS")
    parser.add_argument("--with-bringup-soc", action="store_true", help="include optional TBD-LIGHTUP BRINGUP_SRCS")
    args = parser.parse_args(argv)
    try:
        return run_build(
            args.device,
            args.tree,
            args.check_plan,
            args.json,
            with_debug_shell=args.with_debug_shell,
            with_bringup_soc=args.with_bringup_soc,
        )
    except Exception as exc:  # noqa: BLE001
        print(f"build-piano-core: ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
