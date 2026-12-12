#!/bin/bash
#
# setup-deps.sh — Install external dependencies for svlens
#
# Usage:
#   ./scripts/setup-deps.sh [--prefix <install_dir>] [--slang-tag <version>] [--offline] [--no-mimalloc] [--with-tools]
#
# Defaults:
#   --prefix     $HOME/.local
#   --slang-tag  v10.0  (default pinned version)
#   --offline    Do not download slang; validate existing install and print offline build guidance
#   --no-mimalloc  Build / require slang without mimalloc (for ASan); use a dedicated prefix
#   --with-tools  Build / require the slang CLI for source-derived benchmark checks
#
set -euo pipefail

PREFIX="${HOME}/.local"
SLANG_TAG="v10.0"
OFFLINE=0
NO_MIMALLOC=0
WITH_TOOLS=0
JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"

usage() {
    sed -n '3,13p' "$0"
}

# Usage errors go to stderr with the usage text and exit 2.
usage_error() {
    echo "setup-deps.sh: error: $1" >&2
    usage >&2
    exit 2
}

# Option values must be present and must not look like another option.
require_value() {
    if [[ $# -lt 2 || -z "$2" || "$2" == -* ]]; then
        usage_error "$1 requires a value"
    fi
}

# --- Parse arguments ---
while [[ $# -gt 0 ]]; do
    case "$1" in
        --prefix)  require_value "$@"; PREFIX="$2"; shift 2 ;;
        --slang-tag) require_value "$@"; SLANG_TAG="$2"; shift 2 ;;
        --offline) OFFLINE=1; shift ;;
        --no-mimalloc) NO_MIMALLOC=1; shift ;;
        --with-tools) WITH_TOOLS=1; shift ;;
        -h|--help)
            usage
            exit 0 ;;
        *) usage_error "unknown option: $1" ;;
    esac
done

# Release tags look like v10.0; the installed slangConfigVersion.cmake says
# 10.0.0. Other refs (branches) cannot be compared with an existing install.
SLANG_WANT_VERSION=""
if [[ "$SLANG_TAG" =~ ^v?([0-9]+(\.[0-9]+)*)$ ]]; then
    SLANG_WANT_VERSION="${BASH_REMATCH[1]}"
fi

echo "=== svlens dependency setup ==="
echo "  Install prefix : $PREFIX"
echo "  slang version  : $SLANG_TAG"
echo "  Offline mode   : $OFFLINE"
echo "  No mimalloc    : $NO_MIMALLOC"
echo "  With tools     : $WITH_TOOLS"
echo "  Parallel jobs  : $JOBS"
echo ""

print_ready_to_build() {
    echo "=== Ready to build ==="
    echo "  Online / fallback-fetch build:"
    echo "    cmake -B build -DCMAKE_PREFIX_PATH=\"${PREFIX}\""
    echo "    cmake --build build -j${JOBS}"
    echo ""
    echo "  Offline / preinstalled dependency build:"
    echo "    cmake -B build-offline -DCMAKE_PREFIX_PATH=\"${PREFIX}\" -DSVLENS_FETCH_DEPS=OFF"
    echo "    cmake --build build-offline -j${JOBS}"
}

# --- 1. Check prerequisites ---
check_cmd() {
    if ! command -v "$1" &>/dev/null; then
        echo "ERROR: '$1' not found. Please install it first."
        exit 1
    fi
}

check_cmd cmake
if command -v g++ &>/dev/null; then
    :
elif command -v clang++ &>/dev/null; then
    :
else
    echo "ERROR: neither 'g++' nor 'clang++' was found. Please install a C++20 compiler first."
    exit 1
fi
# Check C++20 support
CXX="${CXX:-$(command -v g++ || command -v clang++)}"
CXX_VER=$("$CXX" -dumpversion 2>/dev/null || echo "0")
echo "  C++ compiler   : $CXX (version $CXX_VER)"

# Check CMake version
CMAKE_VER=$(cmake --version | head -1 | grep -oE '[0-9]+\.[0-9]+')
echo "  CMake version  : $CMAKE_VER"
echo ""

# --- 2. Check if slang is already installed ---
# True when installed version $1 (e.g. 10.0.0) matches requested $2 (e.g.
# 10.0): every component given in $2 must match, missing ones in $1 count as 0.
slang_version_matches() {
    local -a have want
    local i
    IFS=. read -r -a have <<<"$1"
    IFS=. read -r -a want <<<"$2"
    for i in "${!want[@]}"; do
        if [ "$((10#${have[$i]:-0}))" -ne "$((10#${want[$i]}))" ]; then
            return 1
        fi
    done
}

