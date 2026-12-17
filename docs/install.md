# svlens installation guide

`svlens` supports the following installation paths:

1. **Source build with dependency fetching**
2. **Offline / preinstalled dependency build**
3. **Installed binary from a local build prefix**
4. **Prebuilt release archive** (Linux x86_64, macOS arm64)
5. **Docker image** from GHCR
6. **Homebrew formula** (local tap; public tap pending)
7. **Python API** (CLI-backed package)
8. **VS Code extension** (on-demand diagnostics)

`svlens` remains a **pre-signoff structural analysis** tool; the goal of these flows is
reproducible installation and predictable first-run behavior, not universal packaging parity.

---

## 1. Prerequisites

Required for all source-based flows:

- C++20 compiler
- CMake 3.20+
- [`slang`](https://github.com/MikePopoloski/slang) v10+ (10.0 or newer;
  `scripts/setup-deps.sh` installs `v10.0`); CMake rejects older versions

Additional dependencies:

- `yaml-cpp`
- `Catch2` (only when `BUILD_TESTING=ON`)
- `fmt` (usually supplied by `slang`; otherwise install system `fmt`)

---

## 2. Quick source build

Bootstrap `slang` into your prefix:

```bash
./scripts/setup-deps.sh --prefix "$HOME/.local"
```

Then configure and build `svlens`:

```bash
cmake -B build -DCMAKE_PREFIX_PATH="$HOME/.local"
cmake --build build -j"$(nproc 2>/dev/null || sysctl -n hw.ncpu)"
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$HOME/.local"
```

This configures without `CMAKE_BUILD_TYPE`: an unoptimized build with asserts
enabled (what CI and the benchmarks use). For analysing real designs build an
optimized binary with `make release` (`./build-release`), or add
`-DCMAKE_BUILD_TYPE=Release`. `make install-release PREFIX=$HOME/.local`
installs the optimized binary.

This path allows CMake to fetch missing `yaml-cpp` / `Catch2` if they are not already
available.

---

## 3. Offline / preinstalled dependency build

Use this flow when:

- your environment is offline or restricted,
- you want reproducible builds without `FetchContent`, or
- you preinstall dependencies through your package manager or dependency prefix.

First validate the prefix has `slang`:

```bash
./scripts/setup-deps.sh --prefix "$HOME/.local" --offline
```

Then configure with dependency fetching disabled:

```bash
cmake -B build-offline \
  -DCMAKE_PREFIX_PATH="$HOME/.local" \
  -DSVLENS_FETCH_DEPS=OFF
cmake --build build-offline -j"$(nproc 2>/dev/null || sysctl -n hw.ncpu)"
ctest --test-dir build-offline --output-on-failure
cmake --install build-offline --prefix "$HOME/.local"
```

This configures without `CMAKE_BUILD_TYPE`: an unoptimized build with asserts
enabled (what CI and the benchmarks use). For analysing real designs build an
optimized binary with `make release` (`./build-release`), or add
`-DCMAKE_BUILD_TYPE=Release`. `make install-release PREFIX=$HOME/.local`
installs the optimized binary.

When `SVLENS_FETCH_DEPS=OFF` is set, `svlens` will not download `yaml-cpp` / `Catch2`
during configure. Missing dependencies are reported as actionable configuration errors.

---

## Optional OpenTitan benchmark CLI

The source-derived benchmark checks invoke the `slang` executable; the
default library-only dependency install does not build it. Use a separate
prefix with `--with-tools` (an existing library-only prefix is rejected):

```bash
SVLENS_BENCH_PREFIX="$HOME/.local-svlens-bench"
./scripts/setup-deps.sh --prefix "$SVLENS_BENCH_PREFIX" --with-tools
SVLENS_SLANG="$SVLENS_BENCH_PREFIX/bin/slang" \
  make bench CMAKE_PREFIX_PATH="$SVLENS_BENCH_PREFIX"
```

---

## AddressSanitizer validation

Use a separate slang v10 prefix with mimalloc disabled. The normal installed
slang can remain untouched; `setup-deps.sh` refuses `--no-mimalloc` if an
existing prefix exports `SLANG_USE_MIMALLOC`.

```bash
SVLENS_ASAN_PREFIX="$(mktemp -d)"
./scripts/setup-deps.sh --prefix "$SVLENS_ASAN_PREFIX" --no-mimalloc
cmake -B build-asan-nomimalloc \
  -DCMAKE_PREFIX_PATH="$SVLENS_ASAN_PREFIX" \
  -Dslang_DIR="$SVLENS_ASAN_PREFIX/lib/cmake/slang" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address"
cmake --build build-asan-nomimalloc -j"$(nproc 2>/dev/null || sysctl -n hw.ncpu)"
ctest --test-dir build-asan-nomimalloc --output-on-failure
```

