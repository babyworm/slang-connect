#include "AnalysisEngine.h"
#include "ConnRunner.h"
#include "CompilationSession.h"
#include "ConnectionFilters.h"
#include "CommonCli.h"
#include "ConnRunnerUtils.h"
#include "JsonReport.h"
#include "SourceTextScanner.h"

#include <algorithm>
#include <filesystem>
#include <fmt/core.h>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

void connect::printConnUsage() {
    const std::string usage =
        std::string("svlens conn v") + SVLENS_VERSION +
        " -- Module interconnect verification and analysis\n\n"
        "Usage:\n"
        "  " +
        commoncli::usageLine("conn") +
        "\n\n"
        "Required:\n"
        "  --top <module>                 Top-level module name\n"
        "  <SV_FILES...> / -f / -F        SystemVerilog sources or filelists\n\n"
        "Common:\n"
        "  -o, --output <dir>             Output directory (default: ./connect_reports/)\n"
        "  --format <fmt>                 json|md|csv|table|dot|html|all (default: all)\n"
        "  -q, --quiet                    Write the reports but print only a one-line summary\n"
        "  -h, --help                     Show this help\n"
        "  --version                      Show version\n"
        "  " +
        commoncli::passThroughNote() +
        "\n\n"
        "Default checks (use --no-* to disable):\n"
        "  --no-check-width        Disable width mismatch checking\n"
        "  --no-check-type         Disable type mismatch checking\n"
        "  --no-check-dangling     Disable dangling output checking\n"
        "  --no-check-undriven     Disable undriven input checking\n\n"
        "Optional checks (off by default):\n"
        "  --check-protocol        Protocol completeness of flat AXI4 / AXI4-Lite / AXI-Stream / AHB / APB ports\n"
        "  --check-synth           Latch-inference checking: a register-file latch (clocked partial write,\n"
        "                          combinational read) is an ERROR; an incomplete always_comb assignment is a WARN\n"
        "  --check-convention      Naming convention checking (built-in i_/o_/u_ prefix rules)\n"
        "  --convention <file>     Convention rules YAML (implies --check-convention; keys below)\n"
        "  --user-rules <file>     Register YAML name checkers\n"
        "  --expect <file>         Expected/forbidden connectivity spec (YAML: expected:/forbidden: from/to)\n"
        "  --check-clock-reset     Print clock/reset topology (stdout only; not in reports or the exit code)\n"
        "  --depth <n>             Instance levels below --top: 0 = direct children only (default: -1, unlimited)\n\n"
        "Filtering:\n"
        "  --ignore-tie-off        Exclude ports tied to compile-time constants\n"
        "  --ignore-nc             Exclude ports named as no-connect / unused\n"
        "  --waiver <file>         YAML waiver file (format below); waived issues never count toward\n"
        "                          the exit code and stay in connect_report.json under waived_issues;\n"
        "                          entries that match no issue are warned about and listed in unused_waivers\n\n"
        "Waivers (--waiver YAML; unknown keys and unknown types are errors):\n"
        "  waivers:\n"
        "    - pattern: \"soc_top.u_dbg.*\"   glob over the issue's 'port' locator (port path, or file:line)\n"
        "      type: DANGLING_OUTPUT        '*', a rule_id (convention rule or --user-rules checker), or one of\n"
        "                                   WIDTH_MISMATCH, TYPE_MISMATCH, DANGLING_OUTPUT, UNDRIVEN_INPUT,\n"
        "                                   PROTOCOL_INCOMPLETE, CONVENTION, EXPECT_MISSING,\n"
        "                                   EXPECT_FORBIDDEN, SYNTH_RISK\n"
        "      reason: \"debug-only port\"    optional: id, owner, date (all copied into waived_issues)\n"
        "  Use 'source: <exact locator>' instead of 'pattern' for an exact match.\n"
        "  Inline: '// svlens: waive <TYPE> path=<port path> reason: <text>' on (or on the line above)\n"
        "  the declaration of the issue's port -- for connection issues, the driving output port.\n\n"
        "Tracing:\n"
        "  --trace <pattern>       Print fan-out and fan-in of ports matching a glob (stdout only). Through an\n"
        "                          instance it follows the ports that can depend on (or feed) the port reached\n\n"
        "Comparison and CI gating:\n"
        "  --diff <file>           Compare connections and issues against a baseline connect_report.json;\n"
        "                          printed and written to connect_report.json under \"diff\"\n"
        "  --fail-on <level>       error|warn|info|none: only active issues at or above this severity\n"
        "                          count toward the exit code (default: info = all; none = never)\n"
        "  --fail-on-diff          With --diff: each added/removed/changed connection and each new\n"
        "                          issue also counts toward the exit code\n\n"
        "Convention YAML keys (--convention; unknown keys and wrong value types are errors):\n"
        "  input_prefix, output_prefix, instance_prefix   prefixes (default i_, o_, u_; \"\" disables)\n"
        "  input_suffix, output_suffix, inout_suffix      comma-separated suffix alternates, e.g. \"_o,_po\"\n"
        "  clock_pattern, reset_pattern, parameter_case_pattern, typedef_suffix_pattern   regexes\n"
        "  active_low_suffix                              e.g. \"_n\"\n"
        "  lowercase_port_names, reject_digit_only_suffix true|false\n"
        "  reg_output_suffix: \"_q\"                        always_ff registers must end in _q/_q<n>\n"
        "  comb_input_suffix: \"_d\"                        each <base>_q register needs a <base>_d driver\n"
        "  require_sized_literals                         true|false: flag unsized literals other than 0/1\n"
        "  prohibit_legacy_always, prohibit_anonymous_enums, prohibit_two_state_types,\n"
        "  require_named_generate_blocks, enforce_reset_style, require_unique_case,\n"
        "  require_case_default, prohibit_wildcard_port_connections   true|false: lowRISC RTL rules\n"
        "  max_line_length, prohibit_hard_tabs, prohibit_trailing_whitespace,\n"
        "  prohibit_multiple_modules_per_file, enforce_file_module_match   source-text / file rules\n"
        "  Only the i_/o_/u_ prefix rules are on by default; every other rule runs only when its\n"
        "  key is set. Example enabling all of them: examples/styles/lowrisc.yaml\n\n"
        "Outputs:\n"
        "  json  -> <output>/connect_report.json\n"
        "  md    -> <output>/connect_report.md\n"
        "  csv   -> <output>/connection_matrix.csv\n"
        "  dot   -> <output>/connectivity.dot\n"
        "  html  -> <output>/connect_report.html\n"
        "  table -> stdout issue table and Interface Summary (no files)\n"
        "  all   -> every file above plus the stdout table\n\n"
        "Examples:\n"
        "  svlens conn design.sv --top my_top\n"
        "  svlens conn -F rtl/filelist.f --top soc_top --format all -o reports\n"
        "  svlens conn design.sv --top my_top --check-protocol --check-convention\n"
        "  svlens conn design.sv --top my_top --trace \"*.u_cpu.o_addr\"\n"
        "  svlens conn -F rtl/filelist.f --top soc_top --format json -o reports -q --fail-on error\n"
        "  svlens conn -F rtl/filelist.f --top soc_top --diff baseline/connect_report.json \\\n"
        "      --fail-on none --fail-on-diff --format json -o reports\n\n"
        "Exit Codes:\n"
        "  0       No counted findings\n"
        "  1-254   Number of counted findings, capped at 254: active issues at or above --fail-on,\n"
        "          plus diff changes with --fail-on-diff (waived issues never count)\n"
        "  255     Error: bad option or option value, missing/unreadable/malformed input file\n"
        "          (--waiver, --expect, --convention, --user-rules, --diff baseline),\n"
        "          compile/elaboration failure, or a report that could not be written\n\n"
        "Limitations:\n"
        "  Whole-interface / modport ports and procedural glue logic are only partially modeled.\n"
        "  --check-protocol only recognizes flat ports named <prefix>_<signal> (e.g. m_axi_awvalid);\n"
        "  SV interface/modport ports and suffix-style names (awvalid_o) are not checked.\n"
        "  Clock/reset analysis in conn mode is still heuristic and name-oriented, not full semantic domain analysis.\n\n"
        "Notes:\n"
        "  Use docs/schema/connect_report.md for the stable JSON contract.\n"
        "  Use 'svlens help all' for combined-run output behavior.\n"
        "  " +
        commoncli::productBoundaryNote() +
        "\n\n"
        "Docs:\n"
        "  " +
        commoncli::docsHint() + "\n\n";
    fmt::print("{}", usage);
}

