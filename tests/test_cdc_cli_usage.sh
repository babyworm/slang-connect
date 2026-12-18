#!/bin/bash
# CLI regressions for the cdc usage review (exit-code contract, strict input
# handling, waivers, SDC parsing, report content). Run from the repo root.
set -euo pipefail

BIN="$1"
if [ ! -x "$BIN" ]; then
    echo "FAIL: missing binary: $BIN" >&2
    exit 1
fi

F=tests/cdc/basic
U=tests/cdc/usage
W="$(mktemp -d "${TMPDIR:-/tmp}/svlens_cdc_usage.XXXXXX")"
trap 'rm -rf "$W"' EXIT

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

# run <name> <expected-exit> <svlens cdc args...>
run() {
    local name="$1" expected="$2"
    shift 2
    set +e
    "$BIN" cdc "$@" >"$W/$name.out" 2>"$W/$name.err"
    local rc=$?
    set -e
    if [ "$rc" -ne "$expected" ]; then
        echo "--- stdout" >&2; cat "$W/$name.out" >&2
        echo "--- stderr" >&2; cat "$W/$name.err" >&2
        fail "$name: expected exit $expected, got $rc"
    fi
}
has() { grep -Fq -- "$3" "$W/$1.$2" || { cat "$W/$1.$2" >&2; fail "$1: $2 lacks '$3'"; }; }
lacks() { if grep -Fq -- "$3" "$W/$1.$2"; then cat "$W/$1.$2" >&2; fail "$1: $2 must not contain '$3'"; fi; }
file_has() { grep -Fq -- "$2" "$1" || { cat "$1" >&2; fail "$1 lacks '$2'"; }; }
file_lacks() { if grep -Fq -- "$2" "$1"; then cat "$1" >&2; fail "$1 must not contain '$2'"; fi; }
one_error_line() {
    local lines
    lines="$(wc -l <"$W/$1.err")"
    [ "$lines" -eq 1 ] || { cat "$W/$1.err" >&2; fail "$1: expected one stderr line, got $lines"; }
    has "$1" err "svlens cdc: error: "
    lacks "$1" err "sv-cdccheck"
}

MS=(--top missing_sync "$F/02_missing_sync.sv")
TWO=(--top two_ff_sync "$F/03_two_ff_sync.sv")

# --- root-11 / cdc-17: missing values and typos name the command and option
run missing_format 255 "${MS[@]}" -o "$W/o" --format
one_error_line missing_format
has missing_format err "--format requires a value"
run missing_stages 255 "${MS[@]}" -o "$W/o" --sync-stages
has missing_stages err "--sync-stages requires a value"
run missing_sdc_value 255 "${MS[@]}" --sdc -o "$W/o"
has missing_sdc_value err "--sdc requires a value"
run typo 255 "${MS[@]}" -o "$W/o" --chek-protocol
one_error_line typo
# Worded the same in every mode (conn, metrics and all too).
has typo err "svlens cdc: error: unknown option '--chek-protocol' (see 'svlens help cdc')"
run bad_format 255 "${MS[@]}" -o "$W/o" --format xml
one_error_line bad_format
has bad_format err "invalid --format 'xml'"
run no_top 255 "$F/02_missing_sync.sv" -o "$W/o"
one_error_line no_top
run no_source 255 --top missing_sync "$W/does_not_exist.sv" -o "$W/o"
one_error_line no_source
has no_source err "svlens cdc: error: '$W/does_not_exist.sv': No such file or directory"
# slang's own warnings are printed once, with the svlens prefix.
run nodir_warning 0 "${TWO[@]}" -o "$W/nodir" -I "$W/no_such_dir" -q
has nodir_warning err "svlens cdc: warning: include directory '$W/no_such_dir'"
[ "$(grep -c "include directory" "$W/nodir_warning.err")" -eq 1 ] || { cat "$W/nodir_warning.err" >&2; fail "nodir_warning: warning printed more than once"; }
run no_args 255
one_error_line no_args
has no_args err "svlens cdc: error: no input given (see 'svlens help cdc')"

