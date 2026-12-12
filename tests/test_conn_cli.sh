#!/usr/bin/env bash
# svlens conn command-line contract: usage/input/write errors exit 255 with
# "svlens conn: error: ..." before any report is written, finding counts
# follow --fail-on / --fail-on-diff, and --diff / waivers land in the JSON.
set -euo pipefail

SVLENS="$1"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT

SV=tests/sv/mixed_issues.sv # mixed_top: 2 ERROR + 1 WARN, 3 connections
TOP=mixed_top

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

# run <args...>: run `svlens conn`, keep stdout/stderr, set RC.
run() {
    set +e
    "$SVLENS" conn "$@" >"$T/out" 2>"$T/err"
    RC=$?
    set -e
}

# expect_error <label> <stderr text after "svlens conn: error: "> <args...>
# The run must stop before analysis: exit 255 and nothing written to -o.
expect_error() {
    local label="$1" needle="$2"
    shift 2
    rm -rf "$T/never"
    run "$@" -o "$T/never"
    [ "$RC" -eq 255 ] || fail "$label: exit $RC, want 255 (stderr: $(cat "$T/err"))"
    grep -qF "svlens conn: error: $needle" "$T/err" || fail "$label: stderr lacks '$needle': $(cat "$T/err")"
    [ ! -e "$T/never" ] || fail "$label: output directory was created"
    if grep -q "Reports written" "$T/out"; then fail "$label: claimed reports were written"; fi
}

json() { # json <file> <python expression over r>
    python3 - "$1" "$2" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
value = eval(sys.argv[2], {"r": r})
if value is not True:
    sys.exit(f"assertion failed: {sys.argv[2]} -> {value!r}")
PY
}

# --- usage errors (conn-01) -------------------------------------------------
expect_error "missing --format value" "--format requires a value" "$SV" --top $TOP --format
expect_error "option taken as value" "--waiver requires a value" "$SV" --top $TOP --waiver --format json
expect_error "non-integer depth" "--depth requires an integer >= -1, got 'abc'" "$SV" --top $TOP --depth abc
# AM-R4: one wording in every mode, with no stale hint about 'svlens all'.
expect_error "duplicate format" "--format given more than once" "$SV" --top $TOP --format json --format md
if grep -qF "svlens all" "$T/err"; then fail "duplicate format: hint about svlens all: $(cat "$T/err")"; fi
expect_error "duplicate -o" "--output given more than once" "$SV" --top $TOP -o a --output b
# An empty value (an unset "$VAR") is an error, not "option off"; the
# wording is the one every mode uses.
for opt in --expect --waiver --diff --user-rules --convention --depth --trace --format --fail-on; do
    expect_error "empty $opt" "$opt requires a non-empty value" "$SV" --top $TOP "$opt" ""
done
expect_error "empty --top" "--top requires a non-empty value" "$SV" --top ""
expect_error "empty -o" "-o requires a non-empty value" "$SV" --top $TOP -o ""
expect_error "duplicate waiver" "--waiver given more than once" "$SV" --top $TOP --waiver a.yaml --waiver b.yaml
expect_error "invalid format" "invalid --format 'xml'" "$SV" --top $TOP --format xml
expect_error "invalid fail-on" "invalid --fail-on 'bogus'" "$SV" --top $TOP --fail-on bogus
expect_error "fail-on-diff without diff" "--fail-on-diff requires --diff" "$SV" --top $TOP --fail-on-diff
expect_error "missing top" "--top <module> is required" "$SV"
rm -rf "$T/never"
run "$SV" --top $TOP --format json --format md -o
[ "$RC" -eq 255 ] || fail "trailing -o: exit $RC"
grep -qF "svlens conn: error: --format given more than once" "$T/err" || fail "trailing -o: first error not reported"

run "$SV" --depth abc --help
[ "$RC" -eq 0 ] || fail "--help with a bad option: exit $RC, want 0"
# --help wins over every other problem, wherever it is.
for args in "--help --bogus" "--bogus --help" "--top --help" "--format --help" "--top a --top b --help"; do
    run $args
    [ "$RC" -eq 0 ] || fail "'$args': exit $RC, want 0 ($(cat "$T/err"))"
    grep -qF "svlens conn v" "$T/out" || fail "'$args': no help printed"
done

# --- input files are validated before analysis (conn-09, conn-03) -----------
printf 'waivers:\n  - patern: "*"\n' >"$T/typo_waiver.yaml"
printf 'waivers: [\n' >"$T/broken_waiver.yaml"
printf 'expectd:\n  - from: "*.a"\n    to: "*.b"\n' >"$T/typo_expect.yaml"
printf 'inptu_prefix: in_\n' >"$T/typo_convention.yaml"
printf 'max_line_length: wide\n' >"$T/badtype_convention.yaml"
printf 'checkers:\n  - id: U1\n    description: d\n    target: port\n    pattern: ".*"\n    severty: error\n' \
    >"$T/typo_rules.yaml"
printf '{"connections": [\n' >"$T/not_json.json"
printf '{"version": "1.0", "crossings": []}\n' >"$T/not_report.json"
printf '{"connections": [{"source": "t.a.o[7:0]", "dest": "t.b.i[7:0]", "source_bits": {"high": 3}}]}\n' \
    >"$T/bad_bits.json"

