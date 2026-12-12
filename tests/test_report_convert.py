import ast
import contextlib
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
sys.path.insert(0, str(SCRIPTS))
import report_convert
from report_convert import (PathMapper, python_version_error, to_pr_comment,
                            to_pr_comments, to_sarif)

SYNCHRONIZED = {"id": "INFO-1", "category": "INFO", "rule": "Ac_cdc01",
                "source": "two_ff_sync.q_a", "dest": "two_ff_sync.sync_ff1",
                "sync_type": "two_ff", "recommendation": "",
                "rationale": "Source and destination domains are treated as "
                             "asynchronous; CDC synchronization is required.",
                "dest_file": "rtl/sync.sv", "dest_line": 12}


def run_main(*argv):
    """Run main(); return (exit status, stdout, stderr)."""
    stdout, stderr = io.StringIO(), io.StringIO()
    status = 0
    with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
        try:
            report_convert.main([str(arg) for arg in argv])
        except SystemExit as exit:
            status = exit.code
    return status, stdout.getvalue(), stderr.getvalue()


class ReportConvertTests(unittest.TestCase):
    def test_sarif_preserves_real_file_location_and_logical_cdc_path(self):
        conn = {"issues": [{"type": "WIDTH_MISMATCH", "severity": "ERROR",
                            "port": "top.u_a.o_data", "detail": "width differs",
                            "file": "tests/sv/width_mismatch.sv", "line": 7, "column": 4}]}
        cdc = {"crossings": [{"rule": "Ac_cdc01", "category": "VIOLATION",
                             "source": "top.q_a", "dest": "top.q_b",
                             "dest_file": "tests/cdc/basic/03_two_ff_sync.sv",
                             "dest_line": 8,
                             "recommendation": "insert synchronizer"}]}
        sarif = to_sarif(conn, cdc, Path.cwd())
        self.assertEqual(sarif["version"], "2.1.0")
        self.assertEqual(len(sarif["runs"]), 2)
        conn_result = sarif["runs"][0]["results"][0]
        self.assertEqual(conn_result["level"], "error")
        self.assertEqual(conn_result["locations"][0]["physicalLocation"]
                         ["artifactLocation"]["uri"], "tests/sv/width_mismatch.sv")
        cdc_result = sarif["runs"][1]["results"][0]
        self.assertEqual(cdc_result["ruleId"], "CDC/Ac_cdc01")
        self.assertEqual(cdc_result["locations"][0]["physicalLocation"]
                         ["region"]["startLine"], 8)

    def test_pr_summary_skips_waived_crossing(self):
        text = to_pr_comment(None, {"crossings": [
            {"category": "WAIVED", "rule": "Ac_cdc01", "dest": "top.q0"},
            {"category": "CAUTION", "rule": "Ac_cdc10", "dest": "top.q1"},
        ]})
        self.assertIn("1 finding.", text)
        self.assertIn("Ac_cdc10", text)
        self.assertNotIn("top.q0", text)

    def test_pr_summary_counts_read_right(self):
        # N6: "0 findings; showing the first 0." over an empty table, and
        # "1 findings".
        def crossings(number):
            return {"crossings": [{"category": "VIOLATION", "rule": "Ac_cdc01",
                                   "dest": f"top.q{index}"} for index in range(number)]}
        empty = to_pr_comment(None, crossings(0))
        self.assertIn("\nNo findings.\n", empty)
        self.assertNotIn("showing", empty)
        self.assertNotIn("| Mode |", empty)
        self.assertIn("\n1 finding.\n", to_pr_comment(None, crossings(1)))
        self.assertIn("\n2 findings.\n", to_pr_comment(None, crossings(2)))
        cut = to_pr_comment(None, crossings(3), max_items=2)
        self.assertIn("\n3 findings; showing the first 2.\n", cut)
        self.assertEqual(sum(line.startswith("| cdc") for line in cut.splitlines()), 2)

    def test_review_comment_candidates_require_source_location(self):
        conn = {"issues": [
            {"type": "WIDTH_MISMATCH", "severity": "WARN", "detail": "8 to 16",
             "file": "tests/sv/width_mismatch.sv", "line": 3},
            {"type": "CONVENTION", "detail": "no location"},
        ]}
        comments = to_pr_comments(conn, None, Path.cwd())
        self.assertEqual(len(comments), 1)
        self.assertEqual(comments[0]["path"], "tests/sv/width_mismatch.sv")
        self.assertEqual(comments[0]["line"], 3)
        self.assertEqual(comments[0]["side"], "RIGHT")


