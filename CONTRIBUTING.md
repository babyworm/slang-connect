# Contributing to svlens

Thanks for your interest in contributing! This document covers the development
workflow, coding conventions, and testing expectations. For repo-internal AI
agent guidance see [`CLAUDE.md`](CLAUDE.md).

## Development setup

```bash
# 1. Build slang v10 into a prefix (the only dependency the script installs)
./scripts/setup-deps.sh --prefix "$HOME/.local"

# 2. Configure and build ./build (debug for local development)
make debug    # or: cmake -B build -DCMAKE_PREFIX_PATH="$HOME/.local" -DCMAKE_BUILD_TYPE=Debug

# 3. Run the full ctest suite (Catch2 unit tests + shell/Python integration tests)
make test
```

`fmt` comes from slang's bundled copy (or a system `fmt`). `yaml-cpp` and
`Catch2` are taken from the system or your prefix when installed; otherwise
CMake downloads them with `FetchContent` at configure time. For offline /
preinstalled-dependency builds (`-DSVLENS_FETCH_DEPS=OFF`), see
[`docs/install.md`](docs/install.md).

`make build` configures `./build` without `CMAKE_BUILD_TYPE` (unoptimized,
asserts enabled; CI and the benchmarks use it on purpose). `make release`
builds an optimized `NDEBUG` binary in `./build-release`. Run `make help` for
all targets.

## Project layout

| Path | Contents |
|------|----------|
| `src/` | Connectivity + unified CLI + shared frontend |
| `src/cdc/` | CDC implementation |
| `src/metrics/` | Metrics engine (TransformExtractor, ConeAnalyzer, BaselineDiff) |
| `include/sv-cdccheck/` | Imported CDC public headers |
| `tests/` | Catch2 unit tests + shell integration tests |
| `tests/sv/` | SystemVerilog test fixtures |
| `tests/cdc/basic/` | CDC golden fixtures |
| `docs/schema/` | Stable JSON report schemas |

## Coding conventions

- **Language**: C++20, slang v10+ API.
- **Formatting**: enforced via `clang-format` (see [`.clang-format`](.clang-format)).
  Run `make format` to format the whole tree, or `clang-format -i <file>` per file.
  CI runs `clang-format-diff` against the base ref so it only flags violations on
  **changed lines**, allowing legacy code to be reformatted gradually.
- **Headers**: prefer forward declarations in headers; include implementation
  details only in `.cpp`. Keep slang-specific types out of public headers when
  feasible.
- **Naming**: `CamelCase` for types, `camelCase` for functions and methods,
  `snake_case` for namespaces and JSON / YAML field names, `kCamelCase` for
  constants. Use a trailing underscore (e.g., `topModule_`) for private members
  in classes that already use that convention.
- **Error reporting**: prefer structured `Diagnostic` / JSON output over ad-hoc
  `fmt::print`. CLI surfaces should emit machine-parseable JSON when
  `--format json` is set.

### Local format workflow

```bash
make format         # apply clang-format to every tracked C++ source
make format-check   # CI-equivalent dry run; non-zero exit on violations
```

To format only the files you changed:

```bash
git diff --name-only main -- '*.cpp' '*.h' | xargs clang-format -i
```

## Adding a feature or check

1. **Open an issue first** for non-trivial changes so we can align on scope.
2. **Branch off `main`**: `git checkout -b feat/<short-name>`.
3. **Write tests first**:
   - Unit tests in `tests/test_<area>.cpp` (Catch2; add new files to the
     `svlens-tests` source list in `tests/CMakeLists.txt`).
   - Integration tests as `tests/test_<area>.sh` (shell, given the built
     `svlens` path as `$1`), registered with `add_test` in
     `tests/CMakeLists.txt`.
   - SV fixtures in `tests/sv/` (conn), `tests/sv/metrics/` (metrics), or
     `tests/cdc/basic/` (CDC) when exercising new RTL constructs.
4. **Update schemas** in `docs/schema/` if you change JSON report fields.
   Schemas are stable contracts -- additive changes only without a major bump.
5. **Document** new CLI flags in `docs/cli-help.md` and the relevant README
   section.

## Commit / PR conventions

- **Commit style**: imperative subject ≤ 72 chars, then a blank line and a
  rationale paragraph. Examples:
  - `Harden SDC parser tests with edge cases`
  - `Add clock_groups auto-waive and single-group implicit other in CDC`
- **Atomic commits**: each commit should build and pass tests independently
  whenever practical. Avoid mixing refactors with feature work.
- **PR description**: include
  - what changed and why,
  - test plan / `make test` output summary,
  - any schema or CLI surface changes,
  - linked issue if applicable.
- **CI must pass** before merge. The `ci` workflow (format, build/test,
  coverage, ASan, Linux offline smoke) gates the PR. The per-OS
  `portability` workflow (Ubuntu/macOS `portable-smoke`,
  `macos-offline-smoke`) runs only on `v*` tags; trigger it manually via
  `workflow_dispatch` when a change touches platform-specific code.

## Testing expectations

| Change | Required tests |
|--------|----------------|
| New CLI flag | help-contract test + integration shell test; document it in `docs/cli-help.md` |
| New error or exit-code path | test of the exit code (255 for tool errors) and the `svlens <mode>: error:` wording in the "Error messages" section of `docs/cli-help.md` |
| New JSON field | schema test + at least one fixture exercising it; document it in `docs/schema/` |
| Connectivity check | SV fixture under `tests/sv/` + Catch2 assertions on the extracted issues |
| CDC check | fixture under `tests/cdc/basic/` + golden report in `tests/cdc/golden/` |
| Metrics check | fixture under `tests/sv/metrics/` + `tests/test_metrics_*.sh` check |
| Bugfix | regression test that fails without the fix |

Run the full suite locally before pushing:

```bash
make test
ctest --test-dir build --output-on-failure
```

### Coverage builds

```bash
cmake -B build-cov \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_PREFIX_PATH="$HOME/.local" \
  -DSVLENS_ENABLE_COVERAGE=ON
cmake --build build-cov -j"$(nproc)"
ctest --test-dir build-cov
gcovr --root . --html-details build-cov/coverage.html build-cov
open build-cov/coverage.html  # macOS, or xdg-open on Linux
```

CI runs the same flow with `gcovr` and uploads to Codecov. PRs that drop
coverage materially are flagged in the Codecov report.

### Fuzz harnesses

Four libFuzzer harnesses live under [`fuzz/`](fuzz/):

| Harness | Target |
|---------|--------|
| `fuzz_filelist` | `FilelistParser::parseString` |
| `fuzz_sdc` | `SdcParser::parse` |
| `fuzz_waiver` | `WaiverManager::loadString` |
| `fuzz_clock_yaml` | `ClockYamlParser::loadString` |

Build (Clang required):

```bash
cmake -B build-fuzz \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DSVLENS_ENABLE_FUZZ=ON \
  -DSVLENS_FETCH_DEPS=ON
cmake --build build-fuzz -j"$(nproc)"
mkdir -p fuzz/corpus/filelist   # corpus dirs are not checked in
./build-fuzz/fuzz/fuzz_filelist fuzz/corpus/filelist -max_total_time=120
```

See [`fuzz/README.md`](fuzz/README.md) for sanitizer combinations and corpus
management.

## Reporting bugs

Please file issues at <https://github.com/babyworm/svlens/issues> with:

- svlens version (`svlens --version`) and slang version,
- minimal SV reproduction (a small filelist + sources is ideal),
- exact command line and observed vs. expected output,
- platform (OS, compiler version).

## License

By contributing, you agree that your contributions will be licensed under the
[MIT License](LICENSE).