expect_error "missing waiver" "--waiver '$T/nope.yaml': cannot open file" "$SV" --top $TOP --waiver "$T/nope.yaml"
expect_error "waiver typo" "--waiver '$T/typo_waiver.yaml': waiver #1 has unknown key 'patern'" \
    "$SV" --top $TOP --waiver "$T/typo_waiver.yaml"
expect_error "waiver parse error" "--waiver '$T/broken_waiver.yaml': YAML parse error" \
    "$SV" --top $TOP --waiver "$T/broken_waiver.yaml"
expect_error "missing expect" "--expect '$T/nope.yaml': cannot open file" "$SV" --top $TOP --expect "$T/nope.yaml"
printf 'expected:\nforbidden:\n' >"$T/norules_expect.yaml"
expect_error "expect without rules" \
    "--expect '$T/norules_expect.yaml': defines no rules: both 'expected:' and 'forbidden:' are empty" \
    "$SV" --top $TOP --expect "$T/norules_expect.yaml"
printf 'waivers:\n  - id: W1\n    crossing: "clk_a -> clk_b"\n    reason: synchronised\n' >"$T/cdc_waiver.yaml"
expect_error "CDC waiver given to conn" "--waiver '$T/cdc_waiver.yaml': waiver #1 has unknown key 'crossing'" \
    "$SV" --top $TOP --waiver "$T/cdc_waiver.yaml"
grep -qF -- "--cdc-waiver" "$T/err" || fail "CDC waiver given to conn: no --cdc-waiver hint: $(cat "$T/err")"
printf 'waivers:\n  - pattern: "*.o_debug"\n    type: DANGLING_OUTPUT\n    reason:\n' >"$T/nullreason_waiver.yaml"
run "$SV" --top $TOP --format json -o "$T/nullreason" --waiver "$T/nullreason_waiver.yaml"
[ "$RC" -eq 2 ] || fail "null waiver reason: exit $RC, want 2 ($(cat "$T/err"))"
expect_error "expect typo" "--expect '$T/typo_expect.yaml': unknown top-level key 'expectd'" \
    "$SV" --top $TOP --expect "$T/typo_expect.yaml"
expect_error "missing convention" "--convention '$T/nope.yaml': cannot open file" \
    "$SV" --top $TOP --convention "$T/nope.yaml"
expect_error "convention typo" "--convention '$T/typo_convention.yaml': unknown key 'inptu_prefix'" \
    "$SV" --top $TOP --convention "$T/typo_convention.yaml"
expect_error "convention wrong type" \
    "--convention '$T/badtype_convention.yaml': key 'max_line_length' must be an integer, got 'wide'" \
    "$SV" --top $TOP --convention "$T/badtype_convention.yaml"
printf 'clock_pattern: "(("\n' >"$T/badregex_convention.yaml"
expect_error "convention invalid regex" \
    "--convention '$T/badregex_convention.yaml': key 'clock_pattern' has an invalid regex '(('" \
    "$SV" --top $TOP --convention "$T/badregex_convention.yaml" --fail-on warn
# Nested repetition without an alternation used to load (and could stall the
# run), and so did a quantifier on a quantified atom ('++', read as (a+)+),
# an optional part or an empty alternative in a repeated group, and a
# repeating body repeated an exact number of times; the lowRISC style's own
# patterns still load.
for pattern in '(a+)+$' '(a*)*$' '^clk_[a-z0-9]++_i$' 'a*+$' '(a?)+$' '(aa?)+$' '(a|)+$' '(.*a){12}$'; do
    printf "reset_pattern: '%s'\n" "$pattern" >"$T/nested_convention.yaml"
    expect_error "convention nested repetition $pattern" \
        "--convention '$T/nested_convention.yaml': key 'reset_pattern' regex is rejected: longer than 256 characters or a nested-quantifier (ReDoS) pattern such as (a+)+, (a*)* or (a|b+)+" \
        "$SV" --top $TOP --convention "$T/nested_convention.yaml" --fail-on warn
done
run "$SV" --top $TOP --format json -o "$T/lowrisc" --convention examples/styles/lowrisc.yaml
[ "$RC" -ne 255 ] || fail "lowrisc.yaml convention: exit 255 ($(cat "$T/err"))"
expect_error "missing user rules" "--user-rules '$T/nope.yaml': cannot open file" \
    "$SV" --top $TOP --user-rules "$T/nope.yaml"
expect_error "user rules typo" "--user-rules '$T/typo_rules.yaml': checker #1: unknown key 'severty'" \
    "$SV" --top $TOP --user-rules "$T/typo_rules.yaml"
expect_error "missing baseline" "--diff '$T/nope.json': cannot open file" "$SV" --top $TOP --diff "$T/nope.json"
expect_error "baseline not JSON" "--diff '$T/not_json.json': not valid JSON" \
    "$SV" --top $TOP --diff "$T/not_json.json"
expect_error "baseline not a connect report" \
    "--diff '$T/not_report.json': not a connect_report.json (no 'connections' array)" \
    "$SV" --top $TOP --diff "$T/not_report.json"
expect_error "baseline bits without low" "--diff '$T/bad_bits.json': a malformed 'source_bits' in connections" \
    "$SV" --top $TOP --diff "$T/bad_bits.json"

run tests/sv/no_such_file.sv --top $TOP --format json -o "$T/never"
[ "$RC" -eq 255 ] || fail "missing source file: exit $RC, want 255"
run "$SV" --top no_such_top --format json -o "$T/never"
[ "$RC" -eq 255 ] || fail "unknown top: exit $RC, want 255"
grep -q "svlens conn: error:" "$T/err" || fail "unknown top: no svlens conn error line"

