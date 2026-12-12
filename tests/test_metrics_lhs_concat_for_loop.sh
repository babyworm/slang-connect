#!/bin/bash
# Phase B regression guard for the metrics LHS-concat + for-loop
# fixture. Codifies current TransformExtractor behavior so any
# accidental drop in node/depth/normalization counts is surfaced.
set -euo pipefail

SVLENS_BINARY="$1"
if [ ! -x "$SVLENS_BINARY" ]; then
    echo "FAIL: missing binary: $SVLENS_BINARY" >&2
    exit 1
fi

OUTDIR="$(mktemp -d)"
trap 'rm -rf "$OUTDIR"' EXIT

FIXTURE="tests/sv/metrics/lhs_concat_for_loop.sv"

"$SVLENS_BINARY" metrics "$FIXTURE" --top lhs_concat_for_loop \
    -o "$OUTDIR/r" >/dev/null 2>&1

python3 - <<PY
import json, sys
r = json.load(open("$OUTDIR/r/metrics_report.json"))
roots = {rt["root_id"]: rt for rt in r.get("roots", [])}
unsupported = r["summary"]["unsupported_count"]

# Codified expectations:
#   - 3 roots (data_out, hi, lo)
#   - data_out: the loop is unrolled into 4 lanes of
#     {data_in slice, mask_in bit select, {..} wrapper, replicate, xor,
#     data_out slice assign} = 24 nodes; only the xor is logic, so depth 1.
#     The four lanes collapse into 4 groups (data_in slice, replicate, xor,
#     assign); the 1-bit selects and wrappers stay ungrouped (8) -> 12.
#   - hi / lo: not + concat + slice assign = 3 nodes each, depth 1.
#   - no unsupported events
assert sorted(roots) == ["data_out", "hi", "lo"], f"FAIL: roots {sorted(roots)}"
got = {k: (v["raw_node_count"], v["logic_depth_est"], v["normalized_transform_count"])
       for k, v in roots.items()}
want = {"data_out": (24, 1, 12), "hi": (3, 1, 3), "lo": (3, 1, 3)}
assert got == want, f"FAIL: (raw, depth, normalized) {got}, expected {want}"
# Per-root raw_node_count sums double-count shared fanin nodes (the
# {mask_in, ~mask_in} concat RHS is shared by the hi and lo cones),
# whereas the global "transform nodes extracted" counter de-duplicates.
total_raw = sum(rt["raw_node_count"] for rt in roots.values())
assert total_raw == 30, f"FAIL: expected 30 total raw nodes, got {total_raw}"
assert not any(rt["approximate"] for rt in roots.values()), roots

assert unsupported == 0, f"FAIL: unsupported_count={unsupported}, expected 0"

print("PASS: lhs_concat_for_loop metrics within Phase B baseline")
PY
