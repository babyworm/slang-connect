#!/bin/bash
# The function-inlining budget of the whole design (see
# tests/sv/metrics/budget/inline_run_budget.sv): an exponential function
# called from 64 places stops being inlined once the design has spent
# 524288 nodes and calls, so peak memory stays bounded; a realistic design
# with 64 calls of a CRC function is still inlined exactly.
set -euo pipefail

SVLENS_BINARY="$1"
if [ ! -x "$SVLENS_BINARY" ]; then
    echo "FAIL: missing binary: $SVLENS_BINARY" >&2
    exit 1
fi

OUTDIR="$(mktemp -d)"
trap 'rm -rf "$OUTDIR"' EXIT
FIXTURE=tests/sv/metrics/budget/inline_run_budget.sv

python3 - "$SVLENS_BINARY" "$FIXTURE" "$OUTDIR" <<'PY'
import json, os, resource, subprocess, sys, time

binary, fixture, outdir = sys.argv[1:4]

def run(top, timeout):
    out = f"{outdir}/{top}"
    start = time.monotonic()
    proc = subprocess.run([binary, "metrics", fixture, "--top", top, "-o", out, "-q"],
                          capture_output=True, text=True, timeout=timeout)
    elapsed = time.monotonic() - start
    assert proc.returncode == 0, f"{top}: exit {proc.returncode}: {proc.stderr[-2000:]}"
    return json.load(open(f"{out}/metrics_report.json")), elapsed

def named_causes(r):
    named = {x for u in r["unsupported"] for x in u["roots"]}
    bad = [f'{x["root_kind"]}:{x["root_id"]}' for x in r["roots"]
           if x["approximate"] and f'{x["root_kind"]}:{x["root_id"]}' not in named]
    assert not bad, f"approximate without an unsupported[] cause: {bad}"

# Without the design-wide budget each of the 64 calls costs about 80 MB.
r, elapsed = run("run_budget", timeout=300)
rss_kib = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
if sys.platform == "darwin":
    rss_kib //= 1024  # bytes there, KiB on Linux
# ASan's shadow memory more than doubles the peak (1.3 GiB for 590 MiB), so
# the bound holds for uninstrumented builds only.
if not os.environ.get("SVLENS_TEST_ASAN"):
    assert rss_kib < 1024 * 1024, f"run_budget peak RSS {rss_kib} KiB is not under 1 GiB"
[y] = [x for x in r["roots"] if (x["root_kind"], x["root_id"]) == ("output", "y")]
assert y["approximate"] is True, y
budget = [u for u in r["unsupported"] if u["kind"] == "inline_budget"]
assert len(budget) == 1 and budget[0]["roots"] == ["output:y"], r["unsupported"]
# Calls made after the budget is spent: the outermost f16 calls of most of
# the 64 sites, plus the nested calls cut inside the last inlined one.
assert budget[0]["count"] >= 56, budget[0]
assert all(" is not inlined: inlining budget exceeded (524288 nodes and calls for the "
           "whole design) at tests/sv/metrics/budget/inline_run_budget.sv:" in e
           for e in budget[0]["examples"]), budget[0]
named_causes(r)
print(f"PASS: 64 calls of an exponential function stop at the design budget "
      f"({rss_kib // 1024} MiB peak, {elapsed:.1f} s)")

r, _ = run("crc_many", timeout=120)
[y] = [x for x in r["roots"] if (x["root_kind"], x["root_id"]) == ("output", "y")]
assert y["approximate"] is False and y["raw_node_count"] == 36992, y
assert r["unsupported"] == [], r["unsupported"]
print("PASS: 64 calls of a 64-step CRC function are inlined exactly")
PY
