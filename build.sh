#!/usr/bin/env bash
# Cross-builds the FovControl plugin for Windows on Linux with clang-cl and the xwin toolchain.
# Works around include paths in the RED4ext SDK whose case differs from the files on disk.
# Usage: $0 [--clean|-c] [--help|-h]

set -euo pipefail

# ── Colors ────────────────────────────────────────────────────────────────────

nc='\033[0m'
red='\033[0;31m'
green='\033[0;32m'
white='\033[1;37m'
bold='\033[1m'

# ── Config ────────────────────────────────────────────────────────────────────

cd "$(dirname "$(readlink -f "$0")")"

build_dir='build'
build_type="${BUILD_TYPE:-Release}"
sdk_dir='deps/red4ext.sdk'
case_fix_dir="$build_dir/sdk-case-fix"
artifact='bin/red4ext/plugins/FovControl/FovControl.dll'

# ── Helpers ───────────────────────────────────────────────────────────────────

info() { echo -e "${bold}${white}[INFO]${nc} $*"; }
ok()   { echo -e "${green}[OK]${nc} $*"; }
fail() { echo -e "${red}[ERROR]${nc} $*" >&2; exit 1; }

# The SDK is written on Windows and includes e.g. <RED4ext/rtti/...> while the directory is RTTI.
# Instead of patching the submodule, every such include gets a symlink under its wrong spelling in
# a separate include directory that CMakeLists.txt adds to the SDK. Only runs when the SDK changed
# or links went missing, e.g. because a cleanup script deleted all symlinks below the game folder.
build_case_fix() {
    local commit marker inc real links count=0
    local -A by_lower=()
    commit=$(git -C "$sdk_dir" rev-parse HEAD)
    marker="$case_fix_dir/.sdk-commit"
    if [[ -f $marker ]]; then
        links=$(find "$case_fix_dir" -type l | wc -l)
        if [[ $(< "$marker") == "$commit $links" ]]; then
            return 0
        fi
    fi

    info "Scanning SDK ${bold}${commit:0:8}${nc} for case mismatches..."
    rm -rf -- "$case_fix_dir"
    mkdir -p "$case_fix_dir"

    while IFS= read -r real; do
        by_lower[${real,,}]=$real
    done < <(cd "$sdk_dir/include" && find . -type f | sed 's|^\./||')

    while IFS= read -r inc; do
        [[ -e $sdk_dir/include/$inc ]] && continue
        real=${by_lower[${inc,,}]:-}
        [[ -n $real ]] || continue
        mkdir -p "$case_fix_dir/$(dirname "$inc")"
        ln -sr "$sdk_dir/include/$real" "$case_fix_dir/$inc"
        ok "Mapped ${bold}$inc${nc} to ${bold}$real${nc}"
        count=$((count + 1))
    done < <(grep -rhoE '^\s*#\s*include\s*[<"][^>"]+[>"]' "$sdk_dir/include" "$sdk_dir/src" \
        | sed -E 's/.*[<"]([^>"]+)[>"]/\1/' | sort -u)

    echo "$commit $count" > "$marker"
    ok "Found ${bold}$count${nc} case mismatches."
}

usage() {
    echo -e "Usage: $(basename "$0") [OPTION]..."
    echo -e "Cross-builds the FovControl plugin for Windows with clang-cl and xwin.\n"
    echo -e "  ${bold}-c, --clean${nc}  remove the build directory before building"
    echo -e "  ${bold}-h, --help${nc}   display this help and exit"
    echo -e "\nSet ${bold}BUILD_TYPE${nc} to override the CMake build type (default: Release)."
}

# ── Args ──────────────────────────────────────────────────────────────────────

clean=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --clean|-c) clean=1 ;;
        --help|-h)
            usage
            exit 0
            ;;
        *) fail "Unknown option: $1 (see --help)" ;;
    esac
    shift
done

for cmd in cmake ninja git grep sed find; do
    command -v "$cmd" > /dev/null || fail "Missing dependency: ${bold}$cmd${nc}"
done

[[ -f $sdk_dir/CMakeLists.txt ]] || fail "RED4ext SDK is missing, run ${bold}git submodule update --init --recursive${nc} first."

# ── Build ─────────────────────────────────────────────────────────────────────

if (( clean )); then
    info "Removing ${bold}$build_dir${nc}..."
    rm -rf -- "$build_dir"
fi

build_case_fix

# Configure on every run so values taken at configure time, like the build stamp, stay current.
info "Configuring ${bold}$build_type${nc} build..."
cmake -B "$build_dir" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=xwin-toolchain.cmake \
    -DCMAKE_BUILD_TYPE="$build_type" > /dev/null

info "Building..."
cmake --build "$build_dir"

ok "Built ${bold}$artifact${nc} ($(du -h "$artifact" | cut -f1))"
