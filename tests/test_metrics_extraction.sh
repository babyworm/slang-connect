#!/bin/bash
# Exact-number regression tests for metrics cone extraction: hierarchical
# root names, inline always_ff next state, instance port links, generate
# lanes, for-loop unrolling, if/else and case muxes, depth, normalization,
# truncation and unsupported-construct reporting, function inlining (scope,
# nested writes, part-built return values, budget, variables held on a
# branch or assigned on every path), writes and part reads through
# interface ports, what calls that are not inlined read, lane independence,
# FF-to-FF paths and inout concatenations. The last section
# sweeps every fixture: no root may be approximate without an unsupported[]
# entry naming it. Fixtures live under tests/sv/metrics/ and document the
# numbers asserted here.
set -euo pipefail

SVLENS_BINARY="$1"
if [ ! -x "$SVLENS_BINARY" ]; then
    echo "FAIL: missing binary: $SVLENS_BINARY" >&2
    exit 1
fi

OUTDIR="$(mktemp -d)"
trap 'rm -rf "$OUTDIR"' EXIT
M=tests/sv/metrics

fail() { echo "FAIL: $*" >&2; exit 1; }

# run <name> <expected exit> <fixture> <top> [extra args...]
run() {
    local name="$1" want="$2" sv="$3" top="$4"
    shift 4
    local got=0
    "$SVLENS_BINARY" metrics "$sv" --top "$top" -o "$OUTDIR/$name" "$@" \
        >"$OUTDIR/$name.out" 2>"$OUTDIR/$name.err" || got=$?
    [ "$got" -eq "$want" ] || { cat "$OUTDIR/$name.err" >&2; fail "$name: expected exit $want, got $got"; }
}

# check <name> <label>: runs the python assertions on stdin against report <name>.
# Helpers: r (report), root(id, kind='output'), approx_ids(), unsup(kind).
check() {
    local name="$1" label="$2" body
    body="$(cat)"
    python3 - "$OUTDIR/$name/metrics_report.json" <<PY || fail "$label"
import json, sys
r = json.load(open(sys.argv[1]))
def root(rid, kind="output"):
    hits = [x for x in r["roots"] if x["root_id"] == rid and x["root_kind"] == kind]
    assert len(hits) == 1, f"root {kind}:{rid}: {len(hits)} matches in {[(x['root_kind'], x['root_id']) for x in r['roots']]}"
    return hits[0]
def expect(rid, kind="output", **want):
    got = root(rid, kind)
    bad = {k: (got[k], v) for k, v in want.items() if got[k] != v}
    assert not bad, f"{kind}:{rid} (got, want): {bad}"
def unsup(kind):
    return [u for u in r["unsupported"] if u["kind"] == kind]
def examples(kind):
    hits = unsup(kind)
    assert len(hits) == 1, f"{kind}: {r['unsupported']}"
    return hits[0]["examples"]
keys = [(x["root_kind"], x["root_id"]) for x in r["roots"]]
assert len(keys) == len(set(keys)), f"duplicate (root_kind, root_id): {keys}"
assert all("__unknown" not in x["root_id"] for x in r["roots"]), keys
$body
PY
    echo "PASS: $label"
}

# ============================================================
# metrics-02: hierarchical root ids keep instances apart
# ============================================================
run hier 0 "$M/hier_ff_roots.sv" hier_ff_roots
check hier "hierarchical ff_d root ids" <<'PY'
assert sorted(keys) == [("ff_d", "u0.dout"), ("ff_d", "u1.dout"), ("output", "y0"), ("output", "y1")], keys
expect("u0.dout", "ff_d", raw_node_count=3, logic_depth_est=1, source_inputs=1, approximate=False)
expect("u1.dout", "ff_d", raw_node_count=6, logic_depth_est=3, source_inputs=1, approximate=False)
expect("y0", raw_node_count=1, logic_depth_est=0, source_ffs=1)
PY

run hier_same 0 "$M/hier_ff_roots.sv" hier_ff_roots \
    --baseline "$OUTDIR/hier/metrics_report.json" --fail-on-regression
check hier_same "unchanged hierarchical design diffs to zero" <<'PY'
d = r["baseline_diff"]
assert (d["regressions"], d["improvements"], d["new_roots"], d["removed_roots"],
        d["total_raw_delta"], d["matched_roots"]) == (0, 0, 0, 0, 0, 4), d
PY

run hier_grow 2 "$M/hier_ff_roots.sv" hier_ff_roots -D GROW_U0 \
    --baseline "$OUTDIR/hier/metrics_report.json" --fail-on-regression
check hier_grow "growth in one instance is a regression of that instance" <<'PY'
d = r["baseline_diff"]
assert d["regressions"] == 1 and d["matched_roots"] == 4 and d["new_roots"] == 0, d
by = {(x["root_kind"], x["root_id"]): x for x in d["root_diffs"]}
u0, u1 = by[("ff_d", "u0.dout")], by[("ff_d", "u1.dout")]
assert u0["regression"] and u0["raw_delta"] == 2 and u0["depth_delta"] == 1, u0
assert not u1["regression"] and u1["raw_delta"] == 0, u1
PY

# ============================================================
# metrics-03: inline always_ff next state, reset and enable
# ============================================================
run ffin 0 "$M/ff_inline_next.sv" ff_inline_next
check ffin "inline next-state ff_d roots" <<'PY'
expect("q1", "ff_d", raw_node_count=1, logic_depth_est=1, source_inputs=2, approximate=False)
expect("q2", "ff_d", raw_node_count=1, logic_depth_est=1, source_inputs=2, approximate=False)
expect("q3", "ff_d", raw_node_count=0, logic_depth_est=0, source_inputs=1, approximate=False)
assert r["analysis"]["raw_transform_count"] == 2, r["analysis"]
PY

run ffasync 0 "$M/ff_inline_next.sv" ff_async_reset_enable
check ffasync "async reset excluded, enable is a mux" <<'PY'
expect("acc", "ff_d", raw_node_count=3, logic_depth_est=3, source_inputs=2, source_ffs=1,
       gate_cost_proxy=192, approximate=False)
paths = [(p["source_ff"], p["dest_ff"]) for p in r["ff_paths"]]
assert paths == [("acc", "acc")], paths
PY

run ffsync 0 "$M/ff_inline_next.sv" ff_sync_reset_enable
check ffsync "sync reset and enable are muxes" <<'PY'
expect("acc", "ff_d", raw_node_count=4, logic_depth_est=4, source_inputs=3, source_ffs=1,
       approximate=False)