// Parse our custom CLI args and return a cleaned argv for slang.
// Our custom args are removed so slang only sees what it understands.
connect::ConnCliOptions connect::parseConnArgs(int argc, const char* const* argv,
                                               std::vector<std::string>& compilationArgs) {
    ConnCliOptions opts;
    // slang prefixes its own command-line errors with this name.
    compilationArgs.push_back("svlens conn");

    auto fail = [&](std::string message) {
        if (opts.parseError.empty())
            opts.parseError = std::move(message);
    };
    // An invalid value ("--depth x") counts only when the command line has no
    // syntax error (a missing, empty or repeated value, ...) anywhere: cdc,
    // metrics and the 'svlens all' router check the syntax first too.
    std::string valueError;
    auto failValue = [&](std::string message) {
        if (valueError.empty())
            valueError = std::move(message);
    };
    std::string arg;                        // the option being parsed, as the user typed it
    std::optional<std::string> inlineValue; // its value when given as "--name=value"
    // A value given as "--name=value" is the value whatever it starts with.
    // Otherwise the next argument is the value unless it is missing or is
    // itself an option ("--format -o out" must not read "-o" as a format);
    // "--depth -1" still works.
    auto value = [&](int& i) -> std::optional<std::string> {
        std::string text;
        if (inlineValue) {
            text = *inlineValue;
        } else if (i + 1 >= argc || commoncli::looksLikeOption(argv[i + 1])) {
            fail(commoncli::missingValueError(arg));
            return std::nullopt;
        } else {
            text = argv[++i];
        }
        if (text.empty()) {
            fail(commoncli::emptyValueError(arg));
            return std::nullopt;
        }
        return text;
    };
    // Single-value options: the value first, then a repeat is rejected instead
    // of silently keeping the last (-o and --output are one option). cdc,
    // metrics and all check in this order too.
    std::set<std::string> seen;
    auto single = [&](int& i, std::string& dst) {
        auto v = value(i);
        if (!v)
            return;
        if (!seen.insert(arg == "-o" ? "--output" : arg).second) {
            fail(commoncli::duplicateOptionError(arg));
            return;
        }
        dst = *v;
    };

    // A flag given a value ("--quiet=1") is an error, as in cdc, metrics and all.
    auto flag = [&](bool& dst, bool value) {
        if (inlineValue)
            fail(commoncli::flagValueError(arg));
        dst = value;
    };

    for (int i = 1; i < argc; ++i) {
        arg = argv[i];
        inlineValue.reset();
        if (arg.starts_with("--")) {
            if (const auto eq = arg.find('='); eq != std::string::npos) {
                inlineValue = arg.substr(eq + 1);
                arg.erase(eq);
            }
        }
        // Options that take a value, then the flags.
        if (arg == "-o" || arg == "--output") {
            single(i, opts.outputDir);
        } else if (arg == "--top") {
            std::string top;
            single(i, top);
            if (!top.empty()) {
                opts.topModule = top;
                // Also pass --top to slang so it elaborates the correct top module
                compilationArgs.push_back("--top");
                compilationArgs.push_back(top);
            }
        } else if (arg == "--format") {
            single(i, opts.format);
        } else if (arg == "--waiver") {
            single(i, opts.waiverFile);
        } else if (arg == "--depth") {
            std::string text;
            single(i, text);
            if (!text.empty()) {
                if (auto error = commoncli::parseIntValue("--depth", text, -1, opts.depth); !error.empty())
                    failValue(std::move(error));
            }
        } else if (arg == "--convention") {
            single(i, opts.conventionFile);
            opts.checkConvention = true;
        } else if (arg == "--user-rules") {
            single(i, opts.userRulesFile);
        } else if (arg == "--expect") {
            single(i, opts.expectFile);
        } else if (arg == "--diff") {
            single(i, opts.diffFile);
        } else if (arg == "--fail-on") {
            single(i, opts.failOn);
        } else if (arg == "--trace") {
            single(i, opts.traceSignal);
        } else if (arg == "--help" || arg == "-h") {
            flag(opts.showHelp, true);
        } else if (arg == "--version") {
            flag(opts.showVersion, true);
        } else if (arg == "-q" || arg == "--quiet") {
            flag(opts.quiet, true);
        } else if (arg == "--no-check-width") {
            flag(opts.checkWidth, false);
        } else if (arg == "--no-check-type") {
            flag(opts.checkType, false);
        } else if (arg == "--no-check-dangling") {
            flag(opts.checkDangling, false);
        } else if (arg == "--no-check-undriven") {
            flag(opts.checkUndriven, false);
        } else if (arg == "--check-protocol") {
            flag(opts.checkProtocol, true);
        } else if (arg == "--check-synth") {
            flag(opts.checkSynth, true);
        } else if (arg == "--check-convention") {
            flag(opts.checkConvention, true);
        } else if (arg == "--check-clock-reset") {
            flag(opts.checkClockReset, true);
        } else if (arg == "--fail-on-diff") {
            flag(opts.failOnDiff, true);
        } else if (arg == "--ignore-tie-off") {
            flag(opts.ignoreTieOff, true);
        } else if (arg == "--ignore-nc") {
            flag(opts.ignoreNc, true);
        } else if (arg == "-f" || arg == "-F") {
            if (auto error = commoncli::passThroughFilelist(argc, argv, i, compilationArgs); !error.empty())
                fail(std::move(error));
        } else {
            // Pass through to slang as typed (SV files, -I, -D, --std=..., etc.)
            compilationArgs.push_back(argv[i]);
        }
    }
    if (opts.parseError.empty())
        opts.parseError = std::move(valueError);
    return opts;
}

