#!/bin/bash
# Baseline comparison and --fail-on-regression contract for svlens metrics.
#   exit 0   no regression (or no --fail-on-regression)
#   exit 2   regression with --fail-on-regression
#   exit 255 unusable --baseline (nothing analyzed or written)
set -euo pipefail

SVLENS_BINARY="$1"
if [ ! -x "$SVLENS_BINARY" ]; then
    echo "FAIL: missing binary: $SVLENS_BINARY" >&2
    exit 1
fi

OUTDIR="$(mktemp -d)"
trap 'rm -rf "$OUTDIR"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }

# run <name> <args...>: runs svlens metrics, keeps stdout/stderr/exit in $OUTDIR/<name>.*
run() {
    local name="$1"; shift
    set +e
    "$SVLENS_BINARY" metrics "$@" >"$OUTDIR/$name.out" 2>"$OUTDIR/$name.err"
    echo $? >"$OUTDIR/$name.exit"
    set -e
}
exit_of() { cat "$OUTDIR/$1.exit"; }
expect_exit() {
    local got
    got="$(exit_of "$1")"
    [ "$got" -eq "$2" ] || { cat "$OUTDIR/$1.err" >&2; fail "$1: expected exit $2, got $got"; }
}
# check_report_warnings <name> <count>: run <name> (--format all) printed
# <count> baseline warnings, and both reports list the same ones.
check_report_warnings() {
    python3 - "$OUTDIR/$1" "$2" <<'PY' || fail "$1: baseline warnings in the reports"
import json, re, sys
out, count = sys.argv[1], int(sys.argv[2])
prefix = "svlens metrics: warning: --baseline "
want = [re.sub(r"^svlens metrics: warning: --baseline '[^']*' ", "", line)
        for line in open(out + ".err").read().splitlines() if line.startswith(prefix)]
assert len(want) == count, (count, want)
got = json.load(open(out + "/metrics_report.json"))["baseline_diff"]["warnings"]
assert got == want, (got, want)
md = open(out + "/metrics_report.md").read()
if want:
    block = "Baseline warnings:\n\n" + "".join("- The baseline " + w + "\n" for w in want) + "\n"
    assert block in md, md
else:
    assert "Baseline warnings" not in md, md
PY
}

# Fixtures: one module 'rg' in several revisions.
write_rg() {
    local file="$1" y="$2" z="$3" extra_ports="$4" extra_logic="$5"
    cat >"$file" <<SV
module rg (
    input  logic       clk,
    input  logic [7:0] a, b, c, d,
    output logic [7:0] y,
    ${z:+output logic [7:0] z,}
    ${extra_ports}
    output logic [7:0] q
);
    assign y = ${y};
    ${z:+assign z = ${z};}
    ${extra_logic}
    always_ff @(posedge clk) q <= a ^ b;
endmodule
SV
}
write_rg "$OUTDIR/v1.sv"      "(a + b) + (c + d)" "a & b"            "" ""
write_rg "$OUTDIR/grow.sv"    "(a + b) + (c + d)" "(a & b) | (c ^ d)" "" ""
write_rg "$OUTDIR/depth.sv"   "((a + b) + c) + d" "a & b"            "" ""
write_rg "$OUTDIR/newroot.sv" "(a + b) + (c + d)" "a & b" \
    "output logic [7:0] w," "assign w = a * b + c;"
write_rg "$OUTDIR/newwire.sv" "(a + b) + (c + d)" "a & b" \
    "output logic [7:0] q2," "always_ff @(posedge clk) q2 <= q;"
write_rg "$OUTDIR/shrink.sv"  "a + b"             ""                 "" ""

"$SVLENS_BINARY" metrics "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/base" >/dev/null
BASE="$OUTDIR/base/metrics_report.json"