# --- report write failures (conn-02, conn-08) -------------------------------
touch "$T/a_file"
run "$SV" --top $TOP --format json -o "$T/a_file"
[ "$RC" -eq 255 ] || fail "-o names a file: exit $RC, want 255"
grep -qF "svlens conn: error: cannot create output directory (-o) '$T/a_file': Not a directory" "$T/err" ||
    fail "-o names a file: $(cat "$T/err")"
[ ! -s "$T/a_file" ] || fail "-o names a file: the file was overwritten"
# CC-R3: a parent that is a file, or a file named with a trailing slash, is
# caught with the options too: one reason ("Not a directory", never "File
# exists"), one error line, and no analysis output.
for out in "$T/a_file/sub" "$T/a_file/"; do
    run "$SV" --top $TOP --format all -o "$out"
    [ "$RC" -eq 255 ] || fail "-o '$out': exit $RC, want 255"
    [ "$(wc -l <"$T/err")" -eq 1 ] || fail "-o '$out': want exactly one error line: $(cat "$T/err")"
    grep -qxF "svlens conn: error: cannot create output directory (-o) '$out': Not a directory" "$T/err" ||
        fail "-o '$out': $(cat "$T/err")"
    [ ! -s "$T/out" ] || fail "-o '$out': the analysis ran before the error: $(head -5 "$T/out")"
done
[ ! -s "$T/a_file" ] || fail "-o under a file: the file was overwritten"

# --- exit codes and --fail-on (conn-07, rs-11) -----------------------------
run "$SV" --top $TOP --format json -o "$T/base"
[ "$RC" -eq 3 ] || fail "default exit $RC, want 3"
grep -qF "Reports written to: $T/base" "$T/out" || fail "missing 'Reports written' line"
cp "$T/base/connect_report.json" "$T/baseline.json"
for case in "error 2" "warn 3" "info 3" "none 0"; do
    set -- $case
    run "$SV" --top $TOP --format json -o "$T/failon" --fail-on "$1"
    [ "$RC" -eq "$2" ] || fail "--fail-on $1: exit $RC, want $2"
done

# --- quiet mode (gap-08) -----------------------------------------------------
run "$SV" --top $TOP --format all -o "$T/quiet" -q
[ "$RC" -eq 3 ] || fail "-q exit $RC, want 3"
[ "$(wc -l <"$T/out")" -eq 1 ] || fail "-q printed more than one line: $(cat "$T/out")"
grep -qx "svlens conn: $TOP: Connections: 3  Errors: 2  Warnings: 1  Info: 0  Waived: 0" "$T/out" ||
    fail "-q summary line: $(cat "$T/out")"
for f in connect_report.json connect_report.md connection_matrix.csv connectivity.dot connect_report.html; do
    [ -s "$T/quiet/$f" ] || fail "-q did not write $f"
done

# --- waived issues keep provenance in JSON (rs-21, conn-13) -----------------
printf 'waivers:\n  - id: W1\n    pattern: "*.o_debug"\n    type: DANGLING_OUTPUT\n    reason: debug only\n' \
    >"$T/waiver.yaml"
run "$SV" --top $TOP --format json -o "$T/waived" --waiver "$T/waiver.yaml"
[ "$RC" -eq 2 ] || fail "waived run: exit $RC, want 2"
json "$T/waived/connect_report.json" 'r["summary"]["waived"] == 1 and len(r["issues"]) == 2'
json "$T/waived/connect_report.json" '[w["type"] for w in r["waived_issues"]] == ["DANGLING_OUTPUT"]'
json "$T/waived/connect_report.json" \
    'r["waived_issues"][0]["waived"] is True and r["waived_issues"][0]["waiver"]["kind"] == "yaml"'
json "$T/waived/connect_report.json" \
    'r["waived_issues"][0]["waiver"]["reason"] == "debug only" and r["waived_issues"][0]["waiver"]["id"] == "W1"'
json "$T/waived/connect_report.json" 'r["unused_waivers"] == []'
if grep -q "matched no issue" "$T/err"; then fail "a used waiver was reported unused"; fi

# --- unused waivers are warned about and listed, as in cdc (N6) -------------
# #2 shadows W1 (both match o_debug): it is used too. #3 matches nothing.
printf 'waivers:\n  - id: W1\n    pattern: "*.o_debug"\n    type: DANGLING_OUTPUT\n    reason: r\n' >"$T/unused.yaml"
printf '  - pattern: "*.u_prod.*"\n    type: "*"\n    reason: r\n' >>"$T/unused.yaml"
printf '  - pattern: "%s.u_nothing.*"\n    type: "*"\n    reason: r\n' "$TOP" >>"$T/unused.yaml"
run "$SV" --top $TOP --format all -o "$T/unused" --waiver "$T/unused.yaml"
[ "$RC" -eq 1 ] || fail "unused waiver changed the exit code: $RC, want 1"
[ "$(grep -c "matched no issue" "$T/err")" -eq 1 ] || fail "unused waiver warnings: $(cat "$T/err")"
grep -qF "svlens conn: warning: --waiver '$T/unused.yaml': waiver #3 matched no issue; remove it or update its pattern/source/type" \
    "$T/err" || fail "no unused-waiver warning: $(cat "$T/err")"
