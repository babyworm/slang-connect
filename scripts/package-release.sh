#!/bin/bash
#
# package-release.sh -- stage and archive a built svlens for distribution
#
# Usage:
#   scripts/package-release.sh <build-dir> <artifact-name> [output-dir]
#
# <build-dir> and [output-dir] (default: dist) are taken as given when
# absolute and resolved against the current directory when relative; the
# output dir is created if missing. Produces <output-dir>/<artifact-name>/,
# <artifact-name>.tar.gz and, when `zip` is available, <artifact-name>.zip.
#
# Environment:
#   SVLENS_DOCS_REF  git ref the bundled docs link to for files the archive
#                    does not ship (default: v<project version>)
#
set -euo pipefail

usage() {
    echo "usage: $0 <build-dir> <artifact-name> [output-dir]" >&2
}

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
    usage
    exit 2
fi

BUILD_DIR="$1"
ARTIFACT_NAME="$2"
OUTPUT_DIR="${3:-dist}"

# The stage dir is removed before staging, so keep the name a plain file name.
case "$ARTIFACT_NAME" in
    ""|.|..|*/*|-*)
        echo "ERROR: artifact name must be a plain file name: '$ARTIFACT_NAME'" >&2
        usage
        exit 2 ;;
esac

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
if [ ! -d "$BUILD_DIR" ]; then
    echo "ERROR: build dir not found: $BUILD_DIR" >&2
    exit 1
fi
BUILD_DIR_ABS="$(cd "$BUILD_DIR" && pwd)"
mkdir -p "$OUTPUT_DIR"
OUTPUT_DIR_ABS="$(cd "$OUTPUT_DIR" && pwd)"
STAGE_DIR="$OUTPUT_DIR_ABS/$ARTIFACT_NAME"
ARCHIVE_TGZ="$OUTPUT_DIR_ABS/${ARTIFACT_NAME}.tar.gz"
ARCHIVE_ZIP="$OUTPUT_DIR_ABS/${ARTIFACT_NAME}.zip"

if [ ! -x "$BUILD_DIR_ABS/svlens" ]; then
    echo "ERROR: built svlens binary not found in $BUILD_DIR_ABS" >&2
    exit 1
fi

VERSION="$(sed -n -E 's/^project\(svlens VERSION ([0-9][0-9.]*).*/\1/p' "$ROOT_DIR/CMakeLists.txt")"
if [ -z "$VERSION" ]; then
    echo "ERROR: cannot read the project version from $ROOT_DIR/CMakeLists.txt" >&2
    exit 1
fi
DOCS_REF="${SVLENS_DOCS_REF:-v$VERSION}"
REPO_URL="https://github.com/babyworm/svlens"

rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR/docs/schema" "$STAGE_DIR/docs/releases" "$STAGE_DIR/docs/benchmarks" \
    "$STAGE_DIR/scripts"

cp "$BUILD_DIR_ABS/svlens" "$STAGE_DIR/"
cp "$ROOT_DIR/LICENSE" "$STAGE_DIR/"
# The repository README opens with source-build steps; tell archive users
# first how to run what they downloaded.
{
    cat <<EOF
> **svlens ${VERSION} prebuilt archive.** Run \`./svlens --help\` from this
> directory, or symlink \`svlens\` into a directory on your \`PATH\`; keep
> \`lib/\` next to the binary. See [\`docs/install.md\`](docs/install.md) for
> the platform requirements. Building from source (the Quick start below)
> needs the full repository: <${REPO_URL}>.
> \`scripts/report_convert.py\` (SARIF / PR summaries) runs with \`python3\`.

EOF
    cat "$ROOT_DIR/README.md"
} > "$STAGE_DIR/README.md"
for doc in install cli-help waiver-baselines report-integration user-rules; do
    cp "$ROOT_DIR/docs/$doc.md" "$STAGE_DIR/docs/"
done
cp "$ROOT_DIR/docs/schema/"*.md "$STAGE_DIR/docs/schema/"
cp "$ROOT_DIR/docs/releases/"*.md "$STAGE_DIR/docs/releases/"
cp "$ROOT_DIR/docs/benchmarks/"*.md "$STAGE_DIR/docs/benchmarks/"
cp "$ROOT_DIR/scripts/report_convert.py" "$STAGE_DIR/scripts/"

# Bundled docs must not link to files the archive does not ship.
cmake -DDOC_ROOT="$STAGE_DIR" -DSOURCE_ROOT="$ROOT_DIR" \
    -DBASE_URL="$REPO_URL/blob/$DOCS_REF" \
    -P "$ROOT_DIR/packaging/rewrite-doc-links.cmake"

# Ship the exact fmt/yaml-cpp runtimes used by the release build. Homebrew
# minor upgrades can add symbols without changing the dylib major name.
mkdir -p "$STAGE_DIR/lib"
if [ "$(uname -s)" = "Darwin" ]; then
    while IFS= read -r dependency; do
        name="$(basename "$dependency")"
        case "$name" in
            libfmt.*.dylib|libyaml-cpp.*.dylib)
                cp -L "$dependency" "$STAGE_DIR/lib/$name"
                cp "$(dirname "$(dirname "$dependency")")/LICENSE" "$STAGE_DIR/lib/$name.LICENSE"
                install_name_tool -change "$dependency" "@loader_path/lib/$name" "$STAGE_DIR/svlens"
                ;;
        esac
    done < <(otool -L "$BUILD_DIR_ABS/svlens" | sed -E '1d;s/^[[:space:]]*//;s/ \(compatibility version.*$//')
    codesign --force --sign - "$STAGE_DIR/svlens"
else
    while read -r name arrow dependency rest; do
        case "$name" in
            libfmt.so*|libyaml-cpp.so*)
                cp -L "$dependency" "$STAGE_DIR/lib/$name"
                case "$name" in
                    libfmt.so*) notice=/usr/share/doc/libfmt-dev/copyright ;;
                    libyaml-cpp.so*) notice=/usr/share/doc/libyaml-cpp-dev/copyright ;;
                esac
                cp "$notice" "$STAGE_DIR/lib/$name.LICENSE"
                ;;
        esac
    done < <(ldd "$BUILD_DIR_ABS/svlens")
    if ldd "$STAGE_DIR/svlens" | grep -E '(libfmt|libyaml-cpp)' | grep -Fv "$STAGE_DIR/lib/"; then
        echo 'ERROR: configure the Linux release build with -DCMAKE_BUILD_RPATH=$ORIGIN/lib' >&2
        exit 1
    fi
fi

rm -f "$ARCHIVE_TGZ" "$ARCHIVE_ZIP"
tar -C "$OUTPUT_DIR_ABS" -czf "$ARCHIVE_TGZ" "$ARTIFACT_NAME"

if command -v zip >/dev/null 2>&1; then
    (
        cd "$OUTPUT_DIR_ABS"
        zip -qr "$ARCHIVE_ZIP" "$ARTIFACT_NAME"
    )
fi

echo "Created release staging directory: $STAGE_DIR"
echo "Created release archive: $ARCHIVE_TGZ"
if [ -f "$ARCHIVE_ZIP" ]; then
    echo "Created release archive: $ARCHIVE_ZIP"
fi
