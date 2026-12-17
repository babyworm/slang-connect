#!/bin/bash
#
# Packaging regression checks for the build, install, and distribution paths.
# Each section names the usage-review finding IDs it locks.
#
# Usage: tests/test_packaging.sh <built-svlens-binary> <cmake-build-dir>
# Run from the repository root (ctest does). Needs make, cmake, python3, tar.
set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "usage: $0 <built-svlens-binary> <cmake-build-dir>" >&2
    exit 2
fi

BINARY="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
BUILD_DIR="$(cd "$2" && pwd)"
ROOT_DIR="$(pwd)"
unset SVLENS_DOCS_REF  # archive links must default to v<project version>
unset DESTDIR          # each cmake --install below picks its own staging form
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

FAILS=0
fail() {
    echo "FAIL: $*" >&2
    FAILS=$((FAILS + 1))
}

VERSION="$(sed -n -E 's/^project\(svlens VERSION ([0-9][0-9.]*).*/\1/p' CMakeLists.txt)"
[ -n "$VERSION" ] || { echo "FAIL: cannot read project version" >&2; exit 1; }
REPO_BLOB="https://github.com/babyworm/svlens/blob/"

# Every relative Markdown link under $1 must resolve inside $1; every link
# into the GitHub repo must name a file that exists in this checkout.
check_doc_links() {
    python3 -I - "$1" "$ROOT_DIR" "$REPO_BLOB" <<'PY'
import re
import sys
from pathlib import Path

root, repo, blob = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
bad = []
for md in sorted(root.rglob("*.md")):
    for target in re.findall(r"\]\(([^)\n]*)\)", md.read_text()):
        path = target.split("#", 1)[0].split(" ", 1)[0]
        if not path:
            continue
        if path.startswith(blob):
            repo_path = path[len(blob):].split("/", 1)[1]
            if not (repo / repo_path).exists():
                bad.append(f"{md.relative_to(root)}: {target} (not in the repository)")
        elif not re.match(r"^[A-Za-z][A-Za-z0-9+.-]*:", path) and not (md.parent / path).exists():
            bad.append(f"{md.relative_to(root)}: {target}")
for line in bad:
    print(f"broken link: {line}", file=sys.stderr)
sys.exit(1 if bad else 0)
PY
}

# --- inst-07: make build is the assert-enabled default build; make release is optimized
HELP_OUT="$(make -s help)"
if grep -E 'make build .*Release build' <<<"$HELP_OUT" >/dev/null; then
    fail "make help still calls make build a Release build"
fi
grep -q 'make release' <<<"$HELP_OUT" || fail "make help does not list make release"
BUILD_CMDS="$(make -n build)"
if grep -q 'CMAKE_BUILD_TYPE' <<<"$BUILD_CMDS"; then
    fail "make build must keep configuring without CMAKE_BUILD_TYPE: $BUILD_CMDS"
fi
RELEASE_CMDS="$(make -n release 2>&1)" || fail "make release target missing: $RELEASE_CMDS"
grep -q -- '-B build-release .*-DCMAKE_BUILD_TYPE=Release' <<<"$RELEASE_CMDS" \
    || fail "make release must configure build-release with CMAKE_BUILD_TYPE=Release: $RELEASE_CMDS"
if grep -E '^make build .*Release build' CLAUDE.md >/dev/null; then
    fail "CLAUDE.md still calls make build a Release build"
fi

# --- inst-18 / root-18: cmake --install sets an install RPATH and installs the user docs
PREFIX="$TMP/prefix"
cmake --install "$BUILD_DIR" --prefix "$PREFIX" >/dev/null
"$PREFIX/bin/svlens" --version >/dev/null || fail "installed svlens does not run"
for doc in LICENSE install.md cli-help.md waiver-baselines.md report-integration.md user-rules.md \
           schema/connect_report.md schema/cdc_report.md schema/metrics_report.md schema/svlens_summary.md; do
    [ -f "$PREFIX/share/doc/svlens/$doc" ] || fail "cmake --install did not install share/doc/svlens/$doc"
