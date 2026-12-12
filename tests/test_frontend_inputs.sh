#!/bin/bash
# CLI regressions for the shared source-input frontend used by every mode:
# filelist directives and path rule, unreadable inputs, and rendering of
# compile diagnostics (usage review 2026-12-09, frontend lane).
#
# Exit codes are only checked for zero / non-zero here; their exact values are
# owned by each mode.
set -uo pipefail

SVLENS="$1"
if [ ! -x "$SVLENS" ]; then
    echo "FAIL: missing binary: $SVLENS" >&2
    exit 1
fi
SVLENS="$(cd "$(dirname "$SVLENS")" && pwd)/$(basename "$SVLENS")"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

fail() {
    echo "FAIL: $*" >&2
    [ -f "$WORK/err" ] && sed 's/^/  stderr: /' "$WORK/err" >&2
    exit 1
}

# run <mode> <outdir> <args...>: runs svlens from the current directory,
# leaves stderr in $WORK/err and the exit code in $RC.
run() {
    local mode="$1" out="$2"
    shift 2
    case "$mode" in
        cdc) "$SVLENS" cdc "$@" --format json -q -o "$out" > /dev/null 2> "$WORK/err" ;;
        *)   "$SVLENS" "$mode" "$@" --format json -o "$out" > /dev/null 2> "$WORK/err" ;;
    esac
    RC=$?
}

expect_ok() {
    [ "$RC" -eq 0 ] || fail "$1: expected exit 0, got $RC"
}

expect_error() {
    local what="$1" needle="$2"
    [ "$RC" -ne 0 ] || fail "$what: expected a non-zero exit"
    grep -qF -- "$needle" "$WORK/err" || fail "$what: stderr lacks '$needle'"
    if grep -qE 'sv-conncheck|sv-cdccheck|svlens-metrics' "$WORK/err"; then
        fail "$what: stderr shows an internal program name"
    fi
}

# --- README-style project: filelist in rtl/ with -I/-D/--std lines ----------
P="$WORK/my_soc"
mkdir -p "$P/rtl/include" "$P/rtl/pkg" "$P/rtl/top" "$P/rtl/sub"
printf '`define SOC_W 8\n' > "$P/rtl/include/soc_defs.svh"
printf 'package soc_pkg;\n  parameter int W = 8;\nendpackage\n' > "$P/rtl/pkg/soc_pkg.sv"
cat > "$P/rtl/top/soc_top.sv" <<'EOF'
`include "soc_defs.svh"
`ifndef SYNTHESIS
  `error_synthesis_not_defined
`endif
module soc_top(input logic clk, input logic [`SOC_W-1:0] d, output logic [`SOC_W-1:0] q);
  cpu u_cpu(.clk(clk), .d(d), .q(q));
endmodule
EOF
cat > "$P/rtl/sub/cpu.sv" <<'EOF'
module cpu(input logic clk, input logic [7:0] d, output logic [7:0] q);
  always_ff @(posedge clk) q <= d;
endmodule
EOF
printf 'cpu.sv\n' > "$P/rtl/sub/sub.f"
cat > "$P/rtl/filelist.f" <<'EOF'
// README-style filelist: options and paths relative to this file
-I include
-D SYNTHESIS
--std 1800-2017
pkg/soc_pkg.sv top/soc_top.sv   # two sources on one line
-f sub/sub.f
EOF

for mode in conn cdc metrics; do
    for cwd in "$P" "$P/rtl" /; do
        cd "$cwd" || fail "cd $cwd"
        run "$mode" "$WORK/out_ok_$mode" -f "$P/rtl/filelist.f" --top soc_top
        expect_ok "$mode -f filelist.f with -I/-D/--std from $cwd"
    done
done
cd "$P" || fail "cd $P"
run conn "$WORK/out_rel" -f rtl/filelist.f --top soc_top
expect_ok "conn -f rtl/filelist.f (relative top-level filelist)"
echo "PASS: -I/-D/--std/nested -f filelist works in conn, cdc, metrics from any directory"

# --- BOM + CRLF filelist ------------------------------------------------------
printf '\xef\xbb\xbf+incdir+include\r\n+define+SYNTHESIS\r\npkg/soc_pkg.sv\r\ntop/soc_top.sv\r\nsub/cpu.sv\r\n' > "$P/rtl/bom.f"
run conn "$WORK/out_bom" -f rtl/bom.f --top soc_top
expect_ok "conn -f filelist with UTF-8 BOM and CRLF"
echo "PASS: UTF-8 BOM and CRLF filelist"

