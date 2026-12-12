#pragma once

#include "CommonCli.h"

#include <fmt/core.h>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace metrics {

struct MetricsCliOptions {
    std::string topModule;
    std::string outputDir = "./metrics_reports";
    std::string format = "json"; // json | md | all ("both" is an alias of "all")
    std::string roots = "all"; // outputs | ffd | all
    int maxDepth = 65536;      // logic levels; far above --max-for-unroll chains
    bool normalizeBitLanes = true;
    int laneMinWidth = 2;
    int maxForUnroll = 1024;
    int topK = 0; // 0 = all roots
    std::string baselineFile;
    bool failOnRegression = false;
    bool emitCones = false;
    bool emitRawGraph = false;
    bool quiet = false;
    bool showHelp = false;
    bool showVersion = false;
    std::string parseError; // first command-line error; empty when the arguments parsed
};

inline bool wantsJsonReport(const MetricsCliOptions& opts) {
    return opts.format == "json" || opts.format == "all" || opts.format == "both";
}

inline bool wantsMarkdownReport(const MetricsCliOptions& opts) {
    return opts.format == "md" || opts.format == "all" || opts.format == "both";
}

inline void printMetricsError(std::string_view message) {
    fmt::print(stderr, "svlens metrics: error: {}\n", message);
}

inline void printMetricsWarning(std::string_view message) {
    fmt::print(stderr, "svlens metrics: warning: {}\n", message);
}

