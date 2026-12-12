#!/bin/bash
#
# render-formula.sh -- fill in the Homebrew formula template for one release
#
# Usage:
#   packaging/homebrew/render-formula.sh <version> <source-tarball> [output]
#
#   <version>         release version without the leading v, e.g. 0.4.0
#   <source-tarball>  the GitHub source tarball of tag v<version>, downloaded from
#                     https://github.com/babyworm/svlens/archive/refs/tags/v<version>.tar.gz
#   [output]          rendered formula path (default: svlens.rb in the current directory)
#
# Replaces @SVLENS_VERSION@ and @SVLENS_SOURCE_SHA256@ in svlens.rb next to
# this script, drops its template notes, and prints the resulting sha256
# line. The script never downloads anything; the release workflow fetches
# the tarball for the tag.
#
set -euo pipefail

usage() {
    sed -n '5,12p' "$0" | sed 's/^# \{0,1\}//' >&2
}

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
    usage
    exit 2
fi

VERSION="$1"
TARBALL="$2"
OUTPUT="${3:-svlens.rb}"
TEMPLATE="$(cd "$(dirname "$0")" && pwd)/svlens.rb"

if [[ ! "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+([-.][0-9A-Za-z.]+)?$ ]]; then
    echo "render-formula.sh: error: version must look like 0.4.0 (got '$VERSION')" >&2
    exit 2
fi
if [ ! -f "$TARBALL" ] || [ ! -s "$TARBALL" ]; then
    echo "render-formula.sh: error: source tarball missing or empty: $TARBALL" >&2
    exit 1
fi

if command -v sha256sum >/dev/null 2>&1; then
    SHA256="$(sha256sum "$TARBALL" | cut -d' ' -f1)"
else
    SHA256="$(shasum -a 256 "$TARBALL" | cut -d' ' -f1)"
fi
if [[ ! "$SHA256" =~ ^[0-9a-f]{64}$ ]]; then
    echo "render-formula.sh: error: could not compute the SHA256 of $TARBALL" >&2
    exit 1
fi

mkdir -p "$(dirname "$OUTPUT")"
sed -e '/^# --- template notes/,/^# --- end template notes ---$/d' \
    -e "s/@SVLENS_VERSION@/${VERSION}/g" \
    -e "s/@SVLENS_SOURCE_SHA256@/${SHA256}/g" \
    "$TEMPLATE" > "$OUTPUT"
if grep -n '@SVLENS_[A-Z0-9_]*@' "$OUTPUT" >&2; then
    echo "render-formula.sh: error: unreplaced placeholder left in $OUTPUT" >&2
    exit 1
fi

echo "Rendered $OUTPUT for svlens v${VERSION}"
echo "  sha256 \"${SHA256}\""