# --- environment variables -----------------------------------------------------
printf -- '+incdir+$SVLENS_T_RTL/include +define+SYNTHESIS\n$SVLENS_T_RTL/pkg/soc_pkg.sv\n${SVLENS_T_RTL}/top/soc_top.sv\n$(SVLENS_T_RTL)/sub/cpu.sv\n' > "$P/rtl/env.f"
cd / || fail "cd /"
SVLENS_T_RTL="$P/rtl" run conn "$WORK/out_env" -f "$P/rtl/env.f" --top soc_top
expect_ok "conn -f filelist with \$VAR/\${VAR}/\$(VAR)"
env -u SVLENS_T_RTL "$SVLENS" conn -f "$P/rtl/env.f" --top soc_top -o "$WORK/out_env2" > /dev/null 2> "$WORK/err"
RC=$?
expect_error "undefined filelist variable" \
    "svlens conn: error: -f '$P/rtl/env.f': line 1: undefined environment variable 'SVLENS_T_RTL'"
echo "PASS: environment variables in filelists"

# --- unreadable filelists are hard errors ------------------------------------
cd "$P" || fail "cd $P"
for mode in conn cdc metrics; do
    run "$mode" "$WORK/out_missing_$mode" -f nope.f --top soc_top
    expect_error "$mode missing filelist" "svlens $mode: error: -f 'nope.f': cannot open file"
    [ ! -e "$WORK/out_missing_$mode" ] || fail "$mode missing filelist: report directory was written"

    run "$mode" "$WORK/out_extra_$mode" -f rtl/filelist.f -f rtl/typo_extra.f --top soc_top
    expect_error "$mode missing extra filelist" "svlens $mode: error: -f 'rtl/typo_extra.f': cannot open file"
done
printf 'top/soc_top.sv\n-F does_not_exist.f\n' > "$P/rtl/missing_nested.f"
run conn "$WORK/out_nested" -f rtl/missing_nested.f --top soc_top
expect_error "missing nested filelist" \
    "svlens conn: error: -F 'rtl/does_not_exist.f': cannot open file (referenced from rtl/missing_nested.f:2, resolved to '$P/rtl/does_not_exist.f')"
echo "PASS: missing top-level and nested filelists are errors naming the file"

# --- README layout mistake: root-relative paths inside rtl/filelist.f --------
printf 'rtl/pkg/soc_pkg.sv\n' > "$P/rtl/root_relative.f"
run conn "$WORK/out_rootrel" -f rtl/root_relative.f --top soc_top
expect_error "root-relative filelist entries" "hint: 'rtl/pkg/soc_pkg.sv' (rtl/root_relative.f:1)"
echo "PASS: hint for paths that only exist relative to the current directory"

# --- unknown filelist options are reported by slang under the svlens name ---
printf -- '-sverilog\n+incdir+include +define+SYNTHESIS\npkg/soc_pkg.sv top/soc_top.sv sub/cpu.sv\n' > "$P/rtl/vendor.f"
run conn "$WORK/out_vendor" -f rtl/vendor.f --top soc_top
expect_error "unknown filelist option" "svlens conn: error: unknown option '-sverilog' (see 'svlens help conn')"
grep -qF -- "--cmd-ignore" "$WORK/err" || fail "unknown filelist option: no --cmd-ignore hint"
run cdc "$WORK/out_vendor_cdc" -f rtl/vendor.f --top soc_top
expect_error "unknown filelist option (cdc)" "svlens cdc: error: unknown option '-sverilog' (see 'svlens help cdc')"
run conn "$WORK/out_vendor_ok" --cmd-ignore -sverilog,0 -f rtl/vendor.f --top soc_top
expect_ok "conn --cmd-ignore -sverilog,0 -f vendor.f"
echo "PASS: unknown filelist options are forwarded and reported without internal names"

# --- compile diagnostics are rendered ------------------------------------------
M="$WORK/misc"
mkdir -p "$M"
cd "$M" || fail "cd $M"
printf 'module syn_err(input logic a, output logic b);\n  assign b = a +;\nendmodule\n' > syntax_err.sv
printf 'module top_u(input logic a, output logic b);\n  vendor_ip u0(.a(a), .b(b));\nendmodule\n' > undef_mod.sv
printf 'module ok_top(input logic a, output logic b);\n  assign b = a;\nendmodule\n' > ok.sv
for mode in conn cdc metrics; do
    run "$mode" "$WORK/out_syn_$mode" syntax_err.sv --top syn_err
    expect_error "$mode syntax error" "syntax_err.sv:2:17: error: expected expression"
    grep -qF "assign b = a +;" "$WORK/err" || fail "$mode syntax error: source line not shown"
    [ ! -e "$WORK/out_syn_$mode" ] || fail "$mode syntax error: report directory was written"

    run "$mode" "$WORK/out_top_$mode" ok.sv --top no_such_top
    expect_error "$mode unknown --top" "top module 'no_such_top' not found"

    run "$mode" "$WORK/out_undef_$mode" undef_mod.sv --top top_u
    expect_error "$mode unknown module" "unknown module 'vendor_ip'"
    grep -qF -- "--ignore-unknown-modules" "$WORK/err" || fail "$mode unknown module: no --ignore-unknown-modules hint"