inline void printMetricsUsage() {
    const std::string usage =
        std::string("svlens metrics v") + SVLENS_VERSION +
        " -- RTL transformation complexity analysis\n\n"
        "Usage:\n"
        "  " +
        commoncli::usageLine("metrics") +
        "\n\n"
        "Required:\n"
        "  --top <module>                 Top-level module name\n"
        "  <SV_FILES...> / -f / -F        SystemVerilog sources or filelists\n\n"
        "Common:\n"
        "  -o, --output <dir>             Output directory (default: ./metrics_reports)\n"
        "  --format json|md|all           Report format (default: json; 'both' = all)\n"
        "  -q, --quiet                    Print only the summary lines; reports are still written\n"
        "  -h, --help                     Show this help\n"
        "  --version                      Show version\n"
        "  " +
        commoncli::passThroughNote() +
        "\n\n"
        "Metrics-specific:\n"
        "  --roots outputs|ffd|all        Root selection (default: all)\n"
        "  --max-depth <N>                Cut cones more than N logic levels deep, N >= 1\n"
        "                                 (default: 65536)\n"
        "  --normalize-bit-lanes          Enable repeated bit-lane normalization (default)\n"
        "  --no-normalize-bit-lanes       Disable repeated bit-lane normalization\n"
        "  --lane-min-width <N>           Minimum width for lane grouping, N >= 1 (default: 2)\n"
        "  --max-for-unroll <N>           Max for-loop unroll iterations, N >= 1 (default: 1024)\n"
        "  --emit-cones                   Include per-root cone detail (JSON report only)\n"
        "  --emit-raw-graph               Include the raw transform graph (JSON report only)\n"
        "  --topk <N>                     List only the N most complex roots; summary and\n"
        "                                 analysis still cover every root (default: all)\n"
        "  --baseline <file>              Compare against a previous metrics_report.json\n"
        "  --fail-on-regression           Exit 2 when any root regresses vs --baseline\n\n"
        "Baseline comparison:\n"
        "  Roots are matched by root_kind and root_id. A matched root regresses when its\n"
        "  raw transform count or logic depth grows, or when it becomes approximate (its\n"
        "  counts are lower bounds now). A new root regresses when its raw transform\n"
        "  count is above 0. Shrinking and removed roots are improvements, but a root\n"
        "  approximate in both runs is compared by lower bounds: it can regress, never\n"
        "  improve, and the gate cannot prove it unchanged.\n"
        "  The baseline may be a file or a pipe, for example\n"
        "  --baseline <(git show origin/main:reports/metrics_report.json).\n"
        "  It must be a complete metrics_report.json: a missing, unreadable or\n"
        "  non-metrics file, a device, a report written with --topk, or one written for\n"
        "  another --top or with a different --roots, --max-depth, --max-for-unroll,\n"
        "  --lane-min-width or bit-lane normalization is an error. A baseline written\n"
        "  by another svlens version is compared with a warning, as is one that does\n"
        "  not record those options (written before svlens recorded them; they are\n"
        "  not checked).\n\n"
        "Outputs:\n"
        "  <output>/metrics_report.json   Transformation complexity report (--format json|all)\n"
        "  <output>/metrics_report.md     Markdown summary with baseline diff (--format md|all)\n\n"
        "Examples:\n"
        "  svlens metrics design.sv --top my_top\n"
        "  svlens metrics --top soc_top rtl/top.sv --format all --roots outputs\n"
        "  svlens metrics -F rtl/filelist.f --top soc_top -o reports --emit-cones\n"
        "  svlens metrics -F rtl/filelist.f --top soc_top --baseline prev/metrics_report.json \\\n"
        "      --fail-on-regression\n\n"
        "Exit Codes:\n"
        "  0    Analysis completed (no regression, or --fail-on-regression not given).\n"
        "  2    A root regressed vs --baseline and --fail-on-regression was given.\n"
        "  255  Error: bad option or value, unusable --baseline, compile failure, or\n"
        "       report write failure. Nothing is analyzed or written after a usage error.\n\n"
        "Limitations:\n"
        "  Cones follow continuous assigns, input/output/inout port connections (also\n"
        "  of instance arrays; an inout connected to a concatenation is linked slice by\n"
        "  slice), generate blocks, always_comb / always @* / always @(a or b),\n"
        "  always_ff / always @(edge) blocks: if/else and casez/casex become mux chains,\n"
        "  a case whose items are distinct constants one N-input mux, and for loops\n"
        "  with elaboration-time bounds are unrolled up to --max-for-unroll iterations.\n"
        "  Function calls are inlined when the function has only input arguments,\n"
        "  returns only at its end, assigns only its own variables (also through the\n"
        "  subroutines it calls) and is declared in the calling module, a package or\n"
        "  $unit (not in an interface); one outermost call inlines at most 65536 nodes\n"
        "  and calls, and the whole design at most 524288; later calls are not inlined\n"
        "  (unsupported kind inline_budget). A call that is not inlined depends on its\n"
        "  arguments and on the signals its body reads; an interface subroutine reads\n"
        "  the interface instance's signals.\n"
        "  A task or function called as a statement that writes no signal is ignored.\n"
        "  A function variable that every path assigns, whole or by parts that together\n"
        "  cover it (a default followed by a conditional override), stays exact; bits\n"
        "  that some path leaves unassigned make the root approximate (function_call:\n"
        "  'function F inlined approximately: it reads F.V before writing it').\n"
        "  A register's ff_d root is named after the register: a '<=' target of a\n"
        "  register block, or an '=' target whose held value is read. A synchronous\n"
        "  reset or an enable is a mux select; an asynchronous reset branch is not part\n"
        "  of the cone. Variables of unnamed begin/end blocks are named\n"
        "  unnamedblk<N>.<var>.\n"
        "  raw_node_count counts nodes as written: a case of distinct constant items is\n"
        "  one mux node however many items it has, while the same mux written as nested\n"
        "  ?: is one node per ?:. logic_depth_est and gate_cost_proxy are the same for\n"
        "  both forms.\n"
        "  logic_depth_est counts logic levels only (an N-input mux counts ceil(log2 N));\n"
        "  wiring (assigns, port connections, selects, concatenations, casts) adds none.\n"
        "  --max-depth N counts the same levels: logic more than N levels from the root\n"
        "  is cut, so a long unrolled chain needs a limit above its depth.\n"
        "  normalized_transform_count collapses nodes that differ only in bit-lane or\n"
        "  generate/instance-array index, when no lane reads another lane's result: a\n"
        "  serial chain built with generate does not collapse, and separately named\n"
        "  instances do not either. analysis.repeated_lane_groups is the sum of the\n"
        "  roots' repeated_lane_group_count.\n"
        "  Approximate (lower-bound) cones: calls of functions that are not inlined,\n"
        "  system functions and task calls, always_latch, while/repeat/foreach loops,\n"
        "  for loops over --max-for-unroll or with run-time bounds, a sensitivity list\n"
        "  that misses a signal the block reads, reads through interface ports or\n"
        "  hierarchical references (a constant part or packed-struct field select reads\n"
        "  only that part; writes through them are linked to the signal they name),\n"
        "  unpacked struct members, inout nets that cannot be linked slice by slice, and\n"
        "  cones cut by --max-depth (kind depth_limit). Every approximate root is named\n"
        "  by an unsupported[] entry; its examples give file:line and the affected\n"
        "  roots.\n\n"
        "Notes:\n"
        "  Run 'svlens help conn' or 'svlens help cdc' for other analysis modes.\n"
        "  Schema: docs/schema/metrics_report.md\n\n";
    fmt::print("{}", usage);
    fmt::print("Docs:\n  {}\n\n", commoncli::docsHint());
}