# --- cdc-09: --sync-stages is validated and a short chain is a VIOLATION
run stages_abc 255 "${TWO[@]}" -o "$W/o" --sync-stages abc
has stages_abc err "--sync-stages requires an integer >= 2, got 'abc'"
run stages_3x 255 "${TWO[@]}" -o "$W/o" --sync-stages 3x
run stages_1 255 "${TWO[@]}" -o "$W/o" --sync-stages 1
has stages_1 err "--sync-stages requires an integer >= 2, got '1'"
run stages_2 0 "${TWO[@]}" -o "$W/s2" --format json --sync-stages 2
run stages_3 1 "${TWO[@]}" -o "$W/s3" --format json --sync-stages 3
file_has "$W/s3/cdc_report.json" '"violations": 1'
file_has "$W/s3/cdc_report.json" "--sync-stages 3"
file_has "$W/s3/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
# The stage count is the real chain length, not "2 or 3": a 4-FF chain meets
# --sync-stages 4, and a shift-register sync counts its register width.
SC="$U/sync_stage_count.sv"
run four_ff_4 0 --top stage_count_four_ff "$SC" -o "$W/c4" --format json --sync-stages 4
file_has "$W/c4/cdc_report.json" '"sync_stages": 4'
run four_ff_5 1 --top stage_count_four_ff "$SC" -o "$W/c5" --format json --sync-stages 5 -q
has four_ff_5 out "VIOLATION-1 [Ac_cdc01] stage_count_four_ff.a_q"
file_has "$W/c5/cdc_report.json" "Synchronizer has 4 stages but 5 are required"
run shift4_3 0 --top stage_count_shift4 "$SC" -o "$W/sh43" --format json --sync-stages 3
run shift4_4 0 --top stage_count_shift4 "$SC" -o "$W/sh44" --format json --sync-stages 4
file_has "$W/sh44/cdc_report.json" '"sync_stages": 4'
run shift3_3 0 --top stage_count_shift3 "$SC" -o "$W/sh33" --format json --sync-stages 3
run shift3_4 1 --top stage_count_shift3 "$SC" -o "$W/sh34" --format json --sync-stages 4
file_has "$W/sh34/cdc_report.json" "Synchronizer has 3 stages but 4 are required"
# Gray-code / async-FIFO pointer chains are held to the same requirement, and a
# handshake VIOLATION still says why (the shortfall) next to what was found.
SR="$U/sync_recognition.sv"
run gray_s2 0 --top gray_ptr_bitwise "$SR" -o "$W/gp2" --format json --strict
file_has "$W/gp2/cdc_report.json" '"sync_type": "async_fifo", "sync_stages": 2'
file_has "$W/gp2/cdc_report.json" "Async FIFO gray-coded pointer synchronizer detected."
run gray_s3 4 --top gray_ptr_bitwise "$SR" -o "$W/gp3" --format json --sync-stages 3 -q
file_has "$W/gp3/cdc_report.json" "Synchronizer has 2 stages but 3 are required"
# A plain bus named like a pointer (fixture 24) is not gray-coded: Ac_cdc04
# without --sync-stages, and it keeps that rule and its two_ff label with it.
run bus24_s3 4 --top genfor_module_sync "$F/24_genfor_module_sync.sv" -o "$W/g24" --format json --sync-stages 3 -q
has bus24_s3 out "VIOLATION-4 [Ac_cdc04] genfor_module_sync."
file_has "$W/g24/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
file_has "$W/g24/cdc_report.json" "Wide-bus crossing without gray code or handshake."
file_lacks "$W/g24/cdc_report.json" "gray-coded"
# So is a binary counter synchronized bit by bit: 8 Ac_cdc04 CAUTIONs fail
# --strict, as the same counter synchronized as a vector does.
run cnt_bits 8 --top cnt_bitwise "$SR" -o "$W/cnt" --format json --strict -q
has cnt_bits out "[Ac_cdc04] cnt_bitwise.wr_count"
file_lacks "$W/cnt/cdc_report.json" "Gray code synchronizer detected."
file_lacks "$W/cnt/cdc_report.json" "johnson_counter"
# A gray conversion is a gray code only of a counter stepping by one in the
# same domain: of a data register, a step-2 counter or an input port it is a
# plain wide bus.
for top in gray_of_data gray_step2 gray_of_port; do
    run "$top" 4 --top "$top" "$SR" -o "$W/$top" --format json --strict -q
    has "$top" out "[Ac_cdc04] $top.g"
    file_lacks "$W/$top/cdc_report.json" "gray_code"
done
run gray_of_counter 0 --top gray_of_counter "$SR" -o "$W/gray_cnt" --format json --strict -q
file_has "$W/gray_cnt/cdc_report.json" '"sync_type": "gray_code"'
# The gray register must update in step with its counter (same branches):
# sampling a free-running counter now and then skips counts.
run gray_sampled 4 --top gray_sampled "$SR" -o "$W/gray_smp" --format json --strict -q
has gray_sampled out "[Ac_cdc04] gray_sampled.g"
run gray_sampled_vec 1 --top gray_sampled_vec "$SR" -o "$W/gray_smpv" --format json --strict -q
has gray_sampled_vec out "[Ac_cdc04] gray_sampled_vec.g"
run gray_same_enable 0 --top gray_same_enable "$SR" -o "$W/gray_en" --format json --strict -q
file_has "$W/gray_en/cdc_report.json" '"sync_type": "gray_code"'
# A gray code of a next-value net counts only when the counter loads that net.
run gray_other_step 4 --top gray_other_step "$SR" -o "$W/gray_step" --format json --strict -q
has gray_other_step out "[Ac_cdc04] gray_other_step.g"
# ... and only when it resets to the gray code of the counter's reset value.
run gray_reset_mismatch 4 --top gray_reset_mismatch "$SR" -o "$W/gray_rst" --format json --strict -q
has gray_reset_mismatch out "[Ac_cdc04] gray_reset_mismatch.g"
# Data captured under an enable synchronized from its own domain is a
# mux_sync INFO (if, ternary, bundled req/ack).
for top in en_capture_if en_capture_ternary en_capture_reqack; do
    run "$top" 0 --top "$top" "$SR" -o "$W/$top" --format json --strict -q
    file_has "$W/$top/cdc_report.json" '"sync_type": "mux_sync"'
    file_has "$W/$top/cdc_report.json" "MUX synchronizer detected: data captured under synchronized enable $top."
done
# With --sync-stages 3 the 2-stage enable chain is short, and its 2nd stage
# no longer qualifies the data either.
# The SVA file does not call a mux_sync capture verified: the data hold is not checked.
run en_capture_sva 0 --top en_capture_if "$SR" -o "$W/en_sva" --format json --emit-sva "$W/en_sva.sva" -q
file_has "$W/en_sva.sva" "Recognized mux_sync capture under a synchronized enable; the data hold until that enable is seen is not checked"
file_lacks "$W/en_sva.sva" "Verified mux_sync"
run en_capture_s3 2 --top en_capture_if "$SR" -o "$W/en_s3" --format json --sync-stages 3 -q
has en_capture_s3 out "en_capture_if.v_a"
has en_capture_s3 out "VIOLATION-2 [Ac_cdc01] en_capture_if.data_a"
file_has "$W/en_s3/cdc_report.json" "Synchronizer has 2 stages but 3 are required"
file_lacks "$W/en_s3/cdc_report.json" "mux_sync"
# An unsynchronized enable, or one synchronized from a third domain, does not
# qualify the data.
run en_unsynced 2 --top en_capture_unsynced "$SR" -o "$W/en_un" --format json -q
has en_unsynced out "VIOLATION-1 [Ac_cdc01] en_capture_unsynced.data_a"
has en_unsynced out "VIOLATION-2 [Ac_cdc01] en_capture_unsynced.v_a"
run en_other 1 --top en_capture_other_domain "$SR" -o "$W/en_oth" --format json -q
has en_other out "VIOLATION-1 [Ac_cdc01] en_capture_other_domain.data_a"
file_lacks "$W/en_oth/cdc_report.json" "mux_sync"
# A synchronized clear is not a load enable.
run en_clear 1 --top en_capture_clear "$SR" -o "$W/en_clr" --format json -q
has en_clear out "[Ac_cdc01] en_capture_clear.data_a"
file_lacks "$W/en_clr/cdc_report.json" "mux_sync"
# The synchronized enable must gate every load, and every other term of the
# load condition must be a settled destination-domain flop: OR-ed terms, an
# active-low use, a select whose arms both load the data, a third-domain
# term through a net, a generate-scope net that shadows the synchronized
# name, and a term that is the first stage of a synchronizer stay VIOLATIONs.
run en_net_third_domain 2 --top en_net_third_domain "$SR" -o "$W/third" --format json -q
has en_net_third_domain out "VIOLATION-1 [Ac_cdc01] en_net_third_domain.data_a"
has en_net_third_domain out "VIOLATION-2 [Ac_cdc01] en_net_third_domain.en_c"
file_lacks "$W/third/cdc_report.json" "mux_sync"
run en_shadowed 2 --top en_shadowed "$SR" -o "$W/shadow" --format json -q
has en_shadowed out "VIOLATION-1 [Ac_cdc01] en_shadowed.data_a"
has en_shadowed out "VIOLATION-2 [Ac_cdc01] en_shadowed.v_a"
file_lacks "$W/shadow/cdc_report.json" "mux_sync"
for top in en_or_port en_or_tick en_active_low en_select_both \
           en_and_first_stage en_and_own_first_stage en_and_third_first_stage; do
    run "$top" 1 --top "$top" "$SR" -o "$W/$top" --format json -q
    has "$top" out "VIOLATION-1 [Ac_cdc01] $top.data_a"
    file_lacks "$W/$top/cdc_report.json" "mux_sync"
