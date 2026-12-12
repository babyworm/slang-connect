"""Convert svlens JSON reports to SARIF or a PR-ready Markdown summary.

Requires Python 3.10 or newer.
"""

# The version check comes first so that Python 3.6-3.9 print a clear message
# instead of failing on 3.10-only code. Everything up to the check must run
# on 3.6, and the whole file must still parse there: no
# "from __future__ import annotations" (3.7+), no walrus or match statements.
# Annotations below the check are evaluated only on 3.10+.
import sys

MIN_PYTHON = (3, 10)


def python_version_error(version):
    """Return the error message for an interpreter older than MIN_PYTHON."""
    if tuple(version[:2]) >= MIN_PYTHON:
        return None
    found = ".".join(str(part) for part in version[:3])
    return f"report_convert.py requires Python 3.10 or newer (found {found})"


if __name__ == "__main__" and python_version_error(sys.version_info):
    sys.exit(python_version_error(sys.version_info))

import argparse  # noqa: E402 -- imported after the version check on purpose
import json  # noqa: E402
import os  # noqa: E402
import re  # noqa: E402
from pathlib import Path  # noqa: E402

CONN_LEVEL = {"ERROR": "error", "WARN": "warning", "INFO": "note"}
CDC_LEVEL = {"VIOLATION": "error", "CAUTION": "warning",
             "CONVENTION": "note", "INFO": "note"}

# One segment of a hierarchical signal path such as top.u_a[0].o_data or
# pkg::name. Text-scan conn rules can put file text into 'port'; such values
# are not code entities and must not become SARIF logical locations.
_HIER_SEGMENT = re.compile(r"[A-Za-z_][A-Za-z0-9_$]*(?:::[A-Za-z_][A-Za-z0-9_$]*)*"
                           r"(?:\[[^\]]*\])*")

EPILOG = """\
paths:
  svlens writes report file paths relative to the directory it ran in. They
  are resolved against --svlens-cwd (default: --repo-root) and made relative
  to --repo-root. A relative --svlens-cwd, like every other path option, is
  relative to the current directory, not to --repo-root: from the
  repository root, --svlens-cwd build works; from anywhere else, pass an
  absolute path such as --svlens-cwd /path/to/repo/build. A location
  outside --repo-root gets no SARIF or PR-comment file location, and a
  warning is printed.

CDC categories:
  VIOLATION, CAUTION, and CONVENTION crossings are emitted. INFO crossings
  (recognized synchronizers and other informational review items) are left
  out unless --include-info is given. WAIVED crossings are never emitted.

Errors (unreadable or mismatched reports, unwritable --output) exit 2.
"""


class PathMapper:
    """Map report file paths to repository-relative POSIX paths."""

    def __init__(self, repo_root: Path, svlens_cwd: Path | None = None) -> None:
        self.repo_root = Path(repo_root)
        self.svlens_cwd = Path(svlens_cwd) if svlens_cwd is not None else self.repo_root
        self.outside = 0

    def relative(self, filename: str) -> str | None:
        path = Path(filename)
        if not path.is_absolute():
            path = self.svlens_cwd / path
        # Compare lexically first so symlinked directories inside the repo
        # keep their in-repo path, then fall back to fully resolved paths.
        for candidate, root in ((Path(os.path.abspath(path)), Path(os.path.abspath(self.repo_root))),
                                (path.resolve(), self.repo_root.resolve())):
            try:
                relative = candidate.relative_to(root)
            except ValueError:
                continue
            if relative.parts:
                return relative.as_posix()
        self.outside += 1
        return None


def _as_mapper(paths: PathMapper | Path) -> PathMapper:
    return paths if isinstance(paths, PathMapper) else PathMapper(paths)


def _physical_location(issue: dict, paths: PathMapper) -> dict | None:
    filename, line = issue.get("file"), issue.get("line")
    if not filename or not isinstance(filename, str) or not isinstance(line, int) or line < 1:
        return None
    uri = paths.relative(filename)
    if uri is None:
        return None
    region = {"startLine": line}
    if isinstance(issue.get("column"), int) and issue["column"] > 0:
        region["startColumn"] = issue["column"]
    return {"artifactLocation": {"uri": uri}, "region": region}


def _logical_name(port: object) -> str | None:
    if not isinstance(port, str) or not port:
        return None
    if "\\" in port:  # escaped identifiers may contain any character
        return port
    if all(_HIER_SEGMENT.fullmatch(segment) for segment in port.split(".")):
        return port
    return None