json "$T/unused/connect_report.json" \
    "[(w['index'], w['match']) for w in r['unused_waivers']] == [(3, '$TOP.u_nothing.*')]"
grep -qF "## Unused Waivers" "$T/unused/connect_report.md" || fail "markdown lacks Unused Waivers"

# --- a net narrower than both ports is a truncation, not an alias (A NEW-1) --
NARROW=tests/sv/width_narrow_net.sv
run "$NARROW" --top narrow_net_top --format all -o "$T/narrow"
[ "$RC" -eq 1 ] || fail "narrow net: exit $RC, want 1 (one ERROR truncation)"
json "$T/narrow/connect_report.json" '[(c["source_bits"], c["dest_bits"], c["narrowing"]) for c in r["connections"]] == [
    ({"low": 0, "high": 3}, {"low": 0, "high": 3}, {"net": "narrow_net_top.n", "width": 4, "cast": False})]'
json "$T/narrow/connect_report.json" '[(i["severity"], i["detail"]) for i in r["issues"]] == [
    ("ERROR", "Truncation: 8 bits → 4 bits through net '"'"'narrow_net_top.n'"'"', bits [7:4] lost")]'
json "$T/narrow/connect_report.json" '[k["level"] for k in r["analysis"]["risks"]] == ["HIGH"]'
grep -qF "| ERROR | WIDTH_MISMATCH | narrow_net_top.u_s.o_data | Truncation: 8 bits → 4 bits through net 'narrow_net_top.n', bits [7:4] lost |" \
    "$T/narrow/connect_report.md" || fail "narrow net: markdown row: $(grep WIDTH "$T/narrow/connect_report.md")"
run "$NARROW" --top narrow_net_equal_top --format json -o "$T/narrow_equal"
[ "$RC" -eq 0 ] || fail "net as wide as both ports: exit $RC, want 0"
json "$T/narrow_equal/connect_report.json" '[("narrowing" in c, c["kind"]) for c in r["connections"]] == [(False, "direct")]'

# Removing only a local tie-off leaves the port edges identical.
LANES=tests/sv/bit_port_coverage.sv
run "$LANES" --top high_tied --format json -o "$T/tied"
[ "$RC" -eq 0 ] || fail "fully driven input: exit $RC"
sed '/assign n\[7:4\] = /d' "$LANES" > "$T/floating.sv"
run "$T/floating.sv" --top high_tied --format json -o "$T/floating" \
    --diff "$T/tied/connect_report.json" --fail-on none --fail-on-diff
[ "$RC" -eq 1 ] || fail "missing tie-off: --fail-on-diff exit $RC, want 1"
json "$T/floating/connect_report.json" '[(i["type"], i["port"]) for i in r["diff"]["issues_added"]] == [
    ("UNDRIVEN_INPUT", "high_tied.u_k.i_data")]'
# Removing more of the tie-off leaves even the issue type and port unchanged.
sed 's/assign n\[7:4\] = /assign n[7:6] = /' "$LANES" > "$T/partial.sv"
run "$T/partial.sv" --top high_tied --format json -o "$T/partial" \
    --diff "$T/floating/connect_report.json" --fail-on none --fail-on-diff
[ "$RC" -eq 0 ] || fail "smaller undriven range: exit $RC, want 0"
run "$T/floating.sv" --top high_tied --format json -o "$T/grown" \
    --diff "$T/partial/connect_report.json" --fail-on none --fail-on-diff
[ "$RC" -eq 1 ] || fail "larger undriven range: exit $RC, want 1"
json "$T/grown/connect_report.json" 'r["diff"]["issues_added"][0]["undriven_bits"] == [{"low": 4, "high": 7}]'
json "$T/grown/connect_report.json" 'r["diff"]["issues_resolved"][0]["undriven_bits"] == [{"low": 4, "high": 5}]'
sed 's/assign n\[7:4\] = /assign n[5:4] = /' "$LANES" > "$T/moved.sv"
run "$T/moved.sv" --top high_tied --format json -o "$T/moved" \
    --diff "$T/partial/connect_report.json" --fail-on none --fail-on-diff
[ "$RC" -eq 1 ] || fail "moved undriven range: exit $RC, want 1"
json "$T/moved/connect_report.json" 'r["issues"][0]["undriven_bits"] == [{"low": 6, "high": 7}]'
run "$T/floating.sv" --top high_tied --no-check-undriven --format json -o "$T/skip"
[ "$RC" -eq 0 ] || fail "--no-check-undriven: exit $RC"

# A whole packed-struct copy can feed a selected field across a module port.
STRUCT=tests/sv/struct_wire_copy.sv
run "$STRUCT" --top selected_load --format json -o "$T/selected"
[ "$RC" -eq 0 ] || fail "packed field load: exit $RC"
json "$T/selected/connect_report.json" '[(c["kind"], c["source_bits"], c["dest_bits"])
    for c in r["connections"] if c["dest"] == "selected_load.reader.sink.data[3:0]"] == [
    ("direct", {"low": 4, "high": 7}, {"low": 0, "high": 3})]'
run "$STRUCT" --top missing_field --format json -o "$T/missing"
[ "$RC" -eq 1 ] || fail "missing packed field: exit $RC, want 1"
json "$T/missing/connect_report.json" '[(i["type"], i["port"], i["detail"].endswith("[7:4]"))
    for i in r["issues"]] == [("UNDRIVEN_INPUT", "missing_field.sink.data", True)]'

