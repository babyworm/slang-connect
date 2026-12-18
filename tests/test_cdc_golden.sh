#!/bin/bash
set -euo pipefail

BINARY="$1"
if [ ! -x "$BINARY" ]; then
    echo "ERROR: $BINARY not found or not executable"
    exit 1
fi

OUTDIR="$(mktemp -d "${TMPDIR:-/tmp}/sv-cdc-golden-test.XXXXXX")"
trap 'rm -rf "$OUTDIR"' EXIT

echo "=== CDC Golden Integration Test ==="

check_fixture() {
    local name="$1"
    local top="$2"
    local sv="tests/cdc/basic/${name}.sv"
    local sdc="tests/cdc/basic/${name}.sdc"
    local golden="tests/cdc/golden/${name}.json"
    local out="$OUTDIR/${name}"

    local expected_violations
    local expected_infos
    local expected_crossings
    expected_violations="$(grep -o '"expected_violations":[[:space:]]*[0-9]\+' "$golden" | grep -o '[0-9]\+')"
    expected_infos="$(grep -o '"expected_infos":[[:space:]]*[0-9]\+' "$golden" | grep -o '[0-9]\+')"
    expected_crossings="$(grep -o '"expected_crossings":[[:space:]]*[0-9]\+' "$golden" | grep -o '[0-9]\+')"

    # Optional SDC companion: tests/cdc/basic/<name>.sdc is passed via --sdc
    # when present.  Pre-initialize so -u never sees an unbound array.
    local -a sdc_args=()
    if [ -f "$sdc" ]; then
        sdc_args=(--sdc "$sdc")
    fi

    # Optional flags sidecar: tests/cdc/basic/<name>.flags is read into
    # an array of additional arguments. One whitespace-separated token
    # per line; lines starting with `#` are comments. Lets fixtures
    # opt into rule-specific runner flags (e.g. --glitch-free-mux-cell)
    # without bloating every fixture invocation.
    local flags_file="tests/cdc/basic/${name}.flags"
    local -a extra_flags=()
    if [ -f "$flags_file" ]; then
        while IFS= read -r line; do
            [ -z "$line" ] && continue
            case "$line" in \#*) continue ;; esac
            for token in $line; do
                extra_flags+=("$token")
            done
        done < "$flags_file"
    fi

    # Optional "expected_sva_ids": [...] also emits SVA, see below.
    local sva="$out/cdc_assertions.sva"
    local -a sva_args=()
    if grep -q '"expected_sva_ids"' "$golden"; then
        sva_args=(--emit-sva "$sva")
    fi

    set +e
    "$BINARY" cdc --top "$top" "$sv" \
        ${sdc_args[@]+"${sdc_args[@]}"} \
        ${extra_flags[@]+"${extra_flags[@]}"} \
        ${sva_args[@]+"${sva_args[@]}"} \
        --format json -o "$out" >/dev/null 2>&1
    local exit_code=$?
    set -e

    if [ "$exit_code" -ne "$expected_violations" ]; then
        echo "FAIL: ${name} expected exit ${expected_violations}, got ${exit_code}"
        exit 1
    fi

    local actual_violations
    local actual_infos
    local actual_crossings
    actual_violations="$(grep -o '"violations":[[:space:]]*[0-9]\+' "$out/cdc_report.json" | head -1 | grep -o '[0-9]\+')"
    actual_infos="$(grep -o '"info":[[:space:]]*[0-9]\+' "$out/cdc_report.json" | head -1 | grep -o '[0-9]\+')"
    actual_crossings="$(grep -c '"id":' "$out/cdc_report.json" || true)"

    if [ "$actual_violations" -ne "$expected_violations" ]; then
        echo "FAIL: ${name} expected violations ${expected_violations}, got ${actual_violations}"
        exit 1
    fi
    if [ "$actual_infos" -ne "$expected_infos" ]; then
        echo "FAIL: ${name} expected infos ${expected_infos}, got ${actual_infos}"
        exit 1
    fi
    if [ "$actual_crossings" -ne "$expected_crossings" ]; then
        echo "FAIL: ${name} expected crossings ${expected_crossings}, got ${actual_crossings}"
        exit 1
    fi

    # Optional "expected_sync_types": [...] lists every crossing's sync_type
    # in report order, so a label change is a deliberate golden update.
    local expected_types
    local actual_types
    expected_types="$(grep -o '"expected_sync_types":[[:space:]]*\[[^]]*\]' "$golden" |
        grep -o '"[a-z_]*"' | tail -n +2 | tr -d '"' | tr '\n' ' ' || true)"
    if [ -n "$expected_types" ]; then
        actual_types="$(grep -o '"sync_type": "[a-z_]*"' "$out/cdc_report.json" |
            sed 's/.*: "//; s/"$//' | tr '\n' ' ' || true)"
        if [ "$actual_types" != "$expected_types" ]; then
            echo "FAIL: ${name} expected sync_type(s) '${expected_types}', got '${actual_types}'"
            exit 1
        fi
    fi

    # Optional "expected_sync_stages": [...] lists sync_stages in report
    # order, for the crossings that carry one (flop chains and the patterns
    # built on them).
    local expected_stages
    local actual_stages
    expected_stages="$(grep -o '"expected_sync_stages":[[:space:]]*\[[^]]*\]' "$golden" |
        sed 's/.*\[//; s/\]//' | tr -d ' ' | tr ',' ' ' || true)"
    if [ -n "$expected_stages" ]; then
        actual_stages="$(grep -o '"sync_stages": [0-9]*' "$out/cdc_report.json" |
            sed 's/.*: //' | tr '\n' ' ' | sed 's/ $//' || true)"
        if [ "$actual_stages" != "$expected_stages" ]; then
            echo "FAIL: ${name} expected sync_stages '${expected_stages}', got '${actual_stages}'"
            exit 1
        fi
    fi

    # Optional "expected_sva_ids": [...] lists every crossing's single
    # sva_assertion_id in report order (the run adds --emit-sva), and
    # "expected_sva_text": [...] lines that must appear in the SVA file.
    # Values hold no double quotes.
    if [ ${#sva_args[@]} -gt 0 ]; then
        local expected_ids
        local actual_ids
        expected_ids="$(grep -o '"expected_sva_ids":[[:space:]]*\[[^]]*\]' "$golden" |
            grep -o '"[^"]*"' | tail -n +2 | tr -d '"' | tr '\n' ' ' || true)"
        actual_ids="$(grep -o '"sva_assertion_id": "[^"]*"' "$out/cdc_report.json" |
            sed 's/.*: "//; s/"$//' | tr '\n' ' ' || true)"
        if [ "$actual_ids" != "$expected_ids" ]; then
            echo "FAIL: ${name} expected sva_assertion_id(s) '${expected_ids}', got '${actual_ids}'"
            exit 1
        fi
        local text
        while IFS= read -r text; do
            [ -z "$text" ] && continue
            if ! grep -qF -- "$text" "$sva"; then
                echo "FAIL: ${name} SVA lacks '${text}'"
                exit 1
            fi
        done < <(grep -o '"expected_sva_text":[[:space:]]*\[[^]]*\]' "$golden" |
            grep -o '"[^"]*"' | tail -n +2 | tr -d '"' || true)
    fi

    echo "PASS: ${name}"
}