def _conn_rule(issue: dict) -> str:
    return issue.get("rule_id") or issue.get("type") or "UNKNOWN"


def _crossing_endpoint(crossing: dict) -> str:
    return "dest" if crossing.get("dest_file") and crossing.get("dest_line") else "source"


def _crossing_location(crossing: dict, paths: PathMapper) -> dict | None:
    endpoint = _crossing_endpoint(crossing)
    return _physical_location({
        "file": crossing.get(f"{endpoint}_file"),
        "line": crossing.get(f"{endpoint}_line"),
        "column": crossing.get(f"{endpoint}_column"),
    }, paths)


def _crossing_detail(crossing: dict) -> str:
    """Actionable text for a crossing, never 'synchronization is required'
    for a crossing svlens already recognized as synchronized."""
    if crossing.get("recommendation"):
        return crossing["recommendation"]
    sync_type = crossing.get("sync_type")
    if sync_type and sync_type != "none":
        return f"synchronized by a recognized {sync_type} synchronizer; no action required"
    return crossing.get("rationale") or crossing.get("category") or "CDC crossing"


def _emitted_crossings(cdc: dict, include_info: bool) -> list[dict]:
    emitted = []
    for crossing in cdc.get("crossings", []):
        category = crossing.get("category", "")
        if category not in CDC_LEVEL or (category == "INFO" and not include_info):
            continue
        emitted.append(crossing)
    return emitted


def _omitted_info(cdc: dict | None, include_info: bool) -> int:
    if not cdc or include_info:
        return 0
    return sum(1 for crossing in cdc.get("crossings", []) if crossing.get("category") == "INFO")


def _conn_findings(report: dict, paths: PathMapper) -> list[dict]:
    findings = []
    for issue in report.get("issues", []):
        rule = "CONN/" + _conn_rule(issue)
        location = {}
        name = _logical_name(issue.get("port"))
        if name:
            location["logicalLocations"] = [{"fullyQualifiedName": name}]
        physical = _physical_location(issue, paths)
        if physical:
            location["physicalLocation"] = physical
        text = issue.get("detail") or rule
        if not physical and isinstance(issue.get("line"), int) and not issue.get("file"):
            text += f" (line {issue['line']}; svlens reported no source file)"
        findings.append({
            "ruleId": rule,
            "level": CONN_LEVEL.get(issue.get("severity", ""), "warning"),
            "message": {"text": text},
            "locations": [location] if location else [],
        })
    return findings


def _cdc_findings(report: dict, paths: PathMapper, include_info: bool) -> list[dict]:
    findings = []
    for crossing in _emitted_crossings(report, include_info):
        rule = "CDC/" + (crossing.get("rule") or "UNKNOWN")
        source = crossing.get("source", "<unknown source>")
        dest = crossing.get("dest", "<unknown destination>")
        endpoint = _crossing_endpoint(crossing)
        location = {"logicalLocations": [{"fullyQualifiedName":
                    dest if endpoint == "dest" else source}]}
        physical = _crossing_location(crossing, paths)
        if physical:
            location["physicalLocation"] = physical
        findings.append({
            "ruleId": rule,
            "level": CDC_LEVEL[crossing["category"]],
            "message": {"text": f"{source} -> {dest}: {_crossing_detail(crossing)}"},
            "locations": [location],
        })
    return findings


def to_sarif(conn: dict | None, cdc: dict | None, repo_root: PathMapper | Path,
             include_info: bool = False) -> dict:
    paths = _as_mapper(repo_root)
    runs = []
    for mode, findings in (("conn", _conn_findings(conn, paths) if conn else None),
                           ("cdc", _cdc_findings(cdc, paths, include_info) if cdc else None)):
        if findings is None:
            continue
        rule_ids = sorted({finding["ruleId"] for finding in findings})
        runs.append({
            "tool": {"driver": {"name": "svlens " + mode,
                                "rules": [{"id": rule} for rule in rule_ids]}},
            "results": findings,
        })
    return {"$schema": "https://json.schemastore.org/sarif-2.1.0.json",
            "version": "2.1.0", "runs": runs}


