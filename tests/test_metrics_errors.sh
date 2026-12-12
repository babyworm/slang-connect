#!/bin/bash
set -euo pipefail

SVLENS_BINARY="$1"
if [ ! -x "$SVLENS_BINARY" ]; then
    echo "FAIL: missing binary: $SVLENS_BINARY" >&2
    exit 1
fi

OUTDIR="$(mktemp -d)"
trap 'rm -rf "$OUTDIR"' EXIT

# ============================================================
# Test 1: missing --top produces error, exit 255
# ============================================================
set +e
"$SVLENS_BINARY" metrics tests/sv/metrics/simple_cone.sv -o "$OUTDIR/e1" 2>/dev/null
E=$?
set -e
[ "$E" -eq 255 ] || { echo "FAIL: missing --top should exit 255, got $E" >&2; exit 1; }
echo "PASS: missing --top"

# ============================================================
# Test 2: invalid --top module not found
# ============================================================
set +e
"$SVLENS_BINARY" metrics tests/sv/metrics/simple_cone.sv --top nonexistent_module -o "$OUTDIR/e2" 2>/dev/null
E=$?
set -e
[ "$E" -eq 255 ] || { echo "FAIL: invalid --top should exit 255, got $E" >&2; exit 1; }
echo "PASS: invalid --top"

# ============================================================
# Test 3: invalid --format value produces error
# ============================================================
set +e
"$SVLENS_BINARY" metrics tests/sv/metrics/simple_cone.sv --top simple_cone --format xml -o "$OUTDIR/e3" 2>/dev/null
E=$?
set -e
[ "$E" -eq 255 ] || { echo "FAIL: invalid --format should exit 255, got $E" >&2; exit 1; }
echo "PASS: invalid --format"

# ============================================================
# Test 4: invalid --roots value produces error
# ============================================================
set +e
"$SVLENS_BINARY" metrics tests/sv/metrics/simple_cone.sv --top simple_cone --roots invalid -o "$OUTDIR/e4" 2>/dev/null
E=$?
set -e
[ "$E" -eq 255 ] || { echo "FAIL: invalid --roots should exit 255, got $E" >&2; exit 1; }
echo "PASS: invalid --roots"

# ============================================================
# Test 5: non-numeric --max-depth handled gracefully
# ============================================================
set +e
"$SVLENS_BINARY" metrics tests/sv/metrics/simple_cone.sv --top simple_cone --max-depth abc -o "$OUTDIR/e5" 2>/dev/null
E=$?
set -e
[ "$E" -eq 255 ] || { echo "FAIL: non-numeric --max-depth should exit 255, got $E" >&2; exit 1; }
echo "PASS: non-numeric --max-depth"

# ============================================================
# Test 6: --baseline with nonexistent file => error 255, nothing written
# ============================================================
set +e
"$SVLENS_BINARY" metrics tests/sv/metrics/simple_cone.sv --top simple_cone -o "$OUTDIR/e6" \
  --baseline /nonexistent/path/report.json >/dev/null 2>"$OUTDIR/e6.err"
E=$?
set -e
[ "$E" -eq 255 ] || { echo "FAIL: missing baseline file should exit 255, got $E" >&2; exit 1; }
grep -q "svlens metrics: error: --baseline '/nonexistent/path/report.json'" "$OUTDIR/e6.err" ||
  { echo "FAIL: missing baseline message: $(cat "$OUTDIR/e6.err")" >&2; exit 1; }
[ ! -e "$OUTDIR/e6" ] || { echo "FAIL: missing baseline should not write a report" >&2; exit 1; }
echo "PASS: missing baseline file"

# ============================================================
# Test 7: module with no output ports => empty roots, exit 0
# ============================================================
cat > "$OUTDIR/no_ports.sv" << 'SV'
module no_ports (input logic clk);
endmodule
SV
"$SVLENS_BINARY" metrics "$OUTDIR/no_ports.sv" --top no_ports -o "$OUTDIR/e7" >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/e7/metrics_report.json'))
assert r['summary']['outputs_analyzed'] == 0, 'no output ports => 0 outputs'
assert len(r['roots']) == 0 or all(root['root_kind'] != 'output' for root in r['roots']), 'no output roots'
" || { echo "FAIL: no-ports module" >&2; exit 1; }
echo "PASS: module with no output ports"

