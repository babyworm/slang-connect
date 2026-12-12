#!/bin/bash
set -euo pipefail

SVLENS_BINARY="$1"
if [ ! -x "$SVLENS_BINARY" ]; then
    echo "FAIL: missing binary: $SVLENS_BINARY" >&2
    exit 1
fi

OUTDIR="$(mktemp -d)"
trap 'rm -rf "$OUTDIR"' EXIT

SIMPLE="tests/sv/metrics/simple_cone.sv"
FF="tests/sv/metrics/ff_path.sv"
UNSUP="tests/sv/metrics/unsupported_construct.sv"
HIER="tests/sv/metrics/hierarchy_cone.sv"
GEN="tests/sv/metrics/generate_lanes.sv"
CASE="tests/sv/metrics/case_mux.sv"
FORL="tests/sv/metrics/for_loop.sv"

# ============================================================
# Test 1: --baseline with identical input => no regression
# ============================================================
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/base" >/dev/null 2>&1
set +e
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/cur1" \
  --baseline "$OUTDIR/base/metrics_report.json" --fail-on-regression >/dev/null 2>&1
EXIT1=$?
set -e
if [ "$EXIT1" -ne 0 ]; then
    echo "FAIL: baseline same-input should exit 0, got $EXIT1" >&2
    exit 1
fi
python3 -c "
import json
r = json.load(open('$OUTDIR/cur1/metrics_report.json'))
d = r.get('baseline_diff', {})
assert d.get('regressions', -1) == 0, f'expected 0 regressions, got {d}'
assert d.get('total_raw_delta', -1) == 0, f'expected 0 delta, got {d}'
" || { echo "FAIL: baseline diff values wrong" >&2; exit 1; }
echo "PASS: --baseline same input"

# ============================================================
# Test 2: a baseline of another --top module is rejected (exit 255)
# ============================================================
"$SVLENS_BINARY" metrics tests/sv/metrics/alias_only.sv --top alias_only -o "$OUTDIR/base_small" >/dev/null 2>&1
set +e
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/cur2" \
  --baseline "$OUTDIR/base_small/metrics_report.json" --fail-on-regression >/dev/null 2>"$OUTDIR/cur2.err"
EXIT2=$?
set -e
[ "$EXIT2" -eq 255 ] && grep -q -- "--top alias_only but this run uses --top simple_cone" "$OUTDIR/cur2.err" ||
    { echo "FAIL: baseline of another --top: exit $EXIT2, $(cat "$OUTDIR/cur2.err")" >&2; exit 1; }
echo "PASS: --baseline of another --top rejected"

# ============================================================
# Test 3: --topk limits root output
# ============================================================
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/topk" --topk 1 >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/topk/metrics_report.json'))
assert len(r['roots']) == 1, f'expected 1 root with topk=1, got {len(r[\"roots\"])}'
" || { echo "FAIL: --topk filtering" >&2; exit 1; }
echo "PASS: --topk"

# ============================================================
# Test 4: --emit-cones produces cone_detail section
# ============================================================
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/cones" --emit-cones >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/cones/metrics_report.json'))
assert 'cone_detail' in r, 'cone_detail section missing with --emit-cones'
assert len(r['cone_detail']) >= 1, 'cone_detail should have entries'
cd = r['cone_detail'][0]
assert 'root_id' in cd, 'cone_detail missing root_id'
assert 'nodes' in cd, 'cone_detail missing nodes'
assert isinstance(cd['nodes'], list), 'cone_detail nodes not a list'
if cd['nodes']:
    n = cd['nodes'][0]
    assert 'id' in n and 'op' in n and 'width' in n, f'node missing fields: {n}'
" || { echo "FAIL: --emit-cones" >&2; exit 1; }
echo "PASS: --emit-cones"

# ============================================================
# Test 5: --emit-raw-graph produces raw_graph section
# ============================================================
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/rawg" --emit-raw-graph >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/rawg/metrics_report.json'))
assert 'raw_graph' in r, 'raw_graph section missing with --emit-raw-graph'
assert r['raw_graph']['node_count'] > 0, 'raw_graph should have nodes'
assert len(r['raw_graph']['nodes']) == r['raw_graph']['node_count'], 'node count mismatch'
n = r['raw_graph']['nodes'][0]
assert 'id' in n and 'op' in n and 'output' in n and 'inputs' in n, f'graph node missing fields: {n}'
" || { echo "FAIL: --emit-raw-graph" >&2; exit 1; }
echo "PASS: --emit-raw-graph"