# ============================================================
# Unusable baselines are errors (exit 255), before any report is written
# ============================================================
: >"$OUTDIR/empty.json"
echo 'this is not json' >"$OUTDIR/corrupt.json"
echo '{"summary": {}, "crossings": []}' >"$OUTDIR/cdc_like.json"
head -c 200 "$BASE" >"$OUTDIR/truncated.json"
mkdir "$OUTDIR/a_dir"
# A v0.3.x report: two instances' registers were both named 'nxt'.
cat >"$OUTDIR/v037_dup.json" <<'JSON'
{"version": "1.1", "tool_version": "0.3.7", "top": "rg",
 "summary": {"cones_analyzed": 2},
 "roots": [
  {"root_id": "nxt", "root_kind": "ff_d", "raw_node_count": 3, "logic_depth_est": 3,
   "normalized_transform_count": 3},
  {"root_id": "nxt", "root_kind": "ff_d", "raw_node_count": 6, "logic_depth_est": 6,
   "normalized_transform_count": 6}]}
JSON
for case in "missing:$OUTDIR/nope.json:cannot open file" \
            "dup_ids:$OUTDIR/v037_dup.json:regenerate it with this version" \
            "empty:$OUTDIR/empty.json:empty" \
            "corrupt:$OUTDIR/corrupt.json:not valid JSON" \
            "cdc_like:$OUTDIR/cdc_like.json:not a metrics report" \
            "truncated:$OUTDIR/truncated.json:not valid JSON" \
            "dir:$OUTDIR/a_dir:directory" \
            "device:/dev/null:character device"; do
    IFS=: read -r name path reason <<<"$case"
    run "bad_$name" "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/bad_$name" \
        --baseline "$path" --fail-on-regression
    expect_exit "bad_$name" 255
    grep -q "^svlens metrics: error: --baseline '$path'" "$OUTDIR/bad_$name.err" ||
        fail "bad_$name: stderr does not name the baseline: $(cat "$OUTDIR/bad_$name.err")"
    grep -q "$reason" "$OUTDIR/bad_$name.err" || fail "bad_$name: stderr lacks '$reason'"
    [ ! -e "$OUTDIR/bad_$name" ] || fail "bad_$name: output directory was created"
done
[ "$(cat "$OUTDIR/bad_missing.err")" = \
  "svlens metrics: error: --baseline '$OUTDIR/nope.json': cannot open file" ] ||
    fail "bad_missing: wording differs from cdc: $(cat "$OUTDIR/bad_missing.err")"
[ "$(cat "$OUTDIR/bad_dup_ids.err")" = \
  "svlens metrics: error: --baseline '$OUTDIR/v037_dup.json': roots[0] and roots[1] are both ff_d 'nxt', so roots cannot be matched; this baseline was written by an older svlens (0.3.x names roots by leaf signal), regenerate it with this version" ] ||
    fail "bad_dup_ids: $(cat "$OUTDIR/bad_dup_ids.err")"
echo "PASS: unusable --baseline exits 255 without analysis"

# A pipe holding bad content is rejected like a bad file.
run pipe_bad "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/pipe_bad" \
    --baseline <(echo 'this is not json') --fail-on-regression
expect_exit pipe_bad 255
grep -q "^svlens metrics: error: --baseline '/dev/fd/[0-9]*': not valid JSON" "$OUTDIR/pipe_bad.err" ||
    fail "pipe_bad: $(cat "$OUTDIR/pipe_bad.err")"
run pipe_empty "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/pipe_empty" --baseline <(true)
expect_exit pipe_empty 255
grep -q "empty" "$OUTDIR/pipe_empty.err" || fail "pipe_empty: $(cat "$OUTDIR/pipe_empty.err")"
echo "PASS: unusable pipe baseline exits 255"

run noflag "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/noflag" --fail-on-regression
expect_exit noflag 255
grep -q "fail-on-regression requires --baseline" "$OUTDIR/noflag.err" || fail "noflag message"
echo "PASS: --fail-on-regression without --baseline exits 255"