PY

run ffpart 0 "$M/ff_inline_next.sv" ff_part_select
check ffpart "register read through part selects keeps its ff path" <<'PY'
expect("s2", "ff_d", raw_node_count=3, logic_depth_est=1, source_ffs=1, approximate=False)
paths = [(p["source_ff"], p["dest_ff"]) for p in r["ff_paths"]]
assert paths == [("s1", "s2")], paths
PY

# ============================================================
# metrics-04: cones cross instance ports
# ============================================================
run hpass 0 "$M/hier_passthrough.sv" hier_passthrough
check hpass "six pass-through levels reach the primary input" <<'PY'
expect("y", raw_node_count=13, logic_depth_est=0, gate_cost_proxy=0, source_inputs=1,
       approximate=False)
PY

run harr 0 "$M/hier_passthrough.sv" hier_inst_array --emit-raw-graph
check harr "instance array elements are linked per element" <<'PY'
expect("y", raw_node_count=10, logic_depth_est=1, source_inputs=1, approximate=False)
links = sorted((n["detail"], n["output"]) for n in r["raw_graph"]["nodes"]
               if n["detail"] in ("port_in", "port_out"))
assert links == [("port_in", "u[0].i"), ("port_in", "u[1].i"),
                 ("port_out", "y[15:8]"), ("port_out", "y[7:0]")], links
PY

run hcone 0 "$M/hierarchy_cone.sv" hierarchy_cone
check hcone "submodule logic is in the parent output cone" <<'PY'
expect("result", raw_node_count=7, logic_depth_est=2, source_inputs=2, approximate=False)
PY

# ============================================================
# metrics-05: generate lanes read the parent signals
# ============================================================
run glanes 0 "$M/generate_lanes.sv" generate_lanes
check glanes "generate-for lanes reach data_out" <<'PY'
expect("data_out", raw_node_count=16, logic_depth_est=1, source_inputs=2,
       normalized_transform_count=4, repeated_lane_group_count=4, approximate=False)
PY