// ===========================================================================
bool connect::validateConnOptions(const ConnCliOptions& opts) {
    if (!opts.parseError.empty()) {
        printConnError(opts.parseError);
        return false;
    }

    if (opts.topModule.empty()) {
        printConnError("--top <module> is required (see 'svlens help conn')");
        return false;
    }

    const std::vector<std::string> formats = {"json", "md", "csv", "table", "dot", "html", "all"};
    if (std::find(formats.begin(), formats.end(), opts.format) == formats.end()) {
        printConnError(commoncli::invalidChoiceError("--format", opts.format, formats));
        return false;
    }

    const std::vector<std::string> failOnLevels = {"error", "warn", "info", "none"};
    if (std::find(failOnLevels.begin(), failOnLevels.end(), opts.failOn) == failOnLevels.end()) {
        printConnError(commoncli::invalidChoiceError("--fail-on", opts.failOn, failOnLevels));
        return false;
    }

    if (opts.failOnDiff && opts.diffFile.empty()) {
        printConnError("--fail-on-diff requires --diff <baseline connect_report.json>");
        return false;
    }

    // Catch an -o that names an existing file before spending time on the
    // analysis; later write failures are still reported per report.
    if (opts.format != "table") {
        if (const auto conflict = commoncli::outputDirectoryConflict(opts.outputDir); !conflict.empty()) {
            printConnError(conflict);
            return false;
        }
    }
    return true;
}

