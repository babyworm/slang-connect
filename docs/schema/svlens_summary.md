# svlens_summary.json schema contract (stable-now)

`svlens_summary.json` is written by `svlens all` (`svlens both` is a
backward-compatible alias) at the root of the output tree (`-o`, default
`./svlens_reports`). It records dispatch results and artifact paths for
`conn`, `cdc`, and `metrics`.

The summary is written only by a run that compiles. An option, input-file or
compile error (exit 255) writes nothing, so a reused output root keeps the
previous run's summary and reports; check the exit code before reading the
summary.

## Top-level keys
- `version` -- summary format version, `"1.0"` (see [Versions](#versions))
- `tool_version` -- svlens version that wrote the summary, e.g. `"0.4.0"`
- `mode` -- always `"all"`, including when invoked through the `both` alias
- `top` -- the `--top` module
- `conn_format` -- the `--conn-format` value (default `all`)
- `cdc_format` -- the `--cdc-format` value (default `all`)
- `explicit_output` -- `true` when `-o`/`--output` was given
- `used_filelist` -- `true` when a top-level `-f`/`-F` was given
- `conn_exit_code`
- `cdc_exit_code`
- `metrics_exit_code`
- `exit_code` -- `max(conn_exit_code, cdc_exit_code, metrics_exit_code)`,
  the exit code of the run
- `error` -- `null` when every analysis completed; otherwise
  `<analysis>: <its first error message>` for the first analysis that exited
  255 (e.g. `"conn: cannot write report '...'"`)
- `source_file_count` -- number of entries in `source_files`
- `conn_status`
- `cdc_status`
- `metrics_status`
- `filelists` -- the top-level `-f`/`-F` arguments as given
- `source_files` -- the files slang loaded after filelist expansion. Files
  given on the command line keep their spelling (`rtl/top.sv`,
  `./rtl/top.sv`). Filelist entries (`-f` or `-F`) are absolute paths,
  resolved from the filelist's directory, not the spelling inside the
  filelist. A file matched only by a wildcard is listed with slang's absolute
  path. Option values are never included.
- `cross_reference_status`
- `cross_references`
- `outputs`
- `reports`

`conn_status`, `cdc_status` and `metrics_status` are:

| Value | Exit code |
|---|---|
| `ok` | 0 |
| `issues` | 1-254 (conn counted issues; cdc VIOLATIONs, plus CAUTIONs with `--cdc-strict`) |
| `regression` | metrics only: 2, a regression with `--metrics-fail-on-regression` |
| `error` | 255: the analysis failed (see `error`) |

An analysis that fails after the compile does not stop the others; it is
recorded as 255 / `error`.

## `outputs`
- `conn` -- `<root>/conn`
- `cdc` -- `<root>/cdc`
- `metrics` -- `<root>/metrics`
- `conn_dir` -- same as `conn`
- `cdc_dir` -- same as `cdc`
- `metrics_dir` -- same as `metrics`

## `reports`

Each value is the path of the JSON report written by this run, or `null`
when that analysis failed or its format did not include `json`. A stale file
in a reused root is never listed.

- `connect_report`
- `cdc_report`
- `metrics_report`

## `cross_references[*]`

- `conn_issue_index` -- zero-based index in `connect_report.json:issues[]`
- `cdc_crossing_id` -- ID in `cdc_report.json:crossings[]`
- `matched_signal` -- exact signal path present in both records

`cross_reference_status` is `matched`, `no_exact_match`, or `unavailable`.
`unavailable` means one of the two JSON reports was not written by this run
or cannot be read. The array never uses module-prefix or name-similarity
guesses.

## Versions
- `1.0`, first written by svlens 0.4.0. Summaries from earlier svlens
  versions have no `version` or `tool_version`.

## Notes
- The report and output fields are paths. Exact-path links between conn issues
  and CDC crossings are included when both JSON reports are available; metrics
  cones are not correlated yet.
- New analytical fields must be documented before they are treated as stable.