done
# An edge-detected enable, and a generate block reading the module's
# synchronized enable, still qualify.
for top in en_pulse en_in_generate; do
    run "$top" 0 --top "$top" "$SR" -o "$W/$top" --format json --strict -q
    file_has "$W/$top/cdc_report.json" '"sync_type": "mux_sync"'
done
# The enable must sit at least --sync-stages deep in its chain.
run en_mid_s2 0 --top en_mid_stage "$SR" -o "$W/mid2" --format json -q
file_has "$W/mid2/cdc_report.json" '"sync_type": "mux_sync"'
run en_mid_s3 2 --top en_mid_stage "$SR" -o "$W/mid3" --format json --sync-stages 3 -q
# v_s2 also drives dout, so the chain stops before v_s3.
has en_mid_s3 out "VIOLATION-1 [Ac_cdc03] en_mid_stage.v_a"
has en_mid_s3 out "VIOLATION-2 [Ac_cdc01] en_mid_stage.data_a"
run handshake_s3 2 --top handshake_req_ack "$F/07_handshake_req_ack.sv" -o "$W/h07" --format json --sync-stages 3
file_has "$W/h07/cdc_report.json" '"sync_type": "handshake", "sync_stages": 2'
file_has "$W/h07/cdc_report.json" "are required (--sync-stages 3); add stages or relax the requirement. Handshake synchronizer detected."
run handshake_s2 0 --top handshake_req_ack "$F/07_handshake_req_ack.sv" -o "$W/h07b" --format json
# A crossing already flagged Ac_cdc02 (comb before sync), Ac_cdc03
# (reconvergence) or Ac_cdc04 (wide bus) keeps that rule when a stage
# shortfall makes it a VIOLATION; the shortfall leads its recommendation.
for spec in "05_comb_before_sync 1 Ac_cdc02" "12_multi_crossing_mixed 3 Ac_cdc03" "15_bus_cdc_no_gray 1 Ac_cdc04" \
            "16_comb_between_domains 2 Ac_cdc02" "39_macro_gated_sync 1 Ac_cdc04"; do
    read -r fixture code rule <<<"$spec"
    extra=()
    [ "$fixture" = 39_macro_gated_sync ] && extra=(-I "$F/inc" -D SYNC_BACKEND_2FF)
    run "keep_$fixture" "$code" --top "${fixture#*_}" "$F/$fixture.sv" ${extra[@]+"${extra[@]}"} \
        -o "$W/k_$fixture" --format json --sync-stages 3 -q
    has "keep_$fixture" out "VIOLATION-1 [$rule]"
    file_has "$W/k_$fixture/cdc_report.json" \
        "\"rule\": \"$rule\", \"recommendation\": \"[Ac_cdc01] Synchronizer has 2 stages but 3 are required"
    file_lacks "$W/k_$fixture/cdc_report.json" "\"rule\": \"Ac_cdc01\", \"recommendation\": \"[Ac_cdc01] Synchronizer"
done
# sync_type follows the counted stages: n_ff for 4+, three_ff for exactly 3,
# and a 4-stage chain gets a 4-stage SVA assertion.
run nff_label 0 --top stage_count_four_ff "$SC" -o "$W/nff" --format json --emit-sva "$W/nff/four.sva"
file_has "$W/nff/cdc_report.json" '"sync_type": "n_ff", "sync_stages": 4'
file_has "$W/nff/four.sva" "cdc_INFO_1_4ff: assert property"
file_lacks "$W/nff/four.sva" "_3ff"
run shift4_label 0 --top stage_count_shift4 "$SC" -o "$W/sh4l" --format json
file_has "$W/sh4l/cdc_report.json" '"sync_type": "n_ff", "sync_stages": 4'
run shift3_label 0 --top stage_count_shift3 "$SC" -o "$W/sh3l" --format json
file_has "$W/sh3l/cdc_report.json" '"sync_type": "three_ff", "sync_stages": 3'
# An enabled register after the chain is not a stage: the chain is the three
# plain flops before it, and the assertion covers all three.
run nff_enabled_tail 0 --top stage_count_enabled_tail "$U/sync_enabled_tail.sv" -o "$W/net" --format json \
    --emit-sva "$W/net/a.sva"
