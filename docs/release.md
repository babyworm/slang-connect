# svlens release and distribution notes

This document records the Phase 3 distribution / CI polish path for `svlens`.

`svlens` remains a **pre-signoff structural analysis** tool. Distribution work
improves installation ergonomics and repeatability; it does not change the
product boundary.

## 0. Cutting a release

A release is a pushed `v<version>` tag, for example `v0.4.0`. The tag
starts three workflows: `release.yml` (archives and the Homebrew formula,
attached to the GitHub release), `docker.yml` (the GHCR image) and
`portability.yml` (per-OS smoke runs).

1. Set the version in both places, without the `v`:
   `project(svlens VERSION X.Y.Z ...)` in `CMakeLists.txt` and
   `version = "X.Y.Z"` in `pyproject.toml`. The tag must be exactly
   `vX.Y.Z`: the rendered formula's `brew test` expects `svlens --version`
   to print the tag's version, and a locally packaged archive links its
   docs to `v<project version>`.
2. Update what names the version: the `svlens ... vX.Y.Z` help headers that
   `tests/test_help_contract.sh` and `tests/test_svlens_integration.sh`
   check, the "current release notes" link in `README.md`, and the
   examples in `docs/install.md` (`TAG=vX.Y.Z` for the archive download and
   `docker pull ghcr.io/babyworm/svlens:X.Y.Z`).
3. Write the release notes as `docs/releases/vX.Y.Z.md`, named exactly
   like the tag, and commit them **before** tagging. Both release jobs
   read that file from the tagged commit as the GitHub release description
   (`body_path: docs/releases/<tag>.md`). When it is missing,
   `softprops/action-gh-release` only logs a warning and the release is
   published with an empty description; committing the file later does not
   change that release, so its text then has to be edited on GitHub.
4. Run `make build && make test`; it must print `100% tests passed`.
5. Commit, then tag that commit and push the tag:

   ```bash
   git tag -a vX.Y.Z -m "svlens vX.Y.Z"
   git push origin vX.Y.Z
   ```

6. Check the GitHub release for `vX.Y.Z`: `svlens-linux-x86_64` and
   `svlens-macos-arm64` as `.tar.gz`, `.zip` and `.sha256`, plus
   `svlens.rb`. The `homebrew-formula` job log prints the formula's
   `sha256` line.

To try the archive build without releasing, run the `release-artifacts`
workflow by hand (`workflow_dispatch`) on a branch: it builds and uploads
the archives as workflow artifacts, but attaches nothing and skips the
formula, because those steps run only for a `refs/tags/v*` ref.

## 1. Release archive production path

Phase 3 standardizes a release archive flow driven by:

- GitHub Actions workflow: `.github/workflows/release.yml`
- Packaging helper: `scripts/package-release.sh`

### Local packaging

From a built tree:

```bash
./scripts/package-release.sh build-offline svlens-local dist
```

Usage: `scripts/package-release.sh <build-dir> <artifact-name> [output-dir]`.

- `<build-dir>` and `[output-dir]` (default `dist`) are used as given when
  absolute and resolved against the current directory when relative. The
  output directory is created if missing.
- `<artifact-name>` must be a plain file name.
- `SVLENS_DOCS_REF` sets the git ref used for links to files the archive
  does not ship (default `v<project version>`; the release workflow passes
  the tag).

This creates:

- `dist/svlens-local/` staging directory
- `dist/svlens-local.tar.gz`
- `dist/svlens-local.zip` when `zip` is available

For Linux archives, configure the build with
`-DCMAKE_BUILD_RPATH='$ORIGIN/lib'` so the executable resolves its adjacent
bundled runtimes. The packager verifies those paths. macOS dependency paths
are rewritten to `@loader_path/lib/` and the copied executable is ad-hoc signed.

### Archive contents

- `svlens` binary
- matching `fmt` / `yaml-cpp` runtimes and their license notices under `lib/`, resolved relative to the binary
- `LICENSE`
- `README.md`, prefixed with a prebuilt-archive note
- `docs/install.md`
- `docs/cli-help.md`
- `docs/waiver-baselines.md`
- `docs/report-integration.md`
- `docs/user-rules.md`
- `docs/schema/*.md`
- `docs/releases/*.md`
- `docs/benchmarks/*.md`
- `scripts/report_convert.py`

Links in the bundled Markdown to repository files the archive does not ship
are rewritten to GitHub at `SVLENS_DOCS_REF`.

## 2. CI release archive exercise

The release workflow:

1. stages `slang`
2. configures a release build with `SVLENS_FETCH_DEPS=OFF`
3. builds `svlens`
4. runs `scripts/package-release.sh`
5. uploads the generated archives as workflow artifacts
6. renders the Homebrew formula and attaches it to the GitHub release (see
   below)

This is the Phase 3 “documented and exercised” release path.

## 3. Homebrew / tap path

### Current status

Formula template: `packaging/homebrew/svlens.rb` (`url` / `sha256` are
`@SVLENS_VERSION@` / `@SVLENS_SOURCE_SHA256@` placeholders). For every `v*`
tag the release-artifacts workflow job `homebrew-formula` downloads the
GitHub source tarball, runs `packaging/homebrew/render-formula.sh`, prints
the `sha256` line, and attaches the rendered `svlens.rb` to the GitHub
release. The public tap `babyworm/homebrew-svlens` is not published yet;
users install the rendered formula through a local tap (see
[`install.md`](install.md#7-homebrew-formula) and
`packaging/homebrew/README.md`).

### Validation path

1. render the formula for the tag
2. `brew install --build-from-source` it from a local tap
3. `brew test` checks `svlens --version`, a small `svlens conn` JSON run and
   the installed docs; `tests/test_packaging.sh` runs the same checks in
   ctest

## 4. Phase 3 exit interpretation

Phase 3 is considered complete when:

- OS matrix smoke is green
- archive production path is documented and exercised
- Homebrew/tap handling is either exercised or explicitly deferred with rationale