# --- diff compares issues, is written to JSON, and can gate (conn-03, rs-01, gap-02)
# Baseline edits: drop the DANGLING_OUTPUT issue (-> new issue), drop one
# connection (-> added), change one status (-> changed), add an issue that
# no longer exists (-> resolved).
python3 - "$T/baseline.json" "$T/edited.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
r["issues"] = [i for i in r["issues"] if i["type"] != "DANGLING_OUTPUT"]
r["issues"].append({"type": "WIDTH_MISMATCH", "severity": "ERROR", "port": "mixed_top.u_old.o_x", "detail": "gone"})
r["connections"].pop()
r["connections"][0]["status"] = "OK" if r["connections"][0]["status"] != "OK" else "WIDTH_MISMATCH"
json.dump(r, open(sys.argv[2], "w"))
PY
run "$SV" --top $TOP --format json -o "$T/diff" --diff "$T/edited.json" --fail-on none --fail-on-diff
[ "$RC" -eq 3 ] || fail "--fail-on-diff exit $RC, want 3 (1 added + 1 changed + 1 new issue)"
grep -qF "=== Connectivity Diff vs $T/edited.json ===" "$T/out" || fail "diff not printed"
grep -qF "+ NEW:      WARN DANGLING_OUTPUT mixed_top.u_prod.o_debug" "$T/out" || fail "new issue not printed"
json "$T/diff/connect_report.json" 'r["diff"]["baseline"].endswith("edited.json")'
json "$T/diff/connect_report.json" 'r["diff"]["counts"] == {"connections_added": 1, "connections_removed": 0,
    "connections_changed": 1, "issues_added": 1, "issues_resolved": 1}'
json "$T/diff/connect_report.json" '[i["type"] for i in r["diff"]["issues_added"]] == ["DANGLING_OUTPUT"]'
json "$T/diff/connect_report.json" '[i["port"] for i in r["diff"]["issues_resolved"]] == ["mixed_top.u_old.o_x"]'

run "$SV" --top $TOP --format json -o "$T/diff2" --diff "$T/edited.json" --fail-on none
[ "$RC" -eq 0 ] || fail "--diff without --fail-on-diff: exit $RC, want 0"

run "$SV" --top $TOP --format json -o "$T/same" --diff "$T/baseline.json" --fail-on-diff
[ "$RC" -eq 3 ] || fail "unchanged diff: exit $RC, want 3 (issues only)"
grep -qF "Diff: no connectivity or issue changes" "$T/out" || fail "empty diff not reported"

# A width change on the same connection, and the issue severity it changes,
# both count (B N1); an unchanged design still diffs empty, including
# one-bit ports, generate-indexed paths and partial (slice) rows.
mkdir -p "$T/w_old" "$T/w_new"
cat >"$T/w_old/w.sv" <<'SV'
module p(output logic [7:0] o_x); assign o_x = 8'h5; endmodule
module c(input logic [15:0] i_x, output logic o_z); assign o_z = ^i_x; endmodule
module wtop(output logic o_z);
  logic [7:0] x;
  p u_p(.o_x(x));
  c u_c(.i_x(x), .o_z(o_z));
endmodule
SV
sed 's/\[7:0\]/[31:0]/' "$T/w_old/w.sv" >"$T/w_new/w.sv"
run "$T/w_old/w.sv" --top wtop --format json -o "$T/w_base"
[ "$RC" -eq 1 ] || fail "width baseline: exit $RC, want 1 (one WARN zero-extension)"
run "$T/w_new/w.sv" --top wtop --format json -o "$T/w_cur" --diff "$T/w_base/connect_report.json" --fail-on none \
    --fail-on-diff
[ "$RC" -eq 2 ] || fail "width change: --fail-on-diff exit $RC, want 2 (1 changed + 1 new issue): $(cat "$T/out")"
grep -qF "~ CHANGED:  wtop.u_p.o_x -> wtop.u_c.i_x  status: WIDTH_MISMATCH -> WIDTH_MISMATCH  widths: [7:0] -> [15:0], now [31:0] -> [15:0]" \
    "$T/out" || fail "width change not printed: $(cat "$T/out")"
json "$T/w_cur/connect_report.json" '[(c["old_widths"], c["new_widths"]) for c in r["diff"]["connections_changed"]] == [
    ("[7:0] -> [15:0]", "[31:0] -> [15:0]")]'
json "$T/w_cur/connect_report.json" '([i["severity"] for i in r["diff"]["issues_added"]],
    [i["severity"] for i in r["diff"]["issues_resolved"]]) == (["ERROR"], ["WARN"])'
for case in "$T/w_old/w.sv wtop" "$SV $TOP" "tests/sv/width_conversion_flow.sv width_conversion_flow_top" \
    "tests/sv/interface_array_generate.sv interface_array_generate" "tests/sv/slice_overlap_ports.sv slice_overlap_top"; do
    read -r file top <<<"$case"
    run "$file" --top "$top" --format json -o "$T/self_base" -q
    run "$file" --top "$top" --format json -o "$T/self_cur" -q --diff "$T/self_base/connect_report.json" \
        --fail-on none --fail-on-diff
    [ "$RC" -eq 0 ] || fail "unchanged $top: --fail-on-diff exit $RC, want 0: $(cat "$T/out")"
    grep -qF "Diff: connections +0 -0 ~0, issues +0 -0" "$T/out" || fail "unchanged $top: $(cat "$T/out")"
done