file_has "$W/net/cdc_report.json" '"sync_type": "three_ff", "sync_stages": 3'
file_has "$W/net/cdc_report.json" '"sva_assertion_id": "cdc_INFO_1_3ff"'
file_has "$W/net/a.sva" "cdc_INFO_1_3ff: assert property"
file_has "$W/net/a.sva" "stage_count_enabled_tail.p1 == \$past(stage_count_enabled_tail.s2))"
file_lacks "$W/net/a.sva" "no safe generic assertion"
# The Ac_cdc12 hint for a quasi-static source repeats the stage count and the
# assertion; with --sync-stages 5 only the crossing itself is a VIOLATION.
QS="$U/sync_quasi_static.sv"
run quasi_static_stages 0 --top stage_count_quasi_static "$QS" -o "$W/qs" --format json --emit-sva "$W/qs/a.sva"
file_has "$W/qs/cdc_report.json" '"rule": "Ac_cdc12"'
[ "$(grep -c '"sync_type": "n_ff", "sync_stages": 4' "$W/qs/cdc_report.json")" -eq 2 ] ||
    { cat "$W/qs/cdc_report.json" >&2; fail "quasi_static_stages: both records need n_ff with 4 stages"; }
file_has "$W/qs/a.sva" "cdc_INFO_2_4ff: assert property"
run quasi_static_s5 1 --top stage_count_quasi_static "$QS" -o "$W/qs5" --format json --sync-stages 5 -q
# Fixture 50's 2-FF pointer sync feeds 1-bit observer flops; they are not
# stages, so the chain is two_ff and --sync-stages 3 holds it to that.
run fifo50_s3 1 --top multi_pattern_async_fifo "$F/50_multi_pattern_async_fifo.sv" -o "$W/f50" --format json \
    --sync-stages 3 -q
file_has "$W/f50/cdc_report.json" '"sync_type": "two_ff", "sync_stages": 2'
file_has "$W/f50/cdc_report.json" "Synchronizer has 2 stages but 3 are required"

# --- inp-06: -v is slang's library-file option, not --verbose
run vlib 0 --top usage_lib_user "$U/lib_user.sv" -v "$U/lib_cell.sv" -o "$W/vlib" --format json
lacks vlib out "Safe glitch-free mux cells"
run verbose 0 --top usage_lib_user "$U/lib_user.sv" -v "$U/lib_cell.sv" -o "$W/vlib" --format json --verbose
has verbose out "Safe glitch-free mux cells"

# --- cdc-04: explicit input files must exist and parse; nothing is written
run missing_sdc 255 "${MS[@]}" -o "$W/m1" --sdc "$W/nope.sdc"
one_error_line missing_sdc
has missing_sdc err "--sdc '$W/nope.sdc': cannot open file"
[ ! -e "$W/m1/cdc_report.json" ] || fail "missing_sdc wrote a report"
run missing_yaml 255 "${MS[@]}" -o "$W/m2" --clock-yaml "$W/nope.yaml"
has missing_yaml err "--clock-yaml '$W/nope.yaml': cannot open file"
run missing_waiver 255 "${MS[@]}" -o "$W/m3" --waiver "$W/nope.yaml"
has missing_waiver err "--waiver '$W/nope.yaml': cannot open file"
run missing_config 255 "${MS[@]}" -o "$W/m4" --cdc-config "$W/nope.yaml"
has missing_config err "--cdc-config '$W/nope.yaml': cannot open file"

mkdir -p "$W/a_dir"
for opt in --sdc --clock-yaml --waiver --cdc-config; do
    run "dir_${opt#--}" 255 "${MS[@]}" -o "$W/dd" "$opt" "$W/a_dir"
    one_error_line "dir_${opt#--}"
    has "dir_${opt#--}" err "$opt '$W/a_dir': cannot open file: Is a directory"
done
[ ! -e "$W/dd/cdc_report.json" ] || fail "directory input wrote a report"
: >"$W/empty_clock.yaml"
run empty_clock_yaml 255 "${MS[@]}" -o "$W/ec" --clock-yaml "$W/empty_clock.yaml"
one_error_line empty_clock_yaml
has empty_clock_yaml err "defines no clock_sources or domain_groups"
printf '# nothing yet\n' >"$W/comment_clock.yaml"
run comment_clock_yaml 255 "${MS[@]}" -o "$W/ec" --clock-yaml "$W/comment_clock.yaml"
has comment_clock_yaml err "defines no clock_sources or domain_groups"
# An empty or comment-only --waiver is an error, like --clock-yaml; an empty
# --sdc or --cdc-config only warns (the run uses inferred clocks / built-in
# cells). None of them loads silently.
: >"$W/empty.in"
printf '\xef\xbb\xbf# to do\n\n   \n' >"$W/comment.in"
for empty in /dev/null "$W/empty.in" "$W/comment.in"; do
    run empty_waiver 255 "${TWO[@]}" -o "$W/ew" --waiver "$empty"
    one_error_line empty_waiver
    has empty_waiver err "--waiver '$empty': the file is empty or holds only comments (an empty YAML document); expected a top-level 'waivers:' list"
    [ ! -e "$W/ew/cdc_report.md" ] || fail "empty --waiver wrote a report"
    run empty_sdc 0 "${TWO[@]}" -o "$W/es" --sdc "$empty" -q
    has empty_sdc err "svlens cdc: warning: --sdc '$empty': the file is empty or holds only comments (no SDC command); no SDC constraints are applied"
    run empty_config 0 "${TWO[@]}" -o "$W/ecf" --cdc-config "$empty" -q
    has empty_config err "svlens cdc: warning: --cdc-config '$empty': the file is empty or holds only comments (an empty YAML document)"
done
# An empty YAML document ('---', '...', '~', 'null') is no different: an
# error for --waiver (as for conn's --waiver and --clock-yaml), a warning for
# --cdc-config.
for doc in '---' '...' '~' 'null' '--- # later'; do
    printf '%s\n' "$doc" >"$W/null_doc.yaml"
    run null_doc_waiver 255 "${MS[@]}" -o "$W/nd" --waiver "$W/null_doc.yaml"
    one_error_line null_doc_waiver
    has null_doc_waiver err "(an empty YAML document); expected a top-level 'waivers:' list"
    run null_doc_config 1 "${MS[@]}" -o "$W/ndc" --cdc-config "$W/null_doc.yaml" -q
    has null_doc_config err "svlens cdc: warning: --cdc-config '$W/null_doc.yaml': the file is empty or holds only comments (an empty YAML document)"