class SvlensCwdTests(unittest.TestCase):
    """svlens writes paths relative to its own cwd (rs-06)."""

    def setUp(self):
        self.repo = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.repo)
        (self.repo / "build").mkdir()
        self.conn = {"issues": [{"type": "WIDTH_MISMATCH", "severity": "ERROR",
                                 "port": "top.u.o", "detail": "w",
                                 "file": "../rtl/x.sv", "line": 5}]}
        self.cdc = {"crossings": [{"category": "VIOLATION", "rule": "Ac_cdc01",
                                   "source": "a", "dest": "b",
                                   "dest_file": "../rtl/x.sv", "dest_line": 9}]}

    def test_svlens_cwd_maps_parent_relative_paths_into_the_repo(self):
        paths = PathMapper(self.repo, self.repo / "build")
        comments = to_pr_comments(self.conn, self.cdc, paths)
        self.assertEqual([(c["path"], c["line"]) for c in comments],
                         [("rtl/x.sv", 5), ("rtl/x.sv", 9)])
        self.assertEqual(paths.outside, 0)

    def test_absolute_report_paths_are_made_repo_relative(self):
        conn = {"issues": [dict(self.conn["issues"][0],
                                file=str(self.repo / "rtl" / "x.sv"))]}
        sarif = to_sarif(conn, None, PathMapper(self.repo, Path("/elsewhere")))
        self.assertEqual(sarif["runs"][0]["results"][0]["locations"][0]
                         ["physicalLocation"]["artifactLocation"]["uri"], "rtl/x.sv")

    def test_symlinked_directory_inside_the_repo_keeps_its_repo_path(self):
        shared = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, shared)
        (self.repo / "ip").symlink_to(shared, target_is_directory=True)
        paths = PathMapper(self.repo)
        self.assertEqual(paths.relative("ip/fifo.sv"), "ip/fifo.sv")
        self.assertEqual(paths.relative(str(shared / "fifo.sv")), None)
        self.assertEqual(paths.outside, 1)

    def test_paths_outside_the_repo_are_counted_and_warned_about(self):
        report = self.repo / "build" / "connect_report.json"
        report.write_text(json.dumps(self.conn))
        status, stdout, stderr = run_main("--conn", report, "--repo-root", self.repo,
                                          "--format", "pr-comments-json")
        self.assertEqual(status, 0)
        self.assertEqual(json.loads(stdout), [])
        self.assertIn("1 finding location(s) are outside --repo-root", stderr)
        self.assertIn("--svlens-cwd", stderr)

        status, stdout, stderr = run_main("--conn", report, "--repo-root", self.repo,
                                          "--svlens-cwd", self.repo / "build",
                                          "--format", "pr-comments-json")
        self.assertEqual(json.loads(stdout)[0]["path"], "rtl/x.sv")
        self.assertEqual(stderr, "")

    def test_relative_svlens_cwd_is_relative_to_the_current_directory(self):
        report = self.repo / "build" / "connect_report.json"
        report.write_text(json.dumps(self.conn))
        elsewhere = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, elsewhere)
        self.addCleanup(os.chdir, os.getcwd())
        os.chdir(elsewhere)
        status, stdout, stderr = run_main("--conn", report, "--repo-root", self.repo,
                                          "--svlens-cwd", "build",
                                          "--format", "pr-comments-json")
        self.assertEqual((status, json.loads(stdout)), (0, []))
        self.assertIn(f"resolved against --svlens-cwd {Path.cwd() / 'build'}", stderr)
        self.assertIn("relative to the current directory, not to --repo-root", stderr)

        os.chdir(self.repo)
        status, stdout, stderr = run_main("--conn", report, "--svlens-cwd", "build",
                                          "--format", "pr-comments-json")
        self.assertEqual(json.loads(stdout)[0]["path"], "rtl/x.sv")
        self.assertEqual(stderr, "")