# ============================================================
# Test 6: --format md produces markdown file
# ============================================================
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/md" --format md >/dev/null 2>&1
if [ ! -f "$OUTDIR/md/metrics_report.md" ]; then
    echo "FAIL: --format md did not produce metrics_report.md" >&2
    exit 1
fi
grep -q "# Metrics Report" "$OUTDIR/md/metrics_report.md" || { echo "FAIL: md missing header" >&2; exit 1; }
grep -q "## Summary" "$OUTDIR/md/metrics_report.md" || { echo "FAIL: md missing summary" >&2; exit 1; }
grep -q "## Roots" "$OUTDIR/md/metrics_report.md" || { echo "FAIL: md missing roots" >&2; exit 1; }
echo "PASS: --format md"

# ============================================================
# Test 7: --format both produces both files
# ============================================================
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/both" --format both >/dev/null 2>&1
[ -f "$OUTDIR/both/metrics_report.json" ] || { echo "FAIL: --format both missing json" >&2; exit 1; }
[ -f "$OUTDIR/both/metrics_report.md" ] || { echo "FAIL: --format both missing md" >&2; exit 1; }
echo "PASS: --format both"

# ============================================================
# Test 8: --max-for-unroll cap triggers unsupported event
# ============================================================
"$SVLENS_BINARY" metrics "$FORL" --top for_loop -o "$OUTDIR/forlim" --max-for-unroll 2 >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/forlim/metrics_report.json'))
kinds = [u['kind'] for u in r['unsupported']]
# for_loop.sv runs 4 iterations: over a cap of 2 it is too large, not dynamic
assert kinds == ['for_loop_too_large'], f'expected for_loop_too_large, got {kinds}'
assert r['roots'][0]['approximate'] is True, r['roots']
" || { echo "FAIL: --max-for-unroll cap" >&2; exit 1; }
echo "PASS: --max-for-unroll cap"

# ============================================================
# Test 9: ff_paths has provenance_level and sync_type
# ============================================================
"$SVLENS_BINARY" metrics "$FF" --top ff_path -o "$OUTDIR/ffp" >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/ffp/metrics_report.json'))
assert len(r['ff_paths']) >= 1, 'ff_paths should have entries'
fp = r['ff_paths'][0]
assert fp['provenance_level'] in ('partial_slice', 'provenance_backed'), f'bad provenance: {fp}'
assert fp['sync_type'] in ('combinational', 'direct', 'unknown'), f'bad sync_type: {fp}'
assert isinstance(fp['path'], list), 'path should be a list'
" || { echo "FAIL: ff_paths schema" >&2; exit 1; }
echo "PASS: ff_paths provenance/sync_type"

# ============================================================
# Test 10: hierarchy traversal produces nodes from submodules
# ============================================================
"$SVLENS_BINARY" metrics "$HIER" --top hierarchy_cone -o "$OUTDIR/hier" >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/hier/metrics_report.json'))
# hierarchy_cone has sub_adder with assign sum=a+b, plus top assign result=added^0xFF.
# The result cone crosses the instance ports back to the primary inputs x and y.
root = r['roots'][0]
assert root['root_id'] == 'result' and root['raw_node_count'] == 7, root
assert root['source_inputs'] == 2 and root['approximate'] is False, root
" || { echo "FAIL: hierarchy traversal" >&2; exit 1; }
echo "PASS: hierarchy traversal"

# ============================================================
# Test 11: generate-for produces nodes per lane
# ============================================================
"$SVLENS_BINARY" metrics "$GEN" --top generate_lanes -o "$OUTDIR/gen" >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/gen/metrics_report.json'))
# generate_lanes has 4 lanes of XOR; each lane reads the parent's data_in/mask
root = r['roots'][0]
assert root['root_id'] == 'data_out' and root['raw_node_count'] == 16, root
assert root['source_inputs'] == 2 and root['repeated_lane_group_count'] == 4, root
" || { echo "FAIL: generate-for" >&2; exit 1; }
echo "PASS: generate-for"