def _position(location: dict | None, filename: object, line: object,
              name: str | None, fallback: str) -> str:
    """Markdown position: repo path if mapped, else the reported path."""
    where = None
    if location:
        where = f"{location['artifactLocation']['uri']}:{location['region']['startLine']}"
    elif isinstance(line, int) and line > 0:
        where = f"{filename}:{line}" if filename else f"line {line}"
    if where:
        return f"{where} ({name})" if name else where
    return name or fallback


def to_pr_comment(conn: dict | None, cdc: dict | None, max_items: int = 50,
                  repo_root: PathMapper | Path | None = None,
                  include_info: bool = False) -> str:
    paths = _as_mapper(repo_root if repo_root is not None else Path.cwd())
    rows = []
    if conn:
        for issue in conn.get("issues", []):
            position = _position(_physical_location(issue, paths), issue.get("file"),
                                 issue.get("line"), _logical_name(issue.get("port")),
                                 "<no location>")
            rows.append(("conn", issue.get("severity", "WARN"), _conn_rule(issue),
                         position, issue.get("detail", "")))
    if cdc:
        for crossing in _emitted_crossings(cdc, include_info):
            endpoint = _crossing_endpoint(crossing)
            position = _position(_crossing_location(crossing, paths),
                                 crossing.get(f"{endpoint}_file"),
                                 crossing.get(f"{endpoint}_line"),
                                 crossing.get(endpoint), "<unknown destination>")
            rows.append(("cdc", crossing.get("category", "INFO"),
                         crossing.get("rule", "UNKNOWN"), position,
                         _crossing_detail(crossing)))

    def cell(value: str) -> str:
        return str(value).replace("|", "\\|").replace("\n", " ")

    def count(number: int, noun: str) -> str:
        return f"{number} {noun}{'' if number == 1 else 's'}"

    if not rows:
        summary = "No findings."
    elif len(rows) > max_items:
        summary = f"{count(len(rows), 'finding')}; showing the first {max_items}."
    else:
        summary = f"{count(len(rows), 'finding')}."
    lines = ["## svlens report", "", summary, ""]
    omitted = _omitted_info(cdc, include_info)
    if omitted:
        one = omitted == 1
        lines += [f"{count(omitted, 'informational CDC crossing')} (INFO), such as recognized "
                  f"synchronizers, {'is' if one else 'are'} not listed; pass --include-info "
                  f"to list {'it' if one else 'them'}.", ""]
    shown = rows[:max_items]
    if shown:
        lines += ["| Mode | Severity | Rule | Signal / location | Detail |",
                  "|---|---|---|---|---|"]
        for row in shown:
            lines.append("| " + " | ".join(cell(value) for value in row) + " |")
        lines += ["", "Inline PR comments require a source file and line;",
                  "findings without them are included in this summary only.", ""]
    return "\n".join(lines)


def to_pr_comments(conn: dict | None, cdc: dict | None,
                   repo_root: PathMapper | Path, max_items: int = 50,
                   include_info: bool = False) -> list[dict]:
    """Return GitHub review-comment candidates; callers must check the PR diff."""
    paths = _as_mapper(repo_root)
    comments = []
    if conn:
        for issue in conn.get("issues", []):
            physical = _physical_location(issue, paths)
            if not physical:
                continue
            comments.append({
                "path": physical["artifactLocation"]["uri"],
                "line": physical["region"]["startLine"],
                "side": "RIGHT",
                "body": f"svlens {_conn_rule(issue)} "
                        f"({issue.get('severity', 'WARN')}): {issue.get('detail', '')}",
            })
    if cdc:
        for crossing in _emitted_crossings(cdc, include_info):
            physical = _crossing_location(crossing, paths)
            if not physical:
                continue
            comments.append({
                "path": physical["artifactLocation"]["uri"],
                "line": physical["region"]["startLine"],
                "side": "RIGHT",
                "body": f"svlens {crossing.get('rule') or 'CDC'} "
                        f"({crossing.get('category', 'INFO')}): "
                        f"{crossing.get('source', '?')} → {crossing.get('dest', '?')}. "
                        f"{_crossing_detail(crossing)}",
            })
    return comments[:max_items]


_REPORT_NAMES = {"conn": "connect_report.json (svlens conn)",
                 "cdc": "cdc_report.json (svlens cdc)",
                 "summary": "svlens_summary.json (svlens all)"}