class InfoCrossingTests(unittest.TestCase):
    """Recognized synchronizers are not alerts (rs-08)."""

    def test_info_crossings_are_left_out_by_default(self):
        cdc = {"crossings": [SYNCHRONIZED]}
        self.assertEqual(to_sarif(None, cdc, Path.cwd())["runs"][0]["results"], [])
        self.assertEqual(to_pr_comments(None, cdc, Path.cwd()), [])
        text = to_pr_comment(None, cdc)
        self.assertIn("No findings.", text)
        self.assertIn("1 informational CDC crossing (INFO), such as recognized synchronizers, "
                      "is not listed; pass --include-info to list it.", text)
        self.assertNotIn("| Mode |", text)

    def test_included_info_crossings_never_say_synchronization_is_required(self):
        cdc = {"crossings": [SYNCHRONIZED]}
        result = to_sarif(None, cdc, Path.cwd(), include_info=True)["runs"][0]["results"][0]
        self.assertEqual(result["level"], "note")
        self.assertNotIn("synchronization is required", result["message"]["text"])
        self.assertIn("two_ff synchronizer", result["message"]["text"])
        comment = to_pr_comments(None, cdc, Path.cwd(), include_info=True)[0]
        self.assertTrue(comment["body"].endswith("no action required"))
        text = to_pr_comment(None, cdc, include_info=True)
        row = [line for line in text.splitlines() if line.startswith("| cdc")][0]
        self.assertTrue(row.rstrip(" |").endswith("no action required"), row)

    def test_info_crossing_with_recommendation_keeps_it(self):
        gated = dict(SYNCHRONIZED, sync_type="none",
                     recommendation="[Ac_cdc01] Gated-clock crossing — verify clock gating is safe")
        result = to_sarif(None, {"crossings": [gated]}, Path.cwd(),
                          include_info=True)["runs"][0]["results"][0]
        self.assertIn("Gated-clock crossing", result["message"]["text"])


class GarbledConnIssueTests(unittest.TestCase):
    """Text-scan conn rules report file text as 'port' and no file (rs-07)."""

    ISSUES = {"issues": [
        {"type": "CONVENTION", "severity": "INFO",
         "port": "rtl/x.sv.rtl/x.sv:13", "detail": "line length 131 exceeds max 100",
         "line": 13, "column": 101},
        {"type": "CONVENTION", "severity": "INFO", "port": "rtl/x.sv.2",
         "detail": "bare integer literal", "line": 454},
        {"type": "SYNTH_RISK", "severity": "WARN", "port": "top.u_a[0].y_latch",
         "detail": "latch", "line": 16},
        {"type": "DANGLING_OUTPUT", "severity": "WARN", "detail": "unused"},
    ]}

    def test_sarif_uses_only_hierarchical_names_as_logical_locations(self):
        results = to_sarif(self.ISSUES, None, Path.cwd())["runs"][0]["results"]
        self.assertEqual(len(results), 4)
        self.assertEqual(results[0]["locations"], [])
        self.assertEqual(results[1]["locations"], [])
        self.assertIn("(line 13; svlens reported no source file)",
                      results[0]["message"]["text"])
        self.assertEqual(results[2]["locations"][0]["logicalLocations"],
                         [{"fullyQualifiedName": "top.u_a[0].y_latch"}])
        self.assertEqual(results[3]["locations"], [])

    def test_pr_summary_shows_line_without_garbled_port(self):
        text = to_pr_comment(self.ISSUES, None)
        self.assertNotIn("rtl/x.sv.rtl", text)
        self.assertIn("| line 13 |", text)
        self.assertIn("| line 16 (top.u_a[0].y_latch) |", text)
        self.assertIn("| <no location> |", text)
        self.assertEqual(to_pr_comments(self.ISSUES, None, Path.cwd()), [])