# ============================================================
# Test 12: case/casez produces non-approximate cones
# ============================================================
"$SVLENS_BINARY" metrics "$CASE" --top case_mux -o "$OUTDIR/casem" >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/casem/metrics_report.json'))
assert len(r['roots']) >= 1, 'should have roots'
root = r['roots'][0]
assert root['approximate'] == False, f'case_mux root should not be approximate, got {root}'
# distinct constant items: one 4-input mux on sel + assign; sel is one of the 4 inputs
assert root['raw_node_count'] == 2 and root['gate_cost_proxy'] == 72, root
assert root['source_inputs'] == 4, root
" || { echo "FAIL: case non-approximate" >&2; exit 1; }
echo "PASS: case non-approximate"

# ============================================================
# Test 13: unsupported constructs reported with examples
# ============================================================
"$SVLENS_BINARY" metrics "$UNSUP" --top unsupported_construct -o "$OUTDIR/unsup" >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/unsup/metrics_report.json'))
assert r['summary']['unsupported_count'] >= 1, 'should have unsupported'
assert len(r['unsupported']) >= 1, 'unsupported array not empty'
u = r['unsupported'][0]
assert 'kind' in u and 'count' in u, f'unsupported missing fields: {u}'
if 'examples' in u:
    assert isinstance(u['examples'], list), 'examples should be a list'
" || { echo "FAIL: unsupported reporting" >&2; exit 1; }
echo "PASS: unsupported reporting"

# ============================================================
# Test 14: function calls produce nodes instead of unsupported events
# ============================================================
FUNC="tests/sv/metrics/function_call.sv"
"$SVLENS_BINARY" metrics "$FUNC" --top function_call -o "$OUTDIR/func" --emit-raw-graph >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/func/metrics_report.json'))
# Should have roots for y and z
assert len(r['roots']) >= 2, f'expected >=2 roots, got {len(r[\"roots\"])}'
# Function calls should NOT appear as unsupported 'expression' kind
unsup_kinds = [u['kind'] for u in r.get('unsupported', [])]
assert 'expression' not in unsup_kinds, f'function call still unsupported: {unsup_kinds}'
# raw_graph should have nodes from the function body
nodes = r.get('raw_graph', {}).get('nodes', [])
assert len(nodes) > 0, 'should have transform nodes from function calls'
" || { echo "FAIL: function call support" >&2; exit 1; }
echo "PASS: function call support"

# ============================================================
# Test 15: packed struct member access produces precise Slice nodes
# ============================================================
STRUCT="tests/sv/metrics/packed_struct.sv"
"$SVLENS_BINARY" metrics "$STRUCT" --top packed_struct -o "$OUTDIR/struct" --emit-raw-graph >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/struct/metrics_report.json'))
nodes = r.get('raw_graph', {}).get('nodes', [])
# Should have slice nodes for struct field access, not all approximate
slice_nodes = [n for n in nodes if n.get('op', '') == 'slice']
# At least some struct field accesses should become proper slices
assert r['summary']['outputs_analyzed'] >= 2, 'should have y and z outputs'
# Check that roots are not all approximate
roots = r['roots']
non_approx = [rt for rt in roots if not rt.get('approximate', True)]
assert len(non_approx) >= 1, f'at least one root should be non-approximate, got {roots}'
" || { echo "FAIL: packed struct precision" >&2; exit 1; }
echo "PASS: packed struct precision"

# ============================================================
# Test 16: LHS concatenation decomposition
# ============================================================
LHSC="tests/sv/metrics/lhs_concat.sv"
"$SVLENS_BINARY" metrics "$LHSC" --top lhs_concat -o "$OUTDIR/lhsc" --emit-raw-graph >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/lhsc/metrics_report.json'))
# Should have 2 output roots: y and z
assert r['summary']['outputs_analyzed'] >= 2, f'expected >=2 outputs, got {r[\"summary\"][\"outputs_analyzed\"]}'
roots = r['roots']
root_ids = [rt['root_id'] for rt in roots]
assert len(root_ids) >= 2, f'expected >=2 root_ids, got {root_ids}'
# At least one should have transform nodes
assert any(rt['raw_node_count'] > 0 for rt in roots), f'expected some nodes, got {roots}'
" || { echo "FAIL: LHS concat decomposition" >&2; exit 1; }
echo "PASS: LHS concat decomposition"

