#!/usr/bin/env bash
# check-toolchain.sh — read-only host toolchain probe for UniXNU-piano.
#
# Checks three tiers across PATH, MacPorts (/opt/local), and Homebrew:
#   1. Offline gate (python3 >= 3.11, clang, clang++, make, ar, nm, otool, dtc)
#   2. Official UniXNU kernel build (git, cmake, ninja, unifdef, xcodebuild,
#      llvm-objcopy, lld, ld64.lld)
#   3. UEFI (uefi-piano) native macOS CLANGPDB build & flashing tools
#      (clang, lld-link, llvm-lib, llvm-rc, llvm-objcopy, iasl, mtools/newfs_msdos, fastboot, adb)
#
# Exit status: 0 = required tiers ready, 1 = missing required tool(s).
set -uo pipefail

STRICT=0
for arg in "$@"; do
    case "$arg" in
        --strict) STRICT=1 ;;
        -h|--help)
            echo "Usage: bash scripts/check-toolchain.sh [--strict]"
            exit 0
            ;;
        *)
            echo "check-toolchain: unknown argument: $arg" >&2
            exit 2
            ;;
    esac
done

EXTRA_PATHS=()
[ -d "/opt/local/bin" ] && EXTRA_PATHS+=("/opt/local/bin")
for d in /opt/local/libexec/llvm-*/bin; do
    [ -d "$d" ] && EXTRA_PATHS+=("$d")
done
for d in /opt/homebrew/opt/llvm/bin /opt/homebrew/opt/lld/bin /usr/local/opt/llvm/bin /usr/local/opt/lld/bin; do
    [ -d "$d" ] && EXTRA_PATHS+=("$d")
done
if [ "${#EXTRA_PATHS[@]}" -gt 0 ]; then
    OLD_IFS="$IFS"
    IFS=":"
    PATH="${EXTRA_PATHS[*]}:$PATH"
    IFS="$OLD_IFS"
    export PATH
fi

OS_NAME="$(uname -s)"
OS_ARCH="$(uname -m)"
echo "check-toolchain: host=$OS_NAME/$OS_ARCH"
if [ "$OS_NAME" = "Darwin" ] && command -v sw_vers >/dev/null 2>&1; then
    echo "check-toolchain: macOS $(sw_vers -productVersion) ($(sw_vers -buildVersion))"
fi

MISSING_REQUIRED=0
MISSING_UEFI=0

check_tool() {
    local name="$1"
    local tier="$2"
    local hint="$3"
    local found=""
    found="$(command -v "$name" 2>/dev/null || true)"
    if [ -n "$found" ]; then
        printf "   ok   %-15s %s\n" "$name" "$found"
    else
        printf "   MISS %-15s (%s)\n" "$name" "$hint"
        if [ "$tier" = "required" ]; then
            MISSING_REQUIRED=$((MISSING_REQUIRED + 1))
        else
            MISSING_UEFI=$((MISSING_UEFI + 1))
        fi
    fi
}

echo
echo "== 1. Offline gate"
if command -v python3 >/dev/null 2>&1; then
    PY_OK="$(python3 -c 'import sys; print(1 if sys.version_info >= (3, 11) else 0)')"
    PY_VER="$(python3 -c 'import sys; print(sys.version.split()[0])')"
    if [ "$PY_OK" = "1" ]; then
        printf "   ok   %-15s %s (%s)\n" "python3" "$(command -v python3)" "$PY_VER"
    else
        printf "   MISS %-15s found %s, need >= 3.11\n" "python3" "$PY_VER"
        MISSING_REQUIRED=$((MISSING_REQUIRED + 1))
    fi
else
    check_tool python3 required "install Python 3.11+"
fi
check_tool clang required "xcode-select --install"
check_tool clang++ required "xcode-select --install"
check_tool make required "xcode-select --install"
check_tool ar required "xcode-select --install"
check_tool nm required "xcode-select --install"
check_tool otool required "xcode-select --install"
check_tool dtc required "brew install dtc / port install dtc"

echo
echo "== 2. Official UniXNU kernel build"
check_tool git required "xcode-select --install"
check_tool cmake required "brew install cmake / port install cmake"
check_tool ninja required "brew install ninja / port install ninja"
check_tool unifdef required "brew install unifdef / port install unifdef"
check_tool xcodebuild required "install Xcode"
check_tool llvm-objcopy required "brew install llvm / port install llvm-20"
check_tool lld required "brew install lld / port install llvm-20"
check_tool ld64.lld required "brew install lld / port install llvm-20"

echo
echo "== 3. UEFI (uefi-piano) native CLANGPDB & flashing tools (strict=$STRICT)"
check_tool clang uefi "brew install llvm / port install llvm-20"
check_tool lld-link uefi "brew install lld / port install llvm-20"
check_tool llvm-lib uefi "brew install llvm / port install llvm-20"
check_tool llvm-rc uefi "brew install llvm / port install llvm-20"
check_tool llvm-objcopy uefi "brew install llvm / port install llvm-20"
check_tool iasl uefi "brew install acpica / port install acpica"
check_tool mtools uefi "brew install mtools / port install mtools"
if command -v newfs_msdos >/dev/null 2>&1; then
    printf "   ok   %-15s %s\n" "newfs_msdos" "$(command -v newfs_msdos)"
elif command -v mkfs.fat >/dev/null 2>&1; then
    printf "   ok   %-15s %s\n" "mkfs.fat" "$(command -v mkfs.fat)"
else
    check_tool mkfs.fat uefi "brew install dosfstools / port install dosfstools"
fi
check_tool fastboot uefi "brew install android-platform-tools / port install android-tools"
check_tool adb uefi "brew install android-platform-tools / port install android-tools"
echo "   --   (note: AARCH64 CLANGPDB does not require x86 nasm or Linux mkfs.fat on macOS)"

echo
if [ "$MISSING_REQUIRED" -ne 0 ]; then
    echo "check-toolchain: FAIL ($MISSING_REQUIRED required tool(s) missing)"
    exit 1
fi
if [ "$STRICT" -eq 1 ] && [ "$MISSING_UEFI" -ne 0 ]; then
    echo "check-toolchain: FAIL (--strict: $MISSING_UEFI UEFI tool(s) missing)"
    exit 1
fi
if [ "$MISSING_UEFI" -ne 0 ]; then
    echo "check-toolchain: PASS (note: $MISSING_UEFI UEFI tool(s) missing; only needed for Step 4)"
else
    echo "check-toolchain: PASS"
fi
exit 0