# ============================================================
# Test 8: empty SV file => compilation error, exit 255
# ============================================================
echo "" > "$OUTDIR/empty.sv"
set +e
"$SVLENS_BINARY" metrics "$OUTDIR/empty.sv" --top empty -o "$OUTDIR/e8" 2>/dev/null
E=$?
set -e
[ "$E" -eq 255 ] || { echo "FAIL: empty file should exit 255, got $E" >&2; exit 1; }
echo "PASS: empty SV file"

# ============================================================
# Test 9: combined --topk + --emit-cones + --baseline
# ============================================================
"$SVLENS_BINARY" metrics tests/sv/metrics/simple_cone.sv --top simple_cone -o "$OUTDIR/base9" >/dev/null 2>&1
"$SVLENS_BINARY" metrics tests/sv/metrics/simple_cone.sv --top simple_cone -o "$OUTDIR/e9" \
  --topk 1 --emit-cones --baseline "$OUTDIR/base9/metrics_report.json" >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/e9/metrics_report.json'))
assert len(r['roots']) == 1, 'topk 1 should limit to 1 root'
assert 'cone_detail' in r, 'emit-cones should produce cone_detail'
assert 'baseline_diff' in r, 'baseline should produce baseline_diff'
" || { echo "FAIL: combined options" >&2; exit 1; }
echo "PASS: combined --topk + --emit-cones + --baseline"

# ============================================================
# Test 10: --roots outputs only => no ff_d roots
# ============================================================
"$SVLENS_BINARY" metrics tests/sv/metrics/ff_path.sv --top ff_path -o "$OUTDIR/e10" \
  --roots outputs >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/e10/metrics_report.json'))
assert all(root['root_kind'] == 'output' for root in r['roots']), 'roots=outputs should only have output roots'
assert r['summary']['ff_d_roots_analyzed'] == 0, 'no ff_d roots with --roots outputs'
" || { echo "FAIL: --roots outputs" >&2; exit 1; }
echo "PASS: --roots outputs filter"

# ============================================================
# Test 11: usage errors exit 255 with "svlens metrics: error:" naming the option
# ============================================================
SC=tests/sv/metrics/simple_cone.sv
usage_case() {
    local label="$1" token="$2"; shift 2
    set +e
    "$SVLENS_BINARY" metrics "$SC" --top simple_cone -o "$OUTDIR/u_$label" "$@" \
        >"$OUTDIR/u_$label.out" 2>"$OUTDIR/u_$label.err"
    local e=$?
    set -e
    [ "$e" -eq 255 ] || { echo "FAIL: $label: expected exit 255, got $e" >&2; exit 1; }
    grep -q "^svlens metrics: error: .*$token" "$OUTDIR/u_$label.err" ||
        { echo "FAIL: $label: stderr lacks '$token': $(cat "$OUTDIR/u_$label.err")" >&2; exit 1; }
    [ ! -e "$OUTDIR/u_$label" ] || { echo "FAIL: $label: output was written" >&2; exit 1; }
    [ ! -s "$OUTDIR/u_$label.out" ] || { echo "FAIL: $label: analysis ran" >&2; exit 1; }
}
usage_case topk_missing "--topk requires a value" --topk
usage_case baseline_missing "--baseline requires a value" --fail-on-regression --baseline
usage_case baseline_eats_flag "--baseline requires a value" --baseline --fail-on-regression
usage_case output_missing "-o requires a value" --emit-cones -o
usage_case depth_junk "--max-depth requires an integer" --max-depth 5abc
usage_case depth_fraction "--max-depth requires an integer" --max-depth 1.5
usage_case depth_zero "--max-depth requires an integer >= 1" --max-depth 0
usage_case topk_junk "--topk requires an integer" --topk 1x
usage_case topk_zero "--topk requires an integer >= 1" --topk 0
usage_case topk_negative "--topk requires an integer >= 1" --topk -3
usage_case topk_overflow "--topk '99999999999' is out of range (maximum 2147483647)" --topk 99999999999
usage_case unroll_zero "--max-for-unroll requires an integer >= 1" --max-for-unroll 0
usage_case lane_junk "--lane-min-width requires an integer" --lane-min-width x
usage_case topk_twice "--topk given more than once" --topk 1 --topk 2
usage_case format_twice "--format given more than once" --format json --format md
usage_case output_twice "--output given more than once" --output "$OUTDIR/other"
usage_case top_twice "--top given more than once" --top other
# Exact wording, the same as conn and all (CommonCli).
[ "$(cat "$OUTDIR/u_top_twice.err")" = "svlens metrics: error: --top given more than once" ] ||
    { echo "FAIL: duplicate --top wording: $(cat "$OUTDIR/u_top_twice.err")" >&2; exit 1; }