inline MetricsCliOptions parseMetricsArgs(int argc, const char* const* argv,
                                          std::vector<std::string>& compilationArgs) {
    MetricsCliOptions opts;
    compilationArgs.clear();
    compilationArgs.push_back("svlens metrics"); // CompilationSession names the mode in errors

    // Options that take exactly one value, by canonical name. Each may be
    // given once; the alias -o maps to --output.
    struct IntOption {
        int* dest;
        int minValue;
    };
    const std::map<std::string_view, IntOption> intOptions = {
        {"--max-depth", {&opts.maxDepth, 1}},
        {"--lane-min-width", {&opts.laneMinWidth, 1}},
        {"--topk", {&opts.topK, 1}},
        {"--max-for-unroll", {&opts.maxForUnroll, 1}},
    };
    const std::map<std::string_view, std::string*> stringOptions = {
        {"--output", &opts.outputDir}, {"--top", &opts.topModule},         {"--format", &opts.format},
        {"--roots", &opts.roots},      {"--baseline", &opts.baselineFile},
    };
    std::set<std::string, std::less<>> given; // value options seen so far

    auto fail = [&opts](std::string message) {
        if (opts.parseError.empty())
            opts.parseError = std::move(message);
    };
    // An invalid number ("--topk 0") counts only when the command line has no
    // syntax error (a missing, empty or repeated value, ...) anywhere: conn,
    // cdc and the 'svlens all' router check the syntax first too.
    std::string valueError;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        // "--name=value": the value of a value option, whatever it starts
        // with; an error for a flag. Anything else reaches slang as typed.
        std::optional<std::string_view> inlineValue;
        if (arg.starts_with("--")) {
            if (const auto eq = arg.find('='); eq != std::string_view::npos) {
                inlineValue = arg.substr(eq + 1);
                arg = arg.substr(0, eq);
            }
        }
        auto flag = [&](bool& dst, bool value) {
            if (inlineValue)
                fail(commoncli::flagValueError(arg));
            dst = value;
        };
        std::string_view name = (arg == "-o") ? std::string_view("--output") : arg;

        auto intIt = intOptions.find(name);
        auto strIt = stringOptions.find(name);
        if (intIt != intOptions.end() || strIt != stringOptions.end()) {
            const bool numeric = intIt != intOptions.end();
            // A value given as "--name=value" is the value whatever it starts
            // with. Otherwise the next argument is the value unless it is an
            // option itself ("--topk -2" is a value, and then rejected as
            // below 1). Then, as in conn, cdc and all: empty, repeated, valid.
            std::string_view value;
            if (inlineValue) {
                value = *inlineValue;
            } else if (i + 1 >= argc || commoncli::looksLikeOption(argv[i + 1])) {
                fail(commoncli::missingValueError(arg));
                continue;
            } else {
                value = argv[++i];
            }
            if (value.empty()) {
                fail(commoncli::emptyValueError(arg));
                continue;
            }
            if (!given.emplace(std::string(name)).second) {
                fail(commoncli::duplicateOptionError(arg));
                continue;
            }
            if (numeric) {
                auto error = commoncli::parseIntValue(arg, value, intIt->second.minValue, *intIt->second.dest);
                if (!error.empty() && valueError.empty())
                    valueError = std::move(error);
            } else {
                *strIt->second = std::string(value);
                if (name == "--top") {
                    compilationArgs.push_back("--top");
                    compilationArgs.push_back(opts.topModule);
                }
            }
            continue;
        }

        commoncli::BasicCliState basic;
        if (commoncli::consumeBasicCliArg(arg, basic)) {
            if (basic.showHelp)
                flag(opts.showHelp, true);
            if (basic.showVersion)
                flag(opts.showVersion, true);
            continue;
        }
        if (arg == "-q" || arg == "--quiet") {
            flag(opts.quiet, true);
            continue;
        }
        if (arg == "--normalize-bit-lanes") {
            flag(opts.normalizeBitLanes, true);
            continue;
        }
        if (arg == "--no-normalize-bit-lanes") {
            flag(opts.normalizeBitLanes, false);
            continue;
        }
        if (arg == "--fail-on-regression") {
            flag(opts.failOnRegression, true);
            continue;
        }
        if (arg == "--emit-cones") {
            flag(opts.emitCones, true);
            continue;
        }
        if (arg == "--emit-raw-graph") {
            flag(opts.emitRawGraph, true);
            continue;
        }
        if (arg == "-f" || arg == "-F") {
            if (auto error = commoncli::passThroughFilelist(argc, argv, i, compilationArgs); !error.empty())
                fail(std::move(error));
            continue;
        }

        compilationArgs.push_back(std::string(argv[i])); // as typed: "--std=1800-2017" stays whole
    }

    if (opts.parseError.empty())
        opts.parseError = std::move(valueError);
    return opts;
}

