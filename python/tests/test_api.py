import json
import os
import stat
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "python"))
import svlens

# Stand-in for the svlens executable: writes FAKE_CONTENT (default
# {"summary": {}}) to each comma-separated report path in FAKE_REPORT under
# the -o directory, echoes FAKE_STDERR, records its argv in FAKE_ARGV, and
# exits with FAKE_EXIT. Like svlens with a missing input file, it exits 255
# first when the file FAKE_INPUT names does not exist.
FAKE_SVLENS = textwrap.dedent(f"""\
    #!{sys.executable}
    import json, os, sys
    from pathlib import Path
    args = sys.argv[1:]
    Path(os.environ["FAKE_ARGV"]).write_text(json.dumps(args))
    if os.environ.get("FAKE_INPUT") and not Path(os.environ["FAKE_INPUT"]).is_file():
        sys.exit("input: cannot open file")
    out = Path(args[args.index("-o") + 1])
    out.mkdir(parents=True, exist_ok=True)
    for name in filter(None, os.environ.get("FAKE_REPORT", "").split(",")):
        (out / name).parent.mkdir(parents=True, exist_ok=True)
        (out / name).write_text(os.environ.get("FAKE_CONTENT", '{{"summary": {{}}}}'))
    sys.stderr.write(os.environ.get("FAKE_STDERR", ""))
    sys.exit(int(os.environ.get("FAKE_EXIT", "0")))
    """)
ALL_REPORTS = ("svlens_summary.json,conn/connect_report.json,"
               "cdc/cdc_report.json,metrics/metrics_report.json")


class ApiTests(unittest.TestCase):
    binary = Path(os.environ.get("SVLENS_BINARY", ROOT / "build" / "svlens"))

    def test_conn_returns_findings_even_when_exit_is_nonzero(self):
        report = svlens.conn(
            [ROOT / "tests/sv/conn_modport_width_pos.sv"],
            top="conn_modport_width_pos", binary=self.binary)
        self.assertGreater(report["summary"]["warnings"], 0)
        self.assertTrue(any(issue.get("file") for issue in report["issues"]))
        self.assertGreater(report.exit_code, 0)
        self.assertIsNone(report.output_dir)

    def test_metrics_and_all_modes_return_json(self):
        fixture = ROOT / "tests/sv/metrics/simple_cone.sv"
        metrics = svlens.metrics([fixture], top="simple_cone", binary=self.binary)
        self.assertGreater(metrics["summary"]["outputs_analyzed"], 0)
        combined = svlens.all_modes([fixture], top="simple_cone", binary=self.binary)
        self.assertEqual(combined["summary"]["mode"], "all")
        self.assertIn("roots", combined["metrics"])

    def test_single_path_string_is_one_source_file(self):
        fixture = str(ROOT / "tests/sv/metrics/simple_cone.sv")
        report = svlens.metrics(fixture, top="simple_cone", binary=self.binary)
        self.assertGreater(report["summary"]["outputs_analyzed"], 0)
        report = svlens.metrics(Path(fixture), top="simple_cone", binary=self.binary)
        self.assertGreater(report["summary"]["outputs_analyzed"], 0)

    def test_all_modes_never_returns_paths_into_a_deleted_directory(self):
        fixture = ROOT / "tests/sv/metrics/simple_cone.sv"
        combined = svlens.all_modes([fixture], top="simple_cone", binary=self.binary)
        self.assertTrue(combined["summary"]["reports"])
        self.assertTrue(all(value is None for value in combined["summary"]["reports"].values()))
        self.assertTrue(all(value is None for value in combined["summary"]["outputs"].values()))

    def test_output_dir_keeps_reports_at_the_returned_paths(self):
        fixture = ROOT / "tests/sv/metrics/simple_cone.sv"
        with tempfile.TemporaryDirectory() as keep:
            combined = svlens.all_modes([fixture], top="simple_cone", binary=self.binary,
                                        output_dir=Path(keep) / "reports")
            self.assertEqual(combined.output_dir, Path(keep) / "reports")
            for path in combined["summary"]["reports"].values():
                self.assertTrue(Path(path).is_file(), path)
            report = svlens.conn([fixture], top="simple_cone", binary=self.binary,
                                 output_dir=keep)
            self.assertTrue((Path(keep) / "connect_report.json").is_file())
            self.assertEqual(report.output_dir, Path(keep))

    def test_baseline_from_the_last_run_in_output_dir_is_read_not_deleted(self):
        fixture = ROOT / "tests/sv/metrics/simple_cone.sv"
        with tempfile.TemporaryDirectory() as keep:
            svlens.metrics([fixture], top="simple_cone", binary=self.binary, output_dir=keep)
            baseline = str(Path(keep) / "metrics_report.json")
            report = svlens.metrics([fixture], top="simple_cone", binary=self.binary,
                                    output_dir=keep, extra_args=["--baseline", baseline,
                                                                 "--fail-on-regression"])
            self.assertEqual(report.exit_code, 0)
            self.assertEqual(report["baseline_diff"]["baseline"], baseline)
            self.assertEqual(report["baseline_diff"]["regressions"], 0)

    def test_reserved_extra_args_raise_value_error(self):
        for flag in ("-o", "--output", "--format", "--top"):
            with self.subTest(flag=flag), self.assertRaisesRegex(ValueError, flag):
                svlens.conn(["a.sv"], top="top", binary=self.binary,
                            extra_args=[flag, "x"])
        with self.assertRaisesRegex(ValueError, "--cdc-format"):
            svlens.all_modes(["a.sv"], top="top", binary=self.binary,
                             extra_args=["--cdc-format", "md"])
        with self.assertRaises(TypeError):
            svlens.cdc(["a.sv"], top="top", binary=self.binary, extra_args="--strict")

    def test_missing_binary_is_reported_as_not_found(self):
        with self.assertRaisesRegex(svlens.SvlensError, "not found.*/nonexistent/svlens"):
            svlens.conn(["missing.sv"], top="top", binary="/nonexistent/svlens")
        with self.assertRaisesRegex(svlens.SvlensError, "not found.*on PATH"):
            svlens.conn(["missing.sv"], top="top", binary="svlens-no-such-command")
        with mock.patch.dict(os.environ, {"PATH": ""}):
            os.environ.pop("SVLENS_BINARY", None)
            with self.assertRaisesRegex(svlens.SvlensError,
                                        "binary=.*SVLENS_BINARY.*PATH"):
                svlens.conn(["missing.sv"], top="top")

    def test_non_executable_binary_is_reported_as_not_runnable(self):
        with (tempfile.NamedTemporaryFile(prefix="svlens-") as plain,
              self.assertRaisesRegex(svlens.SvlensError, "not runnable")):
            svlens.conn(["missing.sv"], top="top", binary=plain.name)