# A baseline written with --topk lists only some roots; comparing against it
# would make every other root look new.
"$SVLENS_BINARY" metrics "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/base_topk" --topk 1 >/dev/null
run topk_base "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/topk_cur" \
    --baseline "$OUTDIR/base_topk/metrics_report.json"
expect_exit topk_base 255
grep -q -- "--topk 1" "$OUTDIR/topk_base.err" || fail "topk baseline message: $(cat "$OUTDIR/topk_base.err")"
echo "PASS: --topk baseline rejected"

run roots_mismatch "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/rm" --roots outputs --baseline "$BASE"
expect_exit roots_mismatch 255
grep -q -- "--roots all" "$OUTDIR/roots_mismatch.err" || fail "roots mismatch message"
echo "PASS: --roots mismatch rejected"

# Options that change the measured numbers must match the baseline's. A
# shallower --max-depth cuts the deeper new logic of depth.sv, so its y
# regression would read as an improvement and exit 0.
grep -q '"max_depth": 65536' "$BASE" && grep -q '"max_for_unroll": 1024' "$BASE" &&
    grep -q '"normalize_bit_lanes": true' "$BASE" && grep -q '"lane_min_width": 2' "$BASE" ||
    fail "report options do not record the measured options: $(head -15 "$BASE")"
for case in "depth_cut:--max-depth 1:--max-depth 65536 but this run uses --max-depth 1" \
            "unroll:--max-for-unroll 2:--max-for-unroll 1024 but this run uses --max-for-unroll 2" \
            "nonorm:--no-normalize-bit-lanes:--normalize-bit-lanes but this run uses --no-normalize-bit-lanes" \
            "lanes:--lane-min-width 4:--lane-min-width 2 but this run uses --lane-min-width 4"; do
    IFS=: read -r name args reason <<<"$case"
    # shellcheck disable=SC2086 # args holds an option and its value
    run "opt_$name" "$OUTDIR/depth.sv" --top rg -o "$OUTDIR/opt_$name" $args \
        --baseline "$BASE" --fail-on-regression
    expect_exit "opt_$name" 255
    grep -q -- "^svlens metrics: error: --baseline '$BASE' was written with $reason; compare runs" \
        "$OUTDIR/opt_$name.err" || fail "opt_$name: $(cat "$OUTDIR/opt_$name.err")"
    [ ! -e "$OUTDIR/opt_$name" ] || fail "opt_$name: output directory was created"
done
# The same values given explicitly still compare (and regress).
run opt_same "$OUTDIR/depth.sv" --top rg -o "$OUTDIR/opt_same" --max-depth 65536 \
    --max-for-unroll 1024 --normalize-bit-lanes --lane-min-width 2 --baseline "$BASE" --fail-on-regression --format all
expect_exit opt_same 2
! grep -q "warning" "$OUTDIR/opt_same.err" || fail "opt_same: unexpected warning: $(cat "$OUTDIR/opt_same.err")"
check_report_warnings opt_same 0
# all mode names its own option.
set +e
"$SVLENS_BINARY" all "$OUTDIR/depth.sv" --top rg -o "$OUTDIR/all_opt" --metrics-max-depth 1 \
    --metrics-baseline "$BASE" >/dev/null 2>"$OUTDIR/all_opt.err"
E=$?
set -e
[ "$E" -eq 255 ] || fail "all mode with another --metrics-max-depth should exit 255, got $E"
grep -q -- "--metrics-max-depth 65536 but this run uses --metrics-max-depth 1" "$OUTDIR/all_opt.err" ||
    fail "all mode option mismatch message: $(cat "$OUTDIR/all_opt.err")"
# A baseline written before the options were recorded is compared, with a
# warning that names what cannot be checked.
python3 - "$BASE" "$OUTDIR/no_opts.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
d["options"] = {"roots": "all", "topk": 0}
json.dump(d, open(sys.argv[2], "w"))
PY
run no_opts "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/no_opts" --baseline "$OUTDIR/no_opts.json" --fail-on-regression \
    --format all
