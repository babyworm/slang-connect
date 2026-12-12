"""Small Python API around the svlens executable and JSON reports."""

from __future__ import annotations

import contextlib
import json
import os
import shutil
import subprocess
import tempfile
from collections.abc import Sequence
from pathlib import Path

# svlens exit-code contract: 255 means svlens failed (usage, input, compile,
# or I/O error); 0..254 means the run completed and the code is a finding
# count (conn issues, cdc violations) or, for metrics, 2 for a regression.
TOOL_ERROR_EXIT = 255

_REPORT_NAMES = {"conn": "connect_report.json", "cdc": "cdc_report.json",
                 "metrics": "metrics_report.json"}
# Flags the API sets itself; letting extra_args override them would move or
# reformat the JSON report the API reads.
_RESERVED_ARGS = {
    "-o": "use output_dir= instead", "--output": "use output_dir= instead",
    "--top": "use top= instead",
    "--format": "the API always requests JSON reports",
}
_RESERVED_ALL_ARGS = {
    "--conn-format": "the API always requests JSON reports",
    "--cdc-format": "the API always requests JSON reports",
    "--metrics-format": "the API always requests JSON reports",
}

PathArg = str | os.PathLike[str]


class SvlensError(RuntimeError):
    """svlens could not run, failed (exit 255), or wrote no readable report.

    ``stderr`` holds svlens's error output (including compiler diagnostics),
    ``returncode`` the exit status (None when svlens never ran), and
    ``command`` the argument list that was executed.
    """

    def __init__(self, message: str, *, returncode: int | None = None,
                 stderr: str = "", command: list[str] | None = None) -> None:
        super().__init__(message)
        self.returncode = returncode
        self.stderr = stderr
        self.command = command


class Report(dict):
    """A parsed JSON report: a plain dict plus how the svlens run ended.

    ``exit_code`` is svlens's exit status (0..254; see the README for its
    meaning per mode), ``stderr`` its warning output, and ``output_dir`` the
    directory holding the report files, or None when they were written to a
    temporary directory that no longer exists.
    """

    def __init__(self, data: dict, *, exit_code: int, stderr: str,
                 output_dir: Path | None) -> None:
        super().__init__(data)
        self.exit_code = exit_code
        self.stderr = stderr
        self.output_dir = output_dir


def _binary(binary: PathArg | None) -> str:
    """Resolve the executable: binary=, then $SVLENS_BINARY, then PATH."""
    if binary:
        candidate, origin = os.fspath(binary), "binary="
    elif os.environ.get("SVLENS_BINARY"):
        candidate, origin = os.environ["SVLENS_BINARY"], "SVLENS_BINARY"
    else:
        candidate, origin = shutil.which("svlens"), "PATH"
        if candidate is None:
            raise SvlensError("svlens executable not found: pass binary=, set "
                              "SVLENS_BINARY, or put svlens on PATH")
    path = Path(candidate)
    is_bare_name = os.sep not in candidate and (os.altsep or os.sep) not in candidate
    if is_bare_name and not path.exists():
        resolved = shutil.which(candidate)
        if resolved:
            path = Path(resolved)
    if not path.exists():
        where = "on PATH" if is_bare_name else "at that path"
        raise SvlensError(f"svlens executable not found: {candidate!r} "
                          f"(from {origin}) does not exist {where}")
    if not path.is_file() or not os.access(path, os.X_OK):
        raise SvlensError(f"svlens executable is not runnable: {str(path)!r} "
                          f"(from {origin}) is not an executable file")
    return str(path.resolve())


def _source_args(files: Sequence[PathArg] | PathArg | None) -> list[str]:
    # An empty string is no file at all, so the files/filelist check catches
    # it; any other lone path is one file, not a sequence of one-character
    # file names.
    if isinstance(files, (str, bytes)) and not files:
        return []
    if isinstance(files, (str, bytes, os.PathLike)):
        files = [files]
    sources = [os.fsdecode(path) for path in files or ()]
    if "" in sources:
        raise ValueError("files must not contain an empty path")
    return sources


def _check_extra_args(mode: str, extra_args: Sequence[str]) -> list[str]:
    if isinstance(extra_args, (str, bytes)):
        raise TypeError("extra_args must be a sequence of strings, "
                        "e.g. ['--sdc', 'syn/clocks.sdc']")
    reserved = dict(_RESERVED_ARGS)
    if mode == "all":
        reserved.update(_RESERVED_ALL_ARGS)
    for arg in extra_args:
        if arg in reserved:
            raise ValueError(f"extra_args must not contain {arg}: the API "
                             f"manages it ({reserved[arg]})")
    return [str(arg) for arg in extra_args]