class ExitCodeContractTests(unittest.TestCase):
    """Exit 255 is a failure; 0..254 is a completed run with a report."""

    def setUp(self):
        self.work = tempfile.TemporaryDirectory()
        self.addCleanup(self.work.cleanup)
        work = Path(self.work.name)
        self.binary = work / "svlens"
        self.binary.write_text(FAKE_SVLENS)
        self.binary.chmod(self.binary.stat().st_mode | stat.S_IXUSR)
        self.argv = work / "argv.json"
        environment = mock.patch.dict(os.environ, {"FAKE_ARGV": str(self.argv)})
        environment.start()
        self.addCleanup(environment.stop)

    def fake(self, exit_code, report="", stderr="", content='{"summary": {}}'):
        os.environ.update(FAKE_EXIT=str(exit_code), FAKE_REPORT=report,
                          FAKE_STDERR=stderr, FAKE_CONTENT=content)

    def test_exit_255_raises_with_svlens_diagnostics(self):
        diagnostic = "rtl/bad.sv:2:16: error: expected expression\n"
        self.fake(255, stderr=diagnostic)
        with self.assertRaises(svlens.SvlensError) as caught:
            svlens.conn(["rtl/bad.sv"], top="top", binary=self.binary)
        self.assertIn("failed (exit 255)", str(caught.exception))
        self.assertIn("rtl/bad.sv:2:16: error: expected expression", str(caught.exception))
        self.assertEqual(caught.exception.returncode, 255)
        self.assertEqual(caught.exception.stderr, diagnostic)

    def test_exit_255_is_a_failure_even_if_a_report_exists(self):
        self.fake(255, report="cdc_report.json", stderr="svlens cdc: error: bad\n")
        with self.assertRaisesRegex(svlens.SvlensError, "svlens cdc: error: bad"):
            svlens.cdc(["a.sv"], top="top", binary=self.binary)

    def test_finding_counts_return_the_report_and_exit_code(self):
        for exit_code in (1, 3, 254):
            with self.subTest(exit_code=exit_code):
                self.fake(exit_code, report="connect_report.json",
                          stderr="svlens conn: warning: something\n")
                report = svlens.conn(["a.sv"], top="top", binary=self.binary)
                self.assertEqual(report, {"summary": {}})
                self.assertEqual(report.exit_code, exit_code)
                self.assertIn("warning", report.stderr)

    def test_metrics_regression_exit_is_not_an_error(self):
        self.fake(2, report="metrics_report.json")
        report = svlens.metrics(["a.sv"], top="top", binary=self.binary,
                                extra_args=["--fail-on-regression"])
        self.assertEqual(report.exit_code, 2)

    def test_completed_run_without_report_is_an_error(self):
        self.fake(0)
        with self.assertRaisesRegex(svlens.SvlensError, "exited 0 without writing"):
            svlens.cdc(["a.sv"], top="top", binary=self.binary)

    def test_failed_run_never_returns_an_earlier_report_from_output_dir(self):
        # Released svlens binaries exit 1 (not 255) on an elaboration error
        # and write no report; the previous run's report must not stand in.
        output = Path(self.work.name) / "reports"
        self.fake(1, report="connect_report.json")
        self.assertEqual(svlens.conn(["good.sv"], top="top", binary=self.binary,
                                     output_dir=output).exit_code, 1)
        (output / "notes.txt").write_text("kept")
        self.fake(1, stderr="Error: elaboration reported 1 error(s)\n")
        with self.assertRaises(svlens.SvlensError) as caught:
            svlens.conn(["bad.sv"], top="top", binary=self.binary, output_dir=output)
        self.assertRegex(str(caught.exception),
                         r"exited 1 without writing \S*connect_report\.json")
        self.assertIn("elaboration reported 1 error(s)", str(caught.exception))
        self.assertFalse((output / "connect_report.json").exists())
        self.assertEqual((output / "notes.txt").read_text(), "kept")

    def test_all_modes_failure_never_returns_earlier_reports_from_output_dir(self):
        output = Path(self.work.name) / "reports"
        self.fake(0, report=ALL_REPORTS)
        svlens.all_modes(["good.sv"], top="top", binary=self.binary, output_dir=output)
        self.fake(1, report="svlens_summary.json")
        with self.assertRaises(svlens.SvlensError) as caught:
            svlens.all_modes(["bad.sv"], top="top", binary=self.binary, output_dir=output)
        first_line = str(caught.exception).splitlines()[0]
        for name in ("connect_report.json", "cdc_report.json", "metrics_report.json"):
            self.assertIn(name, first_line)
        self.assertNotIn("svlens_summary.json", first_line)

    def test_report_named_as_an_input_is_kept_for_the_run(self):
        # A baseline from the last run, given as "--opt path" or "--opt=path".
        cases = (
            (svlens.metrics, "metrics_report.json", ["--baseline", "{}"]),
            (svlens.conn, "connect_report.json", ["--diff={}"]),
            (svlens.all_modes, "metrics/metrics_report.json", ["--metrics-baseline", "{}"]),
        )
        for run, name, args in cases:
            with self.subTest(report=name, args=args):
                output = Path(self.work.name) / run.__name__
                reports = ALL_REPORTS if run is svlens.all_modes else name
                self.fake(0, report=reports, content='{"previous": true}')
                run(["a.sv"], top="top", binary=self.binary, output_dir=output)
                baseline = output / name
                os.environ["FAKE_INPUT"] = str(baseline)
                self.fake(0, report=reports, content='{"summary": {}}')
                result = run(["a.sv"], top="top", binary=self.binary, output_dir=output,
                             extra_args=[arg.format(baseline) for arg in args])
                self.assertEqual(result.exit_code, 0)
                self.assertEqual(json.loads(baseline.read_text()), {"summary": {}})

    def test_report_linked_to_the_named_baseline_is_never_written_through(self):
        # M1: svlens rewrites a report in place (as this fake does), so a
        # report in output_dir that is a hard link or symlink to the named
        # baseline must be replaced first, or the write lands in the baseline.
        for kind in ("hardlink", "symlink"):
            with self.subTest(kind=kind):
                output, snapshot = Path(self.work.name) / kind / "reports", Path(self.work.name) / kind / "snap"
                output.mkdir(parents=True)
                snapshot.mkdir()
                baseline, report = snapshot / "metrics_report.json", output / "metrics_report.json"
                baseline.write_text('{"previous": true}')
                if kind == "hardlink":
                    os.link(baseline, report)
                else:
                    report.symlink_to(baseline)
                os.environ["FAKE_INPUT"] = str(baseline)
                self.fake(0, report="metrics_report.json", content='{"summary": {}}')
                result = svlens.metrics(["a.sv"], top="top", binary=self.binary, output_dir=output,
                                        extra_args=["--baseline", str(baseline)])
                self.assertEqual(result, {"summary": {}})
                self.assertEqual(json.loads(baseline.read_text()), {"previous": True})
                self.assertEqual(json.loads(report.read_text()), {"summary": {}})
                self.assertFalse(report.is_symlink())
                self.assertEqual(sorted(p.name for p in output.iterdir()), ["metrics_report.json"])

    def test_a_run_that_does_not_write_the_kept_report_leaves_it_as_it_was(self):
        # L11: the private copy must not outlive a run that did not write the
        # report: the user's entry comes back with its inode, mode and mtime,
        # or as the symlink it was.
        for kind in ("plain", "symlink"):
            for exit_code in (255, 1):
                with self.subTest(kind=kind, exit_code=exit_code):
                    work = Path(self.work.name) / f"{kind}{exit_code}"
                    output = work / "reports"
                    output.mkdir(parents=True)
                    report = output / "metrics_report.json"
                    if kind == "plain":
                        baseline = report
                        report.write_text('{"previous": true}')
                        report.chmod(0o444)
                        old_time = 1_600_000_000 * 10**9
                        os.utime(report, ns=(old_time, old_time))
                    else:
                        baseline = work / "gold.json"
                        baseline.write_text('{"previous": true}')
                        report.symlink_to(baseline)
                    before = os.lstat(report)
                    self.fake(exit_code, stderr="Error: elaboration failed\n")
                    with self.assertRaises(svlens.SvlensError):
                        svlens.metrics(["a.sv"], top="top", binary=self.binary, output_dir=output,
                                       extra_args=["--baseline", str(baseline)])
                    after = os.lstat(report)
                    self.assertEqual((after.st_ino, after.st_mode, after.st_mtime_ns),
                                     (before.st_ino, before.st_mode, before.st_mtime_ns))
                    self.assertEqual(json.loads(report.read_text()), {"previous": True})
                    self.assertEqual([p.name for p in output.iterdir()], ["metrics_report.json"])

    def test_later_preparation_failure_restores_the_first_input(self):
        output = Path(self.work.name) / "reports"
        conn = output / "conn" / "connect_report.json"
        cdc = output / "cdc" / "cdc_report.json"
        for report in (conn, cdc):
            report.parent.mkdir(parents=True)
            report.write_text('{"previous": true}')
        before = conn.stat()
        unlink = Path.unlink

        def fail_on_cdc(path, **kwargs):
            if path == cdc:
                raise PermissionError("cannot remove cdc report")
            unlink(path, **kwargs)

        with (mock.patch.object(Path, "unlink", fail_on_cdc),
              self.assertRaisesRegex(svlens.SvlensError, "cannot remove the previous report")):
            svlens.all_modes(["a.sv"], top="top", binary=self.binary, output_dir=output,
                             extra_args=["--conn-diff", str(conn)])
        self.assertFalse(self.argv.exists())
        self.assertEqual(conn.stat().st_ino, before.st_ino)
        self.assertEqual(conn.stat().st_mtime_ns, before.st_mtime_ns)
        self.assertEqual(list(conn.parent.iterdir()), [conn])

    def test_kept_report_does_not_overwrite_files_from_an_interrupted_run(self):
        output = Path(self.work.name) / "reports"
        output.mkdir()
        report = output / "metrics_report.json"
        report.write_text('{"previous": true}')
        original = output / ".metrics_report.json.svlens-original"
        original.write_text("saved original")
        other = output / "unrelated"
        other.write_text("unrelated")
        scratch = output / ".metrics_report.json.svlens-input"
        scratch.symlink_to(other)
        self.fake(0, report=report.name)
        svlens.metrics(["a.sv"], top="top", binary=self.binary, output_dir=output,
                       extra_args=["--baseline", str(report)])
        self.assertEqual(other.read_text(), "unrelated")
        self.assertTrue(scratch.is_symlink())
        self.assertEqual(original.read_text(), "saved original")
        self.assertEqual(json.loads(report.read_text()), {"summary": {}})

    def test_a_rewritten_kept_report_keeps_its_mode(self):
        output = Path(self.work.name) / "reports"
        output.mkdir()
        report = output / "metrics_report.json"
        report.write_text('{"previous": true}')
        report.chmod(0o640)
        self.fake(0, report="metrics_report.json", content='{"summary": {}}')
        svlens.metrics(["a.sv"], top="top", binary=self.binary, output_dir=output,
                       extra_args=["--baseline", str(report)])
        self.assertEqual(json.loads(report.read_text()), {"summary": {}})
        self.assertEqual(report.stat().st_mode & 0o777, 0o640)
        self.assertEqual([p.name for p in output.iterdir()], ["metrics_report.json"])

    def test_kept_input_report_that_the_run_does_not_rewrite_is_an_error(self):
        output = Path(self.work.name) / "reports"
        self.fake(0, report=ALL_REPORTS, content='{"previous": true}')
        svlens.all_modes(["a.sv"], top="top", binary=self.binary, output_dir=output)
        baseline = output / "metrics" / "metrics_report.json"
        self.fake(1, stderr="Error: elaboration reported 1 error(s)\n")
        with self.assertRaises(svlens.SvlensError) as caught:
            svlens.all_modes(["bad.sv"], top="top", binary=self.binary, output_dir=output,
                             extra_args=["--metrics-baseline", str(baseline)])
        self.assertRegex(str(caught.exception).splitlines()[0],
                         r"exited 1 without writing .*metrics_report\.json")
        self.assertEqual(json.loads(baseline.read_text()), {"previous": True})
        self.assertFalse((output / "conn" / "connect_report.json").exists())

    def test_unreadable_report_is_an_error(self):
        self.fake(0, report="cdc_report.json", content="{")
        with self.assertRaisesRegex(svlens.SvlensError,
                                    "unreadable report .*cdc_report.json"):
            svlens.cdc(["a.sv"], top="top", binary=self.binary)

    def test_empty_files_argument_is_rejected_before_running(self):
        self.fake(0, report="connect_report.json")
        for files in ("", b"", []):
            with self.subTest(files=files), self.assertRaisesRegex(
                    ValueError, "exactly one of files or filelist"):
                # Empty bytes exercise invalid input outside the typed API.
                svlens.conn(files, top="top", binary=self.binary)  # pyright: ignore[reportArgumentType]
        with self.assertRaisesRegex(ValueError, "empty path"):
            svlens.conn(["a.sv", ""], top="top", binary=self.binary)
        self.assertFalse(self.argv.exists())

    def test_filelist_is_passed_with_capital_f(self):
        self.fake(0, report="connect_report.json")
        svlens.conn(filelist="rtl/files.f", top="top", binary=self.binary,
                    extra_args=["--check-protocol"])
        argv = json.loads(self.argv.read_text())
        self.assertEqual(argv[-3:], ["--check-protocol", "-F", "rtl/files.f"])

    def test_binary_found_through_environment_then_path(self):
        self.fake(0, report="connect_report.json")
        with mock.patch.dict(os.environ, {"SVLENS_BINARY": str(self.binary)}):
            self.assertEqual(svlens.conn("a.sv", top="top").exit_code, 0)
        with mock.patch.dict(os.environ, {"PATH": str(self.binary.parent)}):
            os.environ.pop("SVLENS_BINARY", None)
            self.assertEqual(svlens.conn("a.sv", top="top").exit_code, 0)


if __name__ == "__main__":
    unittest.main()