expect_exit no_opts 2
grep -q -- "^svlens metrics: warning: --baseline '$OUTDIR/no_opts.json' does not record --max-depth, --max-for-unroll, --normalize-bit-lanes, --lane-min-width" \
    "$OUTDIR/no_opts.err" || fail "no_opts warning: $(cat "$OUTDIR/no_opts.err")"
check_report_warnings no_opts 1
# Without `options` at all (the v0.3.7 shape) --roots cannot be checked
# either: a baseline of --roots outputs makes every ff_d root look new.
"$SVLENS_BINARY" metrics "$OUTDIR/v1.sv" --top rg --roots outputs -o "$OUTDIR/base_outputs" >/dev/null
python3 - "$OUTDIR/base_outputs/metrics_report.json" "$OUTDIR/no_options.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
del d["options"]
json.dump(d, open(sys.argv[2], "w"))
PY
run no_options "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/no_options" --baseline "$OUTDIR/no_options.json" --fail-on-regression
expect_exit no_options 2
grep -q -- "^svlens metrics: warning: --baseline '$OUTDIR/no_options.json' does not record --roots, --max-depth, --max-for-unroll, --normalize-bit-lanes, --lane-min-width" \
    "$OUTDIR/no_options.err" || fail "no_options warning: $(cat "$OUTDIR/no_options.err")"
echo "PASS: a baseline with other measured options is rejected, one without them warns"

# A baseline of another --top compares unrelated roots: rejected.
sed 's/^module rg /module rg2 /' "$OUTDIR/v1.sv" >"$OUTDIR/rg2.sv"
run other_top "$OUTDIR/rg2.sv" --top rg2 -o "$OUTDIR/other_top" --baseline "$BASE"
expect_exit other_top 255
[ "$(cat "$OUTDIR/other_top.err")" = \
  "svlens metrics: error: --baseline '$BASE' was written with --top rg but this run uses --top rg2; compare runs of the same --top" ] ||
    fail "other_top: $(cat "$OUTDIR/other_top.err")"
[ ! -e "$OUTDIR/other_top" ] || fail "other_top: output directory was created"
echo "PASS: a baseline of another --top is rejected"

# A baseline another svlens wrote is compared, with a warning: cone rules
# change between versions. svlens 0.3.7 wrote report version 1.1.
grep -q '"version": "1.3"' "$BASE" || fail "report version is not 1.3: $(head -3 "$BASE")"
sed 's/"tool_version": "[^"]*"/"tool_version": "0.3.7"/; s/"version": "1.3"/"version": "1.1"/' \
    "$BASE" >"$OUTDIR/stale.json"
run stale "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/stale" --baseline "$OUTDIR/stale.json" --fail-on-regression \
    --format all
expect_exit stale 2
grep -q "^svlens metrics: warning: --baseline '$OUTDIR/stale.json' was written by svlens 0.3.7, not this svlens .*, and is in report version 1.1, not 1.3; " \
    "$OUTDIR/stale.err" || fail "stale warning: $(cat "$OUTDIR/stale.err")"
check_report_warnings stale 1
# Another svlens and no recorded options: both warnings, in stderr order.
sed 's/"tool_version": "[^"]*"/"tool_version": "0.3.7"/' "$OUTDIR/no_options.json" >"$OUTDIR/stale_no_options.json"
run stale_no_options "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/stale_no_options" \
    --baseline "$OUTDIR/stale_no_options.json" --format all
expect_exit stale_no_options 0
check_report_warnings stale_no_options 2
# Only the report version differs (a 1.1 report from an earlier 0.4.0
# build): the warning names only that, and it is the only warning.
sed 's/"version": "1.3"/"version": "1.1"/' "$BASE" >"$OUTDIR/stale_v.json"
run stale_v "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/stale_v" --baseline "$OUTDIR/stale_v.json"
expect_exit stale_v 0
[ "$(cat "$OUTDIR/stale_v.err")" = "svlens metrics: warning: --baseline '$OUTDIR/stale_v.json' is in report version 1.1, not 1.3; cone rules can change between versions, so a delta can come from the tool rather than the design; regenerate the baseline with this version" ] ||
    fail "stale_v warning: $(cat "$OUTDIR/stale_v.err")"