done
[ ! -e "$W/nd/cdc_report.md" ] || fail "empty-document --waiver wrote a report"
printf 'waivers: []\n' >"$W/no_waivers.yaml"
run no_waivers 0 "${TWO[@]}" -o "$W/nw" --waiver "$W/no_waivers.yaml"
lacks no_waivers err "--waiver"
printf 'create_clock -name a -period 10 [get_ports clk_a]\n' >"$W/one_clock.sdc"
run one_clock_sdc 0 "${TWO[@]}" -o "$W/oc" --sdc "$W/one_clock.sdc" -q
lacks one_clock_sdc err "empty or holds only comments"
# Inputs from a pipe or process substitution can be read only once; they load
# exactly like the same file, with no empty-file message.
printf 'waivers:\n  - id: W1\n    crossing: "missing_sync.q_a -> missing_sync.q_b"\n    reason: reviewed\n' >"$W/real_waiver.yaml"
printf 'sync_cells: [some_sync_cell]\n' >"$W/real_config.yaml"
run pipe_waiver 0 "${MS[@]}" -o "$W/pw" --format json --waiver <(cat "$W/real_waiver.yaml") -q
has pipe_waiver out "1 waived"
lacks pipe_waiver err "--waiver"
cat "$W/real_waiver.yaml" | run stdin_waiver 0 "${MS[@]}" -o "$W/sw" --waiver /dev/stdin -q
has stdin_waiver out "1 waived"
run pipe_sdc 1 "${MS[@]}" -o "$W/ps" --format json -q --sdc <(cat "$F/false_path_missing_sync.sdc")
lacks pipe_sdc err "--sdc"
file_has "$W/ps/cdc_report.json" '"sdc_false_path": true'
run pipe_config 1 "${MS[@]}" -o "$W/pc" --cdc-config <(cat "$W/real_config.yaml") -q
lacks pipe_config err "--cdc-config"
run pipe_empty_waiver 255 "${MS[@]}" -o "$W/pew" --waiver <(printf '# nothing\n')
has pipe_empty_waiver err "(an empty YAML document)"

printf 'waivers: [\n' >"$W/broken.yaml"
run broken_waiver 255 "${MS[@]}" -o "$W/m5" --waiver "$W/broken.yaml"
has broken_waiver err "invalid YAML"
printf 'clock_sources:\n  - name: c\n    outputs:\n      - signal: clk_a\n        frequncy: 100MHz\n' >"$W/clk_typo.yaml"
run clock_yaml_key 255 "${MS[@]}" -o "$W/m6" --clock-yaml "$W/clk_typo.yaml"
one_error_line clock_yaml_key
has clock_yaml_key err "frequncy"
# domain groups may name auto-detected clocks; the declaration beats inference
printf 'domain_groups:\n  related:\n    - [clk_a, clk_b]\n' >"$W/related.yaml"
run yaml_related 0 "${MS[@]}" -o "$W/yr" --format json --clock-yaml "$W/related.yaml"
file_has "$W/yr/cdc_report.json" '"relationship": "same_source"'
printf 'domain_groups:\n  async:\n    - [clk_a, clk_zz]\n' >"$W/unresolved.yaml"
run yaml_unresolved 1 "${MS[@]}" -o "$W/yu" --format json --clock-yaml "$W/unresolved.yaml"
has yaml_unresolved err "domain group clock 'clk_zz' matches no clock in the design"
printf 'sync_cell: [foo]\n' >"$W/cfg_typo.yaml"
run config_key 255 "${MS[@]}" -o "$W/m7" --cdc-config "$W/cfg_typo.yaml"
has config_key err "unknown key 'sync_cell'"

# --- gap-04: single-value options may not repeat
printf 'create_clock -name clk_a -period 10 [get_ports clk_a]\n' >"$W/a.sdc"
run dup_sdc 255 "${MS[@]}" -o "$W/d" --sdc "$W/a.sdc" --sdc "$W/a.sdc"
# AM-R4: the wording every mode uses, with the option named as typed.
has dup_sdc err "svlens cdc: error: --sdc given more than once"
run dup_waiver 255 "${MS[@]}" -o "$W/d" --waiver "$W/w1.yaml" --waiver "$W/w2.yaml"
has dup_waiver err "svlens cdc: error: --waiver given more than once"
run dup_output 255 "${MS[@]}" -o "$W/d1" --output "$W/d2"
has dup_output err "svlens cdc: error: --output given more than once"
run dup_top 255 "${MS[@]}" -o "$W/d" --top other
has dup_top err "svlens cdc: error: --top given more than once"
lacks dup_top err "pass a single value"

# --- cdc-10: output problems are errors (255), never aborts or silent success
touch "$W/plainfile"
run out_under_file 255 "${MS[@]}" -o "$W/plainfile/sub"
one_error_line out_under_file
has out_under_file err "svlens cdc: error: cannot create output directory (-o) '$W/plainfile/sub': Not a directory"
# -o naming a file is caught with the options, before the compile.
run out_is_file 255 "${MS[@]}" -o "$W/plainfile"
one_error_line out_is_file
has out_is_file err "svlens cdc: error: cannot create output directory (-o) '$W/plainfile': Not a directory"
# CC-R3: with a trailing slash the reason is the same, not "File exists".
run out_file_slash 255 "${MS[@]}" -o "$W/plainfile/"
one_error_line out_file_slash
has out_file_slash err "svlens cdc: error: cannot create output directory (-o) '$W/plainfile/': Not a directory"
mkdir -p "$W/wf/cdc_report.json"
run write_fail 255 "${MS[@]}" -o "$W/wf" --format json
one_error_line write_fail
has write_fail err "cannot write '$W/wf/cdc_report.json'"

# --- cdc-15: --dump-graph creates its directory; only unsynchronized edges are red
run dot_sync 0 "${TWO[@]}" -o "$W/g1" --format json --dump-graph "$W/new/dir/sync.dot"
[ -f "$W/new/dir/sync.dot" ] || fail "dump-graph did not create its directory"
file_lacks "$W/new/dir/sync.dot" "color=red"
file_has "$W/new/dir/sync.dot" "sync: two_ff"
run dot_unsync 1 "${MS[@]}" -o "$W/g2" --format json --dump-graph "$W/g2/unsync.dot"
file_has "$W/g2/unsync.dot" "color=red"