Keep the prefix until testing is finished; use a persistent location if the
build directory will be reused across sessions. CMake caches `slang_DIR`, so
set it explicitly when changing prefixes. An ASan-instrumented svlens linked
against the default mimalloc-enabled prebuilt slang may crash inside mimalloc
before it can provide a meaningful memory-safety result; CMake rejects that
combination. The CI ASan job uses the separate no-mimalloc prefix.

---

## 4. Installed binary smoke check

After installation:

```bash
"$HOME/.local/bin/svlens" --help
"$HOME/.local/bin/svlens" conn --help
"$HOME/.local/bin/svlens" cdc --help
```

Expected outcomes:

- the installed binary exists at `<prefix>/bin/svlens`
- root help lists `conn`, `cdc`, `metrics`, `all`, and `help`, and ends with
  a `Docs:` pointer to `<prefix>/share/doc/svlens/`
- subcommand help remains available after install

`cmake --install` also installs the user docs to `<prefix>/share/doc/svlens/`
(`install.md`, `cli-help.md`, `waiver-baselines.md`, `report-integration.md`,
`user-rules.md`, `schema/*.md`, `LICENSE`) and the SARIF / PR-summary
converter to `<prefix>/share/svlens/report_convert.py` (run it with
`python3 <prefix>/share/svlens/report_convert.py ...`). Links in the
installed docs to files that are not installed point at GitHub for
`v<version>`; this holds for a relative `--prefix` and `DESTDIR` too.

The installed binary carries the RPATH `$ORIGIN/../lib` (macOS
`@loader_path/../lib`) plus any non-system directory it was linked against,
so a shared yaml-cpp installed into the same prefix is found without
`LD_LIBRARY_PATH`.

---

## 5. Prebuilt release archive

Each tagged release publishes per-platform tarballs and zip archives via the
[`release-artifacts`](../.github/workflows/release.yml) workflow. Available
artifacts:

| Platform | Archive |
|----------|---------|
| Linux x86_64 | `svlens-linux-x86_64.tar.gz` / `.zip` |
| macOS arm64 (M-series) | `svlens-macos-arm64.tar.gz` / `.zip` |