echo "PASS: a baseline of another svlens version warns"

# all mode goes through the same baseline check.
set +e
"$SVLENS_BINARY" all "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/all_bad" \
    --metrics-baseline "$OUTDIR/nope.json" --metrics-fail-on-regression >/dev/null 2>"$OUTDIR/all_bad.err"
E=$?
set -e
[ "$E" -eq 255 ] || fail "all mode with a missing --metrics-baseline should exit 255, got $E"
# all mode words it with the option the user typed.
grep -q "svlens all: error: --metrics-baseline" "$OUTDIR/all_bad.err" || fail "all mode baseline message"
echo "PASS: all mode rejects a missing metrics baseline"

# ============================================================
# Regression rule
# ============================================================
# identical design: exit 0, stdout still reports the comparison
run same "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/same" --baseline "$BASE" --fail-on-regression
expect_exit same 0
grep -q "^Baseline comparison: 0 regressions, 0 improvements, raw delta +0 vs $BASE (4 matched, 0 new, 0 removed roots)" \
    "$OUTDIR/same.out" || fail "identical run stdout: $(cat "$OUTDIR/same.out")"
echo "PASS: identical design reports the baseline and exits 0"

# matched root grows in raw count
run grow "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/grow" --baseline "$BASE" --fail-on-regression
expect_exit grow 2
grep -q "regression: output z: raw +2" "$OUTDIR/grow.out" || fail "grow stdout: $(cat "$OUTDIR/grow.out")"
grep -q "^svlens metrics: 1 root(s) regressed" "$OUTDIR/grow.err" || fail "grow stderr"
echo "PASS: raw growth of a matched root exits 2"

# same raw count, one level deeper
run depth "$OUTDIR/depth.sv" --top rg -o "$OUTDIR/depth" --baseline "$BASE" --fail-on-regression
expect_exit depth 2
python3 - "$OUTDIR/depth/metrics_report.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))["baseline_diff"]
y = next(r for r in d["root_diffs"] if r["root_id"] == "y")
assert y["raw_delta"] == 0 and y["depth_delta"] == 1, y
assert y["regression"] is True and y["improvement"] is False, y
assert d["regressions"] == 1 and d["matched_roots"] == 4, d
PY
echo "PASS: depth growth of a matched root exits 2"

# new output with logic: the baseline cannot vouch for it
run newroot "$OUTDIR/newroot.sv" --top rg -o "$OUTDIR/newroot" --baseline "$BASE" --fail-on-regression
expect_exit newroot 2
python3 - "$OUTDIR/newroot/metrics_report.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))["baseline_diff"]
w = next(r for r in d["root_diffs"] if r["root_id"] == "w")
assert w["is_new"] and w["regression"], w
assert w["raw_delta"] > 0 and w["depth_delta"] > 0, w
assert d["new_roots"] == 1 and d["regressions"] == 1, d
PY
echo "PASS: new root with logic exits 2"

# new roots without logic do not regress
run newwire "$OUTDIR/newwire.sv" --top rg -o "$OUTDIR/newwire" --baseline "$BASE" --fail-on-regression
expect_exit newwire 0
grep -q "0 regressions" "$OUTDIR/newwire.out" || fail "newwire stdout"
echo "PASS: new zero-complexity roots exit 0"

# shrinking and removed roots are improvements
run shrink "$OUTDIR/shrink.sv" --top rg -o "$OUTDIR/shrink" --baseline "$BASE" --fail-on-regression
expect_exit shrink 0
python3 - "$OUTDIR/shrink/metrics_report.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))["baseline_diff"]
z = next(r for r in d["root_diffs"] if r["root_id"] == "z")
assert z["is_removed"] and z["improvement"], z
assert d["removed_roots"] == 1 and d["improvements"] == 2 and d["regressions"] == 0, d
assert d["baseline"].endswith("base/metrics_report.json"), d
PY
echo "PASS: shrinking and removed roots are improvements"