done
# conn may still count issues on the black box; only compilation is checked.
run conn "$WORK/out_blackbox" undef_mod.sv --top top_u --ignore-unknown-modules
grep -qF "error:" "$WORK/err" && fail "--ignore-unknown-modules still reports an error"
[ -d "$WORK/out_blackbox" ] || fail "--ignore-unknown-modules: no report was written"
echo "PASS: compile diagnostics are rendered with location and hints in every mode"

# --- unquoted paths with spaces, one per line (worked in v0.3.7) -------------
mkdir -p "$P/rtl/sp ace" "$WORK/uni/설계 dir"
cat > "$P/rtl/sp ace/cpu.sv" <<'EOF'
module cpu(input logic clk, input logic [7:0] d, output logic [7:0] q);
  always_ff @(posedge clk) q <= d;
endmodule
EOF
printf -- '-I include\n-D SYNTHESIS\npkg/soc_pkg.sv\ntop/soc_top.sv\nsp ace/cpu.sv\n' > "$P/rtl/fl_space.f"
cd "$P" || fail "cd $P"
run conn "$WORK/out_space" -f rtl/fl_space.f --top soc_top
expect_ok "conn -f filelist with an unquoted path containing a space"
printf 'module missing_sync(input logic a, output logic b);\n  assign b = a;\nendmodule\n' \
    > "$WORK/uni/설계 dir/동기.sv"
printf '설계 dir/동기.sv\n' > "$WORK/uni/목록.f"
cd "$WORK/uni" || fail "cd $WORK/uni"
run cdc "$WORK/out_uni" -f 목록.f --top missing_sync
expect_ok "cdc -f Korean-named filelist with an unquoted space path"
[ -f "$WORK/out_uni/cdc_report.json" ] || fail "Korean-named filelist: no CDC report was written"
# The quoting hint is given only when the joined line names something: here
# the directory "sp dir" exists, so "sp dir/cpu.sv" is a path with a typo.
mkdir -p "$WORK/uni/sp dir"
printf 'sp dir/cpu.sv\n' > "$WORK/uni/missing_space.f"
run conn "$WORK/out_uni_missing" -f missing_space.f --top missing_sync
expect_error "missing unquoted space path" "quote it (\"sp dir/cpu.sv\")"
# Two ordinary paths with one missing: the missing file is the error, and
# no "path with spaces" hint is added (it was noise).
printf 'module w; endmodule\n' > "$WORK/uni/w.sv"
printf 'w.sv nothere.sv\n' > "$WORK/uni/two_plain.f"
run conn "$WORK/out_uni_two" -f two_plain.f --top w
expect_error "two paths, one missing" "nothere.sv': No such file or directory"
if grep -qF "quote it" "$WORK/err"; then fail "two paths, one missing: quoting hint given"; fi
echo "PASS: unquoted one-per-line paths with spaces keep working"

# --- H1: a long filelist line with missing paths fails fast ----------------
# The quoting-hint search once grew with the cube of the line length: 250
# paths took 2 s, 2000 more than 5 minutes. Now it is bounded per path.
mkdir -p "$WORK/long/sub"
{ printf 'sub/missing.sv'; for i in $(seq 1 2000); do printf ' sub/m%d.sv' "$i"; done; echo; } > "$WORK/long/long.f"
"$SVLENS" conn -f "$WORK/long/long.f" --top top -o "$WORK/out_long" > /dev/null 2> "$WORK/err" &
pid=$!
for _ in $(seq 1 100); do
    kill -0 "$pid" 2> /dev/null || break
    sleep 0.1
done
if kill -0 "$pid" 2> /dev/null; then
    kill "$pid"
    wait "$pid" 2> /dev/null
    fail "a filelist line of 2000 paths, one missing, took more than 10 s"
fi
wait "$pid"
RC=$?
expect_error "long line with missing paths" "sub/missing.sv': No such file or directory"
echo "PASS: a long filelist line with missing paths fails fast"

# --- a deleted current directory ends in a normal error, not an abort ------
printf 'w.sv\nmissing.sv\n' > "$WORK/gone.f"
mkdir -p "$WORK/gone/d"
cd "$WORK/gone/d" || fail "cd $WORK/gone/d"
rmdir "$WORK/gone/d"
"$SVLENS" conn -f "$WORK/gone.f" --top w -o "$WORK/out_gone" > /dev/null 2> "$WORK/err"
RC=$?
[ "$RC" -ne 134 ] || fail "deleted current directory: svlens aborted"
[ "$RC" -eq 255 ] || fail "deleted current directory: exit $RC, want 255"
# slang needs the current directory, so the run stops with that cause
# (it used to print slang's "filesystem error: cannot get current path").
expect_error "deleted current directory" \
    "svlens conn: error: current directory is not accessible: No such file or directory"
