add_executable(svlens-tests
    TestUtils.cpp
    test_width_checker.cpp
    test_type_checker.cpp
    test_dangling_checker.cpp
    test_synthesizability_checker.cpp
    test_undriven_checker.cpp
    test_protocol_checker.cpp
    test_convention_checker.cpp
    test_checker_runner.cpp
    test_waiver_filter.cpp
    test_common_cli.cpp
    test_cli_parsers.cpp
    test_cdc_clock_database.cpp
    test_cdc_ast_utils.cpp
    test_cdc_clock_tree.cpp
    test_cdc_ff_classifier.cpp
    test_cdc_filelist.cpp
    test_cdc_edge_cases.cpp
    test_cdc_sdc_parser.cpp
    test_cdc_connectivity_crossing.cpp
    test_cdc_sync_verifier.cpp
    test_cdc_waiver.cpp
    test_cdc_clock_yaml.cpp
    test_cdc_report_generator.cpp
    test_conn_runner.cpp
    test_cdc_runner.cpp
    test_clock_database.cpp
    test_clock_tree.cpp
    test_clock_yaml.cpp
    test_connectivity_and_crossing.cpp
    test_corner_cases.cpp
    test_coverage_gaps.cpp
    test_edge_cases.cpp
    test_ff_classifier.cpp
    test_fifo_depth.cpp
    test_filelist.cpp
    test_final_features.cpp
    test_golden_reference.cpp
    test_integration_fixtures.cpp
    test_inter_module_e2e.cpp
    test_issue_fixes.cpp
    test_phase2_hierarchy.cpp
    test_phase3_advanced.cpp
    test_phase4_usability.cpp
    test_remaining_features.cpp
    test_report_generator.cpp
    test_sdc_parser.cpp
    test_spyglass_rules.cpp
    test_sync_patterns.cpp
    test_sync_verifier.cpp
    test_reports.cpp
    test_compilation_session.cpp
    test_extractor.cpp
    test_connection_filters.cpp
    test_fixture_resolution.cpp
    test_integration_advanced.cpp
    test_dot_report.cpp
    test_html_report.cpp
    test_graph_diff.cpp
    test_expect_checker.cpp
    test_clock_reset.cpp
    test_interface_grouper.cpp
    test_trace_engine.cpp
    test_analysis_engine.cpp
    test_glob_util.cpp
    test_conn_runner_utils.cpp
)
target_link_libraries(svlens-tests PRIVATE svlens-conn-lib svlens-cdc-lib Catch2::Catch2WithMain)
target_compile_definitions(svlens-tests PRIVATE
    TEST_SV_DIR="${CMAKE_CURRENT_SOURCE_DIR}/sv"
    TEST_CDC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/cdc/basic"
    TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    SOURCE_DIR="${CMAKE_SOURCE_DIR}")
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/test_waivers.yaml DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/waiver_integration.yaml DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/expected_conn.yaml DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/sv DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/basic DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/golden DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
include(CTest)
include(Catch)
catch_discover_tests(svlens-tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_test(NAME integration_shell
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_integration.sh $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME integration_svlens
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_svlens_integration.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME integration_cdc_golden
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_golden.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME install_smoke
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_install_smoke.sh
            $<TARGET_FILE:svlens>
            ${CMAKE_BINARY_DIR}
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(install_smoke PROPERTIES RUN_SERIAL TRUE)

add_test(NAME help_contract
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_help_contract.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME schema_contract
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_schema_contract.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_determinism
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_determinism.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_features
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_features.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_errors
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_errors.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_normalization
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_normalization.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_source_loc
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_source_loc.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME metrics_lhs_concat_for_loop
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_lhs_concat_for_loop.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME report_convert
    COMMAND python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/tests
            -p test_report_convert.py
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME python_api
    COMMAND ${CMAKE_COMMAND} -E env "SVLENS_BINARY=$<TARGET_FILE:svlens>"
            python3 -B -m unittest discover -s ${CMAKE_SOURCE_DIR}/python/tests
            -p test_api.py
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME cross_references
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_cross_references.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME user_rules
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_user_rules.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: frontend ---
add_test(NAME frontend_inputs
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_frontend_inputs.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: conn ---
add_test(NAME conn_bit_paths
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_bit_paths.py $<TARGET_FILE:svlens>)
foreach(check clock_rules clock_constraints reset_rules reconvergence)
    add_test(NAME cdc_${check}
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_${check}.py $<TARGET_FILE:svlens>)
endforeach()
add_test(NAME cdc_boundaries
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_boundaries.py $<TARGET_FILE:svlens>)
add_test(NAME cdc_structural
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_structural.py $<TARGET_FILE:svlens>)
add_test(NAME cdc_gates
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_gates.py $<TARGET_FILE:svlens>)
add_test(NAME conn_cli_contract
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_conn_cli.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: cdc ---
# Usage-review regressions: Catch2 unit cases plus CLI exit-code/IO checks.
target_sources(svlens-tests PRIVATE test_cdc_usage_parsers.cpp test_cdc_usage_analysis.cpp test_cdc_usage_reports.cpp)
add_test(NAME cdc_cli_usage
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_cli_usage.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: metrics-cli ---
# Baseline parser/diff and metrics option parsing. Built from the two
# sources it needs so it stays light next to svlens-tests.
add_executable(svlens-metrics-unit-tests
    test_metrics_baseline_diff.cpp
    ${CMAKE_SOURCE_DIR}/src/metrics/BaselineDiff.cpp
    ${CMAKE_SOURCE_DIR}/src/CommonCli.cpp)
target_include_directories(svlens-metrics-unit-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(svlens-metrics-unit-tests PRIVATE SVLENS_VERSION="${PROJECT_VERSION}")
target_link_libraries(svlens-metrics-unit-tests PRIVATE ${FMT_TARGET} Catch2::Catch2WithMain)
catch_discover_tests(svlens-metrics-unit-tests)

add_test(NAME metrics_baseline
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_baseline.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: integrations ---
# VS Code extension tests use node:test (Node 18+) and a fake vscode module;
# they are registered only when a suitable node is available.
find_program(SVLENS_NODE_EXECUTABLE node)
if(SVLENS_NODE_EXECUTABLE)
    execute_process(COMMAND ${SVLENS_NODE_EXECUTABLE} --version
                    OUTPUT_VARIABLE _svlens_node_version
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    string(REGEX REPLACE "^v([0-9]+).*$" "\\1" _svlens_node_major "${_svlens_node_version}")
    if(_svlens_node_major MATCHES "^[0-9]+$" AND _svlens_node_major GREATER_EQUAL 18)
        add_test(NAME vscode_extension
            COMMAND ${SVLENS_NODE_EXECUTABLE} --test vscode/test/report.test.js
                    vscode/test/extension.test.js
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    endif()
endif()

# --- lane: packaging ---
# Installs the build tree and runs scripts/package-release.sh; RUN_SERIAL
# because install_smoke reconfigures the same build dir via `make install`.
add_test(NAME packaging
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_packaging.sh
            $<TARGET_FILE:svlens>
            ${CMAKE_BINARY_DIR}
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(packaging PROPERTIES RUN_SERIAL TRUE)

# --- lane: all-mode ---
# test_common_cli.cpp checks the all-mode router against the real metrics
# parser, whose header-only help needs the version string.
target_compile_definitions(svlens-tests PRIVATE SVLENS_VERSION="${PROJECT_VERSION}")
add_test(NAME all_mode
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_all_mode.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: metrics-extractor ---
# Exact-number cone extraction checks (hierarchical roots, inline always_ff,
# port links, loops, muxes, depth, normalization, unsupported reporting).
add_test(NAME metrics_extraction
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_extraction.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: cdc-sync ---
# Flop-chain SVA ids against sync_stages on the SVA fixtures; the Verilator
# simulation in the same script stays optional (make test-sva-sim).
add_test(NAME cdc_sva_labels
    COMMAND python3 -B ${CMAKE_CURRENT_SOURCE_DIR}/test_cdc_sva_sim.py --labels-only
            --svlens $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: wording-final ---
# One wording per command-line error (repeated option, missing or empty
# value, unknown option, unusable input file, -o naming a file, missing --top)
# in conn, cdc, metrics and all: exit 255, one error line, nothing written.
add_test(NAME cli_wording
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_cli_wording.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --- lane: metrics-fn ---
# Design-wide function-inlining budget: 64 calls of an exponential function
# stay under 1 GiB peak RSS (about 600 MB, 15 s), and 64 CRC calls stay
# exact.
add_test(NAME metrics_inline_budget
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_inline_budget.sh
            $<TARGET_FILE:svlens>
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
if(_svlens_all_cxx_flags MATCHES "fsanitize=address")
    set_tests_properties(metrics_inline_budget PROPERTIES ENVIRONMENT SVLENS_TEST_ASAN=1)
endif()