# A root whose count turns approximate (a lower bound) cannot show that it
# did not grow: a regression, although its raw count fell.
cat >"$OUTDIR/ap_exact.sv" <<'SV'
module ap (input logic [7:0] a, b, c, output logic [7:0] y);
    assign y = a + b;
endmodule
SV
cat >"$OUTDIR/ap_latch.sv" <<'SV'
module ap (input logic [7:0] a, b, c, output logic [7:0] y);
    always_latch if (c[0]) y = a*b + a*c + b*c;
endmodule
SV
"$SVLENS_BINARY" metrics "$OUTDIR/ap_exact.sv" --top ap -o "$OUTDIR/ap_base" >/dev/null
"$SVLENS_BINARY" metrics "$OUTDIR/ap_latch.sv" --top ap -o "$OUTDIR/ap_lbase" >/dev/null
run ap_turn "$OUTDIR/ap_latch.sv" --top ap -o "$OUTDIR/ap_turn" --format all \
    --baseline "$OUTDIR/ap_base/metrics_report.json" --fail-on-regression
expect_exit ap_turn 2
grep -q "^  regression: output y: became approximate (counts are lower bounds), raw -" "$OUTDIR/ap_turn.out" ||
    fail "ap_turn stdout: $(cat "$OUTDIR/ap_turn.out")"
grep -q "| y | output | regression (became approximate) |" "$OUTDIR/ap_turn/metrics_report.md" ||
    fail "ap_turn md: $(cat "$OUTDIR/ap_turn/metrics_report.md")"
python3 - "$OUTDIR/ap_turn/metrics_report.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))["baseline_diff"]
y = d["root_diffs"][0]
assert y["became_approximate"] and y["regression"] and not y["improvement"], y
assert y["raw_delta"] < 0, y
assert d["regressions"] == 1 and d["improvements"] == 0, d
PY
# Approximate in both: compared as usual, so an unchanged design passes.
run ap_same "$OUTDIR/ap_latch.sv" --top ap -o "$OUTDIR/ap_same" \
    --baseline "$OUTDIR/ap_lbase/metrics_report.json" --fail-on-regression
expect_exit ap_same 0
grep -q "^Baseline comparison: 0 regressions, 0 improvements" "$OUTDIR/ap_same.out" ||
    fail "ap_same stdout: $(cat "$OUTDIR/ap_same.out")"
# A baseline root without "approximate" (hand-written) may be a lower bound:
# the unchanged latch design does not "become approximate". A non-boolean
# "approximate" is malformed input.
python3 - "$OUTDIR/ap_lbase/metrics_report.json" "$OUTDIR/ap_noflag.json" "$OUTDIR/ap_strflag.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
del d["roots"][0]["approximate"]
json.dump(d, open(sys.argv[2], "w"))
d["roots"][0]["approximate"] = "true"
json.dump(d, open(sys.argv[3], "w"))
PY
run ap_noflag "$OUTDIR/ap_latch.sv" --top ap -o "$OUTDIR/ap_noflag" \
    --baseline "$OUTDIR/ap_noflag.json" --fail-on-regression
expect_exit ap_noflag 0
run ap_strflag "$OUTDIR/ap_latch.sv" --top ap -o "$OUTDIR/ap_strflag" \
    --baseline "$OUTDIR/ap_strflag.json" --fail-on-regression
expect_exit ap_strflag 255
grep -q "not a metrics report (roots\[0\] has a non-boolean \"approximate\")" "$OUTDIR/ap_strflag.err" ||
    fail "ap_strflag: $(cat "$OUTDIR/ap_strflag.err")"
[ ! -e "$OUTDIR/ap_strflag" ] || fail "ap_strflag: output directory was created"

