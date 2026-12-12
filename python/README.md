# Python API

The `svlens` Python package runs the `svlens` executable and returns its JSON
reports as dictionaries. It is a thin wrapper around the CLI and the report
contracts in `docs/schema/`; it is not an in-process pybind11 binding.
Python 3.10 or newer is required.

## Install

`pyproject.toml` is at the repository root, not in this directory. Install
from the repository root:

```bash
cd /path/to/svlens          # the repository root
python3 -m pip install .
# or, from any directory:
python3 -m pip install /path/to/svlens
```

`pip install .` run inside `python/` fails because that directory has no
packaging metadata.

The package does not include the analyzer. Build or install `svlens`
separately (see `docs/install.md`). Each call looks for the executable in this
order:

1. the `binary=` argument;
2. the `SVLENS_BINARY` environment variable;
3. `svlens` on `PATH`.

A value without a directory part (for example `binary="svlens"`) is also
looked up on `PATH`. A missing executable raises `SvlensError` with
"svlens executable not found"; a file that exists but cannot be executed
raises "svlens executable is not runnable".

## Functions

```python
import svlens

report = svlens.conn(["rtl/top.sv"], top="soc_top", binary="build/svlens")
report = svlens.cdc(filelist="rtl/filelist.f", top="soc_top",
                    extra_args=["--sdc", "syn/clocks.sdc", "--strict"])
report = svlens.metrics("rtl/top.sv", top="soc_top",
                        extra_args=["--baseline", "base.json", "--fail-on-regression"])
combined = svlens.all_modes(filelist="rtl/filelist.f", top="soc_top",
                            output_dir="reports")
print(combined["cdc"]["crossings"], combined["summary"]["exit_code"])
```

| Function | Runs | Returns |
|---|---|---|
| `conn(...)` | `svlens conn` | `connect_report.json` |
| `cdc(...)` | `svlens cdc` | `cdc_report.json` |
| `metrics(...)` | `svlens metrics` | `metrics_report.json` |
| `all_modes(...)` | `svlens all` | `{"summary", "conn", "cdc", "metrics"}`: `svlens_summary.json` and the three reports |

All four functions take the same arguments:

- `files`: source files, as a list of paths or a single path string or
  `Path`. Relative paths resolve against the current working directory.
- `filelist`: a filelist, passed to svlens as `-F <filelist>`. Paths inside
  the filelist resolve relative to the filelist's own directory, not the
  current directory. Pass exactly one of `files` and `filelist`; an empty
  `files` (`[]` or `""`) counts as not passed, and an empty path inside the
  list raises `ValueError`.
- `top` (required): the elaboration top module.
- `binary`: the svlens executable (see the lookup order above).
- `extra_args`: more CLI arguments, as a list of strings, such as
  `["--sdc", "syn/clocks.sdc"]`, `["--waiver", "waivers.yaml"]`,
  `["--check-protocol"]`, `["-I", "rtl/include", "-D", "SYNTH"]`, or
  `["--topk", "5"]`. They go to svlens unchanged; see `svlens help <mode>`.
  The API sets `-o`/`--output`, `--top`, and the report format itself
  (`--format`; `--conn-format`, `--cdc-format`, and `--metrics-format` for
  `all_modes`), so passing any of them raises `ValueError`. Use
  `output_dir=` and `top=` instead.
- `timeout`: seconds before the run is stopped and `SvlensError` is raised.
  The default `None` waits indefinitely.
- `output_dir`: directory where svlens writes its reports (`-o`). It is
  created if needed and kept after the call. Before each run, the JSON
  reports the call reads are deleted from it (`connect_report.json`,
  `cdc_report.json`, or `metrics_report.json`; for `all_modes()`,
  `svlens_summary.json` and the JSON report in each of `conn/`, `cdc/`, and
  `metrics/`). A failed run therefore raises `SvlensError` instead of
  returning a report left over from an earlier run. A report that
  `extra_args` names as an input is kept, so the last run's report can be
  this run's baseline (`extra_args=["--baseline",
  "reports/metrics_report.json"]`, or `--metrics-baseline` / `--conn-diff`
  with `all_modes()`); the run must rewrite it, or `SvlensError` is raised.
  It is kept as a private copy, so when it is a hard link or symlink to your
  baseline, the new report never overwrites the baseline. The copy keeps the
  report's mode, so a write-protected report stops the run as it does on the
  command line (`cannot write report`). When the run writes no new report,
  the original entry is put back as it was (the same file, mode and mtime,
  or the symlink). This also applies if preparing a later report fails.
  If Python is killed before cleanup, look for the saved entry in
  `.<report name>.<random suffix>/original` beside the report. Each run
  uses a separate directory.
  Other files in the directory are not touched. Without `output_dir`,
  svlens writes to a temporary directory that is deleted before the call
  returns. In that case `all_modes()` sets every path in
  `summary["outputs"]` and `summary["reports"]` to `None` instead of
  returning dangling paths.

The API always requests JSON reports. For Markdown, HTML, SDC, or waiver
template outputs, run the CLI directly.

## Results and exit codes

Each function returns a `svlens.Report`. It is a plain `dict` holding the
parsed JSON, with these extra attributes:

- `exit_code`: the svlens exit status, from 0 to 254. For `conn` it is the
  number of counted active issues. For `cdc` it is the number of VIOLATIONs,
  plus CAUTIONs with `--strict`. Both are capped at 254. For `metrics` it is
  0, or 2 when `--fail-on-regression` found a regression. For `all_modes` it
  is the largest of the three.
- `stderr`: warnings that svlens printed.
- `output_dir`: the `output_dir` you passed, or `None` for a temporary one.

A nonzero `exit_code` is not an error. The report is returned, so CI gates can
check `report.exit_code` the same way they check the CLI exit status.

`svlens.SvlensError` is raised when svlens fails (exit 255: usage error,
unreadable input, compilation or elaboration error, or report write failure),
is killed, times out, cannot be found, or exits without writing the expected
report (or writes one that is not valid JSON). The message includes svlens's error output, including compiler
diagnostics. The exception also has `returncode`, `stderr`, and `command`
attributes. `svlens.TOOL_ERROR_EXIT` is 255.