done
if [ -f "$PREFIX/share/svlens/report_convert.py" ]; then
    python3 -I "$PREFIX/share/svlens/report_convert.py" --help >/dev/null \
        || fail "installed report_convert.py does not run"
else
    fail "cmake --install did not install share/svlens/report_convert.py"
fi
check_doc_links "$PREFIX/share/doc/svlens" || fail "installed docs link to files that are not installed"
case "$(uname -s)" in
    Darwin)
        LOAD_CMDS="$(otool -l "$PREFIX/bin/svlens")"
        grep -qF '@loader_path/../lib' <<<"$LOAD_CMDS" \
            || fail "installed binary has no @loader_path/../lib LC_RPATH" ;;
    *)
        if command -v readelf >/dev/null 2>&1; then
            RPATHS="$(readelf -d "$PREFIX/bin/svlens" | grep -E 'R(UN)?PATH' || true)"
            grep -qF '$ORIGIN/../lib' <<<"$RPATHS" \
                || fail "installed binary has no \$ORIGIN/../lib RPATH: '$RPATHS'"
        else
            fail "readelf not found; cannot check the install RPATH"
        fi ;;
esac

# --- PKG-R1: relative --prefix / DESTDIR forms get the same rewritten docs
# file(INSTALL) takes a relative destination against the directory
# cmake --install runs in and prepends DESTDIR as a string. The link rewrite
# must find the docs there: it used to rewrite nothing for a relative root
# and failed the install for DESTDIR plus a relative --prefix.
REL_CASE=0
rel_install() {  # <label> <DESTDIR, may be empty> <prefix>; runs from a fresh directory
    local label="$1" destdir="$2" prefix="$3" cwd root docdir
    REL_CASE=$((REL_CASE + 1))
    cwd="$TMP/relcase$REL_CASE"
    mkdir -p "$cwd"
    if ! (cd "$cwd" && DESTDIR="$destdir" cmake --install "$BUILD_DIR" --prefix "$prefix" \
            >"$cwd.log" 2>&1); then
        cat "$cwd.log" >&2
        fail "cmake --install with $label failed"
        return 0
    fi
    root="$cwd"
    case "$destdir" in /*) root="$destdir" ;; esac
    docdir="$(find "$root" -type d -path '*/share/doc/svlens')"
    if [ -z "$docdir" ] || [ "$(printf '%s\n' "$docdir" | wc -l)" -ne 1 ]; then
        fail "cmake --install with $label: want one share/doc/svlens under $root, got '$docdir'"
        return 0
    fi
    check_doc_links "$docdir" || fail "cmake --install with $label left links to files that are not installed"
}
rel_install "a relative DESTDIR" stage /usr/local
rel_install "a relative --prefix" "" rel/pfx
rel_install "a relative DESTDIR and --prefix" stage rel/pfx
rel_install "an absolute DESTDIR and a relative --prefix" "$TMP/abs-destdir" rel/pfx

# The script itself resolves a relative DOC_ROOT against the current
# directory, and refuses a DOC_ROOT without Markdown instead of exiting 0.
REWRITE_CWD="$TMP/rewrite-direct"
mkdir -p "$REWRITE_CWD/docs" "$REWRITE_CWD/empty"
cp docs/install.md "$REWRITE_CWD/docs/"
rewrite_links() {  # <DOC_ROOT relative to $REWRITE_CWD>
    (cd "$REWRITE_CWD" && cmake -DDOC_ROOT="$1" -DREPO_PREFIX=docs -DSOURCE_ROOT="$ROOT_DIR" \
        -DBASE_URL="${REPO_BLOB}v${VERSION}" -P "$ROOT_DIR/packaging/rewrite-doc-links.cmake" \
        >/dev/null 2>&1)
}
rewrite_links docs || fail "rewrite-doc-links.cmake failed for a relative DOC_ROOT"
check_doc_links "$REWRITE_CWD/docs" || fail "rewrite-doc-links.cmake rewrote nothing for a relative DOC_ROOT"
if rewrite_links empty; then
    fail "rewrite-doc-links.cmake exited 0 for a DOC_ROOT with no .md files"