// Reports the first usage error in the options or -o as "svlens metrics:
// error: ..." and returns false; prints warnings for flags that the chosen
// --format cannot carry. checkMetricsInputFiles comes next.
[[nodiscard]] inline bool validateMetricsOptions(const MetricsCliOptions& opts) {
    if (!opts.parseError.empty()) {
        printMetricsError(opts.parseError);
        return false;
    }
    if (opts.topModule.empty()) {
        printMetricsError("--top <module> is required (see 'svlens help metrics')");
        return false;
    }
    if (opts.roots != "outputs" && opts.roots != "ffd" && opts.roots != "all") {
        printMetricsError(commoncli::invalidChoiceError("--roots", opts.roots, {"outputs", "ffd", "all"}));
        return false;
    }
    if (!wantsJsonReport(opts) && !wantsMarkdownReport(opts)) {
        printMetricsError(commoncli::invalidChoiceError("--format", opts.format, {"json", "md", "all"}));
        return false;
    }
    if (opts.failOnRegression && opts.baselineFile.empty()) {
        printMetricsError("--fail-on-regression requires --baseline <metrics_report.json>");
        return false;
    }
    // As in conn and cdc: an -o that cannot be a directory stops the run
    // before anything is read or compiled.
    if (const auto conflict = commoncli::outputDirectoryConflict(opts.outputDir); !conflict.empty()) {
        printMetricsError(conflict);
        return false;
    }
    if (!wantsJsonReport(opts)) {
        for (auto [flag, used] :
             {std::pair{"--emit-cones", opts.emitCones}, std::pair{"--emit-raw-graph", opts.emitRawGraph}}) {
            if (used)
                printMetricsWarning(fmt::format("{} detail is written only to metrics_report.json; --format md "
                                                "leaves it out (use --format all)",
                                                flag));
        }
    }
    return true;
}

// Then the input file: missing or unreadable (a directory, no permission) is
// worded as in every mode, with the OS reason; its content is checked when
// the baseline is loaded. 'svlens all' checks every analysis's options first.
[[nodiscard]] inline bool checkMetricsInputFiles(const MetricsCliOptions& opts) {
    if (opts.baselineFile.empty())
        return true;
    if (const auto error = commoncli::inputFileError("--baseline", opts.baselineFile); !error.empty()) {
        printMetricsError(error);
        return false;
    }
    return true;
}

} // namespace metrics

int runMetricsMain(int argc, char* argv[]);