usage_case format_bad "invalid --format 'xml' (expected json, md, or all)" --format xml
usage_case roots_bad "invalid --roots 'everything' (expected outputs, ffd, or all)" --roots everything
usage_case gate_without_baseline "--fail-on-regression requires --baseline" --fail-on-regression
usage_case unknown_option "unknown option '--no-such-option' (see 'svlens help metrics')" --no-such-option
echo "PASS: usage errors exit 255 before analysis"

# ============================================================
# Test 12: output directory problems exit 255 without "Report:" lines
# ============================================================
out_case() {
    local label="$1" token="$2"; shift 2
    set +e
    "$SVLENS_BINARY" metrics "$SC" --top simple_cone "$@" \
        >"$OUTDIR/w_$label.out" 2>"$OUTDIR/w_$label.err"
    local e=$?
    set -e
    [ "$e" -eq 255 ] || { echo "FAIL: $label: expected exit 255, got $e" >&2; exit 1; }
    grep -q "^svlens metrics: error: .*$token" "$OUTDIR/w_$label.err" ||
        { echo "FAIL: $label: stderr lacks '$token': $(cat "$OUTDIR/w_$label.err")" >&2; exit 1; }
    ! grep -q "terminate called" "$OUTDIR/w_$label.err" ||
        { echo "FAIL: $label: uncaught exception" >&2; exit 1; }
    ! grep -q "^Report:" "$OUTDIR/w_$label.out" ||
        { echo "FAIL: $label: printed a Report: line" >&2; exit 1; }
}
touch "$OUTDIR/a_file"
out_case out_is_file "cannot create output directory (-o)" -o "$OUTDIR/a_file"
out_case out_under_file "cannot create output directory (-o)" -o "$OUTDIR/a_file/sub"
# Exact wording, the same as cdc's.
[ "$(cat "$OUTDIR/w_out_is_file.err")" = \
  "svlens metrics: error: cannot create output directory (-o) '$OUTDIR/a_file': Not a directory" ] ||
    { echo "FAIL: -o file wording: $(cat "$OUTDIR/w_out_is_file.err")" >&2; exit 1; }
[ "$(cat "$OUTDIR/w_out_under_file.err")" = \
  "svlens metrics: error: cannot create output directory (-o) '$OUTDIR/a_file/sub': Not a directory" ] ||
    { echo "FAIL: -o under a file wording: $(cat "$OUTDIR/w_out_under_file.err")" >&2; exit 1; }
# Report targets that are directories cannot be opened, even by root.
mkdir -p "$OUTDIR/json_blocked/metrics_report.json"
out_case json_blocked "cannot write report '.*metrics_report.json'" -o "$OUTDIR/json_blocked" --format all
mkdir -p "$OUTDIR/md_blocked/metrics_report.md"
out_case md_blocked "cannot write report '.*metrics_report.md'" -o "$OUTDIR/md_blocked" --format all
echo "PASS: output directory errors exit 255"

# ============================================================
# Test 13: help documents the exit codes and outputs
# ============================================================
HELP="$("$SVLENS_BINARY" help metrics)"
for token in "  2    A root regressed" "  255  Error:" "metrics_report.md" "-q, --quiet" \
             "--format json|md|all" "A new root regresses"; do
    grep -Fq -- "$token" <<<"$HELP" || { echo "FAIL: metrics help lacks '$token'" >&2; exit 1; }
done
! grep -Eq "^  1  " <<<"$HELP" || { echo "FAIL: metrics help still lists exit 1" >&2; exit 1; }
! grep -Eq "sv-conncheck|sv-cdccheck|svlens-metrics" <<<"$HELP" ||
    { echo "FAIL: metrics help uses an internal program name" >&2; exit 1; }
echo "PASS: metrics help exit codes and outputs"

echo ""
echo "PASS: all 13 error/edge case tests"