# --- cdc-08: -q lists exit-relevant findings plus one summary line
run quiet 1 "${MS[@]}" -o "$W/q" --format json -q
[ "$(wc -l <"$W/quiet.out")" -eq 2 ] || { cat "$W/quiet.out" >&2; fail "quiet: expected 2 lines"; }
grep -Eq '^VIOLATION-1 \[Ac_cdc01\] missing_sync\.[a-z_]+ \([a-z_]+\) -> missing_sync\.' "$W/quiet.out" ||
    { cat "$W/quiet.out" >&2; fail "quiet: violation line shape"; }
has quiet out "svlens cdc: 1 violation(s), 0 caution(s)"
run quiet_strict 1 --top bus_cdc_no_gray "$F/15_bus_cdc_no_gray.sv" -o "$W/qs" --format json -q --strict
grep -Eq '^CAUTION-[0-9]+ \[Ac_cdc' "$W/quiet_strict.out" || { cat "$W/quiet_strict.out" >&2; fail "quiet --strict lists CAUTION"; }
run normal 1 "${MS[@]}" -o "$W/n" --format json
has normal out "=== CDC Summary ==="
has normal out "=== CDC Findings ==="
grep -Eq '^  VIOLATION-1 \[Ac_cdc01\] missing_sync\.[a-z_]+ \([a-z_]+\) -> missing_sync\.' "$W/normal.out" ||
    { cat "$W/normal.out" >&2; fail "normal: lists the violation like -q"; }
run normal_clean 0 "${TWO[@]}" -o "$W/n2" --format json
lacks normal_clean out "=== CDC Findings ==="

# --- 254 cap: more findings than fit in an exit code saturate below 255 (error)
run many 254 --top many_violations "$U/many_violations.sv" -o "$W/many" --format json -q
has many out "svlens cdc: 300 violation(s)"

# --- cdc-16 / int-14 / inp-06: help text
run help 0 --help
# --help wins over every other problem, wherever it is (also after a
# value option such as --sync-stages, which used to take it as its value).
run help_after_top 0 --top --help
has help_after_top out "svlens cdc v"
run help_after_stages 0 "${MS[@]}" --sync-stages --help
has help_after_stages out "svlens cdc v"
run help_bogus 0 --bogus --top a --top b --help
has help_bogus out "svlens cdc v"
run help_version 0 --version --help
has help_version out "svlens cdc v"
has help out "cdc_report.html"
has help out "255"
has help out "relative paths resolve from the filelist's directory"
lacks help out "-v, --verbose"

# --- gap-03 / rs-12: the template never replaces the --waiver file, and an
# unedited template cannot waive anything
run tmpl 1 "${MS[@]}" -o "$W/wt"
file_has "$W/wt/cdc_waiver_template.yaml" 'reason: ""'
run tmpl_unedited 255 "${MS[@]}" -o "$W/wt" --waiver "$W/wt/cdc_waiver_template.yaml"
has tmpl_unedited err "empty 'reason'"
sed -i 's/reason: ""/reason: "reviewed: quasi-static"/' "$W/wt/cdc_waiver_template.yaml"
run tmpl_reviewed 0 "${MS[@]}" -o "$W/wt" --waiver "$W/wt/cdc_waiver_template.yaml"
has tmpl_reviewed err "not writing the waiver template over the --waiver file"
file_has "$W/wt/cdc_waiver_template.yaml" "reviewed: quasi-static"
run tmpl_caution 1 --top bus_cdc_no_gray "$F/15_bus_cdc_no_gray.sv" -o "$W/wc" --format waiver --strict
file_has "$W/wc/cdc_waiver_template.yaml" "CAUTION-"

# --- cdc-05 / cdc-06 / cdc-07 / rs-03 / rs-13 / rs-21: waiver semantics and provenance
cat >"$W/waivers.yaml" <<'EOF'
waivers:
  - id: W-OK            # trailing comments are plain YAML
    pattern: "missing_?ync.*"
    reason: "quasi-static config" # reviewed
    owner: "cdc-team"
  - id: W-UNUSED
    crossing: "no.such.src -> no.such.dst"
    reason: "stale entry"
EOF
run waived 0 "${MS[@]}" -o "$W/wv" --waiver "$W/waivers.yaml"
has waived err "waiver W-UNUSED matched no crossing"
lacks waived err "W-OK"
file_has "$W/wv/cdc_report.json" '"unused_waivers": [{"waiver_id": "W-UNUSED"'
file_has "$W/wv/cdc_report.json" '"waiver": {"id": "W-OK", "source": "waiver_file"'
file_has "$W/wv/cdc_report.json" '"reason": "quasi-static config", "owner": "cdc-team"'
file_has "$W/wv/cdc_report.json" '"original_id": "VIOLATION-1", "original_category": "VIOLATION"'
file_lacks "$W/wv/cdc_report.md" "### VIOLATION-1"
file_has "$W/wv/cdc_report.md" "### WAIVED-1"
file_has "$W/wv/cdc_report.md" "Waived by: W-OK: quasi-static config (cdc-team)"
file_has "$W/wv/cdc_report.md" "## Unused Waivers"

cat >"$W/shadow.yaml" <<'EOF'
waivers:
  - id: W-BROAD
    pattern: "missing_sync.*"
    reason: "broad"
  - id: W-EXACT
    crossing: "missing_sync.q_a -> missing_sync.q_b"
    reason: "exact reviewed"
EOF
run waiver_shadowed 0 "${MS[@]}" -o "$W/ws" --format json --waiver "$W/shadow.yaml"
lacks waiver_shadowed err "matched no crossing"
file_has "$W/ws/cdc_report.json" '"unused_waivers": []'
file_has "$W/ws/cdc_report.json" '"waiver": {"id": "W-BROAD"'
# A conn waiver file says what it is (in 'svlens all' a plain --waiver reaches both analyses)
run conn_waiver 255 "${MS[@]}" -o "$W/cw" --waiver tests/test_waivers.yaml
one_error_line conn_waiver
has conn_waiver err "this looks like a conn waiver file -- in 'svlens all' pass it as --conn-waiver"