def _failure(mode: str, process: subprocess.CompletedProcess,
             command: list[str], reason: str) -> SvlensError:
    stderr = process.stderr or ""
    detail = stderr.strip() or "svlens printed no error message"
    return SvlensError(f"svlens {mode} {reason}:\n{detail}",
                       returncode=process.returncode, stderr=stderr,
                       command=command)


def _report_paths(mode: str, root: Path) -> dict[str, Path]:
    if mode == "all":
        return {"summary": root / "svlens_summary.json",
                "conn": root / "conn" / "connect_report.json",
                "cdc": root / "cdc" / "cdc_report.json",
                "metrics": root / "metrics" / "metrics_report.json"}
    return {mode: root / _REPORT_NAMES[mode]}


def _names_file(args: Sequence[str], path: Path) -> bool:
    """True when an argument ("x" or "--opt=x") names the existing file path."""
    for arg in args:
        value = arg.split("=", 1)[1] if arg.startswith("-") and "=" in arg else arg
        with contextlib.suppress(OSError, ValueError):
            if os.path.samefile(value, path):
                return True
    return False


# mtime given to the private copy of a report that extra_args name (see
# _remove_previous_reports); 2000-01-01 fits every filesystem's range, and a
# write by svlens sets the current time, however coarse the clock.
_KEPT_MTIME_NS = 946_684_800 * 10**9


def _remove_previous_reports(mode: str, reports: dict[str, Path],
                             args: Sequence[str], cleanup: contextlib.ExitStack) -> set[Path]:
    """Delete reports an earlier run left in output_dir.

    Otherwise a run that fails without writing a report (for example an svlens
    that still exits 1 on an elaboration error) would hand back the earlier
    run's report as if it were this run's result. A report that args name as
    an input (a --baseline from the last run) is moved aside instead and a
    private copy, with its mode and an mtime of _KEPT_MTIME_NS, takes its
    place: svlens rewrites a report in place, which must not go through a
    hard link or symlink to the user's file. Return the paths of those copies.
    """
    kept = set()
    for path in reports.values():
        if not (path.is_file() or path.is_symlink()):
            continue
        if _names_file(args, path):
            try:
                # Keep interrupted runs' originals intact. Never recursively
                # delete this directory if restoring the original fails.
                work = Path(tempfile.mkdtemp(dir=path.parent, prefix=f".{path.name}."))
                cleanup.callback(work.rmdir)
                copy, aside = work / "input", work / "original"
                cleanup.callback(copy.unlink, missing_ok=True)
                shutil.copyfile(path, copy)
                shutil.copymode(path, copy)
                os.utime(copy, ns=(_KEPT_MTIME_NS, _KEPT_MTIME_NS))
                os.replace(path, aside)
                cleanup.callback(_settle_kept_report, path, aside)
                os.replace(copy, path)
            except OSError as error:
                raise SvlensError(f"svlens {mode}: cannot copy the report {path} that "
                                  f"extra_args name: {error.strerror or error}") from error
            kept.add(path)
            continue
        try:
            path.unlink()
        except OSError as error:
            raise SvlensError(f"svlens {mode}: cannot remove the previous report "
                              f"{path} from output_dir: {error.strerror or error}"
                              ) from error
    return kept


def _rewritten(path: Path) -> bool:
    """True when path is a file this run wrote (not the untouched private copy)."""
    return path.is_file() and path.stat().st_mtime_ns != _KEPT_MTIME_NS


def _settle_kept_report(path: Path, aside: Path) -> None:
    """Restore the original entry unless the run wrote a new report."""
    if _rewritten(path):
        aside.unlink()
    else:
        os.replace(aside, path)