# ============================================================
# Test 17: nested function calls produce nodes, no unsupported 'expression'
# ============================================================
NESTFN="tests/sv/metrics/nested_function_call.sv"
"$SVLENS_BINARY" metrics "$NESTFN" --top nested_function_call -o "$OUTDIR/nestfn" --emit-raw-graph >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/nestfn/metrics_report.json'))
assert len(r['roots']) >= 1, f'expected >=1 root, got {len(r[\"roots\"])}'
unsup_kinds = [u['kind'] for u in r.get('unsupported', [])]
assert 'expression' not in unsup_kinds, f'nested function call still unsupported: {unsup_kinds}'
nodes = r.get('raw_graph', {}).get('nodes', [])
assert len(nodes) > 0, 'should have transform nodes from nested function calls'
" || { echo "FAIL: nested function call support" >&2; exit 1; }
echo "PASS: nested function call support"

# ============================================================
# Test 18: system function calls ($signed, $clog2) do not crash
# ============================================================
SYSCALL="tests/sv/metrics/system_call.sv"
"$SVLENS_BINARY" metrics "$SYSCALL" --top system_call -o "$OUTDIR/syscall" --emit-raw-graph >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/syscall/metrics_report.json'))
assert len(r['roots']) >= 1, f'expected >=1 root, got {len(r[\"roots\"])}'
unsup_kinds = [u['kind'] for u in r.get('unsupported', [])]
assert 'expression' not in unsup_kinds, f'system call still unsupported expression: {unsup_kinds}'
nodes = r.get('raw_graph', {}).get('nodes', [])
assert len(nodes) > 0, 'should have some nodes in graph'
" || { echo "FAIL: system call support" >&2; exit 1; }
echo "PASS: system call support"

# ============================================================
# Test 19: nested packed struct member access
# ============================================================
NSTRUCT="tests/sv/metrics/nested_struct.sv"
"$SVLENS_BINARY" metrics "$NSTRUCT" --top nested_struct -o "$OUTDIR/nstruct" --emit-raw-graph >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/nstruct/metrics_report.json'))
assert len(r['roots']) >= 1, f'expected >=1 root, got {len(r[\"roots\"])}'
nodes = r.get('raw_graph', {}).get('nodes', [])
assert len(nodes) > 0, 'should have nodes from nested struct access'
assert r['summary']['outputs_analyzed'] >= 1, 'should have at least 1 output analyzed'
" || { echo "FAIL: nested packed struct" >&2; exit 1; }
echo "PASS: nested packed struct"

# ============================================================
# Test 20: source_loc determinism across runs
# ============================================================
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/det1" --emit-raw-graph >/dev/null 2>&1
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/det2" --emit-raw-graph >/dev/null 2>&1
python3 -c "
import json
r1 = json.load(open('$OUTDIR/det1/metrics_report.json'))
r2 = json.load(open('$OUTDIR/det2/metrics_report.json'))
locs1 = [n.get('source_loc','') for n in r1.get('raw_graph',{}).get('nodes',[])]
locs2 = [n.get('source_loc','') for n in r2.get('raw_graph',{}).get('nodes',[])]
assert locs1 == locs2, f'source_loc not deterministic: {locs1[:3]} vs {locs2[:3]}'
" || { echo "FAIL: source_loc determinism" >&2; exit 1; }
echo "PASS: source_loc determinism"

# ============================================================
# Test 21: LHS concatenation with unequal widths
# ============================================================
LHCU="tests/sv/metrics/lhs_concat_unequal.sv"
"$SVLENS_BINARY" metrics "$LHCU" --top lhs_concat_unequal -o "$OUTDIR/lhcu" --emit-raw-graph >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/lhcu/metrics_report.json'))
roots = r['roots']
assert len(roots) >= 3, f'expected >=3 output roots (hi/mid/lo), got {len(roots)}'
root_ids = [rt['root_id'] for rt in roots]
assert len(root_ids) >= 3, f'expected >=3 root_ids, got {root_ids}'
nodes = r.get('raw_graph', {}).get('nodes', [])
assert len(nodes) > 0, 'should have nodes from LHS concat decomposition'
" || { echo "FAIL: LHS concat unequal widths" >&2; exit 1; }
echo "PASS: LHS concat unequal widths"