printf 'waivers:\n  - id: W-PREFIX\n    pattern: "missing_sync."\n    reason: "no glob means exact"\n' >"$W/prefix.yaml"
run waiver_exact 1 "${MS[@]}" -o "$W/wp" --format json --waiver "$W/prefix.yaml"
has waiver_exact err "waiver W-PREFIX matched no crossing"
printf 'waivers:\n  - crossing: "a -> b"\n    reason: "no id"\n' >"$W/noid.yaml"
run waiver_noid 255 "${MS[@]}" -o "$W/wn" --waiver "$W/noid.yaml"
has waiver_noid err "waiver entry #1 has no 'id'"

# --- cdc-11 / gap-06 / cdc-18: SDC Tcl forms and diagnostics
{
    printf '\xEF\xBB\xBF'
    printf 'create_clock -period 10 [get_ports clk_a]; create_clock -period 7 \\\n'
    printf '    [get_ports clk_b]\n'
    printf 'set_clock_groups -asynchronous -group {clk_a} -group {clk_b} ;# async pair\n'
    printf 'set_input_delay 1 -clock clk_a [get_ports data_in]\n'
    printf 'set_input_delay 2 -clock clk_a [get_ports rst_n]\n'
    printf 'create_clock -name typo_clk -period 5 [get_ports clk_typo]\n'
} >"$W/tcl.sdc"
run sdc_tcl 1 "${MS[@]}" -o "$W/sdc" --format json --sdc "$W/tcl.sdc"
has sdc_tcl err "$W/tcl.sdc:4: unsupported SDC command 'set_input_delay' ignored (2 occurrences)"
has sdc_tcl err "$W/tcl.sdc:6: create_clock 'typo_clk': get_ports 'clk_typo' matches no port, pin, or net"
lacks sdc_tcl err "set_clock_groups"
file_has "$W/sdc/cdc_report.json" '"relationship": "asynchronous"'
file_lacks "$W/sdc/cdc_report.json" '"name": "", '
# create_clock without -name is named after its source port (SDC semantics)
printf 'create_clock -period 10 [get_ports clk_a]\ncreate_clock -period 7 [get_ports clk_b]\n' >"$W/noname.sdc"
printf 'set_clock_groups -asynchronous -group {clk_a} -group {clk_b}\n' >>"$W/noname.sdc"
run sdc_noname 1 "${MS[@]}" -o "$W/sdc2" --format json --sdc "$W/noname.sdc"
lacks sdc_noname err "SDC clock relationship group"
file_has "$W/sdc2/cdc_report.json" '{"name": "clk_b", "source": "clk_b"'
file_lacks "$W/sdc2/cdc_report.json" '"name": "", '

# SDC pins inside generate-for entries resolve; a wrong index or name is still named
GP=(--top generate_pins_top "$U/generate_pins.sv")
printf 'create_clock -name ca -period 10 [get_pins g_cg[0]/u_cg/clk_o]\ncreate_clock -name cb -period 5 [get_pins g_cg[1].u_cg/clk_o]\n' >"$W/gen_ok.sdc"
run sdc_gen_ok 0 "${GP[@]}" -o "$W/sg1" --format json --sdc "$W/gen_ok.sdc"
lacks sdc_gen_ok err "matches no port"
printf 'create_clock -name cc -period 5 [get_pins g_cg[5]/u_cg/clk_o]\ncreate_clock -name cd -period 5 [get_pins g_cg[0]/u_xx/clk_o]\n' >"$W/gen_bad.sdc"
run sdc_gen_bad 0 "${GP[@]}" -o "$W/sg2" --format json --sdc "$W/gen_bad.sdc"
has sdc_gen_bad err "$W/gen_bad.sdc:1: create_clock 'cc': get_pins 'g_cg[5]/u_cg/clk_o' matches no port"
has sdc_gen_bad err "$W/gen_bad.sdc:2: create_clock 'cd': get_pins 'g_cg[0]/u_xx/clk_o' matches no port"

# --- rs-05 (emission): relationship is never empty; gated crossings say so
run clkmux 1 --top clock_mux "$F/21_clock_mux.sv" -o "$W/r21" --format json
file_lacks "$W/r21/cdc_report.json" '"relationship": ""'
file_has "$W/r21/cdc_report.json" '"relationship": "not_applicable"'
run reset_sync 0 --top missing_reset_sync "$F/19_missing_reset_sync.sv" -o "$W/r19" --format json
file_lacks "$W/r19/cdc_report.json" '"relationship": ""'
run gated 0 --top gated_clock_low_sev "$F/51_gated_clock_low_sev.sv" --sdc "$F/51_gated_clock_low_sev.sdc" \
    -o "$W/r51" --format json
file_has "$W/r51/cdc_report.json" '"relationship": "gated"'

# --- cdc-19: Markdown names the recognized synchronizer
run md_sync 0 "${TWO[@]}" -o "$W/md" --format md
file_has "$W/md/cdc_report.md" "Synchronizer: two_ff (recognized, 2 stages)"

# --- cdc-14: --glitch-free-mux-cell is what clears a submodule clock mux
run submux 1 --top submodule_clock_mux "$U/submodule_clock_mux.sv" -o "$W/sm" --format json
file_has "$W/sm/cdc_report.json" '"rule": "Ac_cdc05"'
run submux_safe 0 --top submodule_clock_mux "$U/submodule_clock_mux.sv" -o "$W/sm2" --format json \
    --glitch-free-mux-cell raw_clk_mux
run fixture34_noflag 1 --top neg_ac_cdc05_safe_mux_cell "$F/34_neg_ac_cdc05_safe_mux_cell.sv" -o "$W/f34" \
    --format json
run fixture34_flag 0 --top neg_ac_cdc05_safe_mux_cell "$F/34_neg_ac_cdc05_safe_mux_cell.sv" -o "$W/f34" \
    --format json --glitch-free-mux-cell my_clkmux_cell

# A parameter-selected clock is a static choice, not a glitching mux
run param_clk_child 0 --top param_clock_select_child "$U/param_clock_select.sv" -o "$W/pc1" --format json
file_lacks "$W/pc1/cdc_report.json" "Ac_cdc05"
run param_clk_local 0 --top param_clock_select_local "$U/param_clock_select.sv" -o "$W/pc2" --format json
file_lacks "$W/pc2/cdc_report.json" "Ac_cdc05"