cd "$WORK" || fail "cd $WORK"
echo "PASS: a deleted current directory does not crash the filelist reader"

# --- the path-rule hint covers -I and the --cmd-ignore hint is targeted -----
cd "$P" || fail "cd $P"
printf -- '-I rtl/include\n-D SYNTHESIS\npkg/soc_pkg.sv top/soc_top.sv sub/cpu.sv\n' > "$P/rtl/fl_badinc.f"
run conn "$WORK/out_badinc" -f rtl/fl_badinc.f --top soc_top
expect_error "-I path relative to the current directory" "hint: 'rtl/include' (rtl/fl_badinc.f:1)"
printf -- '--timescale 1ns/1ps\n-I include -D SYNTHESIS\npkg/soc_pkg.sv top/soc_top.sv sub/cpu.sv\n' > "$P/rtl/fl_ts.f"
run conn "$WORK/out_bogus" -f rtl/fl_ts.f --top soc_top --bogus
expect_error "unknown option on the command line" "svlens conn: error: unknown option '--bogus' (see 'svlens help conn')"
grep -qF -- "--cmd-ignore" "$WORK/err" && fail "command-line typo blamed on the filelist (--cmd-ignore hint)"
echo "PASS: -I path hint and filelist-only --cmd-ignore hint"

# --- '<option>=' with nothing after '=' never swallows the next source -------
E="$WORK/empty_joined"
mkdir -p "$E"
cd "$E" || fail "cd $E"
printf 'module bad(;\n' > bad.sv
printf 'module w(input logic a, output logic b);\n  assign b = a;\nendmodule\n' > w.sv
for line in '-U= bad.sv w.sv' '--suppress-warnings= bad.sv w.sv' '--timescale= w.sv'; do
    option="${line%%=*}"
    printf '%s\n' "$line" > e.f
    for mode in conn cdc metrics; do
        run "$mode" "$WORK/out_ej_$mode" -f e.f --top w
        [ "$RC" -eq 255 ] || fail "$mode filelist '$line': expected exit 255, got $RC"
        expect_error "$mode filelist '$line'" "svlens $mode: error: -f 'e.f': line 1: $option requires a non-empty value"
    done
done
# On the command line too, in every mode, and not as slang's "no value
# provided for argument '-U='".
for mode in conn cdc metrics; do
    for option in -U --timescale; do
        for placement in before after; do
            if [ "$placement" = before ]; then
                run "$mode" "$WORK/out_ej_cli_$mode" "$option=" bad.sv w.sv --top w
            else
                run "$mode" "$WORK/out_ej_cli_$mode" w.sv --top w "$option="
            fi
            what="$mode command-line $option= ($placement the sources)"
            [ "$RC" -eq 255 ] || fail "$what: expected exit 255, got $RC"
            expect_error "$what" "svlens $mode: error: $option requires a non-empty value"
            [ "$(wc -l < "$WORK/err")" -eq 1 ] || fail "$what: expected one stderr line"
        done
    done
done
echo "PASS: '<option>=' without a value is an error naming the filelist line"

# --- slang's own errors read 'svlens <mode>: error:' on a single line ---------
for mode in conn cdc metrics; do
    run "$mode" "$WORK/out_nf_$mode" w.sv nothere.sv --top w
    [ "$RC" -eq 255 ] || fail "$mode missing source: expected exit 255, got $RC"
    expect_error "$mode missing source" "svlens $mode: error: 'nothere.sv': No such file or directory"
    [ "$(wc -l < "$WORK/err")" -eq 1 ] || fail "$mode missing source: expected one stderr line"
done
for mode in conn cdc metrics; do
    run "$mode" "$WORK/out_uo_$mode" w.sv --top w --no-such-flag
    expect_error "$mode unknown option" "svlens $mode: error: unknown option '--no-such-flag' (see 'svlens help $mode')"
    [ "$(wc -l < "$WORK/err")" -eq 1 ] || fail "$mode unknown option: expected one stderr line"
done
run metrics "$WORK/out_top_m" w.sv --top nosuch
expect_error "metrics unknown --top" "svlens metrics: error: 'nosuch' is not a valid top-level module"
if grep -qE '^(error|warning):|^svlens: ' "$WORK/err"; then
    fail "metrics unknown --top: a line lacks the 'svlens metrics:' prefix"
fi
echo "PASS: slang errors carry the svlens mode prefix"

echo "All frontend input tests passed"