# The baseline may live in -o: it is read before this run overwrites it.
mkdir -p "$T/inplace"
cp "$T/edited.json" "$T/inplace/connect_report.json"
run "$SV" --top $TOP --format json -o "$T/inplace" --diff "$T/inplace/connect_report.json" --fail-on none \
    --fail-on-diff
[ "$RC" -eq 3 ] || fail "in-place baseline: exit $RC, want 3"
json "$T/inplace/connect_report.json" 'r["diff"]["counts"]["issues_resolved"] == 1'

# Source-text findings are located by file:line. Inserting a line above them,
# or running from another directory, moves that locator but is no regression.
SVLENS_ABS="$(cd "$(dirname "$SVLENS")" && pwd)/$(basename "$SVLENS")"
LOWRISC="$PWD/examples/styles/lowrisc.yaml"
run_in() { # run_in <dir> <args...>: run `svlens conn` from <dir>
    local dir="$1"
    shift
    set +e
    (cd "$dir" && "$SVLENS_ABS" conn "$@") >"$T/out" 2>"$T/err"
    RC=$?
    set -e
}
mkdir -p "$T/src/sub"
cp tests/sv/lowrisc_style_violations.sv "$T/src/a.sv"
run_in "$T/src" a.sv --top width_lit_bad --convention "$LOWRISC" --format json -o base -q
[ "$RC" -gt 20 ] && [ "$RC" -lt 255 ] || fail "lowRISC baseline: exit $RC ($(cat "$T/err"))"
{ echo "// one inserted line"; cat "$T/src/a.sv"; } >"$T/src/shifted.sv"
mv "$T/src/shifted.sv" "$T/src/a.sv"
run_in "$T/src" a.sv --top width_lit_bad --convention "$LOWRISC" --format json -o next -q \
    --diff base/connect_report.json --fail-on none --fail-on-diff
[ "$RC" -eq 0 ] || fail "inserted line: --fail-on-diff exit $RC, want 0: $(cat "$T/out")"
grep -qF "Diff: connections +0 -0 ~0, issues +0 -0" "$T/out" || fail "inserted line: $(cat "$T/out")"
run_in "$T/src/sub" "$T/src/a.sv" --top width_lit_bad --convention "$LOWRISC" --format json -o ../other -q \
    --diff ../base/connect_report.json --fail-on none --fail-on-diff
[ "$RC" -eq 0 ] || fail "other working directory: --fail-on-diff exit $RC, want 0: $(cat "$T/out")"

# A source named with "../" is written like every report path (absolute when
# outside the run directory) in `port`, the detail, markdown and HTML, not as
# typed (L7). It still pairs with the baseline written from $T/src, and with
# a baseline that kept the "../" spelling (svlens before this fix).
run_in "$T/src/sub" ../a.sv --top width_lit_bad --convention "$LOWRISC" --format all -o ../dotdot -q \
    --diff ../base/connect_report.json --fail-on none --fail-on-diff
[ "$RC" -eq 0 ] || fail "../ source: --fail-on-diff exit $RC, want 0: $(cat "$T/out")"
json "$T/src/dotdot/connect_report.json" '[i for i in r["issues"] if ":" in i["port"] and not (
    i["port"] == i["file"] + ":" + str(i["line"]) and i["file"].startswith("/"))] == []'
json "$T/src/dotdot/connect_report.json" 'any(i["detail"].startswith(i["port"] + ": ") for i in r["issues"])'
if grep -qF "../a.sv" "$T/src/dotdot/connect_report.json" "$T/src/dotdot/connect_report.md" \
    "$T/src/dotdot/connect_report.html"; then
    fail "../ source: a report still names ../a.sv"
fi
python3 - "$T/src/dotdot/connect_report.json" "$T/src/sub/typed.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
for i in r["issues"]:
    if ":" in i["port"]:
        i["port"] = i["port"].replace(i["file"], "../a.sv")
        i["detail"] = i["detail"].replace(i["file"], "../a.sv")
        i["file"] = "../a.sv"
json.dump(r, open(sys.argv[2], "w"))
PY
run_in "$T/src/sub" ../a.sv --top width_lit_bad --convention "$LOWRISC" --format json -o ../dotdot2 -q \
    --diff typed.json --fail-on none --fail-on-diff
[ "$RC" -eq 0 ] || fail "baseline with ../ ports: --fail-on-diff exit $RC, want 0: $(cat "$T/out")"

# A report-format 1.0 baseline has no rule_id on built-in convention findings
# (port-anchored and source-text); an unchanged design still diffs empty (M3).
python3 - "$T/src/next/connect_report.json" "$T/src/old_format.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
r["version"] = "1.0"
conventions = [i for i in r["issues"] if i["type"] == "CONVENTION"]
assert any(":" in i["port"] for i in conventions) and any(":" not in i["port"] for i in conventions)
for i in conventions:
    i.pop("rule_id")
json.dump(r, open(sys.argv[2], "w"))
PY
run_in "$T/src" a.sv --top width_lit_bad --convention "$LOWRISC" --format json -o old_format_cur -q \
    --diff old_format.json --fail-on none --fail-on-diff