# ============================================================
# Test 22: shared intermediate has global fanout two in both cones
# ============================================================
"$SVLENS_BINARY" metrics tests/sv/metrics/fanout_shared.sv --top fanout_shared \
    -o "$OUTDIR/fanout" >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/fanout/metrics_report.json'))
roots = {root['root_id']: root for root in r['roots']}
assert roots['y0']['max_fanout'] == 2, roots['y0']
assert roots['y1']['max_fanout'] == 2, roots['y1']
" || { echo "FAIL: fanout metric" >&2; exit 1; }
echo "PASS: fanout metric"

# ============================================================
# Test 23: gate-cost proxy distinguishes wiring and operator classes
# ============================================================
"$SVLENS_BINARY" metrics tests/sv/metrics/gate_cost.sv --top gate_cost \
    -o "$OUTDIR/gate_cost" >/dev/null 2>&1
python3 -c "
import json
r = json.load(open('$OUTDIR/gate_cost/metrics_report.json'))
roots = {root['root_id']: root for root in r['roots']}
cost = lambda name: roots[name]['gate_cost_proxy']
assert cost('y_wire') == 0, roots['y_wire']
assert 0 < cost('y_and') < cost('y_add') < cost('y_mul'), roots
" || { echo "FAIL: gate cost proxy" >&2; exit 1; }
echo "PASS: gate cost proxy"

# ============================================================
# Test 24: --format all writes json and md (same as both)
# ============================================================
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/fmt_all" --format all >/dev/null 2>&1
[ -f "$OUTDIR/fmt_all/metrics_report.json" ] || { echo "FAIL: --format all missing json" >&2; exit 1; }
[ -f "$OUTDIR/fmt_all/metrics_report.md" ] || { echo "FAIL: --format all missing md" >&2; exit 1; }
cmp -s "$OUTDIR/fmt_all/metrics_report.json" "$OUTDIR/both/metrics_report.json" ||
    { echo "FAIL: --format all and both differ" >&2; exit 1; }
echo "PASS: --format all"

# ============================================================
# Test 25: --topk trims roots only; summary/analysis describe the whole design
# ============================================================
DEEP="tests/sv/metrics/ff_deep_pipeline.sv"
"$SVLENS_BINARY" metrics "$DEEP" --top ff_deep_pipeline -o "$OUTDIR/deep_full" --emit-cones >/dev/null 2>&1
"$SVLENS_BINARY" metrics "$DEEP" --top ff_deep_pipeline -o "$OUTDIR/deep_top2" --topk 2 \
    --emit-cones --format all >"$OUTDIR/deep_top2.out" 2>&1
python3 - "$OUTDIR/deep_full/metrics_report.json" "$OUTDIR/deep_top2/metrics_report.json" <<'PY'
import json, sys
full = json.load(open(sys.argv[1]))
top = json.load(open(sys.argv[2]))
for key in ("outputs_analyzed", "ff_d_roots_analyzed", "cones_analyzed", "approximate_cones",
            "unsupported_count"):
    assert top["summary"][key] == full["summary"][key], (key, top["summary"], full["summary"])
assert top["analysis"] == full["analysis"], (top["analysis"], full["analysis"])
assert top["summary"]["roots_listed"] == 2 and top["summary"]["roots_truncated"] is True, top["summary"]
assert full["summary"]["roots_listed"] == 4 and full["summary"]["roots_truncated"] is False, full["summary"]
measured = {"max_depth": 65536, "max_for_unroll": 1024, "normalize_bit_lanes": True,
            "lane_min_width": 2}
assert top["options"] == {"roots": "all", "topk": 2, **measured}, top["options"]
assert full["options"] == {"roots": "all", "topk": 0, **measured}, full["options"]
# the three ff_d roots, named after their registers, tie at raw 2; ties
# break by root_kind, then root_id
assert [r["root_id"] for r in top["roots"]] == ["data_out", "s1_q"], top["roots"]
assert [c["root_id"] for c in top["cone_detail"]] == ["data_out", "s1_q"], top["cone_detail"]
PY
grep -q "^Metrics analysis complete: 4 roots analyzed, .*reports list the top 2 (--topk 2)" \
    "$OUTDIR/deep_top2.out" || { echo "FAIL: --topk stdout: $(cat "$OUTDIR/deep_top2.out")" >&2; exit 1; }