SLANG_CMAKE="${PREFIX}/lib/cmake/slang/slangConfig.cmake"
if [ -f "$SLANG_CMAKE" ]; then
    SLANG_VERSION_FILE="${PREFIX}/lib/cmake/slang/slangConfigVersion.cmake"
    SLANG_HAVE_VERSION=""
    if [ -f "$SLANG_VERSION_FILE" ]; then
        SLANG_HAVE_VERSION="$(sed -n -E 's/^ *set\(PACKAGE_VERSION "([0-9][0-9.]*)"\).*/\1/p' "$SLANG_VERSION_FILE" | head -n 1)"
    fi
    if [ -z "$SLANG_HAVE_VERSION" ]; then
        echo "ERROR: cannot determine the version of the existing slang at ${PREFIX}" >&2
        echo "       (no PACKAGE_VERSION in ${SLANG_VERSION_FILE})." >&2
        echo "Use a fresh --prefix, or reinstall slang ${SLANG_TAG} there." >&2
        exit 1
    fi
    if [ -z "$SLANG_WANT_VERSION" ]; then
        echo "ERROR: existing slang ${SLANG_HAVE_VERSION} at ${PREFIX} cannot be checked against" >&2
        echo "       --slang-tag ${SLANG_TAG} (not a version tag such as v10.0)." >&2
        echo "Use a fresh --prefix to build ${SLANG_TAG}; the existing install was not modified." >&2
        exit 1
    fi
    if ! slang_version_matches "$SLANG_HAVE_VERSION" "$SLANG_WANT_VERSION"; then
        echo "ERROR: existing slang at ${PREFIX} is version ${SLANG_HAVE_VERSION}, but ${SLANG_TAG} was requested." >&2
        echo "The existing install was not modified. Use a fresh --prefix for ${SLANG_TAG}." >&2
        if [ "$((10#${SLANG_HAVE_VERSION%%.*}))" -ge 10 ]; then
            echo "To keep the installed slang instead, pass --slang-tag v${SLANG_HAVE_VERSION}." >&2
        else
            echo "svlens needs slang v10 or newer." >&2
        fi
        exit 1
    fi
    if [ "$NO_MIMALLOC" -eq 1 ]; then
        SLANG_TARGETS="${PREFIX}/lib/cmake/slang/slangTargets.cmake"
        if [ ! -f "$SLANG_TARGETS" ] || grep -q 'SLANG_USE_MIMALLOC' "$SLANG_TARGETS"; then
            echo "ERROR: existing slang at ${PREFIX} cannot be verified as mimalloc-free."
            echo "Use a fresh dedicated --prefix for --no-mimalloc; the existing install was not modified."
            exit 1
        fi
    fi
    if [ "$WITH_TOOLS" -eq 1 ] && [ ! -x "${PREFIX}/bin/slang" ]; then
        echo "ERROR: existing slang at ${PREFIX} has no slang CLI."
        echo "Use a fresh dedicated --prefix with --with-tools."
        exit 1
    fi
    echo "[OK] slang ${SLANG_HAVE_VERSION} already installed at ${PREFIX}"
    echo "     Config: ${SLANG_CMAKE}"
    echo ""
    echo "To build another allocator configuration, use a separate prefix."
    echo ""
    print_ready_to_build
    exit 0
fi

if [ "$OFFLINE" -eq 1 ]; then
    echo "ERROR: slang is not installed at ${PREFIX}."
    echo "Offline mode cannot download missing dependencies."
    echo ""
    echo "Either:"
    echo "  1) preinstall slang into ${PREFIX}, or"
    echo "  2) rerun without --offline to bootstrap slang,"
    echo "  3) see docs/install.md for preinstalled dependency guidance."
    exit 1
fi

# --- 3. Build and install slang ---
echo "[INSTALLING] slang ${SLANG_TAG} ..."
check_cmd git
WORK_DIR=$(mktemp -d)
trap 'rm -rf "$WORK_DIR"' EXIT

cd "$WORK_DIR"
git clone --depth 1 --branch "$SLANG_TAG" https://github.com/MikePopoloski/slang.git
cd slang

SLANG_MIMALLOC=ON
if [ "$NO_MIMALLOC" -eq 1 ]; then
    SLANG_MIMALLOC=OFF
fi
SLANG_TOOLS=OFF
if [ "$WITH_TOOLS" -eq 1 ]; then
    SLANG_TOOLS=ON
fi
SLANG_BUILD_CXX_FLAGS="${CXXFLAGS:-}"
if [ "$(uname -s)" = "Darwin" ]; then
    # slang v10 uses fmt::format through an indirect include. Xcode 26.6
    # with system fmt 12.1 no longer exposes it without fmt/format.h.
    # Include the system directory even for CMake's compiler try-compile.
    for fmt_include in /opt/homebrew/include /usr/local/include; do
        if [ -f "$fmt_include/fmt/format.h" ]; then
            SLANG_BUILD_CXX_FLAGS="${SLANG_BUILD_CXX_FLAGS} -I${fmt_include} -include fmt/format.h"
            break
        fi
    done
fi

cmake -B build \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS="$SLANG_BUILD_CXX_FLAGS" \
    -DSLANG_INCLUDE_TESTS=OFF \
    -DSLANG_INCLUDE_TOOLS="$SLANG_TOOLS" \
    -DSLANG_USE_MIMALLOC="$SLANG_MIMALLOC"

cmake --build build -j"$JOBS"
cmake --install build

if [ "$WITH_TOOLS" -eq 1 ] && [ ! -x "${PREFIX}/bin/slang" ]; then
    echo "ERROR: slang CLI was not installed to ${PREFIX}/bin/slang."
    exit 1
fi

echo ""
echo "[OK] slang ${SLANG_TAG} installed to ${PREFIX}"
echo ""
print_ready_to_build