[ "$RC" -eq 0 ] || fail "1.0 baseline: --fail-on-diff exit $RC, want 0: $(cat "$T/out")"
grep -qF "Diff: connections +0 -0 ~0, issues +0 -0" "$T/out" || fail "1.0 baseline: $(cat "$T/out")"
# ... but a --user-rules finding on the same port is not that built-in finding.
printf 'module fptop(input logic Data_i, output logic o_q);\n  assign o_q = Data_i;\nendmodule\n' >"$T/fp.sv"
printf 'checkers:\n  - id: PORT-UP\n    description: no uppercase port names\n    target: port\n    forbidden: ".*[A-Z].*"\n    severity: info\n' \
    >"$T/port_up.yaml"
run "$T/fp.sv" --top fptop --check-convention --format json -o "$T/fp_base" -q
python3 - "$T/fp_base/connect_report.json" <<'PY2'
import json, sys
r = json.load(open(sys.argv[1]))
r["version"] = "1.0"
assert [i["rule_id"] for i in r["issues"]] == ["input_naming"], r["issues"]
for i in r["issues"]:
    i.pop("rule_id")
json.dump(r, open(sys.argv[1], "w"))
PY2
run "$T/fp.sv" --top fptop --user-rules "$T/port_up.yaml" --format json -o "$T/fp_cur" -q \
    --diff "$T/fp_base/connect_report.json" --fail-on none --fail-on-diff
[ "$RC" -eq 1 ] || fail "1.0 baseline vs user rule: --fail-on-diff exit $RC, want 1: $(cat "$T/out")"

# --- the convention file decides which style rules run (conn-06) -----------
cat >"$T/legacy.sv" <<'SV'
module leg (input logic i_clk, output logic o_q);
  always @(posedge i_clk) o_q <= 1'b0;
endmodule
module legtop (input logic i_clk, output logic o_q);
  enum logic {X, Y} anon;
  for (genvar g = 0; g < 1; g++) begin
  end
  leg u_leg (.*);
endmodule
SV
printf 'input_prefix: ""\noutput_prefix: ""\ninstance_prefix: ""\nreg_output_suffix: ""\n' >"$T/conv_off.yaml"
printf 'input_prefix: i_\noutput_prefix: o_\n' >"$T/conv_prefix.yaml"
for conv in "--convention $T/conv_off.yaml" "--convention $T/conv_prefix.yaml" "--check-convention"; do
    run "$T/legacy.sv" --top legtop $conv --format json -o "$T/style"
    [ "$RC" -eq 0 ] || fail "$conv: lowRISC-only rules ran (exit $RC): $(grep detail "$T/style/connect_report.json")"
done
run "$T/legacy.sv" --top legtop --convention "$LOWRISC" --format json -o "$T/style"
for needle in "legacy \`always\` block" "anonymous enum" "lacks an explicit \`: name\` label" "wildcard port connection"; do
    grep -qF -- "$needle" "$T/style/connect_report.json" || fail "lowrisc.yaml: no '$needle' finding"
done

# -q still writes the diff to JSON and prints its totals on the one line.
run "$SV" --top $TOP --format json -o "$T/qdiff" --diff "$T/edited.json" -q
[ "$(wc -l <"$T/out")" -eq 1 ] || fail "-q --diff printed more than one line"
grep -qF "Diff: connections +1 -0 ~1, issues +1 -1" "$T/out" || fail "-q diff totals: $(cat "$T/out")"

run tests/sv/trace_lane_split.sv --top trace_lane_split --trace '*.u.d' --format json -o "$T/trace-lanes"
[ "$RC" -eq 0 ] || fail "trace split: exit $RC"
grep -qF "trace_lane_split.m.lo" "$T/out" || fail "trace lost low field"
if grep -qE 'kh\.d|⚠' "$T/out"; then fail "trace includes a disjoint path or spurious width warning"; fi

# A real truncation or extension still shows the checked widths.
run "$LANES" --top output_slice --trace '*.u_s.o_data' --format json -o "$T/trace-truncate" --fail-on none
grep -qF "output_slice.u_s.o_data [8b] -> output_slice.u_k.i_data[7:4] [4b]  ⚠ 8b→4b" "$T/out" ||
    fail "wrong trace widths for a truncated output"
run "$LANES" --top input_slice --trace '*.u_s.o_data' --format json -o "$T/trace-extend" --fail-on none
grep -qF "input_slice.u_s.o_data[7:4] [4b] -> input_slice.u_k.i_data [8b]  ⚠ 4b→8b" "$T/out" ||
    fail "wrong trace widths for an extended input"

# --- --trace with no match says so (gap-10) ----------------------------------
run "$SV" --top $TOP --format table --trace 'nomatch*'
[ "$RC" -eq 3 ] || fail "--trace no match changed the exit code: $RC"
grep -qF "svlens conn: warning: --trace pattern 'nomatch*' matched no ports" "$T/err" || fail "no trace warning"
grep -qF "(pattern matched no ports)" "$T/out" || fail "no trace no-match line"
run "$SV" --top $TOP --format table --trace '*.o_valid'
if grep -q "matched no ports" "$T/out" "$T/err"; then fail "--trace with a match reported no match"; fi
grep -qF "mixed_top.u_cons.i_valid" "$T/out" || fail "--trace fan-out missing"

# --- an --expect forbidden pattern that names no port is warned about (N2) ---
printf 'forbidden:\n  - from: "*.u_prod.o_vlid"\n    to: "*.u_cons.*"\n' >"$T/typo_expect.yaml"
run "$SV" --top $TOP --format json -o "$T/typo_expect" --expect "$T/typo_expect.yaml"
[ "$RC" -eq 3 ] || fail "forbidden typo changed the exit code: $RC"
grep -qF "svlens conn: warning: --expect '$T/typo_expect.yaml': 'forbidden' entry #1 'from' pattern '*.u_prod.o_vlid' matched no ports, so the rule can never fail" \
    "$T/err" || fail "no forbidden-typo warning: $(cat "$T/err")"
