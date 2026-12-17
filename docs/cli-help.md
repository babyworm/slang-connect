# svlens CLI reference

This page is the reference for the command-line contract shared by every
mode: help pages, option syntax, exit codes, error messages, filelists, and
`svlens all`. Per-mode option lists are in the help pages themselves
(`svlens help <mode>`); this page explains the rules behind them.

- [Help pages](#help-pages)
- [Option syntax](#option-syntax)
- [Exit codes](#exit-codes)
- [Error messages](#error-messages)
- [Source files and filelists](#source-files-and-filelists)
- [conn reference](#conn-reference)
- [cdc reference](#cdc-reference)
- [metrics reference](#metrics-reference)
- [svlens all](#svlens-all)

## Help pages

- `svlens --help` -- usage lines for every mode, quick-start examples, the
  exit-code summary, the product boundary, and a docs pointer
  (`<prefix>/share/doc/svlens/`, the release archive's `docs/`, and
  <https://github.com/babyworm/svlens/tree/main/docs>)
- `svlens help conn` / `svlens conn --help` -- connectivity options and contract
- `svlens help cdc` / `svlens cdc --help` -- CDC options and contract
- `svlens help metrics` / `svlens metrics --help` -- metrics options and contract
- `svlens help all` / `svlens all --help` -- combined-run contract
  (`both` remains an alias of `all`)
- `svlens --version` / `svlens <mode> --version` -- `svlens <version>` or
  `svlens <mode> <version>`

Every mode page has the sections `Usage`, `Required`, `Common`, `Outputs`,
`Examples`, `Exit Codes`, `Limitations` and `Notes` (metrics adds
`Metrics-specific`), and lists `-h, --help`. The usage lines are the same in
the root help and in each mode's page:

```text
svlens conn [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}
svlens cdc [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}
svlens metrics [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}
svlens all [OPTIONS] [--conn-* ...] [--cdc-* ...] [--metrics-* ...] --top <module> {-f <filelist> | <SV_FILES...>}
svlens help [conn|cdc|metrics|all]
```

An unknown mode or help topic, or `svlens` with no arguments, prints the
error and the usage on stderr and exits 255. `svlens <mode>` with no
arguments prints `svlens <mode>: error: no input given (see 'svlens help
<mode>')` and exits 255. Help printed because of an error always goes to
stderr; requested help goes to stdout.

## Option syntax

- An option that takes a value accepts `--name value` and `--name=value`
  in every mode (`--top=soc_top`, `--format=json`, `--output=reports`).
- A single-value option (`--top`, `-o/--output`, `--format`, `--sdc`,
  `--waiver`, `--sync-stages`, `--baseline`, ...) may be given once.
  Repeatable options say so in their help (`--sync-cell`,
  `--glitch-free-mux-cell`).
- An empty value (`--top ""`, `-o ""`, `--expect "$UNSET_VAR"`), including a
  value written `<option>=` with nothing after `=` (`--top=`, `-U=`,
  `--timescale=`), is an error, not a missing option, so a CI script with an
  unset variable fails closed. This holds for the slang options below too:
  `-I ""`, `-y ""`, `-v ""`, `-U ""`, `-D ""`, `--libext ""`,
  `--suppress-warnings ""`, `--std ""` and `--timescale ""` (for example
  `-I "$INC"` with `INC` unset) stop the run.
- A value option at the end of the command line, or followed by another
  option, has no value and is an error. A value that starts with `-` and a
  digit (`-o -1`, `--depth -1`) is a value.
- Numeric values must be whole numbers in range: `--sync-stages` at least 2;
  metrics `--max-depth`, `--lane-min-width`, `--max-for-unroll` and `--topk`
  at least 1; conn `--depth` at least -1; none above 2147483647.
- Options svlens does not know are passed to slang (`-I`, `-D`, `--std`,
  `-v`, `-y`, `--timescale`, `--ignore-unknown-modules`, ...). An option that
  slang does not know either is an unknown option, so a typo still stops the
  run.
- slang options use the same wording as svlens options. A single-value one
  given twice (`--std`, `--timescale`) is `<option> given more than once`,
  an unknown one is `unknown option '<option>' (see 'svlens help <mode>')`,
  and an empty value is `<option> requires a non-empty value`. The option is
  named without the `=value` it was given with: `--timescale given more than
  once`, not `--timescale=1ps/1ps given more than once`, and
  `unknown option '--bogus'` for `--bogus=1`. Repeatable slang options
  (`-I`, `-D`, `-y`, `-v`, ...) may be given more than once.
- The exact wording of each of these errors is in
  [Error messages](#error-messages).
- Precedence: a help request wins over every other problem, then a version
  request, then errors. `svlens cdc --sync-stages --help` shows the help, and
  `svlens all --version --top` prints the version and exits 0. In `svlens all`,
  `--conn-help`, `--cdc-help` and `--metrics-help` show the `svlens all` help
  (run `svlens help conn` for conn's own option list).

## Exit codes

This is the one place that states the exit-code contract; the help pages
repeat it per mode.

| Mode | 0 | 1-254 | 2 | 255 |
|---|---|---|---|---|
| `conn` | no counted finding | number of counted findings, capped at 254 | -- | error |
| `cdc` | no VIOLATION (and no CAUTION with `--strict`) | number of VIOLATIONs, plus CAUTIONs with `--strict`, capped at 254 | -- | error |
| `metrics` | analysis completed | -- | a root regressed and `--fail-on-regression` was given | error |
| `all` | every analysis returned 0 | the largest of the three analysis exit codes | (metrics regression) | error |

- **conn counted findings** are active issues at or above `--fail-on`
  (`error`, `warn`, `info`, `none`; default `info`, which counts every active
  issue; `none` counts none), plus, with `--fail-on-diff`, every added,
  removed or changed connection and every new issue in the `--diff`
  comparison. Waived issues never count.
- **cdc counts** VIOLATION crossings; `--strict` adds CAUTION crossings.
  CONVENTION, INFO and WAIVED crossings never count.
- **metrics** has no count: it exits 2 only for a regression under
  `--fail-on-regression`.
- **all** returns the largest of the conn, cdc and metrics exit codes, so a
  metrics regression (2) can be hidden by a larger conn or cdc count; read
  `conn_exit_code`, `cdc_exit_code` and `metrics_exit_code` in
  [`svlens_summary.json`](schema/svlens_summary.md) when the difference
  matters.
- **255 means svlens could not do the job**: an unknown option, a missing,
  empty, repeated or out-of-range value, an input file that is missing,
  unreadable, empty where content is required, or malformed, a compile or
  elaboration failure (including an unknown `--top`), an output directory
  that cannot be created, a report that cannot be written, or a current
  directory that is no longer accessible. An error message on stderr names
  the cause. Usage, input-file and output-directory errors are found before
  anything is compiled or written.
- `--help` and `--version` exit 0.

Exit codes 1-254 are counts, not error codes, so CI can treat `255` as "the
tool failed" and anything else as "the tool ran". The cap keeps a count of
255 or more from looking like a tool failure.

## Error messages

svlens's own error and warning lines start with `svlens <mode>: error:` or
`svlens <mode>: warning:` (`svlens all:` in `svlens all`, `svlens: error:`
for the root dispatcher), and every error exits 255. The same problem is
worded the same way in every mode:

| Problem | Message |
|---|---|
| A single-value option given twice | `svlens <mode>: error: <option> given more than once` |
| A value option with no value (last on the command line, or followed by another option) | `svlens <mode>: error: <option> requires a value` |
| An empty value (`--top ""`, `--top=`, `-o ""`) | `svlens <mode>: error: <option> requires a non-empty value` |
| An option neither svlens nor slang knows | `svlens <mode>: error: unknown option '<option>' (see 'svlens help <mode>')` |
| No `--top` | `svlens <mode>: error: --top <module> is required (see 'svlens help <mode>')` |
| A number that is not a whole number, or is below the option's minimum (`--depth`, `--sync-stages`, `--topk`, ...) | `svlens <mode>: error: <option> requires an integer >= <minimum>, got '<value>'` |
| A whole number above 2147483647 for one of those options | `svlens <mode>: error: <option> '<value>' is out of range (maximum 2147483647)` |
| A value outside the option's fixed set (`--format`, conn's `--fail-on`, metrics' `--roots`) | `svlens <mode>: error: invalid <option> '<value>' (expected <a>, <b>, or <c>)`; `svlens all` adds why for `--metrics-format`: `invalid --metrics-format 'md' (expected json); svlens all writes the metrics report as JSON only (...)` |
| An unknown mode or help topic | `svlens: error: unknown mode '<name>' (expected conn, cdc, metrics, or all)`, or `unknown help topic '<name>' (...)`, followed by the usage |
| An input file that does not exist | `svlens <mode>: error: <option> '<path>': cannot open file` |
| An input file that exists but cannot be read | `svlens <mode>: error: <option> '<path>': cannot open file: <OS reason>`, for example `cannot open file: Permission denied` or `cannot open file: Is a directory` |
| An input file with bad content | `svlens <mode>: error: <option> '<path>': <reason>` |
| An output directory that cannot be created | `svlens <mode>: error: cannot create output directory (-o) '<dir>': <reason>` |
| The current directory was deleted | `svlens <mode>: error: current directory is not accessible: <reason>` |

- `<option>` is the option as typed: `-o` or `--output`. In `svlens all` an
  analysis option is named with its prefix, for example
  `--cdc-format given more than once` or
  `--conn-waiver 'w.yaml': cannot open file`. A prefixed option the analysis
  does not have also names the analysis: `svlens all: error: unknown option
  '--conn-bogus' (svlens conn has no option '--bogus'; see 'svlens help
  conn')`.
- Input files are the `-f` / `-F` filelists in every mode; conn's `--waiver`,
  `--expect`, `--convention`, `--user-rules` and `--diff`; cdc's `--sdc`, `--sgdc`,
  `--waiver`, `--cdc-config` and `--clock-yaml`; and metrics' `--baseline`.
  All of them are checked before any source is compiled.
- The unknown-option message also covers options that reach slang's own
  parser: pass-through options on the command line and options inside a
  filelist. When the option came from a filelist, a `hint:` line says so and
  shows how to skip it with `--cmd-ignore` (see [Directives](#directives)),
  and a closing `svlens <mode>: error: invalid compiler option (slang's error
  is shown above)` line follows the hint.
- The output directory is checked with the options, before compiling, in
  every mode, and nothing is written when it fails. A file in the way -- a
  file, a path under a file (`file/sub`) or a file written with a trailing
  slash (`file/`) -- fails with `Not a directory`; a parent that cannot be
  created fails with the operating system's reason. `svlens all` checks the
  root and its `conn/`, `cdc/` and `metrics/` subdirectories first.
- A source file that slang cannot read is one line:
  `svlens <mode>: error: '<path>': <reason>` (for example
  `No such file or directory`).
- A compile or elaboration failure ends with `svlens <mode>: error:
  compilation failed with N error(s); see the diagnostics above`. An unknown
  `--top` ends with `svlens <mode>: error: top module '<name>' not found in
  the compiled sources (...)`.

### Check order

When a command line has more than one problem, svlens stops at the first
one, found in the same order in every mode:

1. the syntax of svlens's own options: a missing, empty or repeated value, a
   flag given a value (`--strict=1` is `--strict does not take a value`),
   `-f` / `-F` without a filelist, and in `svlens all` an unprefixed or
   unknown analysis option;
2. a value the parser reads as it goes: `--depth`, `--sync-stages` and the
   numeric metrics options (`--topk`, `--max-depth`, ...);
3. a missing `--top`;
4. the other option values (`--format`, `--fail-on`, `--roots`, ...);
5. the output directory (`-o`);
6. the input files named by options (`--waiver`, `--sdc`, `--baseline`, ...);
7. while compiling: the `-f` / `-F` filelists, then the options passed to
   slang. slang's option problems (an unknown option, a missing, empty or
   repeated value) are all reported at once, one line each.

`svlens all` checks every analysis's options and `-o` before any analysis's
input files, in the order conn, cdc, metrics. One exception: `svlens all`
checks `--metrics-format` and the output root (`-o`) before conn's and cdc's
option values.

Examples: `svlens conn a.sv --top top --depth x --depth 1` reports `--depth
given more than once`; `svlens metrics a.sv --top top --topk 0 --roots`
reports `--roots requires a value`; `svlens cdc a.sv --format bogus` (no
`--top`) reports `--top <module> is required (see 'svlens help cdc')`;
`svlens all a.sv --conn-depth x` (no `--top`) reports `--conn-depth requires
an integer >= -1, got 'x'`; and `svlens all a.sv --top top --conn-waiver
nope.yaml --cdc-format bogus` reports the invalid `--cdc-format`, not the
missing waiver. `svlens all a.sv --top top -o <file> --conn-format bogus`
reports the `-o`, while `svlens conn a.sv --top top -o <file> --format bogus`
reports the format.

### Other stderr lines

Other lines on stderr do not start with `svlens <mode>: error:` or
`warning:`:

- Before that last line, a compile failure prints slang's located
  diagnostics: `file:line:col: error: message` (and slang's `note:` lines)
  with the source line and a caret. A diagnostic without a location gets the
  `svlens <mode>: error:` prefix. Only errors are shown; held-back warnings
  are counted in `note: N warning(s) not shown; svlens prints only errors when
  compilation fails`. slang's `--diag-*` and color options apply.
- `hint:` lines go with an error and suggest a fix: a filelist path that
  exists only from the current directory (printed while the filelist is
  read, so it can come before the error line), a path to quote, a filelist
  option to skip with `--cmd-ignore`, or the slang option
  `--ignore-unknown-modules` for a module or interface that has no definition
  (vendor IP, black boxes).
- `svlens metrics --fail-on-regression` reports a regression with
  `svlens metrics: N root(s) regressed vs baseline '<path>'
  (--fail-on-regression, exit 2)` (`svlens all: ...` in `svlens all`). It is
  not an error: the exit code is 2, and the reports are written.

## Source files and filelists

Give sources as positional files (`svlens conn top.sv sub.sv --top top`) or
through filelists (`-f` / `-F`). Use filelists for real projects.

**svlens reads filelists itself.** It expands `-f` and `-F` before slang
sees the command line, so the rules below are svlens rules, not slang's or a
simulator's.

### Paths

- A `-f` / `-F` argument **on the command line** is relative to the current
  directory.
- Every relative path **inside a filelist** -- source files, `-I` /
  `+incdir+` directories, `-y` / `-v` paths, path-valued pass-through options
  (`--isystem`, `-C`, `--libmap`, `--suppress-warnings`,
  `--suppress-macro-warnings`) and nested `-f` / `-F` filelists -- resolves
  from the directory of the filelist that contains it. This holds for `-f`
  and `-F` alike and at every nesting level.
- `-F` is identical to `-f` in svlens; it is accepted for slang/VCS
  command-line compatibility.
- This differs from slang's own `-f` (and VCS `-f`), which resolve entries
  from the current directory, and from tools where only `-F` is
  filelist-relative. A filelist written for those tools with paths relative
  to the project root must be rewritten relative to its own directory, or
  use absolute or `$VARIABLE` paths.
- When a path does not exist from the filelist's directory but does from the
  current directory, svlens prints a `hint:` that names the filelist's
  directory.

Example: with `my_soc/rtl/filelist.f`, run from `my_soc/`:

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

```bash
svlens conn -f rtl/filelist.f --top soc_top
```

### Syntax

- Entries are whitespace-separated tokens; a line may hold several.
- Double quotes group a token: `"my dir/a.sv"`. A backslash escapes a blank:
  `my\ dir/a.sv`.
- For compatibility with one-path-per-line filelists, an unquoted line of
  plain paths whose blank-separated pieces do not all exist, but which names
  an existing file as a whole, is read as that one path. Quoting is the
  reliable form: blanks inside `-I` / `-v` / `-y` / `+incdir+` values, or on
  a line that also holds an option, always split. When a source path split at
  its blanks leaves a missing piece and its pieces joined again (or each
  directory in them that contains a blank) exist, svlens adds a hint that
  names just that path and how to quote it, also on a line that holds an
  option: `my dir/a.sv b.sv` and `+incdir+lib my dir/a.sv` both get
  `quote it ("my dir/a.sv")`. A blank inside an option's value (`+incdir+inc
  dir`, `-I inc dir`, `-v my lib.sv`, `-y my dir`) gets no hint; the errors
  name the pieces it was split into.
- Comments: `//` or `#` at the start of a line or after whitespace (so
  `a.sv//x` and `+define+URL=http://host` are not cut), and `/* ... */`.
- Environment variables: `$VAR`, `${VAR}` and `$(VAR)` expand from the
  environment. An undefined variable is an error naming the variable and
  `file:line`. Write `\$` for a literal `$` (for example a define value such as
  `\$display`).
- A UTF-8 byte-order mark and CRLF line endings are accepted.

### Directives

svlens handles these itself (relative paths as above):

| Directive | Meaning |
|---|---|
| `-I <dir>`, `-I<dir>`, `--include-directory <dir>`, `+incdir+<a>[+<b>...]` | include directories |
| `-D <M[=V]>`, `-D<M[=V]>`, `--define-macro <M[=V]>`, `+define+<A>[=v][+<B>...]` | macro defines (one macro per `+`) |
| `--std <v>`, `--std=<v>` | language version |
| `-y <dir>`, `--libdir <dir>` | library directory |
| `-v <file>`, `--libfile <file>` | library file: its modules are used only when instantiated, never as extra tops |
| `-Y <ext>`, `--libext <ext>`, `+libext+<ext>[+...]` | library file extensions |
| `-f <file>`, `-F <file>` | nested filelist |

Any other `-` or `+` token is passed to slang unchanged, with its value when
slang's option takes one. slang rejects options it does not know, so
simulator-only flags such as `-sverilog`, `+v2k` or `+lint=all` stop the
run with `svlens <mode>: error: unknown option '<option>' (see 'svlens help
<mode>')`, followed by a `hint:` line saying that the option comes from a
filelist. Skip them with slang's `--cmd-ignore <option>,<number of values>`,
placed before `-f`:

```bash
svlens conn --cmd-ignore -sverilog,0 --cmd-ignore +v2k,0 -f sim/files.f --top soc_top
```

The same `--std` value given on the command line and in a filelist (or in two
filelists) is accepted; different values are an error.

### Filelist errors

These stop the run with exit 255 before any source is compiled, naming the
file (and the parent `filelist:line` for nested filelists): a filelist that
cannot be opened (top-level or nested), an empty `-f` path, a filelist that
includes itself (directly or through others), nesting deeper than 10 levels,
an option without a value or with an empty value (`--std=`, `-D ""`), an
unterminated quote, and an undefined environment variable. `+incdir+` and
`+define+` with nothing after the `+` are ignored, as simulators do.

A filelist follows the input-file wording of
[Error messages](#error-messages): `-f '<path>': cannot open file` when it
does not exist, `-f '<path>': cannot open file: <OS reason>` when it cannot
be read (for example `Is a directory`), `-f requires a non-empty value` for
an empty path, and `-f '<path>': line <n>: <reason>` for a problem inside it,
for example `-f 'rtl/files.f': line 3: --std requires a value` (`-F`
likewise). A nested filelist is named by its own path; when it cannot be
opened, the message adds where it was referenced and what it resolved to:
`-f 'sub/missing.f': cannot open file (referenced from top.f:1, resolved to
'<absolute path>')`. These filelist checks come after the input files named
by options (see [Check order](#check-order)).

## conn reference

Defaults: output directory `./connect_reports/`, `--format all`
(`json`, `md`, `csv`, `dot`, `html` and the stdout table).

### CI gating

- `--fail-on <level>` (`error|warn|info|none`, default `info`) chooses which
  active issues count toward the exit code. `--fail-on error` lets warnings
  and info through; `--fail-on none` never counts issues (use it with
  `--fail-on-diff`).
- `--diff <baseline connect_report.json>` compares connections and issues
  against a reviewed baseline. The comparison is printed and written to
  `connect_report.json` under `diff`. A missing, unreadable or malformed
  baseline is an error (exit 255).
- `--fail-on-diff` (with `--diff`) counts each added, removed or changed
  connection and each new issue. Resolved issues do not count.
- A connection is changed when its status, its ports' widths or its
  connected bits change.
- Issues are matched across runs by type, severity, rule id, port, source and
  dest, with the detail text used only to pair duplicates, so a severity
  change is a resolved issue plus a new one. Source-text findings
  (port `<file>:<line>`) are matched by type, severity, rule id, file (the same
  trailing path components, so `a.sv`, `../a.sv` and `/work/a.sv` match) and
  message, nearest line first. Inserting lines above a finding or running
  from another directory is therefore not a change.
- `-q` writes the reports but prints only a one-line summary.

See [`waiver-baselines.md`](waiver-baselines.md) for the rollout recipe.

### Waivers

`--waiver <yaml>` takes a list of entries:

```yaml
waivers:
  - id: CONN-001                   # optional
    pattern: "soc_top.u_dbg.*"     # glob over the issue's port locator
    type: DANGLING_OUTPUT          # '*', a rule_id, or an issue type
    reason: "debug-only port"      # recommended (optional for conn YAML)
    owner: soc-infra               # optional
    date: "2026-12-10"             # optional
```

Use `source: <exact locator>` instead of `pattern` for an exact match. The
port locator is the issue's `port` field: a hierarchical port path, or
`<file>:<line>` for source-text findings, with the file relative below the
run directory and absolute otherwise, never `../` as typed. Issue
types are `WIDTH_MISMATCH`, `TYPE_MISMATCH`, `DANGLING_OUTPUT`,
`UNDRIVEN_INPUT`, `PROTOCOL_INCOMPLETE`, `CONVENTION`, `EXPECT_MISSING`,
`EXPECT_FORBIDDEN` and `SYNTH_RISK`. Unknown keys and unknown types are
errors (exit 255); a null `type` is an error, not `*`. A conn waiver file that
holds the CDC key `crossing` is rejected with a hint to use `--cdc-waiver` in
`svlens all`. An inline waiver is a source comment on, or on the line above,
the declaration of the issue's port (for connection issues, the driving
output port); its `reason:` is required:

```systemverilog
// svlens: waive DANGLING_OUTPUT path=soc_top.u_bus.o_dbg reason: debug-only port
```

Waived issues never count toward the exit code. They stay in
`connect_report.json` under `waived_issues`, each with the waiver that
matched. A waiver-file entry that matches no issue is warned about on stderr
(`svlens conn: warning: --waiver '<file>': waiver <id or #N> matched no
issue; ...`) and listed under `unused_waivers` and in the Markdown report.
Every entry that matches an issue counts as used, even when an earlier entry
already waived it.

### Convention rules

`--check-convention` runs the built-in `i_` / `o_` / `u_` prefix rules.
`--convention <yaml>` implies `--check-convention` and sets the rules. Only
the prefix rules are on by default (plain `--check-convention`, or a YAML that
sets only prefixes); every other rule runs only when its key is set.
[`examples/styles/lowrisc.yaml`](../examples/styles/lowrisc.yaml) enables
all of them. Unknown keys, wrong value types and invalid regexes are errors
(exit 255).

`clock_pattern`, `reset_pattern`, `parameter_case_pattern` and
`typedef_suffix_pattern` are ECMAScript regexes. A pattern is also refused
when the file is loaded (exit 255, `--convention '<file>': key '<key>' regex
is rejected: longer than 256 characters or a nested-quantifier (ReDoS)
pattern such as (a+)+, (a*)* or (a|b+)+`) when it is longer than 256
characters, or when `std::regex` could take exponential time on a long name:

- a quantifier on a quantified atom: `a++`, `a*+`, `[a-z0-9]++`, `a{1,}+`;
- a group that may match more than once in a row (`(...)+`, `(...)*`,
  `(...){n}`, `(...){n,m}`) whose body can match texts of different lengths
  (`a+`, `a?`, an empty alternative `(a|)`, alternatives such as `(a|aa)` or
  `(a|ab|b)`, a back-reference) or one text in two ways (`(a|a)`,
  `([a-z]|\w)`, `(a{2}|aa)`).

Such a group is accepted when every repetition starts or ends with a
character its varying parts cannot match, such as the `_` in
`^clk(_[a-z0-9]+)*_i?$`.

Known limits of this check: it still accepts chains such as `.*a.*a.*a`
(polynomial time) and two repeating parts side by side inside a separated
group, such as `(_a*a*)+` and `(_[a-z]+[a-z0-9]*)*`, which can still stall
on a long name, so avoid them. It refuses some safe patterns:
`(_[a-z]+|_[0-9]+)*` is refused, so write `(_([a-z]+|[0-9]+))*` instead.

| Key | Value | Rule |
|---|---|---|
| `input_prefix`, `output_prefix`, `instance_prefix` | string | port / instance prefixes (default `i_`, `o_`, `u_`; `""` disables). Nested `input.prefix`, `output.prefix`, `instance.prefix` also work |
| `input_suffix`, `output_suffix`, `inout_suffix` | string | comma-separated suffix alternates, e.g. `"_o,_po"` |
| `clock_pattern`, `reset_pattern`, `parameter_case_pattern`, `typedef_suffix_pattern` | regex | name patterns |
| `active_low_suffix` | string | e.g. `"_n"` |
| `lowercase_port_names`, `reject_digit_only_suffix` | bool | port-name rules |
| `reg_output_suffix` | `"_q"` | `always_ff` registers end in `_q` / `_q<n>` |
| `comb_input_suffix` | `"_d"` | each `<base>_q` register has a `<base>_d` driver |
| `require_sized_literals` | bool | unsized literals other than 0/1 |
| `prohibit_legacy_always` | bool | `always @(...)` instead of `always_ff` / `always_comb` |
| `prohibit_anonymous_enums` | bool | `enum {...} sig;` without a typedef |
| `prohibit_two_state_types` | bool | `bit` / `int` / `byte` / ... variables instead of `logic` |
| `require_named_generate_blocks` | bool | generate `if` / `for` without `: name` |
| `enforce_reset_style` | bool | `always_ff` resets must be active-low `negedge rst_n*` joined with `or`, not `,` |
| `require_unique_case` | bool | `case` without `unique` / `priority` |
| `require_case_default` | bool | `case` without `default:` |
| `prohibit_wildcard_port_connections` | bool | `.*` instance connections |
| `max_line_length` | integer | source-text line length |
| `prohibit_hard_tabs`, `prohibit_trailing_whitespace` | bool | source-text rules |
| `prohibit_multiple_modules_per_file`, `enforce_file_module_match` | bool | file / module naming |

Each `CONVENTION` finding has a `rule_id` in `connect_report.json`, so SARIF
lists every rule separately (`CONN/<rule_id>`). The id is the key above that
enables the rule, with two exceptions: `input_naming` and `output_naming`
cover the prefix-or-suffix contract of input and output ports
(`input_prefix` / `input_suffix`, `output_prefix` / `output_suffix`). A
`--user-rules` finding has the checker's `id`. A waiver `type` and an inline `// svlens: waive <rule_id>`
accept these ids.

### --trace

`--trace <glob>` prints, on stdout, the fan-out of the matching ports
(connections they drive, then onward) and their fan-in. Each hop is
indented under the hop that reached it.

When a trace reaches an input or inout of an instance, it continues only
with the outputs that can depend on that port; the fan-in does the same in
reverse. The dependence is coarse: each `assign`, each net or variable
initializer and each whole `always` block (clocked or not) is one unit, and
every signal the unit writes depends on every signal it reads. So an
`always_comb` that writes `o_b1 = i_a` and `o_b2 = i_b` makes both outputs
depend on both inputs, and a trace from `i_a` lists both; separate `assign`s
or blocks keep them apart. Dependence passes through child instances, and
through an inout the module also writes.

svlens follows every output whose dependence it cannot work out:

- one that reads a hierarchical or interface reference, calls a user
  function or task, or has a signal in its cone with no driver in the
  instance;
- one that reads a net a child instance drives through an inout or `ref`
  port, or that a child without a summary drives;
- every output of an instance that contains a gate primitive, an instance
  array, a checker or an instance of an undefined module
  (`--ignore-unknown-modules`), or that has a non-ANSI port made of several
  signals, such as `.p({a, b})` in its header;
- every output of the instances left once a design-wide work limit for this
  analysis is used up (2^28 64-bit set-union steps).

### --check-synth

`--check-synth` reports `SYNTH_RISK` issues for inferred latches, at two
severities:

- `ERROR`: a register file whose elements are written by a clocked partial
  write (a variable index under a data-dependent condition) and read
  combinationally. Synthesis infers latches for it.
- `WARN`: an `always_comb` signal that is assigned on some branches only (an
  `if` without `else` or a `case` without `default`, and no default
  assignment).

`--fail-on error` therefore counts only the register-file latches.

### Other inputs

- `--expect <yaml>` takes `expected:` and `forbidden:` lists of `from` / `to`
  glob pairs. A file with no rule in either list is an error. A `forbidden`
  rule whose `from` or `to` pattern matches no port can never fail, so it
  prints a warning (`svlens conn: warning: --expect '<file>': 'forbidden'
  entry #N 'from' pattern '...' matched no ports, ...`); the exit code does
  not change.
- `--user-rules <yaml>` registers name checkers; see
  [`user-rules.md`](user-rules.md).

## cdc reference

Use `--extended-checks` for [additional structural CDC and RDC checks](cdc-extended-checks.md).
The corresponding option for `svlens all` is `--cdc-extended-checks`.
This opt-in mode checks effective reset roots, gate controls, actual
synchronizer joins, bit-level port dependencies and analysis coverage.
New cautions count with `--strict`. The default rules are unchanged.

Defaults: output directory `./cdc_reports/`, `--format all` (`md`, `json`,
`html`, `sdc`, `waiver`; `--dump-graph` adds a DOT file).

### Terminal output

- Default: progress lines, then `=== CDC Findings ===` with one line per
  VIOLATION (and per CAUTION with `--strict`), then the `=== CDC Summary ===`
  counts.
- `-q` / `--quiet`: the same finding lines plus a one-line summary.
- `--verbose` adds detailed progress. `-v` is not a verbose alias: it is
  slang's `-v <file>` (library file).

### --sync-stages

`--sync-stages N` (N >= 2, default 2) is the number of synchronizer stages a
recognized flop chain must have. Each recognized chain -- `two_ff`,
`three_ff`, `n_ff`, gray code, FIFO pointer, handshake, pulse and Johnson
counter synchronizers -- reports its counted length as `sync_stages`. A chain
with fewer stages than N becomes a VIOLATION: it keeps a more specific rule it
already had (for example `Ac_cdc02` or `Ac_cdc03`), otherwise it gets
`Ac_cdc01`, and its recommendation starts with `[Ac_cdc01] Synchronizer has K
stages but N are required (--sync-stages N)`. A `sync_cell` crossing (a
registered cell with no flop chain recognized inside it, see below) and
mux-sync data paths have no counted chain and are not gated; a mux-sync
enable must come from a stage at least N deep, so with `--sync-stages 3` the
2nd stage of a chain qualifies no data. The `Ac_cdc12`
quasi-static hint repeats the crossing's `sync_type` and `sync_stages` but
never becomes a VIOLATION; the crossing's own record carries the requirement.

How stages are counted:

- Stage 1 is the capture flop, the flop on the destination clock that
  receives the crossing as data. A source used only as an enable, case
  selector or runtime index does not qualify, even if a second flop
  copies the selected data. Control uses also count toward fanout.
- Stage 2 is a flop on the same clock that the capture flop feeds directly,
  with no logic in between, whose data is the capture flop alone (the
  conditions it is written under, such as an `if` enable or a `case`
  selector, aside). Together they are the recognized pair, and stage 2 does
  not have to be a plain copy: it may be enabled (`if (en) q <= m;`), written
  in `case` items, or take only part of the capture flop (`q <= m[0]`). A
  second flop that also reads another signal as data (`q <= {m, x}`) or
  uses the first stage to enable its own copy (`if (m) q <= m;`) cannot
  establish a second stage.
- The capture flop may feed other flops besides stage 2. Counting goes on,
  but the crossing becomes a CAUTION with `Ac_cdc05` (data used before the
  synchronizer chain completes). `--no-check-clock-mux` does not turn this
  CAUTION off; it disables only the clock-mux use of `Ac_cdc05` below.
- From stage 3 on, a flop counts only when it is fed directly by the
  previous stage, with no logic in between, at the same width, the previous
  stage drives no other flop, and the flop is a plain copy of it. A plain
  copy means that on every pass through its always block, outside the branch
  its recognized asynchronous reset runs: every bit is written; the last
  write to each bit either copies the same bits of the previous stage
  unchanged (a whole-value copy, or bit by bit from the same positions,
  `q[1] <= d[1]`) or sets a constant; and every bit is copied on some pass.
  So a synchronous reset or clear to a constant in the stage's own writes is
  allowed (`if (clr) q <= '0; else q <= d;`).
- The last write wins: `s3 <= s2; s3[0] <= 1'b0;` is not a stage, and
  neither is `s3 <= s2; s3.a <= 1'b0;` (a write to a packed struct member
  writes that member's bits).
- svlens follows `if`/`else`, `case` items (with their `default`; without
  one, the pass on which no item matches writes nothing, so the flop is not
  a stage), constant conditions, `for` loops with constant start, stop and
  step, and `foreach` loops over fixed ranges (up to 1024 iterations). A loop
  it cannot count, a `break`, `continue`, `return` or `disable`, or a user
  task or function called as a statement makes the flop no stage; system
  tasks such as `$display` do not.
- A flop left out of its recognized asynchronous reset branch still counts
  (it holds only during that reset). A flop left out of a synchronous reset
  or clear branch holds like an enabled flop and does not count.
- Not counted from stage 3 on (the chain ends before them): a flop that reads
  only part of the previous stage (an observer flop on one bit of the
  synchronized value) or follows a stage that also feeds other flops (an edge
  detector's delay flop), an enabled flop, and a flop whose last write
  overrides part of its copy.
- A self-shift register (`q <= {q[N-2:0], d}` or `q[i] <= q[i-1]`) as the
  capture flop counts its N elements only when nothing but the element
  shifted out last is read; the flop after it may then be one element wide.
  A deserializer read in parallel, an enabled shift, or a shift register
  that is itself a port counts 2 when the pair qualifies. XOR/LFSR
  feedback does not qualify as a direct shift.

`two_ff` and `three_ff` mean exactly 2 and 3 counted stages; `n_ff` means 4 or
more. With `--sync-stages 3`, every 2-stage synchronizer -- including 2-FF
gray-code and FIFO-pointer syncs, handshake syncs, and a pair whose second
flop is enabled -- becomes a VIOLATION.

### Synchronizer and clock-mux cells

- `--sync-cell <module>` (repeatable) and the cdc-config `sync_cells` list
  register a module as a synchronizer cell; the built-in names
  `prim_flop_2sync`, `prim_pulse_sync`, `sync`, `sync_2ff` and `sync_3ff` are
  always registered. Only instances below the top qualify; the top module
  itself never does.
- A registered cell is trusted only when no flop chain is recognized inside
  it. A crossing captured inside such a cell is INFO with
  `sync_type: sync_cell` and is not gated by `--sync-stages`. When the
  cell's flops form a visible chain (the stage rules above), the crossing is
  reported as `two_ff`, `three_ff` or `n_ff` with its `sync_stages`, and
  `--sync-stages` gates it like any other chain: a registered or built-in
  2-flop cell such as `sync_2ff` is a VIOLATION under `--sync-stages 3`.
- `--glitch-free-mux-cell <module>` (repeatable) and the cdc-config
  `glitch_free_mux_cells` list trust instances as glitch-free clock muxes.
  Other clock muxes, including a run-time `sel ? a : b` inside a child
  module, are `Ac_cdc05` VIOLATIONs. A condition fixed at elaboration (for
  example a parameter select) is not a mux.

### Input files

`--sdc`, `--sgdc`, `--clock-yaml`, `--waiver` and `--cdc-config` must exist, be files
(not directories) and parse; otherwise the run stops with exit 255 before
compiling. An empty or comment-only file, or a YAML file that holds only an
empty document (`---`, `...`, `~`, `null`), is an error for `--sgdc`,
`--clock-yaml` and `--waiver` (write `waivers: []` to waive nothing); for `--sdc` and
`--cdc-config` it is a warning and the run continues without them. Every
input may come from a pipe or process substitution (`--waiver <(...)`,
`--sdc /dev/stdin`); each is read once.

**Clock YAML** (`--clock-yaml`):

```yaml
clock_sources:
  - name: pll
    outputs:
      - signal: clk_a
        frequency: 200MHz
      - signal: clk_b
        frequency: 100MHz
        relationship: divided
domain_groups:
  async:
    - [clk_a, clk_c]
  related:
    - [clk_a, clk_b]
```

Unknown keys, wrong types and bad frequencies are errors. A file that defines
neither `clock_sources` nor `domain_groups` is an error. Groups match clocks
by source name (the report's `Source` column): a YAML or SDC clock, a
clock-named port, or a clock found only on a flop's event control (`aclk`).
Inferred dividers with the same leaf name use their full paths, such as
`top.a.dq` and `top.b.dq`. For other duplicate names a YAML group takes
the first match. An unmatched name produces a warning and its pairs are
ignored.

When a YAML output and an SDC or SGDC declaration target the same signal,
the declaration supplies the report name. YAML groups can still use the
output name. A primary clock without a period can use the YAML frequency.
Check `Setup_clock` for conflicting periods. Explicit asynchronous pairs
take precedence over related or exclusive pairs.

**cdc-config** (`--cdc-config`): top-level `sync_cells` and
`glitch_free_mux_cells` lists of module names. Any other key is an error.

**SDC** (`--sdc`): `create_clock`, `create_generated_clock`,
`set_clock_groups`, `set_false_path` and `set_max_delay` are read; other
commands are warned about once, with `file:line`. An unnamed `create_clock`
takes its port or pin name. `;` separators, `;#` comments, a byte-order mark
and backslash continuation are handled. `create_clock` and
`create_generated_clock` targets that match nothing print a warning.
Hierarchy may use `/` or `.`, and indexed generate entries or instance-array
elements (`g_cg[0]/u_cg/clk_o`) resolve; symbolic indices and wildcards are
not checked. SDC timing is context only: it never waives or downgrades a
crossing.

For generated clocks, `get_clocks` selects an SDC declaration while
`get_ports` and `get_pins` follow physical paths through transparent wiring.
An invalid ratio, repeated source or ratio option, or unsupported
`-edges`, `-edge_shift` or `-master_clock` leaves the master and period
unresolved and produces a warning.

Clock groups and clock-to-clock timing exceptions use the declared clock
name before considering an inferred source of that name. Duplicate
declarations remain ambiguous. Use literal indices in brace lists, for
example `set_clock_groups -asynchronous -group {clk[0]} -group {clk[1]}`.
A selector containing a wildcard or variable cannot establish a group.
Only an unqualified `set_false_path -from [get_clocks A] -to [get_clocks B]`
applies to the entire directed pair. A path filter such as `-through`
limits the exception to a subset of paths.

When multiple wrappers use the same internal clock wire, the clock tree
can trace their input pins and simple aliases back to that wire. A clock
declared on a pin takes precedence there. A shared mux output does not
merge its input clocks or suppress clock-logic checks.
Packed clock connections follow bit positions across different index
ranges, constant slices and concatenations. A child clock port can share
its name with a parent signal while using a different clock.
If SDC groups declare the same pair both asynchronous and exclusive,
asynchronous takes precedence in either order. Extended checks report
the conflict as `Setup_constraint`.

#### SGDC clock declarations

Pass `--sgdc clocks.sgdc` to `svlens cdc` or `--cdc-sgdc clocks.sgdc` to
`svlens all`. Choose either SDC or SGDC. This example uses `--top soc_top`.

```text
current_design soc_top
clock -name soc_top.clk_a -domain CORE -period 10 -edge {0 5} -tag A
clock -name u_cpu/clk_i -domain CORE -period 10 -edge {0 5} -tag CPU
clock -name clk_io -domain IO -period 10 -tag IO_CLK
sg_clock_group -asynchronous -group1 {A CPU} -group2 IO_CLK
```

Only `clock -name` is required. Paths can start at the top or be relative,
with dots or slashes and literal indices. Optional `current_design` must
match `--top`. Periods are positive in ns. The optional edge pair in ns
must satisfy `0 <= rise < fall` and, when given, `fall < period`.

A common explicit domain suppresses a data crossing only when capture
edges, periods and edge pairs match. Matching omissions count as equal.
Different periods, phases or sampling edges leave a related crossing for
review. Clocks without a shared domain stay independent even at equal
periods. Physical sources stay separate in the clock inventory.
Synchronizer stages, gate enables, reconvergence and reset-domain checks
use the same criteria for distinct SGDC clocks. In particular, two different asynchronous resets
can still produce an RDC finding inside a shared domain.

A unique `-tag` supplies the report's source name. An explicit
`sg_clock_group [-asynchronous] -group1 tags -group2 tags` takes precedence
over a shared domain for pairs across the groups. A chain through a
third clock cannot override that exception. Each side accepts one
tag or a brace list. Missing, unknown or overlapping tags cause exit 255.

There is no Tcl evaluation. Other commands produce warnings. No clock,
duplicate targets, wildcards and unsupported clock options cause exit 255.
Check `Setup_port` and `Setup_constraint` with `--extended-checks`.

#### Waivers

For `--waiver`, see [`waiver-baselines.md`](waiver-baselines.md#cdc-waiver-format). In short:
`id` and a non-empty `reason` are required, `crossing` (`src -> dst`) and
`pattern` are globs, unknown keys are errors, and waivers that match no
crossing are warned about and listed in `unused_waivers`.

### Scope

cdc analyzes only the hierarchy under `--top`. Other modules in the sources
are elaborated, but their flops, clocks and crossings are not reported.

## metrics reference

Defaults: output directory `./metrics_reports`, `--format json`
(`json | md | all`; `both` is an alias of `all`). `metrics_report.md` has a
Baseline Diff section when `--baseline` is given, with a "Baseline warnings"
list when the baseline warnings below apply. `--emit-cones` and
`--emit-raw-graph` detail is written only to `metrics_report.json`; with
`--format md` the tool warns. `-q` prints only the summary lines; the
reports are still written.

### --topk

`--topk N` lists only the N most complex roots in `roots[]`, `cone_detail[]`
and the Markdown roots table (ties broken by `root_kind`, then `root_id`).
`summary` and `analysis` still cover every root. The report records
`options.topk` and `summary.roots_truncated: true`, and it cannot be used as
a `--baseline`.

### --baseline and --fail-on-regression

- Roots are matched by `root_kind` + `root_id`.
- A matched root **regresses** when its `raw_node_count` or `logic_depth_est`
  grows, or when it becomes approximate (exact in the baseline, a lower bound
  now; stdout says `became approximate`). A **new** root regresses when its `raw_node_count` is above 0 (the
  baseline cannot vouch for it). Shrinking and removed roots are
  improvements.
- A root approximate in both runs is compared by lower bounds, so the gate
  cannot prove it unchanged or improved: it regresses when a lower bound
  grows, but a lower bound that drops is not an improvement (the Markdown
  status is `changed`; `regression` and `improvement` are both `false`).
- `--fail-on-regression` (requires `--baseline`) exits 2 when any root
  regresses.
- stdout prints `Baseline comparison: ... vs <path> (N matched, N new, N
  removed roots)` and one line per regressed root (up to 20).
- The baseline may be a file or a pipe: `--baseline <(git show
  origin/main:reports/metrics_report.json)`, or a pipe into
  `--baseline /dev/stdin`. It is checked before compiling.
- These baselines are errors (exit 255): missing, unreadable, empty, not
  JSON, not a metrics report, a device such as `/dev/zero` (or a terminal on
  `/dev/stdin`), a report written with `--topk`, a report of another
  `--top`, a report written with a different `--roots` selection, a report
  written with a different
  `--max-depth`, `--max-for-unroll`, `--lane-min-width` or
  `--no-normalize-bit-lanes` (these change the measured numbers; the message
  names the option), and a report that lists the same (`root_kind`,
  `root_id`) twice (written by 0.3.x; regenerate it).
- A baseline written by another svlens version (its `tool_version`) or in
  another report version is compared with a warning: cone rules can change
  between versions, so a delta can come from the tool. A baseline that does
  not record one of those options (written before svlens recorded them) is
  compared with a warning naming the options it cannot check. Both reports
  keep these warnings: `baseline_diff.warnings` in the JSON (`[]` when there
  are none) and a "Baseline warnings" list in the Markdown.
- Cone semantics changed in v0.4.0; regenerate baselines written by earlier
  versions before gating on them. Roots fed by calls that are not inlined
  (interface subroutines, tasks) now count the signals those bodies read, so
  an older baseline can report regressions (exit 2) on such designs.

### Cone semantics

`svlens help metrics` lists what cones follow and what makes a cone
approximate. Key points:

- `logic_depth_est` counts logic levels; wiring (assigns, port connections,
  selects, concatenations, casts) counts 0, and a mux over N inputs counts
  `ceil(log2 N)`. `--max-depth N` (default 65536) uses the same unit: logic
  more than N levels from the root is cut, and the cut is reported as an
  `unsupported[]` entry of kind `depth_limit`.
- `raw_node_count` counts nodes as written: a `case` of distinct constant
  items is one N-input mux node, while the same mux written as nested `?:` is
  one node per `?:`. `logic_depth_est` and `gate_cost_proxy` are the same for
  both forms.
- Function inlining is capped at 65536 nodes and calls for one outermost
  call and 524288 for the whole design; later calls are not inlined
  (`unsupported[]` kind `inline_budget`). A call that is not inlined depends
  on its arguments and on the signals its body reads.
- A function variable that every path assigns, whole or by parts that
  together cover it, stays exact; bits some path leaves unassigned make the
  root approximate (`function F inlined approximately: it reads F.V before
  writing it`).
- Writes through modports, hierarchical paths and interface subroutines are
  linked to the interface signal they name. Reads through them stay
  approximate, but a constant part or packed-struct field select reads only
  that part.
- Every approximate root is named by at least one `unsupported[]` entry.

## svlens all

`svlens all` compiles once and runs conn, cdc and metrics on the result.

### Options

- Only `--top`, `-o/--output`, `-q`, `-h/--help` and `--version` are written
  unprefixed. Every other option belongs to one analysis and takes its
  prefix: `--conn-<option>`, `--cdc-<option>`, `--metrics-<option>` (for
  example `--conn-format json`, `--cdc-sdc syn/clocks.sdc`,
  `--metrics-topk 10`; `--cdc-format=json` also works).
- An unprefixed analysis option (`--format`, `--sdc`, `--waiver`, `--topk`,
  `--strict`, ...) is an error that names the prefixed forms. Give conn
  waivers with `--conn-waiver` and CDC waivers with `--cdc-waiver`; the two
  file formats differ.
- cdc's own `--cdc-config` is written as is (`--cdc-cdc-config` also works).
- Not available: `--conn-output`, `--cdc-output`, `--metrics-output` (use
  `-o`), and a `--metrics-format` other than `json`.
- Pass-through slang options (`-I`, `-D`, `--std`, ...) and `-f` / `-F` are
  written as usual.

### Output layout

```text
<root>/                      -o, default ./svlens_reports
  conn/                      conn reports chosen by --conn-format (default all)
  cdc/                       cdc reports chosen by --cdc-format (default all)
  metrics/metrics_report.json
  svlens_summary.json
```

[`svlens_summary.json`](schema/svlens_summary.md) records each analysis's
exit code and status, the source files compiled, and the JSON reports this
run wrote (`null` for a report that was not written).

### Errors and partial failures

Option values, input files (SDC, waivers, clock YAML, cdc-config, conn
`--diff` / `--expect`, metrics baseline), the output root and the compile are
all checked before anything is written. Any such error exits 255 and leaves
the output root as it was, including an earlier run's summary and reports, so
check the exit code before reading `svlens_summary.json`. Every analysis's
options and the output root are checked before any analysis's input files
(conn, then cdc, then metrics), so `--conn-waiver nope.yaml --cdc-format
bogus` reports the invalid `--cdc-format`; `--metrics-format` and the output
root are checked before conn's and cdc's option values (see
[Check order](#check-order)). An analysis that
fails later (for example a report that cannot be written) does not stop the
others; the summary records it with exit code 255, status `error` and the
message in `error`.

Messages from the analyses read `svlens all: error:` / `svlens all:
warning:` with prefixed option names. Each analysis's messages appear when
that analysis finishes, after its console output.

## Product boundary

`svlens` is a **pre-signoff structural analysis** tool. Use it for CI gates,
review support, and early structural/CDC checks. Do not treat the help text
or a clean run as a claim of sign-off equivalence.

## Related docs

- [`install.md`](install.md)
- [`waiver-baselines.md`](waiver-baselines.md)
- [`schema/connect_report.md`](schema/connect_report.md)
- [`schema/cdc_report.md`](schema/cdc_report.md)
- [`schema/metrics_report.md`](schema/metrics_report.md)
- [`schema/svlens_summary.md`](schema/svlens_summary.md)