# ============================================================
# metrics-06: bounded for loops unroll up to --max-for-unroll
# ============================================================
run floop 0 "$M/for_loop.sv" for_loop
check floop "4-iteration loop unrolled" <<'PY'
expect("data_out", raw_node_count=12, logic_depth_est=1, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run floop4 0 "$M/for_loop.sv" for_loop --max-for-unroll 4
check floop4 "loop at exactly --max-for-unroll is unrolled" <<'PY'
expect("data_out", raw_node_count=12, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run floop3 0 "$M/for_loop.sv" for_loop --max-for-unroll 3
check floop3 "loop over --max-for-unroll is approximate" <<'PY'
expect("data_out", approximate=True)
too = unsup("for_loop_too_large")
assert len(too) == 1 and too[0]["count"] == 1, r["unsupported"]
assert "--max-for-unroll 3" in too[0]["examples"][0], too
assert [u["kind"] for u in r["unsupported"]] == ["for_loop_too_large"], r["unsupported"]
PY

run floop1 0 "$M/for_loop.sv" for_loop --max-for-unroll 1
check floop1 "for_loop_too_large wording is singular for one iteration" <<'PY'
assert examples("for_loop_too_large") == [
    "for loop runs more than 1 iteration (--max-for-unroll 1); body analyzed once at "
    "tests/sv/metrics/for_loop.sv:8; affects roots: output:data_out"], r["unsupported"]
PY

run fbounds 0 "$M/for_loop_bounds.sv" for_loop_bounds
check fbounds "2000-iteration loop over the default limit" <<'PY'
expect("y_small", raw_node_count=9, logic_depth_est=4, approximate=False)
expect("y_big", approximate=True)
too = unsup("for_loop_too_large")
assert len(too) == 1 and too[0]["count"] == 1, r["unsupported"]
ex = too[0]["examples"][0]
assert "at tests/sv/metrics/for_loop_bounds.sv:19" in ex and "affects roots: output:y_big" in ex, ex
assert r["summary"]["approximate_cones"] == 1, r["summary"]
PY

run fbounds_full 0 "$M/for_loop_bounds.sv" for_loop_bounds --max-for-unroll 2000 --max-depth 5000
check fbounds_full "2000-iteration loop unrolled when allowed" <<'PY'
expect("y_big", raw_node_count=4001, logic_depth_est=2000, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

# ============================================================
# metrics-07: if/else and case become compare + mux
# ============================================================
run ifelse 0 "$M/if_else_mux.sv" if_else_mux
check ifelse "procedural if/else equals the ternary" <<'PY'
for rid in ("y_proc", "y_assign"):
    expect(rid, raw_node_count=3, logic_depth_est=2, gate_cost_proxy=26, source_inputs=3,
           approximate=False)
PY

run casemux 0 "$M/case_mux.sv" case_mux --emit-cones
check casemux "case selector reaches the cone" <<'PY'
# 3 distinct constant items + default: one 4-input mux on sel (ME-3)
expect("y", raw_node_count=2, logic_depth_est=2, gate_cost_proxy=72, source_inputs=4,
       approximate=False)
ops = sorted(n["op"] for n in r["cone_detail"][0]["nodes"])
assert ops == ["alias", "mux"], ops
PY

# ============================================================
# metrics-10 / metrics-22: order-independent depth, truncation flagged
# ============================================================
run dorder 0 "$M/depth_operand_order.sv" depth_operand_order
check dorder "depth independent of operand order" <<'PY'
for rid in ("y1", "y2"):
    expect(rid, raw_node_count=8, logic_depth_est=4, source_inputs=4, approximate=False)
PY

run dcut 0 "$M/depth_operand_order.sv" depth_operand_order --max-depth 2
check dcut "--max-depth truncation marks cones approximate" <<'PY'
# --max-depth counts logic levels (ME-7): the xor and the adders of t and v
# are kept, u's adder (level 3) is cut, so c is not reached.
for rid in ("y1", "y2"):
    expect(rid, raw_node_count=7, logic_depth_est=2, source_inputs=3, approximate=True)
assert r["summary"]["approximate_cones"] == 2, r["summary"]
# The cut is an unsupported[] entry at u's adder, naming both roots (ME-7).
assert examples("depth_limit") == [
    "cone cut at --max-depth 2 logic levels at tests/sv/metrics/depth_operand_order.sv:18; "
    "affects roots: output:y1, output:y2"], r["unsupported"]
assert unsup("depth_limit")[0]["roots"] == ["output:y1", "output:y2"], r["unsupported"]
assert unsup("depth_limit")[0]["source_locs"] == ["tests/sv/metrics/depth_operand_order.sv:18"]
PY

# ============================================================
# metrics-11: only repeated bit-lanes collapse
# ============================================================
run dops 0 "$M/distinct_ops.sv" distinct_ops
check dops "distinct same-shape operations are not lanes" <<'PY'
expect("w", raw_node_count=15, normalized_transform_count=15, repeated_lane_group_count=0)
expect("s", raw_node_count=6, normalized_transform_count=6, repeated_lane_group_count=0)
PY

run rlanes 0 "$M/repeated_lanes.sv" repeated_lanes
check rlanes "per-byte lanes still collapse" <<'PY'
expect("y", raw_node_count=16, normalized_transform_count=4, repeated_lane_group_count=4)
PY

# ============================================================
# metrics-19: wiring adds no depth
# ============================================================
run wchain 0 "$M/wire_chain.sv" wire_chain
check wchain "rename chain has depth 0" <<'PY'
expect("y", raw_node_count=13, logic_depth_est=0, gate_cost_proxy=0, source_inputs=1)
expect("z", raw_node_count=2, logic_depth_est=1)
PY

# ============================================================
# metrics-12: unsupported constructs mark the roots they reach
# ============================================================
run unsup 0 "$M/unsupported_construct.sv" unsupported_construct
check unsup "unsupported example names location and roots" <<'PY'
expect("q", approximate=True)
expect("y", approximate=False)
assert r["summary"]["approximate_cones"] == 1, r["summary"]
ev = unsup("procedural_block")
assert len(ev) == 1, r["unsupported"]
assert ev[0]["examples"] == ["unsupported procedural block kind: always_latch at "
                             "tests/sv/metrics/unsupported_construct.sv:13; affects roots: output:q"], ev
PY

# ============================================================
# metrics-23: no CDC-hint provenance
# ============================================================
for fx in ff_path ff_deep_pipeline; do
    run "prov_$fx" 0 "$M/$fx.sv" "$fx"
    check "prov_$fx" "$fx ff_paths provenance" <<'PY'
levels = {p["provenance_level"] for p in r["ff_paths"]}
assert r["ff_paths"] and levels <= {"provenance_backed", "partial_slice"}, levels
PY
done

# ============================================================
# ME-1: arms assigning different constants are still muxed
# ============================================================
run carms 0 "$M/const_arms.sv" if_const
check carms "if/else of constants equals the ternary" <<'PY'
for rid in ("y_proc", "y_tern"):
    expect(rid, raw_node_count=3, logic_depth_est=2, gate_cost_proxy=5, source_inputs=2,
           approximate=False)
expect("y_same", raw_node_count=1, logic_depth_est=0, source_inputs=0)
PY

run cdec 0 "$M/const_arms.sv" dec_case
check cdec "constant decoder keeps its selector" <<'PY'
expect("data", raw_node_count=2, logic_depth_est=2, gate_cost_proxy=72, source_inputs=1,
       approximate=False)
PY

run cfsm 0 "$M/const_arms.sv" fsm_ff
check cfsm "inline FSM next state depends on go" <<'PY'
expect("state", "ff_d", raw_node_count=1, logic_depth_est=1, source_inputs=1, approximate=False)
PY

# ============================================================
# ME-2: whole reads after part writes see the part writes
# ============================================================
run rbloop 0 "$M/part_readback.sv" readback_loop
check rbloop "per-bit loop writes reach the later whole read" <<'PY'
expect("y", raw_node_count=27, logic_depth_est=2, source_inputs=3, approximate=False)
PY

run rbff 0 "$M/part_readback.sv" readback_ff
check rbff "blocking temp with a bit override feeds the register" <<'PY'
expect("q", "ff_d", raw_node_count=2, source_inputs=2, source_ffs=1, approximate=False)
assert ("ff_d", "tmp") not in keys, keys
PY

run rbpart 0 "$M/part_readback.sv" partial_read
check rbpart "whole read after a bit write sees both writers" <<'PY'
expect("z", raw_node_count=2, source_inputs=2)
PY

run rbapart 0 "$M/part_readback.sv" bits_apart
check rbapart "a bit read sees only the write to that bit" <<'PY'
expect("y1", source_inputs=1)
expect("z", source_inputs=2)
PY

run rbcover 0 "$M/part_readback.sv" parts_cover
check rbcover "part writes that cover a signal hide its old value" <<'PY'
expect("y", raw_node_count=5, logic_depth_est=1, source_inputs=2, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

# ============================================================
# ME-3: a case of distinct constant items is one N-input mux
# ============================================================
run c16 0 "$M/case_parallel.sv" case16
check c16 "16-way case is log2 deep" <<'PY'
expect("y", raw_node_count=2, logic_depth_est=4, gate_cost_proxy=360, source_inputs=17)
PY

for top in mux4_case mux4_tern; do
    run "$top" 0 "$M/case_parallel.sv" "$top"
    check "$top" "$top: 4:1 mux depth and cost" <<'PY'
expect("y", logic_depth_est=2, gate_cost_proxy=72, source_inputs=5)
PY
done

run cprio 0 "$M/case_parallel.sv" casez_prio
check cprio "overlapping casez items stay a priority chain" <<'PY'
expect("y", raw_node_count=5, logic_depth_est=3, source_inputs=4)
PY

# ============================================================
# ME-4: '=' in an edge-triggered block can be a register
# ============================================================
run bff 0 "$M/blocking_ff.sv" blk_ff
check bff "blocking assignment to a port register" <<'PY'
expect("q", "ff_d", raw_node_count=1, logic_depth_est=1, source_inputs=2)
expect("q", raw_node_count=0, source_ffs=1)
PY

run bshift 0 "$M/blocking_ff.sv" blk_shift
check bshift "blocking shift register has two registers" <<'PY'
assert sorted(keys) == [("ff_d", "q1"), ("ff_d", "q2"), ("output", "q2")], keys
expect("q1", "ff_d", source_inputs=1, source_ffs=0)
expect("q2", "ff_d", source_inputs=0, source_ffs=1)
PY

run btemp 0 "$M/blocking_ff.sv" blk_temp
check btemp "blocking temp written before read is a wire" <<'PY'
assert sorted(keys) == [("ff_d", "q"), ("output", "q")], keys
expect("q", "ff_d", raw_node_count=2, logic_depth_est=2, source_inputs=3)
PY

# ============================================================
# ME-5: inout port connections are linked
# ============================================================
run inout 0 "$M/inout_port.sv" io_top --emit-raw-graph
check inout "inout top port reaches the child driver" <<'PY'
expect("pad", raw_node_count=6, logic_depth_est=1, source_inputs=2, approximate=False)
links = sorted((n["detail"], n["output"]) for n in r["raw_graph"]["nodes"]
               if n["detail"].startswith("port_inout"))
assert links == [("port_inout_in", "u.p"), ("port_inout_out", "pad")], links
PY

# ============================================================
# ME-6: sensitivity lists are approximate only when incomplete
# ============================================================
run sfull 0 "$M/sensitivity_list.sv" sens_full
check sfull "complete sensitivity list equals always @*" <<'PY'
expect("y", raw_node_count=4, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run smiss 0 "$M/sensitivity_list.sv" sens_missing
check smiss "incomplete sensitivity list is reported" <<'PY'
expect("y", approximate=True)
expect("z", approximate=False)
ev = unsup("sensitivity_list")
assert len(ev) == 1 and r["summary"]["approximate_cones"] == 1, r["unsupported"]
assert ev[0]["examples"] == ["sensitivity list misses b, analyzed as always @* at "
                             "tests/sv/metrics/sensitivity_list.sv:30; affects roots: output:y"], ev
PY

run sdelay 0 "$M/sensitivity_list.sv" delay_always
check sdelay "always without an event control is reported" <<'PY'
expect("y", approximate=True)
ev = unsup("procedural_block")
assert len(ev) == 1, r["unsupported"]
assert "sensitivity_list.sv:39; affects roots: output:y" in ev[0]["examples"][0], ev
PY

# ============================================================
# ME-7: --max-depth counts logic levels, not wiring hops
# ============================================================
run hpass1 0 "$M/hier_passthrough.sv" hier_passthrough --max-depth 1
check hpass1 "pure wiring is never cut by --max-depth" <<'PY'
expect("y", raw_node_count=13, logic_depth_est=0, source_inputs=1, approximate=False)
PY

run acc300 0 "$M/acc_chain.sv" acc_chain --max-depth 300
check acc300 "300-adder chain fits --max-depth 300" <<'PY'
expect("cnt", logic_depth_est=300, source_inputs=1, approximate=False)
PY

run acc299 0 "$M/acc_chain.sv" acc_chain --max-depth 299
check acc299 "300-adder chain is cut at --max-depth 299" <<'PY'
expect("cnt", logic_depth_est=299, approximate=True)
assert examples("depth_limit") == [
    "cone cut at --max-depth 299 logic levels at tests/sv/metrics/acc_chain.sv:14; "
    "affects roots: output:cnt"], r["unsupported"]
PY

run accdef 0 "$M/acc_chain.sv" acc_chain
check accdef "default --max-depth does not cut a 300-iteration loop" <<'PY'
expect("cnt", raw_node_count=901, logic_depth_est=300, source_inputs=1, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

# ============================================================
# ME-8: generate/instance-array lanes collapse through local signals
# ============================================================
run lgen 0 "$M/lane_arrays.sv" gen_local
check lgen "generate lanes with a lane-local signal collapse" <<'PY'
expect("y", raw_node_count=28, normalized_transform_count=7, repeated_lane_group_count=7)
PY

run larr 0 "$M/lane_arrays.sv" inst_array
check larr "instance-array lanes collapse" <<'PY'
expect("y", raw_node_count=32, normalized_transform_count=8, repeated_lane_group_count=8)
PY

run lnamed 0 "$M/lane_arrays.sv" inst_named
check lnamed "separately named instances do not collapse" <<'PY'
expect("y", raw_node_count=32, normalized_transform_count=20)
PY

# ============================================================
# ME-9: registers in different unnamed blocks stay apart
# ============================================================
run unblk 0 "$M/unnamed_block_regs.sv" unnamed_block_regs
check unblk "same-named registers of unnamed blocks" <<'PY'
expect("unnamedblk1.r", "ff_d", raw_node_count=1, gate_cost_proxy=40)
expect("unnamedblk2.r", "ff_d", raw_node_count=1, gate_cost_proxy=128)
assert ("ff_d", "r") not in keys, keys
PY

# ============================================================
# ME-6: functions are inlined; other calls name their roots
# ============================================================
run finl 0 "$M/subroutine_calls.sv" func_inline
check finl "simple function is inlined exactly" <<'PY'
expect("y", raw_node_count=2, logic_depth_est=1, gate_cost_proxy=40, source_inputs=2,
       approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run fcall 0 "$M/function_call.sv" function_call
check fcall "function_call.sv cones are exact" <<'PY'
# add_sat: two zero-extensions, add, two selects, mux, assign
expect("y", raw_node_count=7, logic_depth_est=2, source_inputs=2, approximate=False)
expect("z", raw_node_count=2, logic_depth_est=1, source_inputs=3, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run fnest 0 "$M/nested_function_call.sv" nested_function_call
check fnest "nested calls are inlined" <<'PY'
expect("y", raw_node_count=4, logic_depth_est=3, source_inputs=2, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run fearly 0 "$M/subroutine_calls.sv" func_early
check fearly "function with an early return is a function_call event" <<'PY'
expect("y", approximate=True)
assert examples("function_call") == [
    "function pick is not inlined: it returns before its last statement at "
    "tests/sv/metrics/subroutine_calls.sv:27; affects roots: output:y"], r["unsupported"]
PY

run ftask 0 "$M/subroutine_calls.sv" task_out
check ftask "task output argument is a task_call event" <<'PY'
expect("y", raw_node_count=2, source_inputs=2, approximate=True)
assert examples("task_call") == [
    "task add_t called as a statement is not inlined; the signals it writes are approximate "
    "at tests/sv/metrics/subroutine_calls.sv:34; affects roots: output:y"], r["unsupported"]
PY

run fsys 0 "$M/subroutine_calls.sv" sys_count
check fsys "system function is a function_call event" <<'PY'
expect("y", approximate=True)
assert examples("function_call") == [
    "system function $countones is not modeled at tests/sv/metrics/subroutine_calls.sv:38; "
    "affects roots: output:y"], r["unsupported"]
PY

run fstale 0 "$M/subroutine_calls.sv" func_stale
check fstale "static local read before written is approximate" <<'PY'
# The stale acc.total is an unknown value of the event, not a primary input.
expect("y", approximate=True, source_inputs=1)
assert examples("function_call") == [
    "function acc inlined approximately: it reads acc.total before writing it at "
    "tests/sv/metrics/subroutine_calls.sv:47; affects roots: output:y"], r["unsupported"]
PY

run umem 0 "$M/unpacked_member.sv" unpacked_member
check umem "unpacked struct members name the roots they make approximate" <<'PY'
expect("y", approximate=True)
expect("z", approximate=False)
u = unsup("unpacked_member")
assert len(u) == 1 and u[0]["count"] == 4 and u[0]["roots"] == ["output:y"], r["unsupported"]
assert u[0]["source_locs"] == ["tests/sv/metrics/unpacked_member.sv:%d" % n for n in (14, 15, 16)], u
PY

# ============================================================
# Calls write what their nested calls write; calls that write nothing
# are not events; part-built return values; where a function lives
# ============================================================
run wnest 0 "$M/subroutine_writes.sv" task_nested
check wnest "a task's nested task call writes are approximate" <<'PY'
# x = a + 2 in inner(): the unknown value of x depends on a.
expect("y", approximate=True, source_inputs=1)
assert examples("task_call") == [
    "task outer called as a statement is not inlined; the signals it writes are approximate "
    "at tests/sv/metrics/subroutine_writes.sv:28; affects roots: output:y"], r["unsupported"]
PY

run wside 0 "$M/subroutine_writes.sv" func_side
check wside "a function whose nested call writes a signal is not inlined" <<'PY'
expect("y", approximate=True)
expect("z", approximate=True)
assert examples("function_call") == [
    "function f is not inlined: its call of setx assigns x, which is declared outside it at "
    "tests/sv/metrics/subroutine_writes.sv:41; affects roots: output:y, output:z"], r["unsupported"]
PY

run wnone 0 "$M/subroutine_writes.sv" call_no_write
check wnone "calls that write no signal record no event" <<'PY'
expect("y", raw_node_count=1, source_inputs=1, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
assert r["summary"]["unsupported_count"] == 0, r["summary"]
PY

run wparts 0 "$M/subroutine_writes.sv" func_parts
check wparts "a return value built by covering part selects is exact" <<'PY'
expect("y", raw_node_count=4, source_inputs=1, approximate=False)
expect("z", raw_node_count=10, source_inputs=1, approximate=False)
expect("w", source_inputs=1, approximate=True)
assert examples("function_call") == [
    "function lo inlined approximately: it reads lo.lo before writing it at "
    "tests/sv/metrics/subroutine_writes.sv:78; affects roots: output:w"], r["unsupported"]
PY

run wunused 0 "$M/subroutine_writes.sv" func_unused_stale
check wunused "a stale variable the return value does not use is not an event" <<'PY'
expect("y", raw_node_count=1, source_inputs=1, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run sifc 0 "$M/subroutine_scope.sv" ifc_fn_two --emit-raw-graph
check sifc "an interface function is not inlined into the caller" <<'PY'
# Each call reads its own interface instance's data and valid.
expect("y0", source_inputs=2, approximate=True)
expect("y1", source_inputs=2, approximate=True)
assert examples("function_call") == [
    "function masked is not inlined: it is declared in interface bus2_if, outside the calling "
    "instance at tests/sv/metrics/subroutine_scope.sv:24; affects roots: output:" + y
    for y in ("y0", "y1")], r["unsupported"]
names = {s for n in r["raw_graph"]["nodes"] for s in [n["output"]] + n["inputs"]}
invented = sorted(s for s in names if s.split("[")[0] in ("u0.data", "u0.valid", "u1.data", "u1.valid"))
assert not invented, invented
calls = sorted(sorted(n["inputs"]) for n in r["raw_graph"]["nodes"] if n["detail"] == "call:masked")
assert calls == [["b0.data", "b0.valid"], ["b1.data", "b1.valid"]], calls
PY

run spkg 0 "$M/subroutine_scope.sv" pkg_fn_user
check spkg "a package function is inlined" <<'PY'
expect("y", raw_node_count=2, logic_depth_est=1, source_inputs=1, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run sgen 0 "$M/subroutine_scope.sv" gen_fn_user
check sgen "a function of the caller's generate block is inlined" <<'PY'
expect("y", raw_node_count=2, logic_depth_est=1, source_inputs=1, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

run ibudget 0 "$M/inline_budget.sv" inline_budget
check ibudget "inlining stops at the budget of one outermost call" <<'PY'
expect("y", source_inputs=1, approximate=True)
u = unsup("function_call")
assert len(u) == 1 and u[0]["roots"] == ["output:y"], r["unsupported"]
assert all(" is not inlined: inlining budget exceeded (65536 nodes and calls for one "
           "outermost call) at tests/sv/metrics/inline_budget.sv:" in e for e in u[0]["examples"]), u
assert 60000 > root("y")["raw_node_count"] > 10000, root("y")["raw_node_count"]
PY

run ismall 0 "$M/inline_budget.sv" inline_small
check ismall "nested calls under the budget are inlined in full" <<'PY'
expect("y", raw_node_count=65, logic_depth_est=64, source_inputs=1, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY

# ============================================================
# A function variable kept on a branch that does not assign it is not an
# input; writes through an interface port land in the interface instance
# ============================================================
hold_event() { # <function> <variable> <line>
    echo "function $1 inlined approximately: it reads $2 before writing it at tests/sv/metrics/function_hold.sv:$3; affects roots: output:y"
}
for spec in "hpart hold_part pick pick.pick 32 2" "hnoelse hold_noelse f f.f 39 2" \
            "hlocal hold_local g g.t 48 2" "hcase hold_case pick pick.pick 58 3"; do
    set -- $spec
    run "$1" 0 "$M/function_hold.sv" "$2" --emit-raw-graph
    check "$1" "$2: a held function variable is an unknown value, not an input" <<PY
expect("y", source_inputs=$6, approximate=True)
assert examples("function_call") == ["$(hold_event "$3" "$4" "$5")"], r["unsupported"]
inputs = {s for n in r["raw_graph"]["nodes"] for s in n["inputs"]}
assert "$4" not in {s.split("[")[0] for s in inputs}, sorted(inputs)
PY
done

for spec in "hfull hold_full 2" "hover hold_overwrite 1"; do
    set -- $spec
    run "$1" 0 "$M/function_hold.sv" "$2"
    check "$1" "$2: the returned value never holds the variable: exact" <<PY
expect("y", source_inputs=$3, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
PY
done

# A path that leaves a variable alone keeps what it already assigned to
# those bits, through the whole variable or other parts of it: exact, and
# never an input named after the variable.
for spec in "hdef hold_default f.f 2" "hdec hold_decoder dec.dec 1" "hfield hold_field mk.mk 2" \
            "hmerge hold_merge merge.merge 3" "hformal hold_formal f.x 2" "hinit hold_init g.t 2" \
            "hwhole hold_whole k.k 3" "hsplit hold_split k.k 3" "hrange hold_range k.k 3" \
            "helems hold_elems m.m 3" "hcover hold_cover f.f 2"; do
    set -- $spec
    run "$1" 0 "$M/function_hold_assigned.sv" "$2" --emit-raw-graph
    check "$1" "$2: every path assigns the variable's bits: exact" <<PY
expect("y", source_inputs=$4, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
names = {s.split("[")[0] for n in r["raw_graph"]["nodes"] for s in [n["output"]] + n["inputs"]}
assert "$3" not in names, sorted(names)
PY
done
for spec in "hbit hold_bit h h.h 144 2" "helems3 hold_elems3 m m.m 155 3"; do
    set -- $spec
    run "$1" 0 "$M/function_hold_assigned.sv" "$2"
    check "$1" "$2: bits that a path never assigns keep the root approximate" <<PY
expect("y", source_inputs=$6, approximate=True)
assert examples("function_call") == [
    "function $3 inlined approximately: it reads $4 before writing it at "
    "tests/sv/metrics/function_hold_assigned.sv:$5; affects roots: output:y"], r["unsupported"]
PY
done

ifc_writes() { # <name> <top> <event kind> <event text>
    run "$1" 0 "$M/interface_writes.sv" "$2" --emit-raw-graph
    check "$1" "$2: writes through an interface port name the interface's signal" <<PY
expect("y", source_inputs=1, approximate=True)
assert examples("expression") == [
    "unsupported expression kind: HierarchicalValue at tests/sv/metrics/interface_writes.sv:35; "
    "affects roots: output:y"], r["unsupported"]
want_kind, want_text = "$3", "$4"
if want_kind:
    assert examples(want_kind) == [want_text], r["unsupported"]
    assert unsup(want_kind)[0]["roots"] == ["output:y"], r["unsupported"]
assert sorted(u["kind"] for u in r["unsupported"]) == sorted(["expression"] + ([want_kind] if want_kind else [])), r["unsupported"]
nodes = r["raw_graph"]["nodes"]
names = {s for n in nodes for s in [n["output"]] + n["inputs"]}
assert not any(s.startswith("s.data") or s.startswith("__expr") for s in names), sorted(names)
assert [n["detail"] for n in nodes if n["output"] == "bus.data"] == ["proc_assign"], nodes
PY
}
ifc_writes iset ifc_set_top function_call \
    "function set called as a statement is not inlined; the signals it writes are approximate at tests/sv/metrics/interface_writes.sv:39; affects roots: output:y"
ifc_writes iput ifc_put_top task_call \
    "task put called as a statement is not inlined; the signals it writes are approximate at tests/sv/metrics/interface_writes.sv:49; affects roots: output:y"
ifc_writes imtask ifc_mtask_top task_call \
    "task wr called as a statement is not inlined; the signals it writes are approximate at tests/sv/metrics/interface_writes.sv:62; affects roots: output:y"
ifc_writes idirect ifc_direct_top "" ""

# A constant part or field select through a hierarchical reference reads
# that part only: the writers of the other parts stay out of the cone.
for spec in "iprf ipr_field_top bus.req 15:8 33" "iprp ipr_part_top bus.data 7:4 49" \
            "iprd ipr_down_top u.x 7:4 67"; do
    set -- $spec
    run "$1" 0 "$M/interface_part_reads.sv" "$2" --emit-raw-graph
    check "$1" "$2: a part read through a hierarchical reference reads that part" <<PY
expect("y", source_inputs=1, approximate=True)
assert examples("expression") == [
    "unsupported expression kind: HierarchicalValue at tests/sv/metrics/interface_part_reads.sv:$5; "
    "affects roots: output:y"], r["unsupported"]
assert len(r["unsupported"]) == 1, r["unsupported"]
reads = sorted({s for n in r["raw_graph"]["nodes"] if n["detail"] == "unsupported:expression"
                for s in n["inputs"]})
assert reads == ["$3[$4]"], reads
PY
done

# A call that is not inlined reads what its body reads: an interface
# subroutine reads the interface instance's signals, so their writer's
# event names the roots.
run icrf 0 "$M/interface_call_reads.sv" icr_fn_top --emit-raw-graph
check icrf "icr_fn_top: an interface function that is not inlined reads the interface signal" <<'PY'
expect("y", source_inputs=1, approximate=True)
assert examples("task_call") == [
    "task put called as a statement is not inlined; the signals it writes are approximate at "
    "tests/sv/metrics/interface_call_reads.sv:36; affects roots: output:y"], r["unsupported"]
assert examples("function_call") == [
    "function low is not inlined: it is declared in interface icr_if, outside the calling instance "
    "at tests/sv/metrics/interface_call_reads.sv:40; affects roots: output:y"], r["unsupported"]
assert len(r["unsupported"]) == 2, r["unsupported"]
calls = [n["inputs"] for n in r["raw_graph"]["nodes"] if n["detail"] == "call:low"]
assert calls == [["bus.data"]], calls
PY

run icrt 0 "$M/interface_call_reads.sv" icr_task_top --emit-raw-graph
check icrt "icr_task_top: what an interface task writes depends on what it reads" <<'PY'
expect("y", source_inputs=1, approximate=True)
assert unsup("task_call")[0]["roots"] == ["output:y"], r["unsupported"]
writes = [n["inputs"] for n in r["raw_graph"]["nodes"] if n["detail"] == "unsupported:task_call"]
assert len(writes) == 1 and "bus.data" in writes[0], writes
PY

# ============================================================
# Lanes collapse only when no lane reads another lane's result
# ============================================================
run lchain 0 "$M/lane_chains.sv" gen_chain
check lchain "generate serial chain: only the a[] selects collapse" <<'PY'
expect("y", raw_node_count=23, normalized_transform_count=20, repeated_lane_group_count=1,
       logic_depth_est=4)
assert [g["signature"] for g in r["normalization"]["groups"]] == ["stride:slice:8:1"], r["normalization"]
PY

run ichain 0 "$M/lane_chains.sv" inst_chain
check ichain "cascaded instances: the multipliers do not collapse" <<'PY'
expect("y", raw_node_count=31, normalized_transform_count=25, repeated_lane_group_count=2,
       logic_depth_est=4)
sigs = sorted(g["signature"] for g in r["normalization"]["groups"])
assert sigs == ["alias:port_in:8:1", "stride:slice:8:1"], sigs
PY

run ipar 0 "$M/lane_chains.sv" inst_parallel
check ipar "parallel instances collapse to one lane" <<'PY'
expect("y", raw_node_count=28, normalized_transform_count=7, repeated_lane_group_count=7,
       logic_depth_est=1)
assert "binary:mul:8:2" in [g["signature"] for g in r["normalization"]["groups"]], r["normalization"]
PY

# ============================================================
# analysis.repeated_lane_groups sums the roots' groups
# ============================================================
run lsum 0 "$M/inout_concat.sv" io_cat_top
check lsum "lane groups of different roots are not merged" <<'PY'
# pa and pb have the same three group shapes; merged by signature they
# were counted as fewer groups than the roots report.
expect("pa", repeated_lane_group_count=3)
expect("pb", repeated_lane_group_count=3)
assert r["analysis"]["repeated_lane_groups"] == 6, r["analysis"]
PY

# ============================================================
# FF-to-FF paths include register-to-register connections
# ============================================================
for top in dynamic_ff_reads dynamic_ff_writes dynamic_ff_parts dynamic_ff_targets; do
    run "$top" 0 "$M/dynamic_ff_paths.sv" "$top" --roots ffd
    check "$top" "$top: retain data and address FFs across indexed accesses" <<'PYTEST'
if r["top"] == "dynamic_ff_reads":
    want = {q: "ra rb ri" for q in ("bit_q", "packed_q", "array_q", "up_q", "down_q")}
    want["field_q"] = "ra ri"
elif r["top"] == "dynamic_ff_targets":
    want = {"pair_q": "ra rb ri rj", "vec_q": "ra rb ri rj", "lanes_q": "ra ri rj"}
elif r["top"] == "dynamic_ff_parts":
    want = {"lo_q": "rx ra rb ri rj", "local_q": "rx ra rb ri rj", "hi_q": "ry",
            "packed_q": "rx ra ri", "array_q": "rx ra ri"}
else:
    want = {"local_q": "ra rb rbase ri rj rk", "fixed_q": "ra rb rbase ri rj",
            "whole_q": "ra rb rbase ri rj"}
got = sorted((p["dest_ff"], p["source_ff"]) for p in r["ff_paths"])
paths = sorted((q, source) for q, sources in want.items() for source in sources.split())
assert got == paths, (set(paths) - set(got), set(got) - set(paths))
PYTEST
done

for top in packed_ff_wire packed_ff_gap packed_ff_nibble packed_ff_roundtrip; do
    run "$top" 0 "$M/packed_ff_paths.sv" "$top" --roots ffd
    check "$top" "$top: register paths follow only the selected packed bits" <<'PYTEST'
paths = sorted((p["source_ff"], p["dest_ff"]) for p in r["ff_paths"])
assert paths == [("ra", "q"), ("ra", "ql"), ("rb", "q"), ("rb", "qh")], paths
logic = [(p["source_ff"], p["dest_ff"]) for p in r["ff_paths"] if p["has_comb_logic"]]
assert logic == ([("rb", "q")] if r["top"] == "packed_ff_roundtrip" else []), logic
expect("q", "ff_d", source_ffs=2, logic_depth_est=int(bool(logic)), approximate=False)
for dest in ("ql", "qh"):
    expect(dest, "ff_d", source_ffs=1, approximate=False)
if r["top"] == "packed_ff_gap":
    expect("qu", "ff_d", source_ffs=0, source_inputs=0)
PYTEST
done

run ffdir 0 "$M/ff_direct.sv" ff_direct
check ffdir "direct and blocking register copies are ff paths" <<'PY'
got = [(p["source_ff"], p["dest_ff"], p["sync_type"], p["has_comb_logic"], p["comb_signal_count"],
        p["path"], p["provenance_level"]) for p in r["ff_paths"]]
assert got == [("q1", "q2", "direct", False, 0, ["q1"], "provenance_backed"),
               ("q1", "q4", "combinational", True, 1, ["q1"], "provenance_backed"),
               ("q2", "q3", "direct", False, 0, ["q2"], "provenance_backed")], got
assert r["analysis"]["ff_to_ff_paths"] == 3, r["analysis"]
PY

run ffdir_out 0 "$M/ff_direct.sv" ff_direct --roots outputs
check ffdir_out "ff paths do not depend on --roots" <<'PY'
assert [(p["source_ff"], p["dest_ff"]) for p in r["ff_paths"]] == [
    ("q1", "q2"), ("q1", "q4"), ("q2", "q3")], r["ff_paths"]
PY

run ffmix 0 "$M/ff_direct.sv" ff_mix
check ffmix "has_comb_logic is per source register" <<'PY'
got = [(p["source_ff"], p["dest_ff"], p["sync_type"], p["has_comb_logic"], p["comb_signal_count"])
       for p in r["ff_paths"]]
assert got == [("q1", "q3", "direct", False, 5),
               ("q2", "q3", "combinational", True, 5)], got
PY

# ============================================================
# ME-5: an inout concatenation is linked slice by slice
# ============================================================
run iocat 0 "$M/inout_concat.sv" io_cat_top --emit-cones --emit-raw-graph
check iocat "pa and pb cones stay apart" <<'PY'
expect("pa", raw_node_count=18, logic_depth_est=1, source_inputs=2, approximate=False)
expect("pb", raw_node_count=18, logic_depth_est=1, source_inputs=2, approximate=False)
assert r["unsupported"] == [], r["unsupported"]
g = {n["id"]: n for n in r["raw_graph"]["nodes"]}
for c in r["cone_detail"]:
    other = "pb" if c["root_id"] == "pa" else "pa"
    touched = {s for n in c["nodes"] for s in [g[n["id"]]["output"]] + g[n["id"]]["inputs"]}
    assert not any(s.startswith(other) for s in touched), (c["root_id"], sorted(touched))
PY

run iosplit 0 "$M/inout_concat.sv" io_cat_split
check iosplit "a slice that cannot be linked is an inout_concat event" <<'PY'
expect("pa", approximate=True)
expect("pb", approximate=True)
assert examples("inout_concat") == [
    "inout port u.l.p is connected to part of inout net u.p, which is joined from a "
    "concatenation, that cannot be linked slice by slice; linked as a whole signal at "
    "tests/sv/metrics/inout_concat.sv:31; affects roots: output:pa, output:pb"], r["unsupported"]
PY

# ============================================================
# metrics-12: the Markdown report lists each example with location and roots
# ============================================================
run mdunsup 0 "$M/unpacked_member.sv" unpacked_member --format all
sed -n '/^## Unsupported Constructs/,/^## /p' "$OUTDIR/mdunsup/metrics_report.md" \
    >"$OUTDIR/mdunsup.section"
cat >"$OUTDIR/mdunsup.want" <<'MD'
## Unsupported Constructs

Approximate roots are lower bounds. Up to 3 examples per kind, each with its location and the roots it affects:

- **unpacked_member**: 4 occurrences
  - member s.a of an unpacked struct or union is a separate signal, not linked to whole-variable reads and writes at tests/sv/metrics/unpacked_member.sv:14; affects roots: output:y
  - member s.b of an unpacked struct or union is a separate signal, not linked to whole-variable reads and writes at tests/sv/metrics/unpacked_member.sv:15; affects roots: output:y
  - member s.a of an unpacked struct or union is a separate signal, not linked to whole-variable reads and writes at tests/sv/metrics/unpacked_member.sv:16; affects roots: output:y
  - ... 1 more

MD
diff -u "$OUTDIR/mdunsup.want" "$OUTDIR/mdunsup.section" ||
    fail "markdown Unsupported Constructs section"
echo "PASS: markdown Unsupported Constructs lists examples with file:line and roots"

run mdone 0 "$M/unsupported_construct.sv" unsupported_construct --format md
grep -qx -- "- \*\*procedural_block\*\*: 1 occurrence" "$OUTDIR/mdone/metrics_report.md" ||
    fail "markdown occurrence count is not singular for 1"
grep -qx -- "  - unsupported procedural block kind: always_latch at tests/sv/metrics/unsupported_construct.sv:13; affects roots: output:q" \
    "$OUTDIR/mdone/metrics_report.md" || fail "markdown always_latch example"
echo "PASS: markdown single occurrence"

# ============================================================
# metrics-23: no code path emits the CDC-hint provenance level
# ============================================================
if grep -q "hint_only" "$SVLENS_BINARY"; then
    fail "the svlens binary still contains the dead 'hint_only' provenance level"
fi
echo "PASS: no hint_only provenance level in the binary"

# ============================================================
# Every approximate root has a cause in unsupported[] (sweep)
# ============================================================
# Each module of each fixture that elaborates as a top is analyzed; a root
# that is approximate must be named in some unsupported[] entry's roots,
# and analysis.repeated_lane_groups must be the sum over the roots. Only a
# tool error (255, e.g. a top with interface ports) skips a module; any
# other non-zero exit, a crash included, fails.
swept=0
skipped=0
for sv in "$M"/*.sv; do
    for top in $(sed -n 's/^[[:space:]]*module[[:space:]]\{1,\}\([A-Za-z_][A-Za-z0-9_]*\).*/\1/p' "$sv"); do
        name="sweep_$(basename "$sv" .sv)_$top"
        got=0
        "$SVLENS_BINARY" metrics "$sv" --top "$top" -o "$OUTDIR/$name" \
            >"$OUTDIR/$name.out" 2>"$OUTDIR/$name.err" || got=$?
        if [ "$got" -eq 255 ]; then
            grep -q "^svlens metrics: error: " "$OUTDIR/$name.err" ||
                fail "sweep: $sv $top: exit 255 without an 'svlens metrics: error:' line"
            skipped=$((skipped + 1))
            continue # not a top on its own (e.g. interface ports)
        fi
        [ "$got" -eq 0 ] || { cat "$OUTDIR/$name.err" >&2; fail "sweep: $sv $top: exit $got"; }
        python3 - "$OUTDIR/$name/metrics_report.json" "$sv" "$top" <<'PY' || fail "sweep: $sv $top"
import json, sys
r = json.load(open(sys.argv[1]))
named = {x for u in r["unsupported"] for x in u["roots"]}
for u in r["unsupported"]:
    assert u["count"] >= 1 and isinstance(u["source_locs"], list), u
bad = [f'{x["root_kind"]}:{x["root_id"]}' for x in r["roots"]
       if x["approximate"] and f'{x["root_kind"]}:{x["root_id"]}' not in named]
assert not bad, f"{sys.argv[2]} {sys.argv[3]}: approximate without an unsupported[] cause: {bad}"
total = sum(x["repeated_lane_group_count"] for x in r["roots"])
assert r["analysis"]["repeated_lane_groups"] == total, (r["analysis"], total)
PY
        swept=$((swept + 1))
    done
done
[ "$swept" -ge 80 ] || fail "sweep analyzed only $swept tops"
echo "PASS: every approximate root has an unsupported[] cause ($swept tops, $skipped not tops)"

"$SVLENS_BINARY" metrics --help >"$OUTDIR/help.txt" 2>&1 || true
if grep -qi "cdc hint\|hint_only" "$OUTDIR/help.txt"; then
    fail "metrics help still claims CDC hint data"
fi
grep -q "unrolled up to --max-for-unroll" "$OUTDIR/help.txt" ||
    fail "metrics help Limitations do not describe for-loop unrolling"
for phrase in "inout" "sensitivity list" "--max-depth N counts" "unnamedblk" "(default: 65536)" \
              "a case of distinct constant items is" "logic_depth_est and gate_cost_proxy are the same" \
              "kind depth_limit" "Function calls are inlined" "serial chain built with generate" \
              "sum of the" "Every approximate root is named" "(not in an interface)" \
              "inlines at most 65536 nodes" "called as a statement that writes no signal"; do
    grep -q -- "$phrase" "$OUTDIR/help.txt" ||
        fail "metrics help Limitations do not mention '$phrase'"
done
echo "PASS: metrics help Limitations (no CDC-hint claim; loops, inout, lists, depth)"