if grep -qF "'to' pattern" "$T/err"; then fail "forbidden typo: the matching 'to' side was warned about"; fi
printf 'forbidden:\n  - from: "*.u_prod.o_valid"\n    to: "*.u_cons.*"\n' >"$T/hit_expect.yaml"
run "$SV" --top $TOP --format json -o "$T/hit_expect" --expect "$T/hit_expect.yaml"
[ "$RC" -eq 4 ] || fail "matching forbidden rule: exit $RC, want 4"
if grep -q "matched no ports" "$T/err"; then fail "matching forbidden rule was warned about"; fi

# --- each built-in convention rule is its own SARIF rule (rs-07) -------------
printf 'module leaf(input logic data, output logic res); assign res = data; endmodule\n' >"$T/rules.sv"
printf 'module rtop(input logic i_a, output logic o_b); leaf core0(.data(i_a), .res(o_b)); endmodule\n' >>"$T/rules.sv"
run "$T/rules.sv" --top rtop --check-convention --format json -o "$T/rules"
json "$T/rules/connect_report.json" \
    "sorted(i.get('rule_id') for i in r['issues']) == ['input_naming', 'instance_prefix', 'output_naming']"
# The instance-naming finding points at the instance (N8).
json "$T/rules/connect_report.json" \
    "[(i.get('file', '').endswith('rules.sv'), i.get('line')) for i in r['issues'] if i['rule_id'] == 'instance_prefix'] == [(True, 2)]"
python3 scripts/report_convert.py --conn "$T/rules/connect_report.json" --format sarif --output "$T/rules.sarif"
json "$T/rules.sarif" "[x['id'] for x in r['runs'][0]['tool']['driver']['rules']] == \
['CONN/input_naming', 'CONN/instance_prefix', 'CONN/output_naming']"

# --- require_sized_literals also checks nonblocking and compound assignments (N5)
cat >"$T/lit.sv" <<'SV'
module lit(input logic clk_i, input logic [7:0] a_i, output logic [7:0] b_q, c_q, d_o, e_o);
  always_ff @(posedge clk_i) b_q <= a_i + 4;
  always_ff @(posedge clk_i) c_q <= a_i + 8'd4;
  always_comb begin d_o = a_i; d_o += 3; end
  always_comb e_o = a_i + 7;
SV
printf 'endmodule\n' >>"$T/lit.sv"
printf 'require_sized_literals: true\ninput_prefix: ""\noutput_prefix: ""\n' >"$T/lit.yaml"
run "$T/lit.sv" --top lit --convention "$T/lit.yaml" --format json -o "$T/lit"
json "$T/lit/connect_report.json" \
    "sorted((i['line'], i['detail'].split(\"'\")[1]) for i in r['issues']) == [(2, '4'), (4, '3'), (5, '7')]"

# --- --check-synth: register-file latches are ERRORs, comb latches WARNs (N4) -
run tests/fixtures/latch_incomplete_comb.sv --top latch_incomplete_comb --check-synth --fail-on error \
    --format json -o "$T/synth_comb"
[ "$RC" -eq 0 ] || fail "--check-synth comb latch counted under --fail-on error: exit $RC"
json "$T/synth_comb/connect_report.json" "[i['severity'] for i in r['issues'] if i['type'] == 'SYNTH_RISK'] == ['WARN']"
run tests/fixtures/latch_regfile_bug.sv --top latch_regfile_bug --check-synth --fail-on error --format json \
    -o "$T/synth_rf"
[ "$RC" -eq 1 ] || fail "--check-synth register-file latch: exit $RC, want 1"

# --- slang pass-through options still work -----------------------------------
run "$SV" --top $TOP --format table -DUNUSED_DEFINE=1 -I tests/sv
[ "$RC" -eq 3 ] || fail "slang pass-through: exit $RC, want 3 ($(cat "$T/err"))"

# --- no legacy tool name in user-facing output (conn-15) ---------------------
run "$SV" --top $TOP --format all -o "$T/names"
if grep -qi "sv-conncheck" "$T/out" "$T/err" "$T/names/connect_report.html" "$T/names/connect_report.md"; then
    fail "legacy name sv-conncheck in output"
fi
grep -qF "=== svlens conn: $TOP ===" "$T/out" || fail "table header"
grep -qF '"u_prod" -> "u_cons"' "$T/names/connectivity.dot" || fail "DOT IDs are not quoted"

run --help
[ "$RC" -eq 0 ] || fail "--help exit $RC"
if grep -qi "sv-conncheck" "$T/out"; then fail "legacy name in help"; fi
for needle in "--fail-on <level>" "--fail-on-diff" "-q, --quiet" "Exit Codes:" "1-254" "255     Error" \
    "Default checks" "Optional checks" "svlens help all" "Docs:" "SV interface/modport ports" "waived_issues" \
    "EXPECT_FORBIDDEN, SYNTH_RISK" "// svlens: waive <TYPE> path=" "require_sized_literals" \
    "an incomplete always_comb assignment is a WARN"; do
    grep -qF -- "$needle" "$T/out" || fail "help lacks '$needle'"
done

echo "conn CLI contract: OK"
