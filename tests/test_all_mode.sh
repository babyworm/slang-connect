#!/bin/bash
# CLI regressions for 'svlens all' and the root dispatcher (usage review,
# all-mode lane). Each block names the findings it locks. Run from the repo root.
set -euo pipefail

BIN="$1"
if [ ! -x "$BIN" ]; then
    echo "FAIL: missing binary: $BIN" >&2
    exit 1
fi
case "$BIN" in /*) ;; *) BIN="$PWD/$BIN" ;; esac
REPO="$PWD"

W="$(mktemp -d "${TMPDIR:-/tmp}/svlens_all_mode.XXXXXX")"
trap 'rm -rf "$W"' EXIT

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

# run <name> <expected-exit> <svlens args...>   (stdout/stderr in $W/<name>.out/.err)
run() {
    local name="$1" expected="$2"
    shift 2
    set +e
    "$BIN" "$@" >"$W/$name.out" 2>"$W/$name.err"
    local rc=$?
    set -e
    if [ "$rc" -ne "$expected" ]; then
        echo "--- stdout" >&2; tail -20 "$W/$name.out" >&2
        echo "--- stderr" >&2; cat "$W/$name.err" >&2
        fail "$name: expected exit $expected, got $rc"
    fi
}
has() { grep -Fq -- "$3" "$W/$1.$2" || { cat "$W/$1.$2" >&2; fail "$1: $2 lacks '$3'"; }; }
lacks() { if grep -Fq -- "$3" "$W/$1.$2"; then cat "$W/$1.$2" >&2; fail "$1: $2 must not contain '$3'"; fi; }
# Exactly one stderr line, in 'svlens all' terms, and nothing analyzed.
all_error() {
    local name="$1" message="$2"
    local lines
    lines="$(wc -l <"$W/$name.err")"
    [ "$lines" -eq 1 ] || { cat "$W/$name.err" >&2; fail "$name: expected one stderr line, got $lines"; }
    grep -q "^svlens all: error: " "$W/$name.err" || { cat "$W/$name.err" >&2; fail "$name: not an all-mode error"; }
    has "$name" err "$message"
    lacks "$name" err "sv-conncheck"
    [ ! -s "$W/$name.out" ] || { cat "$W/$name.out" >&2; fail "$name: analysis output on stdout"; }
}
absent() { [ ! -e "$1" ] || fail "$1 must not exist"; }
# summary <file> <python expression over d (the summary)>
summary() {
    python3 - "$1" "$2" <<'PY'
import json, os, sys
d = json.load(open(sys.argv[1]))
assert eval(sys.argv[2]), f"{sys.argv[2]} is false for {json.dumps(d, indent=1)}"
PY
}

MS_SV=tests/cdc/basic/02_missing_sync.sv
MS=("$MS_SV" --top missing_sync)

# --- all-01 / root-09 / rs-04: without -o everything goes under ./svlens_reports
mkdir -p "$W/noout"
(cd "$W/noout" && "$BIN" all "$REPO/$MS_SV" --top missing_sync >/dev/null 2>&1) && rc=0 || rc=$?
[ "$rc" -eq 1 ] || fail "no -o: exit $rc, want 1"
for f in conn/connect_report.json cdc/cdc_report.json metrics/metrics_report.json svlens_summary.json; do
    [ -f "$W/noout/svlens_reports/$f" ] || fail "no -o: missing svlens_reports/$f"
done
absent "$W/noout/connect_reports"
absent "$W/noout/cdc_reports"
summary "$W/noout/svlens_reports/svlens_summary.json" \
    'd["explicit_output"] is False and d["exit_code"] == 1 and d["error"] is None'
run explicit 1 all "${MS[@]}" -o "$W/explicit"
summary "$W/explicit/svlens_summary.json" 'd["explicit_output"] is True'

# --- root-05 / all-03 / metrics-15: bad metrics numbers are usage errors, not aborts
run topk_abc 255 all "${MS[@]}" -o "$W/tk" --metrics-topk abc
all_error topk_abc "--metrics-topk requires an integer >= 1, got 'abc'"
run unroll_big 255 all "${MS[@]}" -o "$W/tk" --metrics-max-for-unroll 99999999999
all_error unroll_big "--metrics-max-for-unroll '99999999999' is out of range (maximum 2147483647)"
run topk_last 255 all "${MS[@]}" -o "$W/tk" --metrics-topk
all_error topk_last "--metrics-topk requires a value"
absent "$W/tk"

# --- root-06 / all-02: cdc options are validated before anything runs
run good_json 1 all "${MS[@]}" -o "$W/stale" --conn-format json --cdc-format json
cp "$W/stale/cdc/cdc_report.json" "$W/cdc_before.json"
run cdc_fmt 255 all tests/cdc/basic/13_three_domain_chain.sv --top three_domain_chain -o "$W/stale" \
    --conn-format json --cdc-format jsn
all_error cdc_fmt "invalid --cdc-format 'jsn'"
cmp -s "$W/cdc_before.json" "$W/stale/cdc/cdc_report.json" || fail "a rejected run touched the old cdc report"
run stages_abc 255 all "${MS[@]}" -o "$W/st" --cdc-sync-stages abc
all_error stages_abc "--cdc-sync-stages requires an integer >= 2, got 'abc'"
run stages_one 255 all "${MS[@]}" -o "$W/st" --cdc-sync-stages 1
all_error stages_one "--cdc-sync-stages requires an integer >= 2, got '1'"
absent "$W/st"

# --- root-07 / all-04: every documented cdc value option keeps its value
run cells 1 all "${MS[@]}" -o "$W/cells" --cdc-sync-cell my_sync --cdc-glitch-free-mux-cell gfmux \
    --cdc-emit-sva "$W/sva/out.sv"
[ -s "$W/sva/out.sv" ] || fail "--cdc-emit-sva wrote nothing"
summary "$W/cells/svlens_summary.json" \
    'd["source_file_count"] == 1 and d["source_files"][0].endswith("02_missing_sync.sv")'
# An existing SVA file is an output, never a source.
run cells_again 1 all "${MS[@]}" -o "$W/cells2" --cdc-emit-sva "$W/sva/out.sv"
summary "$W/cells2/svlens_summary.json" 'd["source_file_count"] == 1'
MUX=(tests/cdc/basic/34_neg_ac_cdc05_safe_mux_cell.sv --top neg_ac_cdc05_safe_mux_cell --cdc-format json)
run mux_plain 1 all "${MUX[@]}" -o "$W/mux0"
run mux_flag 0 all "${MUX[@]}" -o "$W/mux1" --cdc-glitch-free-mux-cell my_clkmux_cell
printf 'glitch_free_mux_cells:\n  - my_clkmux_cell\n' >"$W/cells.yaml"
run mux_config 0 all "${MUX[@]}" -o "$W/mux2" --cdc-config "$W/cells.yaml"
run mux_config_alias 0 all "${MUX[@]}" -o "$W/mux3" --cdc-cdc-config "$W/cells.yaml"
run mux_config_eq 0 all "${MUX[@]}" -o "$W/mux4" "--cdc-config=$W/cells.yaml"

# --- root-08 / all-05 / all-08 / metrics-15: unknown prefixed flags fail; known ones work
run cdc_typo 255 all tests/cdc/basic/03_two_ff_sync.sv --top two_ff_sync -o "$W/ty" --cdc-sync-stages 4 --cdc-stric
all_error cdc_typo "unknown option '--cdc-stric'"
run metrics_typo 255 all "${MS[@]}" -o "$W/ty" --metrics-emit-cone
all_error metrics_typo "unknown option '--metrics-emit-cone'"
run metrics_bogus 255 all "${MS[@]}" -o "$W/ty" --metrics-bogus
all_error metrics_bogus "unknown option '--metrics-bogus' (svlens metrics has no option '--bogus'; see 'svlens help metrics')"
run wrong_prefix 255 all "${MS[@]}" -o "$W/ty" --cdc-depth 3
all_error wrong_prefix "did you mean --conn-depth?"
run conn_output 255 all "${MS[@]}" -o "$W/ty" --conn-output "$W/co"
all_error conn_output "set the root with -o"
run metrics_md 255 all "${MS[@]}" -o "$W/ty" --metrics-format md
all_error metrics_md "invalid --metrics-format 'md' (expected json); svlens all writes the metrics report as JSON only (metrics/metrics_report.json); use 'svlens metrics --format md' for other formats"
# AM-R6: a misspelled format is not offered to 'svlens metrics'.
run metrics_fmt_typo 255 all "${MS[@]}" -o "$W/ty" --metrics-format bogus
all_error metrics_fmt_typo "invalid --metrics-format 'bogus' (expected json); svlens all writes the metrics report as JSON only"
lacks metrics_fmt_typo err "svlens metrics --format bogus"
absent "$W/ty"
absent "$W/co"
run metrics_opts 0 all tests/sv/metrics/repeated_lanes.sv --top repeated_lanes -o "$W/mo" \
    --metrics-roots outputs --metrics-max-depth 3 --metrics-lane-min-width 4 --metrics-no-normalize-bit-lanes
python3 - "$W/mo/metrics/metrics_report.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["options"]["roots"] == "outputs", d["options"]
assert d["normalization"]["enabled"] is False, d["normalization"]
assert d["normalization"]["lane_min_width"] == 4, d["normalization"]
assert {r["root_kind"] for r in d["roots"]} == {"output"}, d["roots"]
PY
run eq_forms 1 all "${MS[@]}" -o "$W/eq" --cdc-format=json --metrics-topk=1 --conn-format=json
[ "$(ls "$W/eq/cdc")" = "cdc_report.json" ] || fail "--cdc-format=json ignored: $(ls "$W/eq/cdc")"
python3 - "$W/eq/metrics/metrics_report.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert len(d["roots"]) == 1, "--metrics-topk=1 ignored"
PY
run conn_fail_on 0 all tests/sv/dangling_output.sv --top dangling_top -o "$W/fo" --conn-fail-on none
summary "$W/fo/svlens_summary.json" 'd["conn_exit_code"] == 0 and d["conn_status"] == "ok"'

# --- all-06: unusable input files stop the run before anything is written
F13=(tests/cdc/basic/13_three_domain_chain.sv --top three_domain_chain)
printf 'not json\n' >"$W/badbase.json"
run in_sdc 255 all "${F13[@]}" -o "$W/in" --cdc-sdc /nonexistent/c.sdc
all_error in_sdc "--cdc-sdc '/nonexistent/c.sdc'"
run in_base 255 all "${F13[@]}" -o "$W/in" --metrics-baseline /nonexistent/b.json --metrics-fail-on-regression
all_error in_base "--metrics-baseline '/nonexistent/b.json'"
run in_badbase 255 all "${F13[@]}" -o "$W/in" --metrics-baseline "$W/badbase.json" --metrics-fail-on-regression
all_error in_badbase "--metrics-baseline '$W/badbase.json'"
run in_nobase 255 all "${F13[@]}" -o "$W/in" --metrics-fail-on-regression
all_error in_nobase "--metrics-fail-on-regression requires --metrics-baseline"
# conn input files are named by the option typed, in the form cdc and
# metrics use: "<option> '<path>': cannot open file".
run in_diff 255 all "${F13[@]}" -o "$W/in" --conn-diff /nonexistent/d.json
all_error in_diff "--conn-diff '/nonexistent/d.json': cannot open file"
run in_expect 255 all "${F13[@]}" -o "$W/in" --conn-expect /nonexistent/e.yaml
all_error in_expect "--conn-expect '/nonexistent/e.yaml': cannot open file"
run in_cwaiver 255 all "${F13[@]}" -o "$W/in" --conn-waiver /nonexistent/w.yaml
all_error in_cwaiver "--conn-waiver '/nonexistent/w.yaml': cannot open file"
run in_conv 255 all "${F13[@]}" -o "$W/in" --conn-convention /nonexistent/c.yaml
all_error in_conv "--conn-convention '/nonexistent/c.yaml': cannot open file"
run in_rules 255 all "${F13[@]}" -o "$W/in" --conn-user-rules /nonexistent/r.yaml
all_error in_rules "--conn-user-rules '/nonexistent/r.yaml': cannot open file"
run in_sdc_all 255 all "${F13[@]}" -o "$W/in" --cdc-sdc /nonexistent/c.sdc
all_error in_sdc_all "--cdc-sdc '/nonexistent/c.sdc': cannot open file"
run in_dwaiver 255 all "${F13[@]}" -o "$W/in" --cdc-waiver /nonexistent/w.yaml
all_error in_dwaiver "--cdc-waiver '/nonexistent/w.yaml'"
run in_clock 255 all "${F13[@]}" -o "$W/in" --cdc-clock-yaml /nonexistent/c.yaml
all_error in_clock "--cdc-clock-yaml '/nonexistent/c.yaml'"
# A conn waiver file given to cdc says where it belongs; nothing is written.
run in_waiver_kind 255 all "${MS[@]}" -o "$W/in" --cdc-waiver tests/test_waivers.yaml
all_error in_waiver_kind "pass it as --conn-waiver"
absent "$W/in"
# A pipe is read once (the conn --diff baseline and the metrics baseline).
run base_for_pipe 1 all "${MS[@]}" -o "$W/pb" --conn-format json
set +e
"$BIN" all "${MS[@]}" -o "$W/pipe_run" --conn-format json \
    --conn-diff <(cat "$W/pb/conn/connect_report.json") \
    --metrics-baseline <(cat "$W/pb/metrics/metrics_report.json") >/dev/null 2>"$W/pipe_run.err"
rc=$?
set -e
[ "$rc" -eq 1 ] || { cat "$W/pipe_run.err" >&2; fail "pipe baselines: exit $rc, want 1"; }

# --- all-07: unprefixed analysis options name the prefixed form
run un_sdc 255 all "${MS[@]}" -o "$W/un" --sdc tests/cdc/basic/11_sdc_async_groups.sdc
all_error un_sdc "'--sdc' is a cdc option; in 'svlens all' write it as --cdc-sdc"
run un_topk 255 all "${MS[@]}" -o "$W/un" --topk 1
all_error un_topk "write it as --metrics-topk"
run un_strict 255 all "${MS[@]}" -o "$W/un" --strict
all_error un_strict "write it as --cdc-strict"
run un_format 255 all "${MS[@]}" -o "$W/un" --format md
all_error un_format "--conn-format, --cdc-format or --metrics-format"
run un_waiver 255 all "${MS[@]}" -o "$W/un" --waiver tests/test_waivers.yaml
all_error un_waiver "--conn-waiver or --cdc-waiver"
run un_expect 255 all "${MS[@]}" -o "$W/un" --expect tests/expected_conn.yaml
all_error un_expect "write it as --conn-expect"
absent "$W/un"

# --- all-09 / rs-14: reports{} lists only JSON this run wrote
run md_fmt 1 all "${MS[@]}" -o "$W/stale" --conn-format md --cdc-format md
summary "$W/stale/svlens_summary.json" \
    'd["reports"]["connect_report"] is None and d["reports"]["cdc_report"] is None and os.path.exists(d["reports"]["metrics_report"])'
summary "$W/stale/svlens_summary.json" 'd["cross_reference_status"] == "unavailable"'
summary "$W/explicit/svlens_summary.json" 'all(p is None or os.path.exists(p) for p in d["reports"].values())'

# --- all-10 / AM-R2: a compile failure is exit 255 and, like an option or
# input-file error, writes nothing: not in a new root, an empty one, or a
# reused one (an earlier run's summary stays as it was).
printf 'module bad(input a\nendmodule\n' >"$W/bad.sv"
run bad_new 255 all "$W/bad.sv" --top bad -o "$W/bad_new"
has bad_new err "svlens all: error: "
absent "$W/bad_new"
mkdir -p "$W/bad_empty"
run bad_empty 255 all "$W/bad.sv" --top bad -o "$W/bad_empty"
run in_empty 255 all "${MS[@]}" -o "$W/bad_empty" --cdc-sdc /nonexistent/c.sdc
[ -z "$(ls -A "$W/bad_empty")" ] || fail "failed runs wrote into an empty root: $(ls -A "$W/bad_empty")"
run bad_old 1 all "${MS[@]}" -o "$W/bad_old"
cp "$W/bad_old/svlens_summary.json" "$W/bad_old_summary.json"
run bad_reuse 255 all "$W/bad.sv" --top bad -o "$W/bad_old"
cmp -s "$W/bad_old_summary.json" "$W/bad_old/svlens_summary.json" || fail "a compile failure rewrote the summary"
run in_reuse 255 all "${MS[@]}" -o "$W/bad_old" --cdc-sdc /nonexistent/c.sdc
cmp -s "$W/bad_old_summary.json" "$W/bad_old/svlens_summary.json" || fail "an input-file error rewrote the summary"
run top_missing 255 all "${MS[@]}" -o "$W/bad_old" --top nosuch_top
has top_missing err "svlens all: error: "
lacks top_missing err "svlens conn"
cmp -s "$W/bad_old_summary.json" "$W/bad_old/svlens_summary.json" || fail "an elaboration failure rewrote the summary"

# --- AM-R1: --top does not follow a slang option that lacks its value
for opt in -I -f --timescale; do
    run "trail$opt" 255 all "${MS[@]}" -o "$W/trail" "$opt"
    all_error "trail$opt" "svlens all: error: $opt requires a value"
    lacks "trail$opt" err "'--top'"
done
absent "$W/trail"

# --- AM-R3: what the analyses print reads in 'svlens all' terms too
mkdir -p "$W/wf/conn/connect_report.json"
run write_fail 255 all "${MS[@]}" -o "$W/wf" --conn-format json
has write_fail err "svlens all: error: cannot write report '$W/wf/conn/connect_report.json'"
lacks write_fail err "svlens conn:"
summary "$W/wf/svlens_summary.json" \
    'd["conn_status"] == "error" and d["error"].startswith("conn: cannot write report") and d["cdc_status"] == "issues"'
run trace_none 1 all "${MS[@]}" -o "$W/tw" --conn-trace 'zz_*'
has trace_none err "svlens all: warning: --conn-trace pattern 'zz_*' matched no ports"
lacks trace_none err "svlens conn:"
# 'svlens all -q --conn-trace' is 'svlens conn -q --trace': -q prints conn's
# one summary line only, so neither the trace nor its no-match warning shows.
i=0
for pattern in 'zz_*' '*'; do
    i=$((i + 1))
    run "conn_q_trace$i" 0 conn "${MS[@]}" -o "$W/cq$i" -q --trace "$pattern"
    run "all_q_trace$i" 1 all "${MS[@]}" -o "$W/aq$i" -q --conn-trace "$pattern"
    [ "$(wc -l <"$W/conn_q_trace$i.out")" -eq 1 ] || fail "conn -q --trace '$pattern': not one stdout line"
    grep -Fxq -f "$W/conn_q_trace$i.out" "$W/all_q_trace$i.out" ||
        fail "all -q --conn-trace '$pattern': conn's summary line differs from 'svlens conn -q --trace'"
    for name in "conn_q_trace$i" "all_q_trace$i"; do
        lacks "$name" out "Trace"
        [ ! -s "$W/$name.err" ] || { cat "$W/$name.err" >&2; fail "$name: stderr is not empty"; }
    done
done

# --- all-11 / root-16 / inp-12: all-mode wording for a missing or repeated --top
run no_top 255 all "$MS_SV" -o "$W/nt"
all_error no_top "--top <module> is required (see 'svlens help all')"
run two_tops 255 all "${MS[@]}" --top cpu -o "$W/nt"
all_error two_tops "--top given more than once"
absent "$W/nt"

# --- AM-R4: a repeated option is "<option> given more than once", named as typed
run two_outputs 255 all "${MS[@]}" -o "$W/nt" --output "$W/nt2"
all_error two_outputs "--output given more than once"
run two_formats 255 all "${MS[@]}" -o "$W/nt" --cdc-format=json --cdc-format json
all_error two_formats "--cdc-format given more than once"
absent "$W/nt"
absent "$W/nt2"

# --- output directory errors read the same in every mode, and stop the run
# before anything is written (cdc checks its directory with the options too).
touch "$W/plain"
run out_file 255 all "${MS[@]}" -o "$W/plain"
all_error out_file "cannot create output directory (-o) '$W/plain': Not a directory"
run out_under_file 255 all "${MS[@]}" -o "$W/plain/sub"
all_error out_under_file "cannot create output directory (-o) '$W/plain/sub': Not a directory"
# CC-R3: a file named with a trailing slash is the same error, not "File exists".
run out_file_slash 255 all "${MS[@]}" -o "$W/plain/"
all_error out_file_slash "cannot create output directory (-o) '$W/plain/': Not a directory"
# CC-R1: a file at <root>/<analysis> stops the run before any analysis writes,
# for metrics (checked last) as for conn and cdc.
for sub in conn cdc metrics; do
    mkdir -p "$W/${sub}file" && touch "$W/${sub}file/$sub"
    run "out_${sub}_file" 255 all "${MS[@]}" -o "$W/${sub}file"
    all_error "out_${sub}_file" "cannot create output directory (-o) '$W/${sub}file/$sub': Not a directory"
    for other in conn cdc metrics svlens_summary.json; do
        [ "$other" = "$sub" ] || absent "$W/${sub}file/$other"
    done
done
for mode in conn cdc; do
    run "out_$mode" 255 "$mode" "${MS[@]}" -o "$W/plain"
    has "out_$mode" err "svlens $mode: error: cannot create output directory (-o) '$W/plain': Not a directory"
done

# --- a help request wins over a missing --top or a bad option in every mode
for opt in --conn-help --cdc-help --metrics-help --help -h; do
    run "help$opt" 0 all "$MS_SV" "$opt"
    has "help$opt" out "svlens all v"
    run "help_bad$opt" 0 all "$MS_SV" --conn-bogus --top a --top b "$opt"
    has "help_bad$opt" out "svlens all v"
done
# CC-R5: then --version, before any error, as in conn, cdc and metrics.
VERSION="$("$BIN" --version)"
VERSION="${VERSION#svlens }"
for args in "--version --top" "--top --version" "--version --conn-format" "--metrics-version --top a --top b" \
    "--cdc-version --conn-bogus"; do
    name="version_bad_${args// /_}"
    # shellcheck disable=SC2086 # split the option list on purpose
    run "$name" 0 all "$MS_SV" $args
    [ "$(cat "$W/$name.out")" = "svlens all $VERSION" ] || fail "$name: stdout is not the version: $(cat "$W/$name.out")"
    [ ! -s "$W/$name.err" ] || fail "$name: stderr is not empty: $(cat "$W/$name.err")"
done
for mode in conn cdc metrics; do
    run "version_$mode" 0 "$mode" --version --top
    [ "$(cat "$W/version_$mode.out")" = "svlens $mode $VERSION" ] || fail "version_$mode: $(cat "$W/version_$mode.out")"
done

run help_conn_bad 0 conn --bogus --top --help
has help_conn_bad out "svlens conn v"
run help_cdc_top 0 cdc --top --help
has help_cdc_top out "svlens cdc v"

# --- inp-10 / all-13: source_files are the files slang loaded, not option values
mkdir -p "$W/fl/inc"
printf '+incdir+inc\n+define+SYNTHESIS\n+libext+.sv\n%s\n' "$REPO/$MS_SV" >"$W/fl/files.f"
run src_files 1 all -f "$W/fl/files.f" --top missing_sync -o "$W/src" --timescale 1ns/1ps --std 1800-2017 \
    -DFOO=1 +define+BAR -I "$W/fl/inc"
summary "$W/src/svlens_summary.json" \
    'd["source_file_count"] == 1 and d["source_files"][0].endswith("02_missing_sync.sv")'
summary "$W/src/svlens_summary.json" 'd["used_filelist"] is True and d["filelists"] == [sys.argv[1].replace("src/svlens_summary.json", "fl/files.f")]'
# AM-R5: a source keeps the spelling it was given (here relative to the repo
# root on the command line, absolute in the filelist), not slang's path.
summary "$W/cells/svlens_summary.json" 'd["source_files"] == ["tests/cdc/basic/02_missing_sync.sv"]'
summary "$W/src/svlens_summary.json" "d['source_files'] == ['$REPO/$MS_SV']"

# --- int-05: an issue without source/dest does not hide the cross-references
run dangling 1 all tests/sv/dangling_output.sv --top dangling_top -o "$W/xr" --conn-format json --cdc-format json
summary "$W/xr/svlens_summary.json" 'd["cross_reference_status"] == "no_exact_match"'

# --- metrics regression status and exit code
printf 'module rg(input logic a, b, output logic y);\n  assign y = a & b;\nendmodule\n' >"$W/v1.sv"
printf 'module rg(input logic a, b, output logic y);\n  assign y = (a & b) ^ (a | b);\nendmodule\n' >"$W/v2.sv"
run reg_base 0 all "$W/v1.sv" --top rg -o "$W/rb"
run regress 2 all "$W/v2.sv" --top rg -o "$W/rn" \
    --metrics-baseline "$W/rb/metrics/metrics_report.json" --metrics-fail-on-regression
summary "$W/rn/svlens_summary.json" 'd["metrics_status"] == "regression" and d["metrics_exit_code"] == 2'

# --- gap-01: closing stdout early does not kill the run or lose the reports
python3 - "$W/big.sv" <<'PY'
import sys
n = 600
with open(sys.argv[1], "w") as f:
    f.write("module prod(output logic [3:0] q);\n  assign q = 4'h1;\nendmodule\n")
    f.write("module cons(input logic [7:0] d, output logic o);\n  assign o = ^d;\nendmodule\n")
    f.write(f"module big_top(output logic [{n - 1}:0] z);\n")
    for i in range(n):
        f.write(f"  logic [3:0] w{i};\n  prod p{i}(.q(w{i}));\n  cons c{i}(.d(w{i}), .o(z[{i}]));\n")
    f.write("endmodule\n")
PY
set +e
"$BIN" conn "$W/big.sv" --top big_top -o "$W/pipe_conn" 2>/dev/null | head -1 >/dev/null
rc_conn=${PIPESTATUS[0]}
"$BIN" all "$W/big.sv" --top big_top -o "$W/pipe_all" 2>/dev/null | head -1 >/dev/null
rc_all=${PIPESTATUS[0]}
set -e
[ "$rc_conn" -eq 254 ] || fail "conn | head: exit $rc_conn, want 254"
[ "$rc_all" -eq 254 ] || fail "all | head: exit $rc_all, want 254"
[ -f "$W/pipe_conn/connect_report.json" ] || fail "conn | head: no report"
[ -f "$W/pipe_all/svlens_summary.json" ] || fail "all | head: no summary"
[ -f "$W/pipe_all/metrics/metrics_report.json" ] || fail "all | head: no metrics report"

# --- gap-09: --opt=value for svlens options in every mode
run eq_conn 0 conn tests/sv/clean_design.sv --top=clean_top --format=json --output="$W/eqc"
[ -f "$W/eqc/connect_report.json" ] || fail "conn --output= ignored"
run eq_cdc 1 cdc "${MS_SV}" --top=missing_sync --format=json --output="$W/eqd"
[ -f "$W/eqd/cdc_report.json" ] || fail "cdc --output= ignored"
run eq_metrics 0 metrics tests/sv/metrics/simple_cone.sv --top=simple_cone --format=md --output="$W/eqm"
[ -f "$W/eqm/metrics_report.md" ] || fail "metrics --format= ignored"
run eq_all 1 all "${MS_SV}" --top=missing_sync --output="$W/eqa"
summary "$W/eqa/svlens_summary.json" 'd["top"] == "missing_sync" and d["explicit_output"] is True'

# --- top-level errors: an exception is an 'error:' line and exit 255, not an abort
mkdir -p "$W/gone"
set +e
(cd "$W/gone" && rmdir "$W/gone" && "$BIN" conn "$REPO/$MS_SV" --top missing_sync -o "$W/gone_out" \
    >/dev/null 2>"$W/gone.err")
rc=$?
set -e
[ "$rc" -eq 255 ] || { cat "$W/gone.err" >&2; fail "deleted cwd: exit $rc, want 255"; }
grep -q "^svlens conn: error: " "$W/gone.err" || { cat "$W/gone.err" >&2; fail "deleted cwd: message"; }
# It says what is wrong (it used to be slang's "filesystem error: cannot
# get current path"), in every mode, and help still works there.
for mode in conn cdc metrics all; do
    mkdir -p "$W/gone_$mode"
    set +e
    (cd "$W/gone_$mode" && rmdir "$W/gone_$mode" &&
        "$BIN" "$mode" "$REPO/$MS_SV" --top missing_sync -o "$W/gone_out_$mode" >/dev/null 2>"$W/gone_$mode.err")
    rc=$?
    set -e
    [ "$rc" -eq 255 ] || { cat "$W/gone_$mode.err" >&2; fail "deleted cwd ($mode): exit $rc, want 255"; }
    grep -qx "svlens $mode: error: current directory is not accessible: No such file or directory" \
        "$W/gone_$mode.err" || { cat "$W/gone_$mode.err" >&2; fail "deleted cwd ($mode): message"; }
    absent "$W/gone_out_$mode"
done
mkdir -p "$W/gone_help"
(cd "$W/gone_help" && rmdir "$W/gone_help" && "$BIN" conn --help >/dev/null) || fail "deleted cwd: --help failed"

echo "all mode CLI contract: OK"