check_fixture "01_no_crossing" "single_domain"
check_fixture "02_missing_sync" "missing_sync"
check_fixture "03_two_ff_sync" "two_ff_sync"
check_fixture "04_three_ff_sync" "three_ff_sync"
check_fixture "05_comb_before_sync" "comb_before_sync"
check_fixture "06_submodule_sync" "submodule_sync"
check_fixture "07_handshake_req_ack" "handshake_req_ack"
check_fixture "08_gray_fifo_ptr" "gray_fifo_ptr"
check_fixture "09_pulse_sync" "pulse_sync"
check_fixture "10_naming_no_false_clock" "naming_no_false_clock"
check_fixture "11_sdc_async_groups" "sdc_async_groups"
check_fixture "12_multi_crossing_mixed" "multi_crossing_mixed"
check_fixture "13_three_domain_chain" "three_domain_chain"
check_fixture "14_single_ff_only" "single_ff_only"
check_fixture "15_bus_cdc_no_gray" "bus_cdc_no_gray"
check_fixture "16_comb_between_domains" "comb_between_domains"
check_fixture "17_reset_synchronizer" "reset_synchronizer"
check_fixture "18_internal_reset_cdc" "internal_reset_cdc"
check_fixture "19_missing_reset_sync" "missing_reset_sync"
check_fixture "20_fanout_mixed_sync" "fanout_mixed_sync"
check_fixture "21_clock_mux" "clock_mux"
check_fixture "22_two_level_submodule_sync" "two_level_submodule_sync"
check_fixture "23_packed_array_indexed" "packed_array_indexed"
check_fixture "24_genfor_module_sync" "genfor_module_sync"
check_fixture "25_nested_sync_clock_inherit" "nested_sync_clock_inherit"
check_fixture "26_genfor_in_wrapper_clock_inherit" "genfor_in_wrapper_clock_inherit"
check_fixture "27_neg_ac_cdc01_proper_sync" "neg_ac_cdc01_proper_sync"
check_fixture "28_neg_ac_cdc02_clean_path" "neg_ac_cdc02_clean_path"
check_fixture "29_neg_ac_cdc03_distinct_pairs" "neg_ac_cdc03_distinct_pairs"
check_fixture "30_neg_ac_cdc06_synced_reset" "neg_ac_cdc06_synced_reset"
check_fixture "31_parameter_type_genfor_sync" "parameter_type_genfor_sync"
check_fixture "32_neg_ac_cdc04_single_bit" "neg_ac_cdc04_single_bit"
check_fixture "33_always_comb_sync_chain" "always_comb_sync_chain"
check_fixture "34_neg_ac_cdc05_safe_mux_cell" "neg_ac_cdc05_safe_mux_cell"
check_fixture "35_neg_ac_cdc05_sdc_clock_mux" "neg_ac_cdc05_sdc_clock_mux"
check_fixture "36_v2005_reg_port_chain" "v2005_reg_port_chain"
check_fixture "37_concat_lhs_sync_chain" "concat_lhs_sync_chain"
check_fixture "38_neg_cross_inst_missing_2nd_stage" "neg_cross_inst_missing_2nd_stage"
check_fixture "39_macro_gated_sync" "macro_gated_sync"
check_fixture "40_neg_macro_gated_no_sync" "neg_macro_gated_no_sync"
check_fixture "41_param_reset_2sync" "param_reset_2sync"
check_fixture "42_neg_param_reset_no_sync" "neg_param_reset_no_sync"
check_fixture "43_clk_unify_no_sdc" "clk_unify_no_sdc"
check_fixture "44_neg_clk_unify_single_domain" "neg_clk_unify_single_domain"
check_fixture "45_hier_ref_xdom" "hier_ref_xdom"
check_fixture "46_neg_hier_ref_same_domain" "neg_hier_ref_same_domain"
check_fixture "47_gen_array_href_xdom" "gen_array_href_xdom"
check_fixture "48_neg_gen_array_same_domain" "neg_gen_array_same_domain"
check_fixture "49_gen_label_digit_medial" "gen_label_digit_medial"
check_fixture "50_multi_pattern_async_fifo" "multi_pattern_async_fifo"
check_fixture "51_gated_clock_low_sev" "gated_clock_low_sev"
check_fixture "52_neg_gen_label_digit_medial_same_domain" "neg_gen_label_digit_medial_same_domain"
check_fixture "53_neg_unused_module_flops" "unused_module_flops"
check_fixture "54_shift_sync_tail_flop" "shift_sync_tail_flop"
check_fixture "55_neg_deserializer_stage_count" "neg_deserializer_stage_count"
check_fixture "56_neg_enabled_reg_after_sync" "neg_enabled_reg_after_sync"
check_fixture "57_sync_clear_tail_sva" "sync_clear_tail_sva"
check_fixture "58_sync_clear_unstated_sva" "sync_clear_unstated_sva"
check_fixture "59_shared_sync_reset_sva" "shared_sync_reset_sva"
check_fixture "60_neg_last_write_override" "last_write_override"
check_fixture "61_case_loop_sync_chain" "case_loop_sync_chain"
check_fixture "62_case_loop_missing_sync" "case_loop_missing_sync"
check_fixture "63_xor_uart_capture" "xor_uart_capture"
check_fixture "64_xor_boundary_logic" "xor_boundary_logic"
check_fixture "65_xor_comb_unsynced" "xor_comb_unsynced"
check_fixture "66_xor_port_expr_sync" "xor_port_expr_sync"
check_fixture "67_neg_struct_member_override" "struct_member_override"
check_fixture "68_neg_bus_slice_domains" "bus_slice_domains"
check_fixture "69_bus_slice_sync" "bus_slice_sync"
check_fixture "70_xor_comb_netdecl_func" "xor_comb_netdecl_func"
check_fixture "func_body_read" "func_body_read"
check_fixture "neg_func_body_read" "neg_func_body_read"
check_fixture "task_output_read" "task_output_read"
check_fixture "func_logic_sync" "func_logic_sync"
check_fixture "func_index_arg" "func_index_arg"
check_fixture "task_split_outputs" "task_split_outputs"
check_fixture "task_branch_outputs" "task_branch_outputs"
check_fixture "task_inout_read" "task_inout_read"
check_fixture "71_neg_generate_scope_nets" "generate_scope_nets"
check_fixture "72_neg_generate_loop_same_names" "generate_loop_same_names"
check_fixture "73_generate_loop_same_names_xdom" "generate_loop_same_names_xdom"
check_fixture "74_generate_written_var_xdom" "generate_written_var_xdom"
check_fixture "75_generate_self_written_var_xdom" "generate_self_written_var_xdom"

echo "=== All CDC golden tests passed ==="