Download from the [Releases page](https://github.com/babyworm/svlens/releases),
verify against the `*.sha256` companion file, then extract and install:

Archives include the fmt / yaml-cpp shared runtimes the release build links
against under `lib/` (the Linux archive bundles `libyaml-cpp`; fmt is linked
statically from slang). Keep this directory alongside the executable. The
archive also contains `docs/` (install, cli-help, waiver-baselines,
report-integration, user-rules, schema, releases, benchmarks) and
`scripts/report_convert.py`; links to other repository files point at GitHub
for the release tag.
Linux archives are built on GitHub's `ubuntu-latest` runner (Ubuntu 24.04)
and need the system C/C++ runtimes it links against: glibc 2.38 or newer and
the GCC 13 `libstdc++` (`GLIBCXX_3.4.32`). On an older distribution, build
from source (sections 2-3) or use the Docker image. The Docker image supplies its own
runtime environment.

```bash
TAG=v0.5.3  # replace with the desired tag
ARCH=linux-x86_64  # or macos-arm64

# The checksum manifest lists both archive formats, so download both.
for EXT in tar.gz zip sha256; do
  curl -fLO "https://github.com/babyworm/svlens/releases/download/${TAG}/svlens-${ARCH}.${EXT}"
done
shasum -a 256 -c "svlens-${ARCH}.sha256"

tar -xzf "svlens-${ARCH}.tar.gz"
install -d "$HOME/.local/bin"
install -d "$HOME/.local/lib/svlens/${TAG}"
cp -R "svlens-${ARCH}/." "$HOME/.local/lib/svlens/${TAG}/"
ln -sfn "$HOME/.local/lib/svlens/${TAG}/svlens" "$HOME/.local/bin/svlens"
```

---

## 6. Docker image

Each tagged release also publishes an image to GHCR via the
[`docker`](../.github/workflows/docker.yml) workflow:

```bash
docker pull ghcr.io/babyworm/svlens:latest
# or pin a version
docker pull ghcr.io/babyworm/svlens:0.5.3

docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" -w /work \
  ghcr.io/babyworm/svlens:latest conn -f rtl/filelist.f --top soc_top
```

The image entrypoint is `/usr/local/bin/svlens`, so all svlens subcommands
work directly. Mount your project at `/work` (or any path) and pass relative
paths; entries inside `rtl/filelist.f` are relative to `rtl/`.

- The image runs as root by default; without `--user` the report
  directories svlens writes into `/work` become root-owned on the host.
- The published image is linux/amd64 only. On Apple silicon it runs under
  emulation (`--platform linux/amd64`), or build a native image with
  `docker build -t svlens:dev .`.
- User docs are in the image at `/usr/local/share/doc/svlens`.

---

## 7. Homebrew formula

There is no public tap yet (`brew tap babyworm/svlens` does not work). Each
release attaches a rendered `svlens.rb`, built from the template
[`packaging/homebrew/svlens.rb`](../packaging/homebrew/svlens.rb). Download it
from the release and install it through a local tap:

```bash
brew tap-new "$USER/local"
cp svlens.rb "$(brew --repository "$USER/local")/Formula/"
brew install --build-from-source "$USER/local/svlens"
```

The formula builds from source against the tagged tarball. `brew install
--HEAD` builds `main`. See
[`packaging/homebrew/README.md`](../packaging/homebrew/README.md) for
`brew test` and the release-time workflow.

---

## 8. Python API

The CLI-backed Python package needs Python 3.10+. Install it from the
repository root with `python3 -m pip install .` (or
`python3 -m pip install /path/to/svlens` from anywhere); `pip install .`
inside `python/` fails because `pyproject.toml` is at the root. The package
does not include the analyzer: build or install svlens with one of the paths
above, then pass `binary=`, set `SVLENS_BINARY`, or put `svlens` on `PATH`
(looked up in that order). See [`python/README.md`](../python/README.md).

---

## 9. VS Code extension

Run `code --extensionDevelopmentPath=/path/to/svlens/vscode /path/to/rtl-project`
and set `svlens.binary`, `svlens.top` and optionally `svlens.filelist`
(relative to the workspace folder; entries inside resolve relative to the
filelist) and `svlens.cdcArgs` (e.g. `["--sdc", "syn/clocks.sdc"]`). See
[`vscode/README.md`](../vscode/README.md).

---

## 10. Packaging scope

The approved install direction is:

- **source build**
- **prebuilt release archives** (Linux x86_64, macOS arm64)
- **Docker image** (GHCR)
- **Homebrew formula** (local tap; public tap pending)

The following remain out of scope for the current milestone:

- deb/rpm packaging
- nix flake support
- Windows installers
- static universal binaries

For release archive production and Homebrew/tap validation guidance, see
[`docs/release.md`](release.md).

---

## 11. Troubleshooting

### `yaml-cpp not found` or `Catch2 not found`

- install them in your prefix or system package paths, then rerun with:

```bash
cmake -B build-offline -DCMAKE_PREFIX_PATH="$HOME/.local" -DSVLENS_FETCH_DEPS=OFF
```

- the installed binary carries the RPATH `$ORIGIN/../lib` (macOS
  `@loader_path/../lib`) plus any non-system directory it was linked against,
  so a shared yaml-cpp installed into the same prefix is found without
  `LD_LIBRARY_PATH`.

### `slang 10.0 or newer not found`

- bootstrap it with:

```bash
./scripts/setup-deps.sh --prefix "$HOME/.local"
```

- when CMake found an older slang, the message names its version and config
  file, for example `slang 10.0 or newer not found (found slang 9.1.0 at
  /opt/slang/lib/cmake/slang/slangConfig.cmake)`. Install slang 10.0 or
  newer into its own prefix and pass that prefix in `CMAKE_PREFIX_PATH`.
- CMake uses a slang 10.x found anywhere on the search path, even behind an
  older slang. Without a 10.x it takes the first slang it finds, so an 11.x
  is used only when no older slang comes before it. `-Dslang_DIR=<dir with
  slangConfig.cmake>` picks one install and skips that search.

### Offline mode fails immediately

- `./scripts/setup-deps.sh --offline` only validates an existing `slang` install
- it does **not** download missing dependencies
- `setup-deps.sh` checks an existing slang in `--prefix` against
  `--slang-tag` (`v10.0` accepts any 10.0.x); a different version, or a
  branch name given as `--slang-tag`, is rejected without touching the
  install, so use a fresh `--prefix`. Usage errors (missing option value,
  unknown option) exit 2.