class CliErrorTests(unittest.TestCase):
    """Bad inputs give a one-line error, not a traceback (rs-17)."""

    def setUp(self):
        self.work = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.work)
        self.conn = self.work / "connect_report.json"
        self.conn.write_text(json.dumps({"issues": [], "connections": []}))
        self.cdc = self.work / "cdc_report.json"
        self.cdc.write_text(json.dumps({"crossings": []}))

    def test_missing_input_is_a_clear_error(self):
        status, _, stderr = run_main("--conn", self.work / "missing.json")
        self.assertEqual(status, 2)
        self.assertIn("cannot read --conn", stderr)
        self.assertIn("No such file or directory", stderr)
        self.assertNotIn("Traceback", stderr)

    def test_directory_input_is_a_clear_error(self):
        status, _, stderr = run_main("--cdc", self.work)
        self.assertEqual(status, 2)
        self.assertIn("is a directory", stderr)
        self.assertIn("cdc_report.json", stderr)

    def test_non_utf8_input_is_a_clear_error(self):
        binary = self.work / "binary.json"
        binary.write_bytes(b"\xff\xfe")
        status, _, stderr = run_main("--conn", binary)
        self.assertEqual(status, 2)
        self.assertIn("is not a UTF-8 JSON report", stderr)
        self.assertIn("connect_report.json", stderr)
        self.assertNotIn("Traceback", stderr)
        self.assertEqual(len([line for line in stderr.splitlines()
                              if "error:" in line]), 1)

    def test_invalid_json_is_a_clear_error(self):
        bad = self.work / "bad.json"
        bad.write_text("{")
        status, _, stderr = run_main("--conn", bad)
        self.assertEqual(status, 2)
        self.assertIn("is not valid JSON", stderr)

    def test_swapped_reports_are_detected(self):
        status, _, stderr = run_main("--conn", self.cdc, "--cdc", self.conn)
        self.assertEqual(status, 2)
        self.assertIn("were --conn and --cdc swapped?", stderr)
        status, _, stderr = run_main("--cdc", self.conn)
        self.assertEqual(status, 2)
        self.assertIn("pass it with --conn", stderr)

    def test_output_parent_directory_is_created(self):
        target = self.work / "new" / "dir" / "svlens.sarif"
        status, _, stderr = run_main("--conn", self.conn, "--output", target)
        self.assertEqual((status, stderr), (0, ""))
        self.assertEqual(json.loads(target.read_text())["version"], "2.1.0")

    def test_unwritable_output_is_a_clear_error(self):
        status, _, stderr = run_main("--conn", self.conn, "--output", self.conn / "x.sarif")
        self.assertEqual(status, 2)
        self.assertIn("cannot write --output", stderr)


class PythonVersionTests(unittest.TestCase):
    """report_convert.py needs Python 3.10+ and says so (rs-18)."""

    def test_old_python_gets_a_clear_message(self):
        self.assertIn("requires Python 3.10 or newer (found 3.9.18)",
                      python_version_error((3, 9, 18, "final", 0)))
        self.assertIsNone(python_version_error((3, 10, 0)))

    SOURCE_PATH = SCRIPTS / "report_convert.py"

    def test_script_compiles_on_python_3_6(self):
        # The version check can only run if older interpreters can compile
        # the script: no 3.7+ syntax, and no "from __future__ import
        # annotations", which is a compile error before Python 3.7.
        tree = ast.parse(self.SOURCE_PATH.read_text(), feature_version=(3, 6))
        futures = [alias.name for node in ast.walk(tree)
                   if isinstance(node, ast.ImportFrom) and node.module == "__future__"
                   for alias in node.names]
        self.assertEqual(futures, [])

    def test_version_check_runs_before_any_3_10_only_code(self):
        source = self.SOURCE_PATH.read_text()
        tree = ast.parse(source)
        gate = next(index for index, node in enumerate(tree.body)
                    if isinstance(node, ast.If) and "__main__" in ast.unparse(node.test))
        # Annotations are evaluated at definition time; none may run before
        # the check (PEP 604 unions and builtin generics fail on 3.6-3.9).
        for node in tree.body[:gate]:
            for inner in ast.walk(node):
                self.assertNotIsInstance(inner, ast.AnnAssign)
                if isinstance(inner, ast.arg):
                    self.assertIsNone(inner.annotation, inner.arg)
                if isinstance(inner, ast.FunctionDef):
                    self.assertIsNone(inner.returns, inner.name)
        namespace = {"__name__": "__main__"}
        with mock.patch.object(sys, "version_info", (3, 6, 15, "final", 0)):
            with self.assertRaises(SystemExit) as caught:
                exec(compile(source, str(self.SOURCE_PATH), "exec"), namespace)
        self.assertEqual(caught.exception.code,
                         "report_convert.py requires Python 3.10 or newer (found 3.6.15)")
        self.assertNotIn("PathMapper", namespace)
        self.assertNotIn("argparse", namespace)

    def test_help_states_the_python_requirement(self):
        status, stdout, _ = run_main("--help")
        self.assertEqual(status, 0)
        self.assertIn("Requires Python 3.10 or newer", stdout)
        self.assertIn("--svlens-cwd", stdout)
        self.assertIn("--include-info", stdout)
        self.assertIn("relative to the current directory", stdout)


if __name__ == "__main__":
    unittest.main()