bool connect::checkConnInputFiles(const ConnCliOptions& opts) {
    // In the order they are loaded, before any is read: a missing or
    // unreadable one (a directory, no permission) is worded as in every
    // mode, with the OS reason.
    const std::pair<const char*, const std::string*> inputFiles[] = {{"--user-rules", &opts.userRulesFile},
                                                                     {"--waiver", &opts.waiverFile},
                                                                     {"--expect", &opts.expectFile},
                                                                     {"--convention", &opts.conventionFile},
                                                                     {"--diff", &opts.diffFile}};
    for (const auto& [option, path] : inputFiles) {
        if (path->empty())
            continue;
        if (const auto error = commoncli::inputFileError(option, *path); !error.empty()) {
            printConnError(error);
            return false;
        }
    }
    return true;
}

namespace {

int runConnAnalysis(slang::ast::Compilation& compilation, const connect::ConnCliOptions& opts,
                    const connect::ConnInputs& inputs) {
    using namespace connect;
    ConnectionGraph graph;
    if (!buildConnectionGraph(compilation, opts, graph))
        return commoncli::kToolErrorExit;

    GraphFilterOptions filterOptions;
    filterOptions.ignoreTieOff = opts.ignoreTieOff;
    filterOptions.ignoreNc = opts.ignoreNc;
    graph = applyGraphFilters(graph, filterOptions);

    // US-39E / US-39F: source-text and file-naming checks run when
    // convention checking is enabled, with the already-validated rules.
    // Scope scanning to files that participate in the requested top so a
    // filelist with unrelated vendor IP does not produce INFOs.
    if (inputs.convention) {
        try {
            SourceTextScanner::scan(compilation, opts.topModule, *inputs.convention, graph);
        } catch (const std::exception& e) {
            printConnError(fmt::format("source-text convention scan failed: {}", e.what()));
            return commoncli::kToolErrorExit;
        }
    }

    std::vector<Issue> issues;
    try {
        issues = runConnCheckers(opts, graph, inputs);
    } catch (const std::exception& e) {
        printConnError(e.what());
        return commoncli::kToolErrorExit;
    }

    auto waiverResult = inputs.waivers.apply(issues, compilation.getSourceManager());
    for (const auto& unused : waiverResult.unused) {
        const auto label = unused.id.empty() ? fmt::format("#{}", unused.index) : unused.id;
        printConnWarning(
            fmt::format("--waiver '{}': waiver {} matched no issue; remove it or update its pattern/source/type",
                        opts.waiverFile, label));
    }

    ReportData reportData{opts.topModule, std::move(graph), std::move(waiverResult.active),
                          std::move(waiverResult.waived), std::move(waiverResult.unused)};
    reportData.sourceManager = compilation.getSourceManager();
    AnalysisEngine analysisEngine;
    reportData.analysis = analysisEngine.analyze(reportData);

    // The baseline was read before anything is written, so a baseline that
    // lives inside -o is compared before this run overwrites it.
    if (inputs.baseline)
        reportData.diff =
            ReportData::Diff{opts.diffFile, computeDiff(*inputs.baseline, diffInputFromReport(reportData))};

    // -o before anything is printed: a run that cannot write its reports exits
    // 255 without first showing the table and "No issues found." as if it passed.
    if (opts.format != "table") {
        if (const auto error = commoncli::createOutputDirectory(opts.outputDir); !error.empty()) {
            printConnError(error);
            return commoncli::kToolErrorExit;
        }
    }
    if (!generateConnReports(opts, reportData))
        return commoncli::kToolErrorExit;

    if (opts.quiet) {
        printConnSummaryLine(reportData);
    } else {
        printConnInterfaceSummary(opts, reportData);
        printConnDiff(reportData);
        if (opts.checkClockReset)
            printConnClockResetTopology(reportData);
        runConnSignalTrace(opts, reportData);
        if (opts.format != "table")
            fmt::print("\nReports written to: {}\n", opts.outputDir);
    }

    return commoncli::findingsExit(countConnFindings(opts, reportData));
}

} // namespace