fi

# --- inst-11 / rs-15 / inst-12: package-release.sh output dir, contents, links
# A stub binary keeps this independent of how the test build links fmt /
# yaml-cpp; release.yml checks runtime relocation of the real binary.
STUB_BUILD="$TMP/stub-build"
mkdir -p "$STUB_BUILD" "$TMP/cwd"
printf '#!/bin/sh\necho "svlens stub"\n' > "$STUB_BUILD/svlens"
chmod +x "$STUB_BUILD/svlens"

# Runs package-release.sh from $TMP/cwd; ldd's "not a dynamic executable"
# for the stub is expected, so stderr is only shown on failure.
package() {
    if ! (cd "$TMP/cwd" && "$ROOT_DIR/scripts/package-release.sh" "$@" >/dev/null 2>"$TMP/package.err"); then
        cat "$TMP/package.err" >&2
        return 1
    fi
}
ABS_OUT="$TMP/abs-out"
package "$STUB_BUILD" svlens-pkgtest "$ABS_OUT" || fail "package-release.sh with an absolute output dir"
[ -f "$ABS_OUT/svlens-pkgtest.tar.gz" ] || fail "absolute output dir ignored: no $ABS_OUT/svlens-pkgtest.tar.gz"
package ../stub-build svlens-rel rel-out || fail "package-release.sh with a relative output dir"
[ -f "$TMP/cwd/rel-out/svlens-rel.tar.gz" ] || fail "relative output dir not resolved against the current directory"
if package "$STUB_BUILD" ../escape rel-out 2>/dev/null; then
    fail "package-release.sh accepted an artifact name with a path separator"
fi

if [ -f "$ABS_OUT/svlens-pkgtest.tar.gz" ]; then
    EXTRACT="$TMP/extract"
    mkdir -p "$EXTRACT"
    tar -xzf "$ABS_OUT/svlens-pkgtest.tar.gz" -C "$EXTRACT"
    PKG="$EXTRACT/svlens-pkgtest"
    for f in svlens LICENSE README.md docs/install.md docs/cli-help.md docs/waiver-baselines.md \
             docs/report-integration.md docs/user-rules.md docs/schema/connect_report.md \
             scripts/report_convert.py; do
        [ -e "$PKG/$f" ] || fail "release archive is missing $f"
    done
    head -n 3 "$PKG/README.md" | grep -q 'prebuilt archive' \
        || fail "archive README does not start with the prebuilt-archive note"
    check_doc_links "$PKG" || fail "archive docs link to files the archive does not ship"
    grep -qF "${REPO_BLOB}v${VERSION}/CONTRIBUTING.md" "$PKG/README.md" \
        || fail "archive README does not link CONTRIBUTING.md to the v${VERSION} tag"
fi

# --- inst-14: setup-deps.sh option values and existing-slang version check
SETUP="$ROOT_DIR/scripts/setup-deps.sh"
# None of these cases may download or build slang; a git stub makes a
# regression that reaches `git clone` fail fast instead of fetching.
mkdir -p "$TMP/nogit"
printf '#!/bin/sh\necho "git disabled by test_packaging.sh" >&2\nexit 97\n' > "$TMP/nogit/git"
chmod +x "$TMP/nogit/git"
run_setup() {
    set +e
    PATH="$TMP/nogit:$PATH" "$SETUP" "$@" >"$TMP/setup.out" 2>"$TMP/setup.err"
    SETUP_RC=$?
    set -e
}
run_setup --prefix
[ "$SETUP_RC" -eq 2 ] || fail "setup-deps.sh --prefix (no value) exit $SETUP_RC, want 2"
grep -q -- '--prefix requires a value' "$TMP/setup.err" || fail "setup-deps.sh --prefix (no value) message: $(cat "$TMP/setup.err")"
[ ! -s "$TMP/setup.out" ] || fail "setup-deps.sh usage error wrote to stdout"
run_setup --prefix --offline
[ "$SETUP_RC" -eq 2 ] || fail "setup-deps.sh --prefix --offline exit $SETUP_RC, want 2"
run_setup --bogus
[ "$SETUP_RC" -eq 2 ] || fail "setup-deps.sh --bogus exit $SETUP_RC, want 2"
grep -q 'unknown option: --bogus' "$TMP/setup.err" || fail "setup-deps.sh --bogus message: $(cat "$TMP/setup.err")"
grep -q 'Usage:' "$TMP/setup.err" || fail "setup-deps.sh --bogus prints no usage on stderr"

