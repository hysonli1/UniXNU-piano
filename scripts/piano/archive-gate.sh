#!/usr/bin/env bash
# archive-gate.sh — static-constructor and exported-symbol gate for one module archive.
#
# Usage: archive-gate.sh <archive> <nm> <otool> <export-symbol>...
# Set ALLOW_CTORS=1 to skip the static-constructor check (not used by the L0/L0.5 build).
set -euo pipefail

archive="$1"
nm_tool="$2"
otool_tool="$3"
shift 3

[ -f "$archive" ] || { echo "  GATE FAIL: archive '$archive' was not produced" >&2; exit 1; }

if [ -z "${ALLOW_CTORS:-}" ]; then
    if "$nm_tool" -a "$archive" 2>/dev/null | grep -q '__GLOBAL__sub_I_'; then
        echo "  GATE FAIL: $(basename "$archive") has a static constructor (__GLOBAL__sub_I_)" >&2
        exit 1
    fi
    if "$otool_tool" -l "$archive" 2>/dev/null | grep -Eq 'sectname (__mod_init_func|__init_offsets)'; then
        echo "  GATE FAIL: $(basename "$archive") has a static initializer section" >&2
        exit 1
    fi
fi

missing=0
for symbol in "$@"; do
    if ! "$nm_tool" -g "$archive" 2>/dev/null | grep -v ' U ' \
        | grep -Eq "(^|[[:space:]])_?${symbol}\$"; then
        echo "  GATE FAIL: $(basename "$archive") missing exported symbol ${symbol}" >&2
        missing=1
    fi
done
[ "$missing" -eq 0 ] || exit 1
