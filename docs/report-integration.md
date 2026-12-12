# SARIF and PR summaries

`scripts/report_convert.py` converts existing JSON reports without rerunning
analysis or posting to GitHub. An installed svlens carries it as
`<prefix>/share/svlens/report_convert.py`; a release archive carries it as
`scripts/report_convert.py`.

**Requirements:** `scripts/report_convert.py` requires Python 3.10 or newer;
older Python 3 versions exit with a one-line message.

```bash
python3 scripts/report_convert.py \
  --conn reports/conn/connect_report.json \
  --cdc reports/cdc/cdc_report.json \
  --format sarif --output reports/svlens.sarif

python3 scripts/report_convert.py \
  --conn reports/conn/connect_report.json \
  --cdc reports/cdc/cdc_report.json \
  --format pr-comment --max-items 50 --output reports/pr-summary.md

# svlens ran inside build/ (cd build && svlens all gen/top.sv ... -o ../reports)
python3 scripts/report_convert.py --svlens-cwd build \
  --conn reports/conn/connect_report.json \
  --cdc reports/cdc/cdc_report.json \
  --format pr-comments-json --output reports/pr-comment-candidates.json
```

The converter emits SARIF 2.1.0 with stable conn/CDC rule IDs. Conn findings
use trusted port declaration locations; CDC findings use destination FF
declaration locations when available. Other findings keep logical signal
locations. GitHub code scanning needs physical source locations for inline PR
alerts, so location-free findings may appear only in the Markdown summary. The
converter never fabricates a file or line for them. These commands publish
neither comments nor SARIF; a CI workflow can use the generated files.
`pr-comments-json` emits `{path, line, side, body}` candidates for findings with
source locations. Review-comment lines must also be present in the PR diff,
which this converter does not inspect. No comment is posted automatically.
See [GitHub's review-comment API](https://docs.github.com/en/rest/pulls/comments)
for the line and diff requirements.

## Source paths

svlens writes `file`, `dest_file` and `source_file` paths relative to the
directory it ran in when the file is below it, and absolute otherwise. The
converter resolves relative ones against `--svlens-cwd` (default:
`--repo-root`, which defaults to the current directory) and writes them
relative to `--repo-root`. If svlens ran in another directory and read files
below it, for example `cd build && svlens conn gen/top.sv ...`, pass that
directory with `--svlens-cwd`. Like every other path option, a relative `--svlens-cwd` is
relative to the converter's current directory, not to `--repo-root`. From
the repository root, use `--svlens-cwd build`. When the converter runs
elsewhere, pass absolute paths, for example
`--repo-root /path/to/repo --svlens-cwd /path/to/repo/build`. Absolute report
paths are made relative to `--repo-root`. A location outside `--repo-root`
gets no SARIF physicalLocation and no PR comment, and a warning on stderr
names the directory that `--svlens-cwd` resolved to.

## What is emitted

Conn issues of every severity, and VIOLATION, CAUTION and CONVENTION CDC
crossings, are emitted. INFO crossings (recognized synchronizers and other
informational review items) are omitted unless `--include-info` is given, and
the Markdown summary states how many were omitted. WAIVED crossings are never
emitted. A synchronized crossing without a recommendation is described as
"synchronized by a recognized `<sync_type>` synchronizer; no action required".
Conn issues whose port is not a hierarchical signal name, such as text-scan
convention findings, get no logical location. Issues with a line but no file
show "line N" in the summary and are not PR-comment candidates.

## Errors

A missing or unreadable input, a directory, a file that is not UTF-8 or not
valid JSON, a report of the wrong kind (for example `--conn` and `--cdc`
swapped), or an unwritable `--output` ends the run with exit status 2 and no
traceback. stderr shows the argparse usage text, then one
`report_convert.py: error: <problem>` line, for example
`report_convert.py: error: cannot read --conn missing.json: No such file or
directory`. Missing `--output` parent directories are created.

See the [OASIS SARIF 2.1.0 standard](https://docs.oasis-open.org/sarif/sarif/v2.1.0/os/sarif-v2.1.0-os.html)
and [GitHub's SARIF location guidance](https://docs.github.com/en/code-security/reference/code-scanning/sarif-files/sarif-support)
for consumer-specific behavior.