FAKE="$TMP/fake-prefix"
mkdir -p "$FAKE/lib/cmake/slang"
: > "$FAKE/lib/cmake/slang/slangConfig.cmake"
echo 'set(PACKAGE_VERSION "9.1.0")' > "$FAKE/lib/cmake/slang/slangConfigVersion.cmake"
run_setup --prefix "$FAKE" --offline
[ "$SETUP_RC" -eq 1 ] || fail "setup-deps.sh accepted slang 9.1.0 for v10.0 (exit $SETUP_RC)"
grep -q '9.1.0' "$TMP/setup.err" || fail "setup-deps.sh version mismatch message: $(cat "$TMP/setup.err")"
echo 'set(PACKAGE_VERSION "10.0.0")' > "$FAKE/lib/cmake/slang/slangConfigVersion.cmake"
run_setup --prefix "$FAKE" --offline
[ "$SETUP_RC" -eq 0 ] || fail "setup-deps.sh rejected slang 10.0.0 for v10.0 (exit $SETUP_RC): $(cat "$TMP/setup.err")"
run_setup --prefix "$FAKE" --offline --slang-tag v10.1
[ "$SETUP_RC" -eq 1 ] || fail "setup-deps.sh accepted slang 10.0.0 for --slang-tag v10.1 (exit $SETUP_RC)"

# --- inst-05 / inst-06: Homebrew formula template, rendering, and its test block
FORMULA="$ROOT_DIR/packaging/homebrew/svlens.rb"
if grep -qE 'sha256 "0{64}"' "$FORMULA"; then
    fail "formula template still carries an all-zero sha256"
fi
grep -q 'refs/tags/v@SVLENS_VERSION@.tar.gz' "$FORMULA" || fail "formula url does not use the @SVLENS_VERSION@ tag placeholder"
printf 'not really a tarball\n' > "$TMP/source.tar.gz"
"$ROOT_DIR/packaging/homebrew/render-formula.sh" "$VERSION" "$TMP/source.tar.gz" "$TMP/svlens.rb" >/dev/null
WANT_SHA="$(python3 -I -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$TMP/source.tar.gz")"
grep -qF "sha256 \"$WANT_SHA\"" "$TMP/svlens.rb" || fail "rendered formula sha256 is not the tarball's"
grep -qF "refs/tags/v$VERSION.tar.gz" "$TMP/svlens.rb" || fail "rendered formula url is not v$VERSION"
if grep -qE '@SVLENS_|template notes' "$TMP/svlens.rb"; then
    fail "rendered formula still has template placeholders or notes"
fi

# Run the formula's `test do` commands against the built CLI.
mkdir -p "$TMP/brewtest"
python3 -I - "$FORMULA" "$TMP/brewtest" <<'PY' || fail "formula test block parse"
import re
import sys
import textwrap
from pathlib import Path

text = Path(sys.argv[1]).read_text()
out = Path(sys.argv[2])
block = text[text.index("  test do"):]
sv = re.search(r'\(testpath/"top\.sv"\)\.write <<~SV\n(.*?\n)\s*SV\n', block, re.S).group(1)
(out / "top.sv").write_text(textwrap.dedent(sv))
assert 'assert_match "svlens #{version}", shell_output("#{bin}/svlens --version")' in block
# PKG-R2: a --HEAD keg's version is HEAD-<sha>, which the binary never
# prints, so the exact-version assertion needs a HEAD branch of its own.
guard = re.search(
    r'if version\.to_s\.start_with\?\("HEAD"\)\n'
    r'\s*assert_match\(/(.+)/, shell_output\("#\{bin\}/svlens --version"\)\)\n'
    r'\s*else\n'
    r'\s*assert_match "svlens #\{version\}", shell_output\("#\{bin\}/svlens --version"\)\n'
    r'\s*end\n', block)