# Approximate in both, cut by the same --max-depth: the new design's logic
# grew, but its lower bound dropped (raw 4 -> 3). Not an improvement.
cat >"$OUTDIR/cut_old.sv" <<'SV'
module dtop(input logic [7:0] a, b, c, d, output logic [7:0] y);
  logic [7:0] s1, s2;
  assign s1 = a + b;
  assign s2 = s1 + c;
  assign y = s2;
endmodule
SV
cat >"$OUTDIR/cut_new.sv" <<'SV'
module dtop(input logic [7:0] a, b, c, d, output logic [7:0] y);
  logic [7:0] s1, s2, s3;
  assign s1 = a + b;
  assign s2 = s1 + c;
  assign s3 = s2 * d;
  assign y = s3 ^ a;
endmodule
SV
"$SVLENS_BINARY" metrics "$OUTDIR/cut_old.sv" --top dtop --max-depth 1 -o "$OUTDIR/cut_base" >/dev/null
run cut_drop "$OUTDIR/cut_new.sv" --top dtop --max-depth 1 -o "$OUTDIR/cut_drop" --format all \
    --baseline "$OUTDIR/cut_base/metrics_report.json" --fail-on-regression
expect_exit cut_drop 0
grep -q "^Baseline comparison: 0 regressions, 0 improvements, raw delta -1" "$OUTDIR/cut_drop.out" ||
    fail "cut_drop stdout: $(cat "$OUTDIR/cut_drop.out")"
grep -q "| y | output | changed | -1 |" "$OUTDIR/cut_drop/metrics_report.md" ||
    fail "cut_drop md: $(cat "$OUTDIR/cut_drop/metrics_report.md")"
echo "PASS: a root that turns approximate is a regression; one approximate in both never improves"

# without --fail-on-regression a regression is reported but exits 0
run report_only "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/report_only" --baseline "$BASE"
expect_exit report_only 0
grep -q "^Baseline comparison: 1 regressions" "$OUTDIR/report_only.out" || fail "report-only stdout"
echo "PASS: regression without --fail-on-regression exits 0"

# A pipe is a usable baseline: CI often feeds the previous report straight from
# git, e.g. --baseline <(git show origin/main:reports/metrics_report.json).
run pipe_same "$OUTDIR/v1.sv" --top rg -o "$OUTDIR/pipe_same" --baseline <(cat "$BASE") --fail-on-regression
expect_exit pipe_same 0
grep -q "^Baseline comparison: 0 regressions, 0 improvements, raw delta +0 vs /dev/fd/[0-9]* (4 matched, 0 new, 0 removed roots)" \
    "$OUTDIR/pipe_same.out" || fail "pipe_same stdout: $(cat "$OUTDIR/pipe_same.out") $(cat "$OUTDIR/pipe_same.err")"
run pipe_grow "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/pipe_grow" --baseline <(cat "$BASE") --fail-on-regression
expect_exit pipe_grow 2
grep -q "regression: output z: raw +2" "$OUTDIR/pipe_grow.out" || fail "pipe_grow stdout"
cat "$BASE" | run stdin_grow "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/stdin_grow" \
    --baseline /dev/stdin --fail-on-regression
expect_exit stdin_grow 2
grep -q "^Baseline comparison: 1 regressions.* vs /dev/stdin " "$OUTDIR/stdin_grow.out" ||
    fail "stdin_grow stdout: $(cat "$OUTDIR/stdin_grow.out") $(cat "$OUTDIR/stdin_grow.err")"
echo "PASS: a pipe or /dev/stdin baseline is compared like a file"

# --topk on the current run does not hide regressions outside the listed roots
run topk_cur "$OUTDIR/grow.sv" --top rg -o "$OUTDIR/topk_cur2" --topk 1 --baseline "$BASE" --fail-on-regression
expect_exit topk_cur 2
echo "PASS: --topk on the current run still gates every root"

echo ""
echo "PASS: metrics baseline tests"
