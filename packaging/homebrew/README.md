# Homebrew packaging

This directory holds the Homebrew formula template for svlens. There is no
published tap yet: `brew tap babyworm/svlens` does not work until the tap
repository exists.

## Files

- [`svlens.rb`](svlens.rb) -- formula **template**. Its `url` and `sha256`
  carry the placeholders `@SVLENS_VERSION@` and `@SVLENS_SOURCE_SHA256@`, so
  Homebrew rejects it until it is rendered. Do not edit them by hand.
- [`render-formula.sh`](render-formula.sh) -- fills in the placeholders for one
  release from the GitHub **source** tarball of the tag (not a binary
  archive: the formula builds from source, with slang built by
  `scripts/setup-deps.sh`).

## Release-time flow

For every `v*` tag, the `release-artifacts` workflow
(`.github/workflows/release.yml`, job `homebrew-formula`) runs after the
binary archives are attached and:

1. downloads `https://github.com/babyworm/svlens/archive/refs/tags/vX.Y.Z.tar.gz`,
2. runs `packaging/homebrew/render-formula.sh X.Y.Z <tarball> dist/svlens.rb`,
   which prints the `sha256 "..."` line it wrote,
3. attaches the rendered `svlens.rb` to the GitHub release.

To render by hand (for example for a tag cut before this job existed):

```bash
curl -fsSL -o svlens-vX.Y.Z.tar.gz \
  https://github.com/babyworm/svlens/archive/refs/tags/vX.Y.Z.tar.gz
packaging/homebrew/render-formula.sh X.Y.Z svlens-vX.Y.Z.tar.gz svlens.rb
```

## Installing the rendered formula

Homebrew only installs formulae that live in a tap. Until the public tap
(`babyworm/homebrew-svlens`, layout below) exists, use a local tap:

```bash
brew tap-new "$USER/local"
cp svlens.rb "$(brew --repository "$USER/local")/Formula/"
brew install --build-from-source "$USER/local/svlens"
brew test "$USER/local/svlens"
brew audit --strict "$USER/local/svlens"
```

`brew test` runs the formula's `test do` block: `svlens --version` must print
`svlens X.Y.Z` (for a `--HEAD` install, any `svlens <major>.<minor>.<patch>`),
`svlens conn ... --format json -o out` must write
`out/connect_report.json` with `"top": "top"`, and the user docs must be
installed under `share/doc/svlens`. `tests/test_packaging.sh` runs the same
checks against a local build, so a CLI change that would break `brew test`
fails `ctest` first.

## Tap repository layout

Once published, the tap repo (`babyworm/homebrew-svlens`) follows the standard
Homebrew tap layout:

```text
homebrew-svlens/
├── Formula/
│   └── svlens.rb     # the rendered svlens.rb from the GitHub release
└── README.md
```

End users then install with:

```bash
brew tap babyworm/svlens
brew install svlens
```

## Notes

- The formula uses `SVLENS_FETCH_DEPS=OFF` and builds slang v10 with
  `scripts/setup-deps.sh` (a `git clone` of slang during `brew install`). If
  a Homebrew slang formula becomes available upstream, switch to a
  `depends_on "slang"` block and remove the setup-deps call from `install`.
- `head` builds (`brew install --HEAD svlens`) track the `main` branch. Their
  Homebrew version is `HEAD-<sha>`, while `svlens --version` prints the CMake
  project version of that commit, so for them `brew test` only checks that
  `--version` prints `svlens <major>.<minor>.<patch>`. The other `brew test`
  checks are the same as for a tagged release.