(out / "head_regex").write_text(guard.group(1) if guard else "")
args =re.search(r'system bin/"svlens", (.*)\n', block).group(1)
(out / "args").write_text("\n".join(re.findall(r'"([^"]*)"', args)) + "\n")
m = re.search(r'assert_match "((?:[^"\\]|\\.)*)", \(testpath/"([^"]+)"\)\.read', block)
(out / "expect").write_text(m.group(1).replace('\\"', '"'))
(out / "report").write_text(m.group(2))
doc = re.search(r'assert_path_exists doc/"([^"]+)"', block).group(1)
(out / "doc").write_text(doc)
PY
if [ -f "$TMP/brewtest/args" ]; then
    [ "$("$BINARY" --version)" = "svlens $VERSION" ] || fail "svlens --version is not 'svlens $VERSION' as the formula expects"
    HEAD_RE="$(cat "$TMP/brewtest/head_regex")"
    if [ -z "$HEAD_RE" ]; then
        fail "formula test block: the 'svlens #{version}' assertion has no branch for --HEAD kegs (HEAD-<sha>)"
    elif ! "$BINARY" --version | python3 -I -c \
            'import re, sys; sys.exit(0 if re.search(sys.argv[1], sys.stdin.read(), re.M) else 1)' "$HEAD_RE"; then
        fail "formula --HEAD assertion /$HEAD_RE/ does not match svlens --version"
    fi
    BREW_ARGS=()
    while IFS= read -r arg; do BREW_ARGS+=("$arg"); done < "$TMP/brewtest/args"
    if ! (cd "$TMP/brewtest" && "$BINARY" "${BREW_ARGS[@]}" >/dev/null 2>&1); then
        fail "formula test command failed: svlens ${BREW_ARGS[*]}"
    fi
    REPORT="$TMP/brewtest/$(cat "$TMP/brewtest/report")"
    [ -f "$REPORT" ] || fail "formula test expects $REPORT, which svlens did not write"
    [ -f "$REPORT" ] && { grep -qF "$(cat "$TMP/brewtest/expect")" "$REPORT" \
        || fail "formula test expects '$(cat "$TMP/brewtest/expect")' in $REPORT"; }
    [ -f "$PREFIX/share/doc/svlens/$(cat "$TMP/brewtest/doc")" ] \
        || fail "formula test expects doc/$(cat "$TMP/brewtest/doc") after cmake --install"
fi

# --- inst-10 / inst-15: Docker image claims match the workflow; bind-mount ownership
DOCKER_PLATFORMS="$(sed -n -E 's/^ *platforms: *//p' .github/workflows/docker.yml)"
[ "$DOCKER_PLATFORMS" = "linux/amd64" ] \
    || fail "docker.yml must publish exactly linux/amd64 (as the Dockerfile header says), got '$DOCKER_PLATFORMS'"
grep -q 'a linux/amd64 image only' Dockerfile \
    || fail "Dockerfile header does not state the published architecture"
grep -q -- '--user "$(id -u):$(id -g)"' Dockerfile \
    || fail "Dockerfile run example does not pass --user to keep reports user-owned"
grep -q '/usr/local/share/doc/svlens' Dockerfile || fail "Docker runtime image does not ship the user docs"

# --- inst-13: CONTRIBUTING.md names real paths, every fuzz harness, no stale test count
python3 -I - CONTRIBUTING.md <<'PY' || fail "CONTRIBUTING.md is out of date with the tree"
import re
import sys
from pathlib import Path

text = Path(sys.argv[1]).read_text()
bad = []
for path in sorted(set(re.findall(r"`((?:tests|fuzz|docs|scripts|src|include)/[^`\s]*)`", text))):
    if not any(c in path for c in "<*") and not Path(path).exists():
        bad.append(f"missing path {path}")
for harness in sorted(p.stem for p in Path("fuzz").glob("fuzz_*.cpp")):
    if f"`{harness}`" not in text:
        bad.append(f"fuzz harness {harness} not listed")