def report_kind(report: object) -> str | None:
    if not isinstance(report, dict):
        return None
    if "crossings" in report:
        return "cdc"
    if "issues" in report or "connections" in report:
        return "conn"
    if report.get("mode") == "all" or "cross_reference_status" in report:
        return "summary"
    return None


def load_report(parser: argparse.ArgumentParser, flag: str, path: Path,
                expected: str) -> dict:
    """Read one report or exit through parser.error() with a clear message."""
    if path.is_dir():
        parser.error(f"{flag} {path} is a directory; pass the report file, "
                     f"e.g. {path / _REPORT_NAMES[expected].split()[0]}")
    try:
        text = path.read_text(encoding="utf-8")
    except UnicodeDecodeError as error:
        parser.error(f"{flag} {path} is not a UTF-8 JSON report (invalid byte at "
                     f"offset {error.start}); pass the {_REPORT_NAMES[expected]}")
    except OSError as error:
        parser.error(f"cannot read {flag} {path}: {error.strerror or error}")
    try:
        report = json.loads(text)
    except json.JSONDecodeError as error:
        parser.error(f"{flag} {path} is not valid JSON: {error}")
    kind = report_kind(report)
    if kind != expected:
        if kind == "cdc" or kind == "conn":
            other = "--cdc" if kind == "cdc" else "--conn"
            parser.error(f"{flag} {path} is a {_REPORT_NAMES[kind]}, not a "
                         f"{_REPORT_NAMES[expected]}; pass it with {other} "
                         "(were --conn and --cdc swapped?)")
        if kind == "summary":
            parser.error(f"{flag} {path} is a {_REPORT_NAMES[kind]}; pass the "
                         f"{_REPORT_NAMES[expected]} from its {expected}/ directory")
        parser.error(f"{flag} {path} is not a {_REPORT_NAMES[expected]}")
    return report


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, epilog=EPILOG,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--conn", type=Path, help="connect_report.json from svlens conn")
    parser.add_argument("--cdc", type=Path, help="cdc_report.json from svlens cdc")
    parser.add_argument("--format", choices=("sarif", "pr-comment", "pr-comments-json"),
                        default="sarif")
    parser.add_argument("--repo-root", type=Path, default=Path.cwd(),
                        help="repository root that output paths are relative to "
                             "(default: current directory)")
    parser.add_argument("--svlens-cwd", type=Path, default=None,
                        help="directory svlens ran in; relative report paths are "
                             "resolved against it (default: --repo-root). A "
                             "relative value is relative to the current directory, "
                             "not to --repo-root")
    parser.add_argument("--include-info", action="store_true",
                        help="also emit INFO CDC crossings, such as recognized synchronizers")
    parser.add_argument("--max-items", type=int, default=50)
    parser.add_argument("--output", type=Path, help="write to file instead of stdout")
    args = parser.parse_args(argv)
    if not args.conn and not args.cdc:
        parser.error("at least one of --conn or --cdc is required")
    if args.max_items < 0:
        parser.error("--max-items must be non-negative")

    conn = load_report(parser, "--conn", args.conn, "conn") if args.conn else None
    cdc = load_report(parser, "--cdc", args.cdc, "cdc") if args.cdc else None
    paths = PathMapper(args.repo_root, args.svlens_cwd)
    if args.format == "sarif":
        output = json.dumps(to_sarif(conn, cdc, paths, args.include_info), indent=2) + "\n"
    elif args.format == "pr-comments-json":
        output = json.dumps(to_pr_comments(conn, cdc, paths, args.max_items,
                                           args.include_info), indent=2) + "\n"
    else:
        output = to_pr_comment(conn, cdc, args.max_items, paths, args.include_info)
    if paths.outside:
        if args.svlens_cwd is None:
            hint = ("if svlens ran in another directory, pass that directory with "
                    "--svlens-cwd")
        else:
            hint = ("relative report paths were resolved against --svlens-cwd "
                    f"{os.path.abspath(args.svlens_cwd)} (a relative --svlens-cwd is "
                    "relative to the current directory, not to --repo-root)")
        print(f"report_convert.py: warning: {paths.outside} finding location(s) are "
              f"outside --repo-root {args.repo_root}, so they have no repository path; "
              f"{hint}", file=sys.stderr)
    if args.output:
        try:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(output, encoding="utf-8")
        except OSError as error:
            parser.error(f"cannot write --output {args.output}: {error.strerror or error}")
    else:
        print(output, end="")


if __name__ == "__main__":
    main()