def _run(mode: str, files: Sequence[PathArg] | PathArg | None, *,
         filelist: PathArg | None, top: str, binary: PathArg | None,
         extra_args: Sequence[str], timeout: float | None,
         output_dir: PathArg | None) -> Report:
    sources = _source_args(files)
    if bool(sources) == bool(filelist):
        raise ValueError("pass exactly one of files or filelist")
    if not top:
        raise ValueError("top must be non-empty")
    extra = _check_extra_args(mode, extra_args)
    executable = _binary(binary)

    directory = (tempfile.TemporaryDirectory(prefix="svlens-python-")
                 if output_dir is None else contextlib.nullcontext(os.fspath(output_dir)))
    with directory as location:
        root = Path(location)
        reports = _report_paths(mode, root)
        command = [executable, mode, "--top", top, "-o", str(root)]
        if mode == "all":
            command += ["--conn-format", "json", "--cdc-format", "json"]
        else:
            command += ["--format", "json"]
        command += extra
        command += ["-F", os.fsdecode(filelist)] if filelist else sources

        with contextlib.ExitStack() as cleanup:
            inputs = (set() if output_dir is None else
                      _remove_previous_reports(mode, reports, extra, cleanup))
            try:
                process = subprocess.run(command, capture_output=True, text=True,
                                         check=False, timeout=timeout)
            except subprocess.TimeoutExpired as error:
                raise SvlensError(f"svlens {mode} timed out after {timeout} s",
                                  command=command) from error
            if process.returncode < 0:
                raise _failure(mode, process, command,
                               f"was killed by signal {-process.returncode}")
            if process.returncode == TOOL_ERROR_EXIT:
                raise _failure(mode, process, command,
                               f"failed (exit {TOOL_ERROR_EXIT})")

            missing = [str(path) for path in reports.values()
                       if not (_rewritten(path) if path in inputs else path.is_file())]
            if missing:
                raise _failure(mode, process, command,
                               f"exited {process.returncode} without writing "
                               f"{', '.join(missing)}")
            data = {}
            for name, path in reports.items():
                try:
                    data[name] = json.loads(path.read_text(encoding="utf-8"))
                except (OSError, ValueError) as error:
                    raise _failure(mode, process, command,
                                   f"exited {process.returncode} with an unreadable "
                                   f"report {path} ({error})") from error

    kept = root if output_dir is not None else None
    if mode == "all":
        if kept is None:
            # The temporary directory is gone; do not hand out its paths.
            for key in ("outputs", "reports"):
                if isinstance(data["summary"].get(key), dict):
                    data["summary"][key] = dict.fromkeys(data["summary"][key])
        result = data
    else:
        result = data[mode]
    return Report(result, exit_code=process.returncode, stderr=process.stderr or "",
                  output_dir=kept)


def conn(files: Sequence[PathArg] | PathArg | None = None, *,
         filelist: PathArg | None = None, top: str,
         binary: PathArg | None = None, extra_args: Sequence[str] = (),
         timeout: float | None = None, output_dir: PathArg | None = None) -> Report:
    """Run ``svlens conn`` and return connect_report.json as a Report (dict).

    A nonzero ``exit_code`` below 255 is the number of counted issues; the
    report is still returned. Exit 255 raises SvlensError.
    """
    return _run("conn", files, filelist=filelist, top=top, binary=binary,
                extra_args=extra_args, timeout=timeout, output_dir=output_dir)


def cdc(files: Sequence[PathArg] | PathArg | None = None, *,
        filelist: PathArg | None = None, top: str,
        binary: PathArg | None = None, extra_args: Sequence[str] = (),
        timeout: float | None = None, output_dir: PathArg | None = None) -> Report:
    """Run ``svlens cdc`` and return cdc_report.json as a Report (dict).

    ``exit_code`` is the VIOLATION count (plus CAUTIONs with --strict).
    """
    return _run("cdc", files, filelist=filelist, top=top, binary=binary,
                extra_args=extra_args, timeout=timeout, output_dir=output_dir)


def metrics(files: Sequence[PathArg] | PathArg | None = None, *,
            filelist: PathArg | None = None, top: str,
            binary: PathArg | None = None, extra_args: Sequence[str] = (),
            timeout: float | None = None, output_dir: PathArg | None = None) -> Report:
    """Run ``svlens metrics`` and return metrics_report.json as a Report (dict).

    ``exit_code`` is 2 when --fail-on-regression found a regression, else 0.
    """
    return _run("metrics", files, filelist=filelist, top=top, binary=binary,
                extra_args=extra_args, timeout=timeout, output_dir=output_dir)


def all_modes(files: Sequence[PathArg] | PathArg | None = None, *,
              filelist: PathArg | None = None, top: str,
              binary: PathArg | None = None, extra_args: Sequence[str] = (),
              timeout: float | None = None, output_dir: PathArg | None = None) -> Report:
    """Run ``svlens all``; return {"summary", "conn", "cdc", "metrics"} dicts.

    Without output_dir the report files are deleted on return, so the path
    fields in summary["outputs"] and summary["reports"] are set to None.
    """
    return _run("all", files, filelist=filelist, top=top, binary=binary,
                extra_args=extra_args, timeout=timeout, output_dir=output_dir)
