# svlens

[![CI](https://github.com/babyworm/svlens/actions/workflows/ci.yml/badge.svg)](https://github.com/babyworm/svlens/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://en.cppreference.com/w/cpp/20)
[![slang](https://img.shields.io/badge/slang-v10%2B-purple.svg)](https://github.com/MikePopoloski/slang)
[![Latest Release](https://img.shields.io/github/v/release/babyworm/svlens)](https://github.com/babyworm/svlens/releases)
[![GitHub stars](https://img.shields.io/github/stars/babyworm/svlens?style=social)](https://github.com/babyworm/svlens/stargazers)

Unified structural analysis toolkit for SystemVerilog RTL designs. It analyzes and checks

- simple connectivity
- simple structural CDC issues
- code quality (based on complexity estimation)

svlens is built on [slang](https://github.com/MikePopoloski/slang) v10+. Thus, C++20 is required to build the project.

---

## Quick start

```bash
./scripts/setup-deps.sh --prefix "$HOME/.local"
cmake -B build -DCMAKE_PREFIX_PATH="$HOME/.local"
cmake --build build -j4
```

This configures without `CMAKE_BUILD_TYPE`: an unoptimized build with
asserts enabled (what CI and the benchmarks use). For analysing real designs,
build an optimized binary with `make release` (in `./build-release`) or add
`-DCMAKE_BUILD_TYPE=Release`; `make install-release PREFIX=$HOME/.local`
installs it. See [`docs/install.md`](docs/install.md).

Every mode accepts source files directly or via filelist.
For real projects, **always use `-f` or `-F`**:

A typical project layout that svlens expects:

```text
my_soc/
├── rtl/
│   ├── filelist.f          # see example below
│   ├── include/            # `include headers (-I include in rtl/filelist.f)
│   ├── pkg/soc_pkg.sv
│   ├── top/soc_top.sv
│   └── sub/{cpu,bus,uart}.sv
├── syn/
│   └── clocks.sdc          # for CDC clock-period awareness
└── waivers/
    ├── conn_waivers.yaml
    └── cdc_waivers.yaml
```

```text
# rtl/filelist.f  (relative paths resolve from this file's directory)
-I include
-D SYNTHESIS
pkg/soc_pkg.sv
top/soc_top.sv
sub/cpu.sv
sub/bus.sv
sub/uart.sv
```

Run every command from `my_soc/`:

```bash
# connectivity
svlens conn -f rtl/filelist.f --top soc_top

# CDC
svlens cdc -f rtl/filelist.f --top soc_top --sdc syn/clocks.sdc

# metrics (transformation complexity)
svlens metrics -f rtl/filelist.f --top soc_top

# all three under one output root
svlens all -f rtl/filelist.f --top soc_top -o reports
```

Relative paths inside a filelist (sources, `-I`/`+incdir+`, `-y`, `-v` and
nested `-f`/`-F`) resolve from the directory of the filelist that contains
them, for both `-f` and `-F` and at every nesting level. A `-f`/`-F` argument
on the command line is relative to the current directory. svlens reads
filelists itself, so this differs from slang's own `-f`, which is
current-directory relative. When a path only exists relative to the current
directory, svlens prints a hint naming the filelist's directory.

Single-file usage also works for quick checks:

```bash
svlens conn design.sv --top my_top
svlens metrics design.sv --top my_top
```

Command reference:

```bash
svlens --help
svlens help conn
svlens help cdc
svlens help metrics
svlens help all
```

## Reference docs

- install / offline builds / installed docs: [`docs/install.md`](docs/install.md)
- CLI reference -- exit codes, error messages, filelist rules, `svlens all`
  options: [`docs/cli-help.md`](docs/cli-help.md)
- JSON report schemas: [`docs/schema/`](docs/schema/)
- large-SoC waiver / baseline rollout and CI gates: [`docs/waiver-baselines.md`](docs/waiver-baselines.md)
- SARIF / PR-summary conversion: [`docs/report-integration.md`](docs/report-integration.md)
- release / packaging flow: [`docs/release.md`](docs/release.md)
- current release notes: [`docs/releases/v0.5.3.md`](docs/releases/v0.5.3.md)
- contributing guide: [`CONTRIBUTING.md`](CONTRIBUTING.md)
- feature roadmap: [`docs/design/feature-roadmap.md`](docs/design/feature-roadmap.md)

An installed svlens carries the user docs in `<prefix>/share/doc/svlens/`;
a release archive carries them in `docs/`.

---

## Source file input

svlens supports three ways to specify SystemVerilog sources:

| Method | Example | When to use |
|--------|---------|-------------|
| `-f <filelist>` | `svlens conn -f rtl/filelist.f --top soc_top` | **Standard for all projects.** Relative paths inside resolve from the filelist's directory. |
| `-F <filelist>` | `svlens cdc -F rtl/filelist.f --top soc_top` | Identical to `-f` in svlens (accepted for slang/VCS command-line compatibility). |
| Positional files | `svlens conn top.sv sub.sv --top my_top` | Quick single-file checks or small testbenches. |

Filelist syntax, in short (the full rules are in
[`docs/cli-help.md`](docs/cli-help.md#source-files-and-filelists)):

- Whitespace-separated tokens, several per line. Double quotes group a token;
  quote a path that contains spaces (`"my dir/a.sv"`) or escape the blanks
  (`my\ dir/a.sv`).
- Comments are `//` or `#` at line start or after whitespace, and `/* ... */`.
- `$VAR`, `${VAR}` and `$(VAR)` expand from the environment (undefined is an
  error; write `\$` for a literal `$`).
- svlens understands `-I <dir>`, `-I<dir>`, `+incdir+<a>[+<b>...]`,
  `-D <M[=V]>`, `-D<M[=V]>`, `+define+<A>[=v][+<B>...]`, `--std <v>` /
  `--std=<v>`, `-y <dir>`, `-v <file>` (library file), `+libext+<ext>` and
  nested `-f`/`-F <file>`.
- Any other `-`/`+` option is passed to slang unchanged. slang rejects options
  it does not know, so skip simulator-only flags with
  `--cmd-ignore <option>,<N>` before `-f` (for example
  `--cmd-ignore -sverilog,0`).
- An unreadable filelist (top-level or nested), an undefined variable, an
  option without a value or with an empty value (`--std=`), and circular
  nesting stop the run with exit code 255.

---

## What it does

`svlens` exposes three analysis modes plus a combined mode:

- **`conn`** -- Port / connectivity analysis
  - port-to-port connectivity extraction
  - width mismatch, type mismatch, dangling output, undriven input
  - protocol completeness, naming convention checks
  - diff / trace / interface grouping / report generation

- **`cdc`** -- Clock-domain crossing analysis
  - clock source and domain analysis
  - FF classification and FF-to-FF crossing detection
  - synchronizer recognition
  - CDC waiver / SDC / report generation

- **`metrics`** -- RTL transformation complexity analysis
  - output-rooted and FF-D-rooted backward transformation cones
  - repeated bit-lane normalization
  - FF-to-FF combinational complexity with provenance levels
  - if/else, case/casez/casex, bounded for loops and simple function calls
  - baseline diff with regression detection

- **`all`** -- Run conn + cdc + metrics under one output root
  - shared elaboration frontend
  - split output trees (`conn/`, `cdc/`, `metrics/`) plus `svlens_summary.json`
  - `both` accepted as backward-compatible alias

---

## Primary CLI

```text
svlens conn [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}
svlens cdc [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}
svlens metrics [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}
svlens all [OPTIONS] [--conn-* ...] [--cdc-* ...] [--metrics-* ...] --top <module> {-f <filelist> | <SV_FILES...>}
svlens help [conn|cdc|metrics|all]
```

Every svlens long option that takes a value accepts `--name value` and
`--name=value`.

### Exit codes

| Code | Meaning |
|------|---------|
| `0` | No counted finding (metrics: analysis completed without a gated regression) |
| `1`-`254` | conn: counted issues (`--fail-on`, `--fail-on-diff`); cdc: VIOLATIONs, plus CAUTIONs with `--strict`; each capped at 254. metrics: `2` = regression with `--fail-on-regression`. all: the largest of the three |
| `255` | svlens could not do the job: bad option or value, unusable input file, compile failure, output directory or report that could not be written |

The full contract, including the error-message wording, is in
[`docs/cli-help.md`](docs/cli-help.md#exit-codes).

Errors are `svlens <mode>: error:` lines, worded the same way in every mode:
`--top given more than once`, `--top requires a value`, `--top requires a
non-empty value`, `unknown option '--bogus' (see 'svlens help conn')`,
`--waiver 'w.yaml': cannot open file`, `cannot create output directory (-o)
'<dir>': <reason>`. slang options that svlens passes through (`-I`, `-D`,
`--std`, `--timescale`, ...) use the same wording and are named without the
`=value` they were given with; an empty value such as `-I "$INC"` with `INC`
unset is an error. When a command line has several problems, every mode
reports the first one in the same order: option syntax, values the parser
reads (`--depth`, `--sync-stages`, numeric metrics options), a missing
`--top`, the other option values, `-o`, the input files named by options,
and last, while compiling, the filelists and slang options. See
[`docs/cli-help.md`](docs/cli-help.md#error-messages).

---

## Connectivity examples

```bash
# Standard project analysis
svlens conn -f rtl/filelist.f --top soc_top --format all -o reports/

# Selective checks with waivers
svlens conn -f rtl/filelist.f --top soc_top --no-check-dangling --waiver waivers/conn_waivers.yaml

# Protocol and convention checking
svlens conn -f rtl/filelist.f --top soc_top --check-protocol --check-convention

# Latch inference: register-file latches are ERRORs, incomplete always_comb assignments WARNs
svlens conn -f rtl/filelist.f --top soc_top --check-synth --fail-on error

# Ignore intentional NC / tie-off ports
svlens conn -f rtl/filelist.f --top soc_top --ignore-nc --ignore-tie-off

# Diff against a reviewed baseline (written to connect_report.json under "diff")
svlens conn -f rtl/filelist.f --top soc_top --diff baseline/connect_report.json

# CI: count only ERROR issues toward the exit code
svlens conn -f rtl/filelist.f --top soc_top --format json -o reports -q --fail-on error

# CI: fail only on changes against the reviewed baseline
svlens conn -f rtl/filelist.f --top soc_top --format json -o reports \
  --diff baseline/connect_report.json --fail-on none --fail-on-diff

# Expected connectivity
svlens conn -f rtl/filelist.f --top soc_top --expect connectivity_spec.yaml

# Clock/reset naming heuristic summary
svlens conn -f rtl/filelist.f --top soc_top --check-clock-reset

# Signal trace
svlens conn -f rtl/filelist.f --top soc_top --trace "*.u_cpu.o_addr"
```

The exit code is the number of counted issues (capped at 254): every active
issue by default, only those at or above `--fail-on`, plus diff changes with
`--fail-on-diff`. Waived issues never count and are kept in
`connect_report.json` under `waived_issues`. See
[`docs/waiver-baselines.md`](docs/waiver-baselines.md) for the waiver format
and the CI rollout recipe.

### Connectivity outputs

`--format` defaults to `all`: every file below plus the stdout table. The
default output directory is `./connect_reports/`.

| Format | Description | File |
|--------|-------------|------|
| `table` | terminal summary | stdout |
| `json` | machine-readable report | `connect_report.json` |
| `md` | markdown report | `connect_report.md` |
| `csv` | connection matrix | `connection_matrix.csv` |
| `dot` | graphviz block diagram | `connectivity.dot` |
| `html` | interactive dashboard | `connect_report.html` |

---

## CDC examples

```bash
# Basic CDC analysis with SDC
svlens cdc -f rtl/filelist.f --top soc_top --sdc syn/clocks.sdc

# Structural review with explicit SGDC clock domains
svlens cdc -f rtl/filelist.f --top soc_top --sgdc syn/clocks.sgdc --extended-checks

# With YAML clock specification
svlens cdc -f rtl/filelist.f --top soc_top --clock-yaml clock_domains.yaml

# Apply waivers and require 3-stage synchronizers
svlens cdc -f rtl/filelist.f --top soc_top --waiver waivers/cdc_waivers.yaml --sync-stages 3

# Strict CI mode (JSON only, quiet: prints the failing crossings and a summary line)
svlens cdc -f rtl/filelist.f --top soc_top --format json --strict -q

# Review reset domains, clock gates, bit-level joins and ports
svlens cdc -f rtl/filelist.f --top soc_top --extended-checks --format json

# Export DOT graph
svlens cdc -f rtl/filelist.f --top soc_top --dump-graph cdc_graph.dot
```

Use either `--sdc` or `--sgdc` (`--cdc-sdc` or `--cdc-sgdc` in `svlens all`).
The [SGDC subset](docs/cli-help.md#sgdc-clock-declarations) accepts literal
clock paths and explicit domains. Equal periods alone leave clocks independent.

The optional [extended structural checks](docs/cdc-extended-checks.md) add
reset and clock diagnostics and refine synchronizer grouping. They can change
the findings counted by `--strict`.

`--sync-stages 3` makes every recognized synchronizer with fewer than 3
counted stages a VIOLATION -- 2-FF chains (including registered 2-flop sync
cells such as `sync_2ff`), and also 2-FF gray-code / FIFO-pointer and
handshake syncs. The exit code is the number of VIOLATIONs
(plus CAUTIONs with `--strict`), capped at 254; 255 means a usage, input,
compile or write error.

Key options (the full list is in `svlens help cdc`; the rules behind them in
[`docs/cli-help.md`](docs/cli-help.md#cdc-reference)):

- `-q` prints one line per VIOLATION (and per CAUTION with `--strict`) and a
  summary line; the default output prints the same lines under
  `=== CDC Findings ===` before the summary. `--verbose` adds progress
  detail; `-v <file>` is slang's library-file option, not a verbose alias.
- `--sync-stages N` (N >= 2, default 2): recognized synchronizers are compared
  by their counted length (`sync_stages` in JSON). A shorter chain is a
  VIOLATION; it keeps a more specific rule (e.g. `Ac_cdc02`) if it has one,
  otherwise `Ac_cdc01`. `sync_cell` and `mux_sync` crossings are not counted.
- `--sync-cell <module>` / cdc-config `sync_cells` register synchronizer
  cells (the built-in `prim_flop_2sync`, `prim_pulse_sync`, `sync`,
  `sync_2ff` and `sync_3ff` are always registered); only instances below the
  top qualify. A cell is trusted (INFO, `sync_type: sync_cell`, not gated)
  only when no flop chain is recognized inside it. A visible 2/3/N-flop chain
  inside the cell is reported as `two_ff`/`three_ff`/`n_ff`, counted and
  gated like any other chain, so a 2-flop cell such as `sync_2ff` is a
  VIOLATION under `--sync-stages 3`.
- `--glitch-free-mux-cell <module>` clears `Ac_cdc05` for that clock-mux
  module. `Ac_cdc05` flags run-time `sel ? a : b` clock muxes, including inside
  child modules; selects fixed at elaboration (parameters) are not flagged.
  `Ac_cdc05` also marks a CAUTION crossing whose capture flop feeds flops
  other than its second stage; `--no-check-clock-mux` turns off only the
  clock-mux check, not that CAUTION.
- `--sdc`, `--sgdc`, `--clock-yaml`, `--waiver` and `--cdc-config` must exist, be files
  and parse, else the run stops with exit 255. An empty `--sgdc`, `--waiver` or
  `--clock-yaml` is an error (write `waivers: []` to waive nothing); an empty
  `--sdc` or `--cdc-config` is a warning. Pipes and process substitution work.
- Single-value options may not repeat.
- CDC waiver `crossing` and `pattern` entries are globs: write
  `top.u_dbg.*`, not `top.u_dbg.`. See
  [`docs/waiver-baselines.md`](docs/waiver-baselines.md#cdc-waiver-format).

### CDC outputs

`--format` defaults to `all` (every file below); the default output directory
is `./cdc_reports/`.

| Format | Description | File |
|--------|-------------|------|
| `md` | markdown CDC report | `cdc_report.md` |
| `json` | machine-readable CDC report | `cdc_report.json` |
| `html` | self-contained crossing explorer | `cdc_report.html` |
| `sdc` | review-only timing template (comments; no executable constraints) | `cdc_constraints.sdc` |
| `waiver` | waiver template (never written over the `--waiver` file) | `cdc_waiver_template.yaml` |
| (`--dump-graph <file>`) | DOT graph; unsynchronized crossings in red | the given file |

---

## Metrics examples

```bash
# Standard complexity analysis
svlens metrics -f rtl/filelist.f --top soc_top

# JSON + markdown reports
svlens metrics -f rtl/filelist.f --top soc_top --format all -o reports/

# List only the 5 most complex roots
svlens metrics -f rtl/filelist.f --top soc_top --topk 5

# Include per-root cone detail and raw transform graph (JSON only)
svlens metrics -f rtl/filelist.f --top soc_top --emit-cones --emit-raw-graph

# CI regression guard: compare against a baseline file, exit 2 on regression
svlens metrics -f rtl/filelist.f --top soc_top \
  --baseline prev/metrics_report.json --fail-on-regression

# CI regression guard against the report committed on main
svlens metrics -f rtl/filelist.f --top soc_top -o reports \
  --baseline <(git show origin/main:reports/metrics_report.json) --fail-on-regression

# Limit for-loop unrolling (default: 1024)
svlens metrics -f rtl/filelist.f --top soc_top --max-for-unroll 512
```

- `--topk N` lists only the N most complex roots in `roots[]`, `cone_detail[]`
  and the Markdown roots table (ties broken by `root_kind`, then `root_id`);
  `summary` and `analysis` still cover every root. A `--topk` report records
  `summary.roots_truncated: true` and cannot be used as a `--baseline`.
- `--baseline`: roots are matched by `root_kind` + `root_id`. A matched root
  regresses when `raw_node_count` or `logic_depth_est` grows or when it
  becomes approximate (exact in the baseline, a lower bound now); a new root
  regresses when its `raw_node_count` > 0 (the baseline cannot vouch for it);
  shrinking and removed roots are improvements. A root approximate in both
  runs is compared by lower bounds, so the gate cannot prove it unchanged or
  improved: a dropping lower bound is not an improvement.
  `--fail-on-regression` (requires `--baseline`) exits 2 when any root regresses. The baseline may be
  a file or a pipe (`<(...)`, `/dev/stdin`). A missing, unreadable, empty,
  non-JSON or non-metrics baseline, a device such as `/dev/zero`, a baseline
  written with `--topk`, or one written for another `--top` or with a
  different `--roots`, `--max-depth`, `--max-for-unroll`, `--lane-min-width`
  or bit-lane normalization is an error (exit 255). A baseline written by
  another svlens version is compared with a warning, which the reports keep
  (`baseline_diff.warnings`). stdout always prints a `Baseline comparison:` line
  with the baseline path and the matched/new/removed counts.
- Exit codes: 0 ok, 2 regression with `--fail-on-regression`, 255 on any
  error. `-q` prints only the summary lines; the reports are still written.
- Cone rules changed in v0.4.0, so regenerate baselines written by earlier
  versions.

### Metrics outputs

`--format` is `json` (default), `md` or `all` (`both` is an alias of `all`);
the default output directory is `./metrics_reports`.

| Format | Description | File |
|--------|-------------|------|
| `json` | machine-readable metrics report | `metrics_report.json` |
| `md` | markdown summary with tables, plus a Baseline Diff section with `--baseline` | `metrics_report.md` |

`--emit-cones` / `--emit-raw-graph` detail is written only to
`metrics_report.json`; with `--format md` the tool warns.

### Understanding metrics output

The metrics report provides quantitative guardrails for RTL complexity.
Key fields and how to interpret them:

| Field | Meaning | What to look for |
|-------|---------|-----------------|
| `raw_node_count` | Transform nodes in the backward cone, counted as written | High values indicate complex datapath. Compare across roots to find hotspots. A `case` of distinct constant items is one N-input mux node, while the same mux written as nested `?:` is one node per `?:`. |
| `logic_depth_est` | Longest path of logic levels from the cone's sources to the root; wiring (assigns, port connections, selects, concatenations, casts) counts 0 and a mux over N inputs (e.g. a case with N constant items) counts ceil(log2 N) | Correlates with combinational timing paths. Values > 15 warrant review. |
| `normalized_transform_count` | Node count after collapsing repeated lanes: nodes that apply the same expression to different bit-lanes of the same signals, or to different entries of a generate or instance array (generate/for-loop lanes, per-byte assigns, `inst u[3:0]`), count once | Compare with `raw_node_count` -- a large gap means repeated per-lane structure. Distinct operators, separately named instances and serial chains (a lane that reads another lane's result) are never collapsed. |
| `source_inputs` | Number of primary inputs feeding the cone | High fan-in suggests complex convergence. |
| `source_ffs` | Number of FF outputs feeding the cone | High values indicate cross-register dependencies. |
| `approximate` | Whether the cone is a lower bound | `true` when the cone reaches an unsupported construct (listed in `unsupported[]` with file:line and the affected roots) or is cut by `--max-depth`. |
| `provenance_level` | Confidence in FF path analysis | `provenance_backed` = full backward cone extracted; `partial_slice` = the destination cone is approximate. |

**Decision guide:**

- **Simple passthrough** (`raw_node_count` = 1, `logic_depth_est` = 0): Pure wiring, no concern.
- **Bus operations** (`raw` >> `normalized`): Repetitive structure. The `normalized` count reflects true complexity.
- **Deep cone** (`logic_depth_est` > 15): Potential timing risk. Review the transformation chain.
- **High fan-in** (`source_inputs` + `source_ffs` > 20): Complex convergence point. Consider whether this is intentional.
- **Approximate cones**: Every approximate root is named by an `unsupported[]` entry, whose examples give file:line and the affected roots. Expand support or accept as lower-bound estimate.
- **Baseline regression** (`--baseline`): a matched root regresses when its raw count or depth grows or it becomes approximate; a new root regresses when it has any logic. Use `--fail-on-regression` in CI to catch unintended growth.

---

## `all` mode

Runs all three analyses under one shared compilation, writing results into separate subdirectories.

```bash
svlens all -f rtl/filelist.f --top soc_top -o reports \
  --conn-format json \
  --cdc-format json \
  --cdc-sync-stages 3
```

Output tree (without `-o`, the root is `./svlens_reports`):

```text
reports/
  conn/connect_report.json
  cdc/cdc_report.json
  metrics/metrics_report.json
  svlens_summary.json
```

- Only `--top`, `-o/--output`, `-q`, `-h/--help` and `--version` are written
  unprefixed. Every other option belongs to one analysis and takes its
  prefix: `--conn-<option>`, `--cdc-<option>`, `--metrics-<option>` (e.g.
  `--conn-format json`, `--cdc-sdc syn/clocks.sdc`, `--metrics-topk 10`;
  `--cdc-format=json` also works). An unprefixed analysis option such as
  `--format`, `--sdc`, `--waiver` or `--topk` is an error that names the
  prefixed form. Pass conn waivers with `--conn-waiver` and CDC waivers with
  `--cdc-waiver`. cdc's own `--cdc-config` is written as is
  (`--cdc-cdc-config` also works).
- The metrics report is always JSON; a `--metrics-format` other than `json`
  is rejected.
- Option values, input files and the compile are checked before anything is
  written; any such error exits 255 and leaves the output root as it was.
  Messages from the analyses read `svlens all: error:` / `warning:` with the
  prefixed option names.
- Exit code: 0 when every analysis passed; otherwise the largest analysis exit
  code (conn counted issues and cdc VIOLATIONs plus CAUTIONs with
  `--cdc-strict`, each capped at 254; metrics 2 = regression with
  `--metrics-fail-on-regression`); 255 for a bad option or value, an unusable
  input file, a compile failure, or a report that could not be written. An
  analysis that fails later does not stop the others and is recorded as 255
  in `svlens_summary.json`.
- `svlens_summary.json` is written only by a run that compiles; check the exit
  code before reading it from a reused root. See
  [`docs/schema/svlens_summary.md`](docs/schema/svlens_summary.md).

`svlens both` is accepted as a backward-compatible alias.

---

## Connectivity configuration

### Expected connectivity

```yaml
expected:
  - from: "*.u_cpu.o_ibus_*"
    to: "*.u_bus.i_cpu_ibus_*"

forbidden:
  - from: "*.u_debug.*"
    to: "*.u_secure_*"
```

```bash
svlens conn -f rtl/filelist.f --top soc_top --expect connectivity_spec.yaml
```

A spec with no rule in either list is an error (exit 255). A `forbidden`
rule whose `from` or `to` pattern matches no port, such as a misspelled port
name, prints a warning but does not change the exit code.

### Custom convention rules

```yaml
input_prefix: in_
output_prefix: out_
instance_prefix: inst_
```

Nested keys such as `input.prefix`, `output.prefix`, and `instance.prefix` are also accepted.

```bash
svlens conn -f rtl/filelist.f --top soc_top --convention convention.yaml
```

Only the `i_`/`o_`/`u_` prefix rules run by default (plain
`--check-convention`, or a YAML that sets only prefixes). Every other rule
runs only when its key is set: `clock_pattern`, `reset_pattern`,
`active_low_suffix`, `lowercase_port_names`, `parameter_case_pattern`,
`typedef_suffix_pattern`, `input_suffix`/`output_suffix`/`inout_suffix`,
`reject_digit_only_suffix`, `reg_output_suffix: "_q"`,
`comb_input_suffix: "_d"`, `require_sized_literals`,
`prohibit_legacy_always`, `prohibit_anonymous_enums`,
`prohibit_two_state_types`, `require_named_generate_blocks`,
`enforce_reset_style`, `require_unique_case`, `require_case_default`,
`prohibit_wildcard_port_connections`, `max_line_length`,
`prohibit_hard_tabs`, `prohibit_trailing_whitespace`,
`prohibit_multiple_modules_per_file`, `enforce_file_module_match`.
[`examples/styles/lowrisc.yaml`](examples/styles/lowrisc.yaml) enables all of
them. Unknown keys, wrong value types and invalid regexes are errors (exit
255). The meaning of each key is in
[`docs/cli-help.md`](docs/cli-help.md#convention-rules).

`clock_pattern`, `reset_pattern`, `parameter_case_pattern` and
`typedef_suffix_pattern` are ECMAScript regexes. A pattern is refused at load
(exit 255, `key '<key>' regex is rejected: ...`) when it is longer than 256
characters, or when `std::regex` could take exponential time on a long name.
That covers a quantifier on a quantified atom (`a++`, `a*+`, `[a-z0-9]++`,
`a{1,}+`). It also covers a group that may match more than once in a row
(`(...)+`, `(...)*`, `(...){n}`, `(...){n,m}`) whose body can match texts of
different lengths (`a+`, `a?`, an empty alternative `(a|)`, alternatives such
as `(a|aa)` or `(a|ab|b)`, a back-reference) or one text in two ways
(`(a|a)`, `([a-z]|\w)`, `(a{2}|aa)`). Such a group is accepted when every
repetition starts or ends with a character its varying parts cannot match,
such as the `_` in `^clk(_[a-z0-9]+)*_i?$`.

Known limits: the check still accepts chains such as `.*a.*a.*a` (polynomial
time) and two repeating parts side by side inside a separated group,
`(_a*a*)+` and `(_[a-z]+[a-z0-9]*)*`, so avoid them. It refuses
`(_[a-z]+|_[0-9]+)*` although it is safe; write `(_([a-z]+|[0-9]+))*`
instead.

---

## Build

For the detailed install guide, including offline / preinstalled dependency flows, see
[`docs/install.md`](docs/install.md).

### Prerequisites

| Dependency | Version | Install |
|------------|---------|---------|
| C++ compiler | C++20 support (GCC 13+, Clang 16+) | system package |
| CMake | 3.20+ | system package |
| [slang](https://github.com/MikePopoloski/slang) | v10+ (CMake rejects older versions) | see below |

By default, CMake can fetch missing `yaml-cpp` and `Catch2` dependencies.
For preinstalled / no-network builds, configure with `-DSVLENS_FETCH_DEPS=OFF`.
`fmt` is provided by `slang` when bundled, otherwise a system `fmt` install is used.

### Quick setup

```bash
./scripts/setup-deps.sh --prefix "$HOME/.local"
cmake -B build -DCMAKE_PREFIX_PATH="$HOME/.local"
cmake --build build -j$(nproc)
```

`make build` does the same: it configures `./build` without
`CMAKE_BUILD_TYPE`, which gives an unoptimized binary with asserts enabled
(what CI and the benchmarks use). For analysing real designs, build the
optimized binary:

```bash
make release                              # ./build-release, CMAKE_BUILD_TYPE=Release
make install-release PREFIX=$HOME/.local  # installs the optimized binary and docs
```

### Manual slang install

```bash
git clone --depth 1 --branch v10.0 https://github.com/MikePopoloski/slang.git
cd slang
cmake -B build -DCMAKE_INSTALL_PREFIX=$HOME/.local -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
cmake --install build
```

### Offline / preinstalled build

```bash
./scripts/setup-deps.sh --prefix "$HOME/.local" --offline
cmake -B build-offline -DCMAKE_PREFIX_PATH="$HOME/.local" -DSVLENS_FETCH_DEPS=OFF
cmake --build build-offline -j$(nproc)
```

### Run tests

```bash
ctest --test-dir build --output-on-failure
```

For a full AddressSanitizer run, build slang in a separate prefix with
`--no-mimalloc`; see the [installation guide](docs/install.md#addresssanitizer-validation).

With Verilator installed, `make test-sva-sim` runs generated 2FF, 4-FF
(`n_ff`), FIFO no-step and SRC-to-DST data-hold assertions, plus the
synchronous-clear and shared-synchronous-reset 3FF stage-transfer assertions
(fixtures 57 and 59). It runs them against six valid RTL fixtures and six
intentional mutations (verified with Verilator 5.054). This is fixture
execution, not full-SoC simulation. Its assertion-id check needs no
Verilator and runs in `make test` as ctest `cdc_sva_labels`
(`tests/test_cdc_sva_sim.py --labels-only`): on eight fixtures, every
flop-chain id `_<N>ff` must equal `sync_stages`.

### Install

```bash
cmake --install build --prefix "$HOME/.local"
```

This installs `<prefix>/bin/svlens`, the user docs in
`<prefix>/share/doc/svlens/` (install, CLI reference, waiver/baseline guide,
report integration, user rules, `schema/*.md`, LICENSE), and the SARIF /
PR-summary converter as `<prefix>/share/svlens/report_convert.py`.

### Integrations

- **Python API** (`python/`): CLI-backed `svlens.conn`, `cdc`, `metrics` and
  `all_modes`. Needs Python 3.10+; install from the repository root with
  `python3 -m pip install .`. See [`python/README.md`](python/README.md).
- **SARIF / PR summaries**: `scripts/report_convert.py` (Python 3.10+). Pass
  `--svlens-cwd <dir>` when svlens ran in another directory (relative to the
  converter's current directory; use an absolute path when the converter does
  not run from the repository root), and `--include-info` to emit INFO CDC
  crossings. See [`docs/report-integration.md`](docs/report-integration.md).
- **VS Code** (`vscode/`): on-demand conn/CDC diagnostics; see
  [`vscode/README.md`](vscode/README.md).

---

## Current implementation limits

### Connectivity mode

- `ConnectionExtractor` follows named values, conversions, selects, struct-member access, continuous assignments and net declaration assignments. Fixed concatenations on input and output ports preserve operand positions.
- Modport members produce per-signal ports and edges, including direct edges when slang exposes the underlying signal; modport width mismatches are checked. Whole-interface ports infer direction for directly used members, including simple generated if/for scopes. Direct constant bit/part selects of one integral member preserve overlapping ordinal ranges, including indexed `+:`/`-:` selects with elaboration-time constant base and width, modport pairings, and two direct slice-rewiring stages between distinct interface instances. Constant member selects inside computed expressions or procedural guards retain their selected input range but remain `approximate`; unsupported expressions retain whole-member may-flow. Small AXI-lite-style modport, nested-forwarding, fixed two-element, and genvar-indexed parameterized-array fixtures pass. Pinned slang v10 rejects nonconstant interface-instance array selections during elaboration; SoC-level accuracy remains unverified.
- A sole unconditional blocking `always_comb` assignment between resolved integral nets or constant selects now carries `direct` ordinal bit ranges. Conditional, overwritten, compound, and legacy `always @*` assignments remain directed `approximate` dependencies, including modport member inputs and generated-scope references to parent nets. Structurally resolved guarded `if/case` copies also expose positional `approximate` ranges; a coarse may-flow edge remains where later casts or aliases need transitive reachability. Compile-time-known `if`, `case`, `casez`, and `casex` select only the active branch, including whole-interface member use; runtime ranges still do not prove branch reachability. Uninstantiated generate branches are skipped. Direct constant and elaborated generated-bank indexed `+:`/`-:` slices, constant-indexed integral unpacked-array elements, nested constant-indexed packed-array elements and bits (also inside constant-indexed unpacked elements and packed-struct fields), whole packed-array ports, and positional concatenations (up to 4,096 bits) carry ordinal bit ranges across simple assignment chains; arithmetic leaves and branch controls remain approximate. Nonconstant interface-instance array selection is rejected during slang v10 elaboration; fixed and genvar-selected lanes are covered by small fixtures. Nonintegral array elements, arbitrary casts, and full branch-sensitive dataflow remain incomplete.
- Runtime selects such as `bank[i].lo`, `x[i +: 4]` and `x[i -: 4]` can produce positional `approximate` edges for each candidate data slice. The index adds a separate control edge without bit ranges. This covers fixed-size packed and unpacked arrays, packed structs, port connections and combinational writes. The [report schema](docs/schema/connect_report.md) describes expansion limits and fallback behavior.
- Equal-width ternary arms with resolved input ranges add positional `approximate` may-flow for both runtime branches; a compile-time-known branch uses only the selected arm. These edges do not prove selector reachability.
- Simple implicit width changes and explicit size casts of a directly resolved integral signal retain low-bit correspondence: unsigned extension adds constant high bits, signed extension repeats the source sign bit, and truncation drops high bits. An unsigned concatenation inside a size cast also preserves its retained operand lanes. Width-changing type casts that also change signedness, casts changing two-state/four-state representation, and computed cast operands remain approximate. Width- or state-changing conversions do not create a contradictory range-free `direct` alias. A net narrower than both module ports it joins (or an explicit size cast of it in one connection) passes only its low bits: the connection maps those bits, names the net under `narrowing`, and each driver's loss through the net is reported once as an `ERROR` truncation (`Truncation: 8 bits → 4 bits through net 'top.n', bits [7:4] lost`), however many sinks it feeds.
- A constant part-select narrower than an ordinary port keeps its position. For example, an 8-bit output driving `n[7:4]` sends output bits `[3:0]` to bits `[7:4]` of a sink reading all of `n`. The lost output bits are a truncation. Reading `n[7:4]` into an 8-bit input instead extends the selected four bits. An explicit size cast to the input width or constant padding such as `{4'b0, n[7:4]}` avoids an implicit-extension warning.
- A whole copy such as `assign s = a; assign y = s;` preserves the positions of separately driven slices of `a`, including when `s` is a packed struct. Selecting a field after the copy retains its offset within the original vector.
- `UNDRIVEN_INPUT` checks the bits consumed at a module input or a register's D input. For example, if only `s.lo` has a driver, both `wire [7:0] y = s;` feeding a port and `always_ff @(posedge clk) q <= s;` expose missing bits `[7:4]`. The register finding names `q`. A clocked write drives Q and ends the combinational path.
- Coverage follows sole, position-preserving writes through child outputs, fixed concatenations, packed assignment patterns and constant-indexed packed or unpacked arrays. The limit is 4,096 bits per declaration. A simple combinational `for` loop copying individual bits can run for up to 4,096 statically evaluated iterations. Independent field writes and XOR with a known integer literal can preserve driver coverage even when the connection is marked `approximate`. A runtime write can drive any candidate bit. A runtime read reports a missing bit only when every candidate lacks a driver there. Overlapping writers, external inputs, variable initializers and implicit pulls can stop propagation.
- `--trace` carries the selected bits through single-driver port copies and shows the width that flows. Unknown mappings retain whole-port dependencies. `--fail-on-diff` detects newly undriven bits on an existing input, including a gap that moves without growing.
- Clock/reset analysis in `conn` mode remains name-based heuristic analysis, not semantic domain analysis.

### CDC mode

- cdc analyzes only the design hierarchy under `--top`. Other modules in the sources are elaborated, but their flops, clocks and crossings are not reported.
- A port is taken as a clock by name when its name has `clk`, `clock` or `ck` as a word of its own, set off by `_` (`clk_a`, `a_clk`, `sys_clock`; not `aclk` or `clka`). Any other signal on a flop's event control is still a clock, and crossings from or to it get a "non-standard clock naming convention" note in their recommendation. The name does not change the relationship svlens assumes: two clocks with different sources default to `asynchronous`. Explicit constraints and structurally recognized clock gating can change the classification. A clock YAML `domain_groups` entry matches clocks by source name (the report's `Source` column), including a clock found only on a flop's event control (`aclk`); when two sources share a name, it takes the first.
- A flop is reported by the path of the scope whose always block writes it, then its variable name. Generate scopes are named as in SystemVerilog hierarchical names: `g_a`, a loop entry `g_ch[0]`, and `genblk<n>` for an unlabeled block, so same-named flops in two loops stay apart. A module-level variable written in a generate block is one flop per writing scope (`q[i]` in loop `g_ch` is `top.g_ch[0].q`, `top.g_ch[1].q`); a read of it is fed by the flops that write the bits it reads, also in the module body or a generate scope that writes other bits of it, in a scope nested inside one, and through a module-level assign; only the bits the reading scope writes come from its own flop. A child instance in a generate scope that writes part of the variable, with the variable or a slice of it on an input port, is still fed by that scope's flop alone, so crossings from the other writers are missed. Waivers written with `genblk<slot>` for a loop entry (before v0.4.0) no longer match.
- A low-latched gate holds its enable while the clock is high (`always_latch if (!clk) held = en;`, then `assign gclk = clk & held;`). For matching edges traced through direct aliases, ports and these gates to one clock, CDC keeps the domains distinct and reports `gated` / low-severity `INFO`. Use `--ignore-gated` to omit these rows. A shared root label or cell name alone is insufficient. A divider starts a separate branch. Clock skew, enable timing and data stability still need review.
- CDC follows fixed bit and packed-field clock selects, clock aliases, and flops in instance arrays. It tracks `if` and `case` controls as well as runtime indices, including through combinational blocks. A control-only dependency can expose a crossing or extra fanout. Copying the selected data into another flop does not synchronize the selector.
- A `handshake` requires single-bit request and acknowledgement chains in opposite directions. The acknowledgement must depend on the synchronized request, except for the paired endpoints of the same `prim_sync_reqack` instance. This structural check does not prove the protocol.
- Synchronizer stages (`sync_stages`, compared against `--sync-stages`): the capture flop and the flop it feeds directly, with no logic in between and no other data read, form the recognized pair (stages 1 and 2; the second flop may be enabled, written in `case` items, or read only part of the capture flop). From the third stage on, a flop counts only when it is fed directly by the previous stage (same width, previous stage driving no other flop) and is a plain copy of it: on every pass through its always block, outside the branch its recognized asynchronous reset runs, every bit is written; the last write to each bit either copies the same bits of the previous stage unchanged or sets a constant; and every bit is copied on some pass. The last write wins: `s3 <= s2; s3[0] <= 1'b0;` is not a stage, and neither is `s3 <= s2; s3.a <= 1'b0;` (a write to a packed struct member writes that member's bits). svlens follows if/else, case items (with their default; without one, the pass on which no item matches writes nothing), constant conditions, for loops with constant start, stop and step, and foreach loops over fixed ranges (up to 1024 iterations). A loop svlens cannot count, break/continue/return/disable, or a user task or function called as a statement makes the flop no stage; system tasks such as `$display` do not. A flop left out of its recognized asynchronous reset branch still counts (it holds only during that reset). A flop left out of a synchronous reset or clear branch holds like an enabled flop and does not count. A synchronous reset or clear to a constant in the stage's own writes is allowed. The full counting rule is in [`docs/cli-help.md`](docs/cli-help.md#--sync-stages).
- Flops written only inside `case` items or `for`/`foreach` loop bodies of an `always_ff` are detected as flops, so their crossings are reported.
- Combinational logic in front of a crossing with no synchronizer (including a pure `assign` alias) keeps the `Ac_cdc01` VIOLATION (severity `high`); its recommendation adds `[Ac_cdc02, Ac_glitch01] combinational logic also feeds this crossing: register the value in the source domain before synchronizing it`. Only logic in front of a recognized synchronizer is an `Ac_cdc02` CAUTION.
- Runtime reads and writes include address and data dependencies. Separate clocked writers of the same dynamically addressed memory retain their own clocks. CDC considers all possible rows without solving address expressions. For arrays of vectors or packed structs it can isolate bits and fields across up to 256 rows and falls back to the whole array above that limit.
- For packed fields or fixed vector slices written by separate clocked blocks, a whole read collects the source clocks of all contributing bits. A partial read uses only overlapping writes. A block that writes part of a vector can have a slice-qualified FF name such as `data[7:4]`.
- In the capturing module, connectivity resolves names through port connections, flop outputs, assigns, net declaration assignments (`wire w = a ^ b;`) and writes in `always_comb` / `always_latch` blocks. It skips constant-false branches and adjacent whole writes overwritten unconditionally. When that finds no source flop, it walks the elaborated hierarchy: expressions in input port connections; assigns, net declaration assignments and combinational always blocks (`always_comb`, `always_latch`, level-sensitive `always`) in any instance or generate block; logic behind a child output port; and child outputs connected to a slice of a parent bus. Drivers are tracked by declaration and by bit. A reader of some bits of a net, or of a packed struct member, is fed only by the drivers of those bits: selects, concatenations, replications and conversions pass bits through, and any other operator is logic. Same-named nets in different generate blocks are distinct. A function call reads its arguments (`$bits`-like queries excepted). Paths through logic are marked combinational. Unary, binary and `inside` expressions in the capturing block count as logic. CDC follows simple local blocking temporaries assigned in full before use. More general procedural dataflow can be conservative. A call also reads what the called function's body reads from outside it (nested calls included), resolved where the function is declared; bodies of package, class and interface subroutines are not followed. A task's output arguments are writes.
- Finite positive SDC periods are recorded as timing context in `domains[*].period_ns` and propagate through uniquely resolved `create_generated_clock` divide/multiply chains, even when a child is declared before its master. Unknown domain periods are `null`. Recognized unconditional or reset-only RTL toggle dividers inherit a scoped master period; enabled toggles need explicit SDC timing. These periods can add an `Ac_cdc08` review hint for fast-to-slow related clocks; they do not establish a safe capture window or change the structural crossing category. Invalid, ambiguous, or cyclic generated masters remain unresolved. A matching SDC `set_false_path` is reported as a timing exception but never waives or downgrades a CDC crossing. `-physically_exclusive` and `-logically_exclusive` clock groups label the declared relationship but leave an unsynchronized crossing at `CAUTION` for mode-transition review (`--strict` gates it). Generated `cdc_constraints.sdc` contains review comments only, because neither a CDC waiver nor a detected synchronizer determines a sign-off timing exception or delay value.
- `set_clock_groups` accepts static brace lists and static `[get_clocks name]` / `[get_clocks {name ...}]` groups. `[get_clocks -include_generated_clocks name]` expands only generated clocks with a uniquely resolved `master` chain from a literal root name. Missing or ambiguous names and overlapping groups skip the entire relationship with a CLI warning. Other Tcl options, wildcards, and dynamic selectors are not evaluated; a command containing one is skipped as a whole with a warning.
- One finite positive clock-to-clock `set_max_delay` for an exact directional pair is exposed as a declared constraint in CDC JSON/Markdown. It never changes CDC category and is not measured path delay. Multiple matching limits or ambiguous clock names are marked ambiguous; malformed, pin-targeted, or path-filtered commands are skipped with a CLI warning. Timing exception precedence and physical delay remain for STA to verify.
- `Ac_cdc08` remains a review hint: fast-to-slow related-clock periods and conditional wide-bus capture controls are surfaced, but data stability, enable synchrony, phase, and path delay are not proven.
- Data captured under a synchronized enable is INFO `mux_sync`: every load of the capture flop happens only while a stage at least `--sync-stages` deep (never the first) of a recognized synchronizer, carrying a signal from the data's own domain, is 1 (an `if` true branch, a `q <= c ? a : q` hold, or one side of `&&` / `&` in that condition), or on an edge of it (`s != t`, t the next stage), and every other signal the load conditions read is a settled destination-domain flop (not a crossing's capture flop or a synchronizer stage before `--sync-stages`). The protocol must hold the data stable until the enable arrives; svlens does not check that. An unsynchronized enable, the synchronizer's first stage, an enable from a third domain, an `else` / `case` / `||` / `!` use, or a term that is a net or a port leaves the `VIOLATION`.
- An unsynchronized multi-bit asynchronous crossing remains a `VIOLATION`, but recommends a coherent bus-transfer scheme (such as a bundled-data handshake, async FIFO, or validated Gray-coded protocol) instead of independent per-bit 2FFs. This is guidance, not proof that any existing control/data protocol is safe.
- An unsynchronized single-bit crossing also remains a `VIOLATION`; its recommendation first asks to verify the clock relationship and whether the signal is a stable level or an event. A 2FF chain is a candidate for a level held across destination samples, while a pulse/toggle transfer protocol may be needed for an event. The analyzer does not prove those assumptions or prescribe a synchronizer for a mode-dependent clock path.
- `Ac_cdc09` matches clock-as-data fan-in against nets within the owning module scope and reports the resolved hierarchical source path, including a direct clock-to-renamed-data-port connection. Unsupported/conditional port aliases may be missed rather than matched by a coincidental name in another instance.
- Direct clock aliases traverse simple assignments, module ports, clock-named struct fields, and instantiated generate scopes even when consumers precede producers. Width- or two-state/four-state-changing casts are not treated as transparent aliases. Conditional muxes and non-direct generated-clock logic remain incomplete. Gate/divider provenance does not make their output the same local domain as the input.
- Connection reports count positional bit-flow gaps for concatenations and bit selections that cannot be mapped exactly (including assignments wider than 4,096 bits). JSON gives reason counts and up to four source-located examples per reason; these are elaborated assignment instances, not missing-connection counts or a correctness verdict.
- CDC JSON distinguishes local clock domains from top-clock root provenance. The latter can follow recognized one-input gates/dividers but is metadata only; equal roots do not waive a crossing.
- Generated-block FFs prefer the nearest scoped clock net before any global same-name fallback. Unresolved external/mux clocks remain distinct rather than being merged by a leaf name.
- A declared generated clock can follow an SDC `get_pins` child output to its connected parent signal; it does not override unrelated same-named ports.
- `--format html` writes a self-contained CDC crossing explorer with module/category filters and a signal trace panel.
- `Ac_cdc12` is a quasi-static hint based on names or empty FF fan-in. `Ac_cdc10` requires a unique hierarchical FF driver reached from an undeclared clock origin through direct assignments or directed ports; a same-named FF in another instance is not treated as its driver. Instance-scoped inferred clocks stay separate when siblings reuse a signal name. Top-level data-as-clock inputs remain naming hints because a non-clock name alone does not establish their source or timing intent. Full RDC analysis is absent.
- `Ac_cdc06` traces an asynchronous reset backward through direct assignments, directed module ports (including reset-named packed-struct fields and a fixed-selected bit feeding a scalar reset), exact hierarchical references, and simple one-bit `~`/`!` inversions, including a sole unconditional `always_comb` assignment or scalar mux input. A selected bit can name its unique aggregate FF driver or the separate FF driving that indexed output bit; other bits are not conflated, while duplicate FF paths and dynamic selectors remain unresolved. Clocked packed-struct member assignments produce an FF node at the member path with its declared width, and member reads can feed CDC FF edges. Inversion and selected-bit edges are reset-only and never merge clock domains; wide inversions, conditional or multiply assigned procedural resets, and conflicting driver/polarity paths remain unresolved. `reset_usage` exposes a unique driver and polarity when proven, or structural `conditional_muxes` routes through recognized two-input reset muxes. Immediately connected mux signals are distinguished from computed-expression dependencies; structurally traced input FFs are labeled as branch candidates with input-relative inversion parity, not output drivers. Conflicting candidate parity is marked ambiguous. Width- or state-changing casts are not direct paths. A runtime/unknown mux selector blocks a unique FF driver claim. An elaboration-time 0/1 selector follows only its chosen input, which must independently resolve to a unique FF; another alias cannot supply that proof. The HMAC scan-mode path remains driver-unresolved, and no deassertion timing or RDC safety is proven.
- A connected, two-clock `prim_sync_reqack_data` port signature produces bidirectional CAUTION records for integration review; the primitive's internal synchronization is not verified by this recognition.
- `--emit-sva` emits covers for eligible unsynchronized violations, and stage-transfer assertions for flop chains (`two_ff`, `three_ff`, `n_ff`) that check each counted stage up to the first one that is not a pure capture (an enable, logic on the data, a later write overriding part of the copy: a bit, a slice or a packed struct member), whose copy condition svlens cannot state (a case item, a multi-bit or compound test, a signal the block writes with a blocking assignment, or another event of the sensitivity list such as an asynchronous control not recognized as a reset, e.g. `por_n`), or that changes width or fans out (at least two stages). Stages under a 1-bit synchronous reset or clear are checked on the clock edges where it is inactive, using an antecedent sampled at the edge: `!srst |=> (s2 == $past(s1) && s3 == $past(s2))`. The recognized asynchronous reset stays `disable iff`. The id suffix `_<N>ff` is always the chain's `sync_stages`, and a `// Checks stages 1-K of this N-stage chain` comment says when fewer stages are checked. It also emits a Gray-pointer transition assertion for verified `prim_fifo_async` crossings, and a pointer-hold assertion when that primitive's relevant one-bit ready/valid ports are connected. It also emits an ACK-requires-REQ contract for verified `prim_sync_reqack` request paths and a direction-specific data-hold contract for fully connected `prim_sync_reqack_data` instances with checked parameters and `DataReg=0`. JSON links all generated IDs. Generic handshake liveness, FIFO full/empty correctness, and data-transfer safety assertions are not generated; these properties do not prove metastability or CDC safety.
- Generated SVA uses AST declaration paths for FF/reset references and scoped clock paths. Compile its assertion module alongside the design top; review simulator binding and assumptions before treating any property result as proof.

### Metrics mode

- Cones follow continuous assigns, input/output/inout port connections (including instance arrays), generate blocks, `always_comb`/`always @*`/`always @(a or b)` and `always_ff`/`always @(edge)` blocks. if/else, casez and casex become mux chains, a case whose items are distinct constants becomes one N-input mux, and for loops with elaboration-time bounds are unrolled up to `--max-for-unroll`. A read sees earlier writes in the same block, including bit writes; a read after part writes that cover the whole variable (such as `f[3:0] = ...; f[7:4] = ...`, or `rev[i] = ...` for every `i`) does not read its value from before the block.
- FF dependencies follow fixed packed slices through equal-width copies, including `wire` declaration assignments. Reading one field from a copied struct excludes drivers confined to a different field. Runtime selections retain index inputs and possible writers, including when a fixed address also has a driver. Dynamic selections and general expressions can still include all input bits.
- A register's ff_d root is named after the register: a `<=` target of a register block, or an `=` target whose held value is read. A synchronous reset or enable is a mux select; an asynchronous reset branch is excluded. Variables of unnamed begin/end blocks are named `unnamedblk<N>.<var>`.
- Function calls are inlined when the function has only input arguments, returns only at its end, assigns only its own variables (also through the subroutines it calls) and is declared in the calling module, a package or `$unit` (not in an interface); one outermost call inlines at most 65536 nodes and calls, and the whole design at most 524288 (later calls are not inlined; unsupported kind `inline_budget`). A task or function called as a statement that writes no signal is ignored. Calls of other functions, system functions and task calls make the roots they reach approximate, and so do the signals they write. A call that is not inlined depends on its arguments and on the signals its body reads; an interface subroutine reads the interface instance's signals.
- A function variable that every path assigns, whole or by parts that together cover it (a default followed by a conditional override), stays exact. Bits that some path leaves unassigned are an unknown value, not a source input: the root is approximate, with a `function_call` event `function F inlined approximately: it reads F.V before writing it`.
- Writes through modports and hierarchical paths, and interface subroutines called through a modport, write the interface instance's signal (`bus.data`, `bus.q`); an `always_ff` write through a modport gives an `ff_d` root named after the interface register. Reads through interface ports or hierarchical references stay approximate, but their cones continue into the named signal, and a constant part or packed-struct field select (`b.data[7:4]`, `b.req.addr`) reads only that part.
- An inout connected to a concatenation is linked slice by slice (the port must be declared `[W-1:0]`); otherwise it is linked as a whole and reported as `inout_concat`.
- `--max-depth N` (default 65536) counts logic levels (the `logic_depth_est` unit): logic more than N levels from the root is cut and reported as `depth_limit`, so long unrolled chains need a higher limit.
- `always_latch`, while/repeat/foreach loops, run-time-bound or over-limit for loops, incomplete sensitivity lists, reads through interface ports or hierarchical references, and unpacked struct members leave the cone approximate and are listed in `unsupported[]` with file:line and the affected roots.
- Roots report maximum extracted-graph fanout and an uncalibrated operator-weighted gate-cost proxy. Calibrated gate-count estimates and video-pipeline classification are not reported.
- `all` mode forwards every metrics option with the `--metrics-` prefix (see `svlens help metrics`); the metrics report is always JSON, and `--metrics-format` other than `json` is rejected.

---

## Project layout

```text
include/sv-cdccheck/    Imported CDC public headers
src/                    Connectivity + unified CLI + shared frontend
src/cdc/                CDC implementation
src/metrics/            Metrics engine (TransformExtractor, ConeAnalyzer, Normalization, BaselineDiff)
tests/                  Catch2 tests + shell integration tests
tests/sv/metrics/       Metrics SV fixtures
tests/cdc/              CDC golden and CLI-usage fixtures
python/                 CLI-backed Python API package
vscode/                 On-demand VS Code diagnostics extension
scripts/                setup-deps.sh, package-release.sh, report_convert.py
examples/styles/        Convention YAML examples (lowrisc.yaml)
packaging/              Homebrew formula template, install-time doc link rewriting
bench/                  OpenTitan and PULP AXI benchmark harnesses
fuzz/                   Fuzz targets
docs/                   User docs; docs/schema/ holds the JSON schema contracts
```

## Output schema documentation

- [`docs/schema/connect_report.md`](docs/schema/connect_report.md)
- [`docs/schema/cdc_report.md`](docs/schema/cdc_report.md)
- [`docs/schema/metrics_report.md`](docs/schema/metrics_report.md)
- [`docs/schema/svlens_summary.md`](docs/schema/svlens_summary.md)
- [`docs/report-integration.md`](docs/report-integration.md) for SARIF and PR-summary conversion
- [`docs/user-rules.md`](docs/user-rules.md) for user-defined name checkers

---

## Validation

```bash
ctest --test-dir build --output-on-failure
```