int connect::runConnWithCompilation(slang::ast::Compilation& compilation, const ConnCliOptions& opts) {
    ConnInputs inputs;
    if (!loadConnInputs(opts, inputs))
        return commoncli::kToolErrorExit;
    return runConnAnalysis(compilation, opts, inputs);
}

int connect::runConnWithInputs(slang::ast::Compilation& compilation, const ConnCliOptions& opts,
                               const ConnInputs& inputs) {
    return runConnAnalysis(compilation, opts, inputs);
}

int runConnMain(int argc, char* argv[]) {
    std::vector<std::string> compilationArgs;
    auto opts = connect::parseConnArgs(argc, argv, compilationArgs);

    if (opts.showHelp) {
        connect::printConnUsage();
        return 0;
    }

    if (opts.showVersion) {
        fmt::print("svlens conn {}\n", SVLENS_VERSION);
        return 0;
    }

    if (!connect::validateConnOptions(opts) || !connect::checkConnInputFiles(opts))
        return commoncli::kToolErrorExit;

    // Fail on a bad input file before spending time on elaboration.
    connect::ConnInputs inputs;
    if (!connect::loadConnInputs(opts, inputs))
        return commoncli::kToolErrorExit;

    connect::CompilationSession session;
    std::string error;
    if (!session.compile(compilationArgs, &error)) {
        connect::printConnError(error);
        return commoncli::kToolErrorExit;
    }

    return runConnAnalysis(session.compilation(), opts, inputs);
}