if re.search(r"\d+\+ tests", text):
    bad.append("hard-coded test count")
for line in bad:
    print(f"CONTRIBUTING.md: {line}", file=sys.stderr)
sys.exit(1 if bad else 0)
PY

# --- inst-14: CMake requires slang 10.0 or newer and names an older one it found
# Fake slang installs are the only ones CMake may search, in the order given.
# Their version files accept only their own major, like slang's SameMajorVersion
# file. 9.1.0 must stop configure at the version check, naming what it found;
# 10.1.0 and 11.0.0 must get past it (configure then fails later: the fake has
# no targets), and so must a newer slang behind 9.1.0 on the search path. With
# several, the first one that is 10.0 or newer is used.
cache_value() { sed -n "s/^$1:[A-Z]*=//p" "$BUILD_DIR/CMakeCache.txt"; }
configure_with_slang() {
    local version fake prefix="" name
    name="$(IFS=-; echo "$*")"
    for version in "$@"; do
        fake="$TMP/slang-$version/lib/cmake/slang"
        mkdir -p "$fake"
        echo 'set(slang_FOUND TRUE)' >"$fake/slangConfig.cmake"
        printf '%s\n' "set(PACKAGE_VERSION \"$version\")" \
            "if(NOT PACKAGE_FIND_VERSION OR PACKAGE_FIND_VERSION_MAJOR STREQUAL \"${version%%.*}\")" \
            "    set(PACKAGE_VERSION_COMPATIBLE TRUE)" "endif()" >"$fake/slangConfigVersion.cmake"
        prefix="${prefix:+$prefix;}$TMP/slang-$version"
    done
    cmake -S "$ROOT_DIR" -B "$TMP/slang-$name-build" -G "$(cache_value CMAKE_GENERATOR)" \
        -DCMAKE_MAKE_PROGRAM="$(cache_value CMAKE_MAKE_PROGRAM)" \
        -DCMAKE_CXX_COMPILER="$(cache_value CMAKE_CXX_COMPILER)" \
        -DCMAKE_PREFIX_PATH="$prefix" \
        -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF \
        -DCMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF -DCMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH=OFF \
        -DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=OFF -DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF \
        >"$TMP/slang-$name.log" 2>&1 && fail "CMake configured against a fake slang $* with no targets"
    tr -s ' \n' ' ' <"$TMP/slang-$name.log"
}
SLANG_MESSAGE="$(configure_with_slang 9.1.0)"
grep -qF "slang 10.0 or newer not found (found slang 9.1.0 at $TMP/slang-9.1.0/lib/cmake/slang/slangConfig.cmake)" \
    <<<"$SLANG_MESSAGE" || fail "CMake did not name the slang 9.1.0 it rejected: $SLANG_MESSAGE"
grep -qF "setup-deps.sh --prefix" <<<"$SLANG_MESSAGE" || fail "CMake slang message lost the setup-deps.sh hint"
for versions in 10.1.0 11.0.0 "9.1.0 10.1.0" "9.1.0 11.0.0" "9.1.0 11.0.0 10.1.0"; do
    # shellcheck disable=SC2086 # one or more versions, in search-path order
    SLANG_MESSAGE="$(configure_with_slang $versions)"
    if grep -qF -e "or newer not found" -e "found slang" <<<"$SLANG_MESSAGE"; then
        fail "CMake rejected slang $versions: $SLANG_MESSAGE"
    fi
done
SLANG_CHOSEN="$(sed -n 's/^slang_DIR:[A-Z]*=//p' "$TMP/slang-9.1.0-11.0.0-10.1.0-build/CMakeCache.txt")"
[ "$SLANG_CHOSEN" = "$TMP/slang-11.0.0/lib/cmake/slang" ] \
    || fail "CMake did not take the first slang 10.0 or newer on the search path: $SLANG_CHOSEN"

if [ "$FAILS" -ne 0 ]; then
    echo "test_packaging: $FAILS check(s) failed" >&2
    exit 1
fi
echo "PASS: packaging"