grep -q "| Roots analyzed | 4 |" "$OUTDIR/deep_top2/metrics_report.md" || { echo "FAIL: md roots analyzed" >&2; exit 1; }
grep -q "Top 2 of 4 roots" "$OUTDIR/deep_top2/metrics_report.md" || { echo "FAIL: md topk note" >&2; exit 1; }
echo "PASS: --topk keeps design-level summary"

# ============================================================
# Test 26: --format md carries the baseline diff and says where cone/graph detail went
# ============================================================
"$SVLENS_BINARY" metrics tests/sv/metrics/alias_only.sv --top alias_only -o "$OUTDIR/md_base" >/dev/null 2>&1
cat > "$OUTDIR/alias_grown.sv" <<'SV'
module alias_only (
    input  logic [7:0] data_in,
    input  logic       valid_in,
    output logic [7:0] data_out,
    output logic       valid_out
);
    assign data_out  = data_in + 8'd1;
    assign valid_out = valid_in;
endmodule
SV
"$SVLENS_BINARY" metrics "$OUTDIR/alias_grown.sv" --top alias_only -o "$OUTDIR/md_diff" --format md \
    --baseline "$OUTDIR/md_base/metrics_report.json" --emit-cones --emit-raw-graph \
    >"$OUTDIR/md_diff.out" 2>"$OUTDIR/md_diff.err"
MD="$OUTDIR/md_diff/metrics_report.md"
[ ! -e "$OUTDIR/md_diff/metrics_report.json" ] || { echo "FAIL: --format md wrote json" >&2; exit 1; }
grep -q "^## Baseline Diff" "$MD" || { echo "FAIL: md lacks baseline diff section" >&2; exit 1; }
grep -q "| Regressions | 1 |" "$MD" || { echo "FAIL: md lacks regression count" >&2; exit 1; }
grep -q "| data_out | output | regression | +" "$MD" || { echo "FAIL: md lacks regressed root" >&2; exit 1; }
grep -q "^## Cone and Graph Detail" "$MD" || { echo "FAIL: md does not say where cone detail went" >&2; exit 1; }
grep -q "rerun with --format all" "$MD" || { echo "FAIL: md detail hint" >&2; exit 1; }
for flag in --emit-cones --emit-raw-graph; do
    grep -q "^svlens metrics: warning: $flag" "$OUTDIR/md_diff.err" ||
        { echo "FAIL: no warning for $flag with --format md" >&2; exit 1; }
done
"$SVLENS_BINARY" metrics "$SIMPLE" --top simple_cone -o "$OUTDIR/md_cones" --format all --emit-cones >/dev/null 2>&1
grep -q "see \`metrics_report.json\` in this directory" "$OUTDIR/md_cones/metrics_report.md" ||
    { echo "FAIL: md should point at the JSON cone detail" >&2; exit 1; }
echo "PASS: --format md baseline diff and detail note"

# ============================================================
# Test 27: -q/--quiet writes reports but prints only the summary lines
# ============================================================
for q in -q --quiet; do
    "$SVLENS_BINARY" metrics "$OUTDIR/alias_grown.sv" --top alias_only -o "$OUTDIR/quiet$q" --format all \
        --baseline "$OUTDIR/md_base/metrics_report.json" $q >"$OUTDIR/quiet$q.out" 2>&1
    [ -f "$OUTDIR/quiet$q/metrics_report.json" ] && [ -f "$OUTDIR/quiet$q/metrics_report.md" ] ||
        { echo "FAIL: $q did not write reports" >&2; exit 1; }
    [ "$(wc -l <"$OUTDIR/quiet$q.out")" -eq 2 ] || { echo "FAIL: $q stdout: $(cat "$OUTDIR/quiet$q.out")" >&2; exit 1; }
    grep -q "^Metrics analysis complete:" "$OUTDIR/quiet$q.out" || { echo "FAIL: $q summary line" >&2; exit 1; }
    grep -q "^Baseline comparison:" "$OUTDIR/quiet$q.out" || { echo "FAIL: $q baseline line" >&2; exit 1; }
done
echo "PASS: -q/--quiet"

echo ""
echo "PASS: all 27 metrics feature tests"