# --- cdc-01: --sync-cell and cdc-config sync_cells are honoured
run synccell_none 1 --top sync_cell_top "$U/sync_cell.sv" -o "$W/sc0" --format json
run synccell_flag 0 --top sync_cell_top "$U/sync_cell.sv" -o "$W/sc1" --format json --sync-cell my_sync_cell
file_has "$W/sc1/cdc_report.json" '"sync_type": "sync_cell"'
printf 'sync_cells:\n  - my_sync_cell\n' >"$W/cfg.yaml"
run synccell_config 0 --top sync_cell_top "$U/sync_cell.sv" -o "$W/sc2" --format json --cdc-config "$W/cfg.yaml"
file_has "$W/sc2/cdc_report.json" '"sync_type": "sync_cell"'
# The top itself is never a trusted sync cell, even when it is named 'sync'
run top_named_sync 1 --top sync "$U/top_named_sync.sv" -o "$W/tns" --format json -q
has top_named_sync out "VIOLATION-1 [Ac_cdc01] sync.a_q (clk_a) -> sync.q (clk_b)"
file_lacks "$W/tns/cdc_report.json" '"sync_type": "sync_cell"'

# --- Each id series is numbered in report order, with no gaps
run id_series 1 --top id_series "$U/id_series.sv" -o "$W/ids" --format json -q
has id_series out "VIOLATION-1 [Ac_cdc01] id_series.a3 (clk_a) -> id_series.o3 (clk_b)"
file_lacks "$W/ids/cdc_report.json" 'VIOLATION-3'

# --- A function body's read of a module signal is a source: the report
# names and locates the clk_a flop itself, as for the read written in place
run func_body 6 --top func_body_read "$F/func_body_read.sv" -o "$W/fbr" --format json
crossing() { grep -Eq -- "$1" "$W/fbr/cdc_report.json" || { cat "$W/fbr/cdc_report.json" >&2; fail "no crossing in the report matches '$1'"; }; }
crossing '"source": "func_body_read.a_fn", "dest": "func_body_read.q_fn",.*"path": \["a_fn"\],.*"source_line": 26,'
crossing '"source": "func_body_read.a_nest", "dest": "func_body_read.q_nest",.*"path": \["a_nest"\],.*"source_line": 27,'
crossing '"source": "func_body_read.a_comb", "dest": "func_body_read.q_comb",.*"path": \["m"\],.*"source_line": 28,'
crossing '"source": "func_body_read.a_init", "dest": "func_body_read.q_init",.*"path": \["a_init"\],.*"source_line": 29,'
crossing '"source": "func_body_read.bus\[0\]", "dest": "func_body_read.q_bit",.*"path": \["bus"\],.*"source_line": 33,'
# A function body's read is looked up where the function is declared, not in
# the generate block calling it, which declares its own a_shadow
crossing '"source": "func_body_read.a_shadow", "dest": "func_body_read.g_shadow.q_shadow",.*"path": \["a_shadow"\],.*"source_line": 77,'
file_lacks "$W/fbr/cdc_report.json" '"source": "func_body_read.g_shadow.a_shadow"'
# --extended-checks: the clock rules no longer evaluate a user function call,
# which crashed on a call with constant arguments
run func_body_ext 6 --top func_body_read "$F/func_body_read.sv" -o "$W/fbx" --format json --extended-checks -q
has func_body_ext out "VIOLATION-6 [Ac_cdc01] func_body_read.a_shadow (clk_a) -> func_body_read.g_shadow.q_shadow (clk_b)"
# --extended-checks: a gated clock whose enable is a system function's value
# (it crashed folding that value at the design root)
run time_gated_ext 1 --top time_gated_clock "$U/time_gated_clock.sv" -o "$W/tg" --format json --extended-checks -q
has time_gated_ext out "VIOLATION-CLKMUX-1 [Ac_cdc05] time_gated_clock.gclk -> time_gated_clock.q (gclk)"
# A task's output argument is written with what the task reads
run task_output 4 --top task_output_read "$F/task_output_read.sv" -o "$W/fbr" --format json
crossing '"source": "task_output_read.a_body", "dest": "task_output_read.q_body",.*"path": \["a_body"\],.*"source_line": 23,'
crossing '"source": "task_output_read.a_arg", "dest": "task_output_read.q_arg",.*"path": \["a_arg"\],.*"source_line": 24,'
crossing '"source": "task_output_read.a_comb", "dest": "task_output_read.q_comb",.*"path": \["m"\],.*"source_line": 25,'
# A task's inout argument passes its incoming value in; one the task
# overwrites with a constant does not
run task_inout 2 --top task_inout_read "$F/task_inout_read.sv" -o "$W/tio" --format json
file_has "$W/tio/cdc_report.json" '"source": "task_inout_read.a_tmp", "dest": "task_inout_read.q_tmp"'
file_has "$W/tio/cdc_report.json" '"source": "task_inout_read.a_out", "dest": "task_inout_read.q_out"'
file_lacks "$W/tio/cdc_report.json" '"source": "task_inout_read.a_clr"'

# --- A clock-YAML group can name a clock found only on a flop's event control
printf 'domain_groups:\n  related:\n    - [aclk, pclk]\n' >"$W/eoc.yaml"
run eoc_related 0 --top event_only_clocks "$U/event_only_clocks.sv" -o "$W/eoc" --format json --clock-yaml "$W/eoc.yaml"
lacks eoc_related err "matches no clock"
file_has "$W/eoc/cdc_report.json" '"relationship": "same_source"'
printf 'domain_groups:\n  async:\n    - [aclk, no_such_clk]\n' >"$W/eoc2.yaml"
run eoc_unknown 1 --top event_only_clocks "$U/event_only_clocks.sv" -o "$W/eoc2" --format json --clock-yaml "$W/eoc2.yaml"
has eoc_unknown err "domain group clock 'no_such_clk' matches no clock in the design"
lacks eoc_unknown err "'aclk' matches no clock"

echo "PASS: cdc cli usage"
