#include "CompilationSession.h"
#include "CdcRunner.h"
#include "CdcRunnerUtils.h"
#include "CommonCli.h"
#include "ConnRunner.h"
#include "ConnRunnerUtils.h"
#include "JsonUtils.h"
#include "MetricsCli.h"
#include "MetricsRunner.h"

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fmt/core.h>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>
#include <yaml-cpp/yaml.h>

namespace {

namespace fs = std::filesystem;
using commoncli::kToolErrorExit;

// ---------------------------------------------------------------------------
// Cross-references between the conn and cdc JSON reports

struct CrossReference {
    size_t connIssueIndex;
    std::string cdcCrossingId;
    std::string matchedSignal;
};

struct CorrelationResult {
    bool available = false;
    std::vector<CrossReference> links;
};

std::string scalar(const YAML::Node& node) {
    return node && node.IsScalar() ? node.as<std::string>() : std::string{};
}

// A missing key of a const yaml-cpp node is an invalid node, and asking an
// invalid node for its type throws; every optional field is checked first.
bool isMap(const YAML::Node& node) {
    return node && node.IsMap();
}
bool isSequence(const YAML::Node& node) {
    return node && node.IsSequence();
}

CorrelationResult correlateReports(const fs::path& connPath, const fs::path& cdcPath) {
    if (!fs::exists(connPath) || !fs::exists(cdcPath))
        return {};
    try {
        const auto conn = YAML::LoadFile(connPath.string());
        const auto cdc = YAML::LoadFile(cdcPath.string());
        if (!isSequence(conn["issues"]) || !isSequence(cdc["crossings"]))
            return {};

        CorrelationResult result;
        result.available = true;
        const auto issues = conn["issues"];
        const auto crossings = cdc["crossings"];
        for (size_t issueIndex = 0; issueIndex < issues.size(); ++issueIndex) {
            std::set<std::string> issueSignals;
            const auto issue = issues[issueIndex];
            if (auto port = scalar(issue["port"]); !port.empty())
                issueSignals.insert(std::move(port));
            // DANGLING_OUTPUT / UNDRIVEN_INPUT issues have no source or dest.
            for (auto side : {"source", "dest"}) {
                const auto endpoint = issue[side];
                if (!isMap(endpoint))
                    continue;
                const auto instance = scalar(endpoint["instance"]);
                const auto port = scalar(endpoint["port"]);
                if (!instance.empty() && !port.empty())
                    issueSignals.insert(instance + "." + port);
            }

            for (const auto& crossing : crossings) {
                const auto id = scalar(crossing["id"]);
                if (id.empty())
                    continue;
                std::set<std::string> crossingSignals;
                for (auto side : {"source", "dest"}) {
                    if (auto signal = scalar(crossing[side]); !signal.empty())
                        crossingSignals.insert(std::move(signal));
                }
                if (isSequence(crossing["path"])) {
                    for (const auto& step : crossing["path"]) {
                        if (auto signal = scalar(step); !signal.empty())
                            crossingSignals.insert(std::move(signal));
                    }
                }
                for (const auto& signal : issueSignals) {
                    if (crossingSignals.count(signal))
                        result.links.push_back({issueIndex, id, signal});
                }
            }
        }
        return result;
    } catch (const YAML::Exception&) {
        return {};
    }
}

// ---------------------------------------------------------------------------
// Messages and help

void printError(std::string_view program, std::string_view message) {
    // stdio, not fmt: this also runs while reporting a failed write.
    std::fprintf(stderr, "%.*s: error: %.*s\n", static_cast<int>(program.size()), program.data(),
                 static_cast<int>(message.size()), message.data());
}

void printDocsPointer(std::FILE* out) {
    fmt::print(out, "Docs:\n  {}\n\n", commoncli::docsHint());
}

void printUsage(std::FILE* out) {
    const std::string usage = std::string("svlens v") + SVLENS_VERSION +
                              " -- Unified SystemVerilog structural analysis\n\n"
                              "Usage:\n"
                              "  " +
                              commoncli::usageLine("conn") +
                              "\n"
                              "  " +
                              commoncli::usageLine("cdc") +
                              "\n"
                              "  " +
                              commoncli::usageLine("metrics") +
                              "\n"
                              "  " +
                              commoncli::usageLine("all") +
                              "\n"
                              "  svlens help [conn|cdc|metrics|all]\n"
                              "  svlens --version\n\n"
                              "Modes:\n"
                              "  conn      Port / connectivity analysis\n"
                              "  cdc       Clock-domain crossing analysis\n"
                              "  metrics   RTL transformation complexity analysis\n"
                              "  all       Run conn + cdc + metrics under one output root ('both' is an alias)\n\n"
                              "Quick start:\n"
                              "  svlens conn -f rtl/filelist.f --top soc_top\n"
                              "  svlens cdc -f rtl/filelist.f --top soc_top --sdc syn/clocks.sdc\n"
                              "  svlens metrics -f rtl/filelist.f --top soc_top\n"
                              "  svlens all -f rtl/filelist.f --top soc_top -o reports\n\n"
                              "Options:\n"
                              "  Run 'svlens help <mode>' for a mode's options. In 'svlens all', give each\n"
                              "  analysis's options with its prefix (--conn-format, --cdc-sdc, --metrics-topk).\n"
                              "  An option that takes a value accepts '--name value' and '--name=value'.\n\n"
                              "Exit Codes:\n"
                              "  0       Success: no counted findings\n"
                              "  1-254   conn: counted issues; cdc: VIOLATIONs (plus CAUTIONs with --strict);\n"
                              "          each capped at 254. metrics: 2 = regression (--fail-on-regression).\n"
                              "          all: the largest of the three.\n"
                              "  255     Error: bad option or value, unusable input file, compile failure,\n"
                              "          or a report that could not be written\n\n"
                              "Product boundary:\n"
                              "  " +
                              commoncli::productBoundaryNote() +
                              "\n"
                              "  Treat it as CI / review support, not a sign-off-equivalent replacement.\n\n";
    fmt::print(out, "{}", usage);
    printDocsPointer(out);
}

void printAllUsage(std::FILE* out) {
    const std::string usage =
        std::string("svlens all v") + SVLENS_VERSION +
        " -- Combined connectivity, CDC, and metrics analysis\n\n"
        "Usage:\n"
        "  " +
        commoncli::usageLine("all") +
        "\n\n"
        "Required:\n"
        "  --top <module>                 Top-level module name (every analysis uses it)\n"
        "  <SV_FILES...> / -f / -F        SystemVerilog sources or filelists\n\n"
        "Common:\n"
        "  -o, --output <dir>             Output root (default: ./svlens_reports)\n"
        "  -q, --quiet                    Short console output from every analysis\n"
        "  -h, --help                     Show this help\n"
        "  --version                      Show version\n"
        "  " +
        commoncli::passThroughNote() +
        "\n\n"
        "Analysis options:\n"
        "  Only the options above are written unprefixed. Every other option belongs to\n"
        "  one analysis and takes that analysis's prefix; its value follows as usual:\n"
        "    --conn-<option>      any option of 'svlens help conn'      e.g. --conn-format json\n"
        "    --cdc-<option>       any option of 'svlens help cdc'       e.g. --cdc-sync-stages 3\n"
        "    --metrics-<option>   any option of 'svlens help metrics'   e.g. --metrics-topk 10\n"
        "  '--cdc-format=json' works too. cdc's own --cdc-config is written as is\n"
        "  (--cdc-cdc-config also works). An unprefixed analysis option such as --format,\n"
        "  --sdc or --topk is an error that names the prefixed form. Not available here:\n"
        "  --conn-output / --cdc-output / --metrics-output (use -o) and a --metrics-format\n"
        "  other than json.\n\n"
        "Outputs:\n"
        "  <output> is the output root (-o), created if missing.\n"
        "  <output>/conn/                 conn reports chosen by --conn-format (default: all)\n"
        "  <output>/cdc/                  cdc reports chosen by --cdc-format (default: all)\n"
        "  <output>/metrics/metrics_report.json   metrics report (always JSON)\n"
        "  <output>/svlens_summary.json   each analysis's exit code and status (ok, issues,\n"
        "                                 regression, error), the source files compiled, and\n"
        "                                 the JSON reports this run wrote (null if not written).\n"
        "                                 Written by every run that compiles.\n\n"
        "Examples:\n"
        "  svlens all -f rtl/filelist.f --top soc_top -o reports --conn-format json --cdc-format json\n"
        "  svlens all -F rtl/filelist.f --top soc_top -o reports --conn-check-protocol --cdc-sync-stages 3\n"
        "  svlens all rtl/top.sv --top soc_top --metrics-topk 10 --metrics-emit-cones\n"
        "  svlens all -f rtl/filelist.f --top soc_top -o reports \\\n"
        "      --metrics-baseline base/metrics/metrics_report.json --metrics-fail-on-regression\n\n"
        "Exit Codes:\n"
        "  0       Every analysis passed\n"
        "  1-254   The largest analysis exit code: conn counted issues and cdc VIOLATIONs\n"
        "          (plus CAUTIONs with --cdc-strict), each capped at 254; metrics exits 2\n"
        "          on a regression with --metrics-fail-on-regression. svlens_summary.json\n"
        "          has each analysis's own exit code.\n"
        "  255     Error: bad option or value, unusable input file, compile failure, or a\n"
        "          report that could not be written. Option, input-file and compile errors\n"
        "          stop the run before anything is written (an earlier run's reports and\n"
        "          summary stay as they were). An analysis that fails later does not stop\n"
        "          the others; svlens_summary.json records it as 255.\n\n"
        "Limitations:\n"
        "  all shares one elaboration frontend, but each mode keeps separate analysis semantics and report schemas.\n\n"
        "Notes:\n"
        "  Run 'svlens help conn', 'svlens help cdc', or 'svlens help metrics' for each analysis's options.\n"
        "  Summary fields: docs/schema/svlens_summary.md.\n"
        "  'svlens both' is an alias for 'svlens all' for backward compatibility.\n\n";
    fmt::print(out, "{}", usage);
    printDocsPointer(out);
}

// ---------------------------------------------------------------------------
// Modes

enum ModeIndex : size_t { kConn = 0, kCdc = 1, kMetrics = 2 };

const std::vector<commoncli::AnalysisMode>& analysisModes() {
    static const std::vector<commoncli::AnalysisMode> modes = {
        {"conn", commoncli::makeModeParser(&connect::parseConnArgs, "svlens conn")},
        {"cdc", commoncli::makeModeParser(&cdccli::parseCdcArgs, "svlens cdc")},
        {"metrics", commoncli::makeModeParser(&metrics::parseMetricsArgs, "svlens metrics")},
    };
    return modes;
}

int invoke(int (*fn)(int, char**), std::vector<std::string> args) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& arg : args)
        argv.push_back(arg.data());
    argv.push_back(nullptr);
    return fn(static_cast<int>(args.size()), argv.data());
}

int runSingleMode(size_t index, int (*run)(int, char**), const std::vector<std::string>& args) {
    const auto& mode = analysisModes()[index];
    const std::string program = "svlens " + mode.name;
    if (args.empty()) {
        printError(program, "no input given (see 'svlens help " + mode.name + "')");
        return kToolErrorExit;
    }
    // Each parser reads "--name=value" itself, so a value that starts with
    // '-' given that way stays a value.
    std::vector<std::string> argv = {program};
    argv.insert(argv.end(), args.begin(), args.end());
    return invoke(run, std::move(argv));
}

template <class Options>
Options parseModeArgs(Options (*parse)(int, const char* const*, std::vector<std::string>&), const char* program,
                      const std::vector<std::string>& args) {
    std::vector<const char*> argv{program};
    for (const auto& arg : args)
        argv.push_back(arg.c_str());
    std::vector<std::string> compilationArgs;
    return parse(static_cast<int>(argv.size()), argv.data(), compilationArgs);
}

// Sends what this process writes to stderr (fd 2) to a temporary file until
// finish(). The modes print their own "svlens <mode>: error:" lines; all mode
// rewords them before showing them. Without a temporary file nothing is
// captured and the messages appear as the mode wrote them.
class StderrCapture {
public:
    StderrCapture() {
        std::fflush(stderr);
        file_ = std::tmpfile();
        if (!file_)
            return;
        saved_ = ::dup(STDERR_FILENO);
        if (saved_ < 0 || ::dup2(::fileno(file_), STDERR_FILENO) < 0) {
            if (saved_ >= 0)
                ::close(saved_);
            saved_ = -1;
        }
    }
    StderrCapture(const StderrCapture&) = delete;
    StderrCapture& operator=(const StderrCapture&) = delete;
    ~StderrCapture() {
        restore();
        if (file_)
            std::fclose(file_);
    }

    std::string finish() {
        if (saved_ < 0)
            return {};
        restore();
        std::string text;
        std::rewind(file_);
        char buffer[4096];
        size_t n = 0;
        while ((n = std::fread(buffer, 1, sizeof buffer, file_)) > 0)
            text.append(buffer, n);
        return text;
    }

private:
    void restore() {
        if (saved_ < 0)
            return;
        std::cerr.flush();
        std::fflush(stderr);
        ::dup2(saved_, STDERR_FILENO);
        ::close(saved_);
        saved_ = -1;
    }

    std::FILE* file_ = nullptr;
    int saved_ = -1;
};

// The message of the first "svlens all: error: " line of `text`, or "".
std::string firstErrorMessage(std::string_view text) {
    constexpr std::string_view kPrefix = "svlens all: error: ";
    for (size_t pos = 0; pos < text.size();) {
        const size_t end = std::min(text.find('\n', pos), text.size());
        const auto line = text.substr(pos, end - pos);
        if (line.starts_with(kPrefix))
            return std::string(line.substr(kPrefix.size()));
        pos = end + 1;
    }
    return {};
}

// Runs one step of a mode (an option or input check, or the analysis) for
// 'svlens all' and then prints what it wrote to stderr in 'svlens all' terms.
// Returns the first error message it printed, or "".
std::string runAsAllMode(const commoncli::AnalysisMode& mode, const std::function<void()>& step) {
    std::string text;
    {
        StderrCapture capture;
        try {
            step();
        } catch (...) {
            std::fputs(commoncli::toAllModeMessage(capture.finish(), mode).c_str(), stderr);
            throw;
        }
        text = commoncli::toAllModeMessage(capture.finish(), mode);
    }
    // What the step printed to stdout comes first, as it did without the capture.
    std::cout.flush();
    std::fflush(stdout);
    std::fputs(text.c_str(), stderr);
    return firstErrorMessage(text);
}

bool runModeCheck(const commoncli::AnalysisMode& mode, const std::function<bool()>& check) {
    bool ok = false;
    runAsAllMode(mode, [&] { ok = check(); });
    return ok;
}

// The files slang loaded (it reports absolute paths), spelled as the command
// line or the expanded filelist named them. A file named only through a
// wildcard keeps the path slang reports.
std::vector<std::string> spelledSourceFiles(const svlens::CompilationSession& session) {
    auto key = [](const std::string& path) {
        std::error_code ec;
        auto canonical = fs::weakly_canonical(path, ec);
        return ec ? fs::path(path).lexically_normal().string() : canonical.string();
    };
    std::map<std::string, std::string> spelling;
    const auto& args = session.expandedArgs();
    for (size_t i = 1; i < args.size(); ++i) {
        if (!args[i].empty() && args[i][0] != '-' && args[i][0] != '+')
            spelling.emplace(key(args[i]), args[i]);
    }
    std::vector<std::string> files;
    for (const auto& path : session.sourceFiles()) {
        const auto it = spelling.find(key(path));
        files.push_back(it == spelling.end() ? path : it->second);
    }
    return files;
}

// ---------------------------------------------------------------------------
// svlens_summary.json

// "version"; docs/schema/svlens_summary.md lists what each one changed.
constexpr const char* kSummaryVersion = "1.0";

struct AllRunRecord {
    std::string top;
    std::string connFormat;
    std::string cdcFormat;
    bool explicitOutput = false;
    std::vector<std::string> filelists;
    std::vector<std::string> sourceFiles;
    // Until the analyses run, every analysis counts as failed.
    int connExit = kToolErrorExit;
    int cdcExit = kToolErrorExit;
    int metricsExit = kToolErrorExit;
    std::string error; // why the run failed; empty when every analysis completed
};

std::string statusForExitCode(int exitCode, bool metrics) {
    if (exitCode == 0)
        return "ok";
    if (exitCode == kToolErrorExit)
        return "error";
    if (metrics && exitCode == 2)
        return "regression";
    return "issues";
}

bool emitsJson(const std::string& format) {
    return format == "json" || format == "all";
}

std::string jsonList(const std::vector<std::string>& items) {
    if (items.empty())
        return "[]";
    std::string text = "[\n";
    for (size_t i = 0; i < items.size(); ++i)
        text += "    " + svlens::jsonStr(items[i]) + (i + 1 < items.size() ? ",\n" : "\n");
    return text + "  ]";
}

std::string jsonPathOrNull(bool written, const fs::path& path) {
    return written ? svlens::jsonStr(path.string()) : std::string("null");
}

bool writeSummary(const fs::path& root, const AllRunRecord& run) {
    const auto connDir = root / "conn";
    const auto cdcDir = root / "cdc";
    const auto metricsDir = root / "metrics";
    // Only reports this run wrote: a reused output root may still hold JSON
    // from an earlier run with other formats or another design.
    const bool connJson = run.connExit != kToolErrorExit && emitsJson(run.connFormat);
    const bool cdcJson = run.cdcExit != kToolErrorExit && emitsJson(run.cdcFormat);
    const bool metricsJson = run.metricsExit != kToolErrorExit;
    const auto connReport = connDir / "connect_report.json";
    const auto cdcReport = cdcDir / "cdc_report.json";
    const auto metricsReport = metricsDir / "metrics_report.json";
    const auto correlations = connJson && cdcJson ? correlateReports(connReport, cdcReport) : CorrelationResult{};

    std::string json = "{\n";
    json += fmt::format("  \"version\": \"{}\",\n", kSummaryVersion);
    json += "  \"tool_version\": " + svlens::jsonStr(SVLENS_VERSION) + ",\n";
    json += "  \"mode\": \"all\",\n";
    json += "  \"top\": " + svlens::jsonStr(run.top) + ",\n";
    json += "  \"conn_format\": " + svlens::jsonStr(run.connFormat) + ",\n";
    json += "  \"cdc_format\": " + svlens::jsonStr(run.cdcFormat) + ",\n";
    json += fmt::format("  \"explicit_output\": {},\n", run.explicitOutput ? "true" : "false");
    json += fmt::format("  \"used_filelist\": {},\n", run.filelists.empty() ? "false" : "true");
    json += fmt::format("  \"conn_exit_code\": {},\n", run.connExit);
    json += fmt::format("  \"cdc_exit_code\": {},\n", run.cdcExit);
    json += fmt::format("  \"metrics_exit_code\": {},\n", run.metricsExit);
    json += fmt::format("  \"exit_code\": {},\n", std::max({run.connExit, run.cdcExit, run.metricsExit}));
    json += "  \"error\": " + (run.error.empty() ? std::string("null") : svlens::jsonStr(run.error)) + ",\n";
    json += fmt::format("  \"source_file_count\": {},\n", run.sourceFiles.size());
    json += "  \"conn_status\": " + svlens::jsonStr(statusForExitCode(run.connExit, false)) + ",\n";
    json += "  \"cdc_status\": " + svlens::jsonStr(statusForExitCode(run.cdcExit, false)) + ",\n";
    json += "  \"metrics_status\": " + svlens::jsonStr(statusForExitCode(run.metricsExit, true)) + ",\n";
    json += "  \"filelists\": " + jsonList(run.filelists) + ",\n";
    json += "  \"source_files\": " + jsonList(run.sourceFiles) + ",\n";
    json += "  \"cross_reference_status\": " +
            svlens::jsonStr(correlations.available ? (correlations.links.empty() ? "no_exact_match" : "matched")
                                                   : "unavailable") +
            ",\n";
    json += "  \"cross_references\": [";
    for (size_t i = 0; i < correlations.links.size(); ++i) {
        const auto& link = correlations.links[i];
        json += fmt::format("\n    {{\"conn_issue_index\": {}, \"cdc_crossing_id\": {}, \"matched_signal\": {}}}{}",
                            link.connIssueIndex, svlens::jsonStr(link.cdcCrossingId),
                            svlens::jsonStr(link.matchedSignal), i + 1 < correlations.links.size() ? "," : "\n  ");
    }
    json += "],\n";
    json += "  \"outputs\": {\n";
    json += "    \"conn\": " + svlens::jsonStr(connDir.string()) + ",\n";
    json += "    \"cdc\": " + svlens::jsonStr(cdcDir.string()) + ",\n";
    json += "    \"metrics\": " + svlens::jsonStr(metricsDir.string()) + ",\n";
    json += "    \"conn_dir\": " + svlens::jsonStr(connDir.string()) + ",\n";
    json += "    \"cdc_dir\": " + svlens::jsonStr(cdcDir.string()) + ",\n";
    json += "    \"metrics_dir\": " + svlens::jsonStr(metricsDir.string()) + "\n";
    json += "  },\n";
    json += "  \"reports\": {\n";
    json += "    \"connect_report\": " + jsonPathOrNull(connJson, connReport) + ",\n";
    json += "    \"cdc_report\": " + jsonPathOrNull(cdcJson, cdcReport) + ",\n";
    json += "    \"metrics_report\": " + jsonPathOrNull(metricsJson, metricsReport) + "\n";
    json += "  }\n";
    json += "}\n";

    std::ofstream ofs(root / "svlens_summary.json", std::ios::binary | std::ios::trunc);
    ofs << json;
    ofs.close();
    return static_cast<bool>(ofs);
}

std::vector<std::string> topLevelFilelists(const std::vector<std::string>& args) {
    std::vector<std::string> filelists;
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "-f" || args[i] == "-F")
            filelists.push_back(args[++i]);
    }
    return filelists;
}

int runAllMode(const std::vector<std::string>& args) {
    if (args.empty()) {
        printError("svlens all", "no input given (see 'svlens help all')");
        return kToolErrorExit;
    }
    const auto& modes = analysisModes();
    const auto route = commoncli::routeAllModeArgs(args, modes);
    // Help, then version, then errors: the order conn, cdc and metrics use.
    if (route.showHelp) {
        printAllUsage(stdout);
        return 0;
    }
    if (route.showVersion) {
        fmt::print("svlens all " SVLENS_VERSION "\n");
        return 0;
    }
    if (!route.error.empty()) {
        printError("svlens all", route.error);
        return kToolErrorExit;
    }

    auto connOpts = parseModeArgs(&connect::parseConnArgs, "svlens conn", route.modeArgs[kConn]);
    auto cdcOpts = parseModeArgs(&cdccli::parseCdcArgs, "svlens cdc", route.modeArgs[kCdc]);
    auto metricsOpts = parseModeArgs(&metrics::parseMetricsArgs, "svlens metrics", route.modeArgs[kMetrics]);

    // 1. Options, in the order every mode checks its own: the command line
    // (the router has checked its syntax; an analysis's parser still rejects
    // a value it reads, such as --conn-depth x), then --top, then the values
    // and -o, then the input files.
    for (const auto& [index, error] : {std::pair<size_t, const std::string*>{kConn, &connOpts.parseError},
                                       {kCdc, &cdcOpts.parseError},
                                       {kMetrics, &metricsOpts.parseError}}) {
        if (!error->empty()) {
            printError("svlens all", commoncli::toAllModeMessage(*error, modes[index]));
            return kToolErrorExit;
        }
    }
    if (route.top.empty()) {
        printError("svlens all", "--top <module> is required (see 'svlens help all')");
        return kToolErrorExit;
    }

    const fs::path root(route.outputRoot);
    connOpts.outputDir = (root / "conn").string();
    cdcOpts.outputDir = (root / "cdc").string();
    metricsOpts.outputDir = (root / "metrics").string();

    if (metricsOpts.format != "json") {
        // Only a valid metrics format is worth suggesting to 'svlens metrics'.
        const std::string& format = metricsOpts.format;
        std::string message = commoncli::invalidChoiceError("--metrics-format", format, {"json"}) +
                              "; svlens all writes the metrics report as JSON only (metrics/metrics_report.json)";
        if (metrics::wantsJsonReport(metricsOpts) || metrics::wantsMarkdownReport(metricsOpts))
            message += "; use 'svlens metrics --format " + format + "' for other formats";
        printError("svlens all", message);
        return kToolErrorExit;
    }
    // The root before the analyses: a file there must be named as the root,
    // not as the conn directory under it.
    if (const auto conflict = commoncli::outputDirectoryConflict(root.string()); !conflict.empty()) {
        printError("svlens all", conflict);
        return kToolErrorExit;
    }
    // Each analysis checks its own directory under the root with its options.
    if (!runModeCheck(modes[kConn], [&] { return connect::validateConnOptions(connOpts); }) ||
        !runModeCheck(modes[kCdc], [&] { return cdccli::validateCdcOptions(cdcOpts); }) ||
        !runModeCheck(modes[kMetrics], [&] { return metrics::validateMetricsOptions(metricsOpts); }))
        return kToolErrorExit;
    // The input files named by options, every analysis's after every
    // analysis's options: '--conn-waiver x --cdc-format bogus' is about the
    // format, as in a single mode.
    if (!runModeCheck(modes[kConn], [&] { return connect::checkConnInputFiles(connOpts); }) ||
        !runModeCheck(modes[kCdc], [&] { return cdccli::checkCdcInputFiles(cdcOpts); }) ||
        !runModeCheck(modes[kMetrics], [&] { return metrics::checkMetricsInputFiles(metricsOpts); }))
        return kToolErrorExit;

    AllRunRecord run;
    run.top = route.top;
    run.connFormat = connOpts.format;
    run.cdcFormat = cdcOpts.format;
    run.explicitOutput = route.explicitOutput;
    run.filelists = topLevelFilelists(route.passThrough);

    // 2. Input files, each read once (a pipe cannot be read twice). Like an
    // option error, an unusable input or a failed compile writes nothing: an
    // earlier run's reports and summary in the root stay as they were.
    connect::ConnInputs connInputs;
    cdccli::CdcInputs cdcInputs;
    metrics::BaselineReport baseline;
    if (!runModeCheck(modes[kConn], [&] { return connect::loadConnInputs(connOpts, connInputs); }) ||
        !runModeCheck(modes[kCdc], [&] { return cdccli::loadCdcInputs(cdcOpts, cdcInputs); }) ||
        !runModeCheck(modes[kMetrics], [&] { return metrics::loadBaselineForRun(metricsOpts, baseline); }))
        return kToolErrorExit;

    // 3. One compile for every analysis. --top goes first: a slang option
    // left without its value at the end ("... -I") must not take it.
    std::vector<std::string> compileArgs = {"svlens all", "--top", route.top};
    compileArgs.insert(compileArgs.end(), route.passThrough.begin(), route.passThrough.end());
    svlens::CompilationSession session;
    std::string error;
    if (!session.compile(compileArgs, &error)) {
        printError("svlens all", error);
        return kToolErrorExit;
    }
    run.sourceFiles = spelledSourceFiles(session);

    if (const auto error = commoncli::createOutputDirectory(root.string()); !error.empty()) {
        printError("svlens all", error);
        return kToolErrorExit;
    }

    // 4. The analyses. One that fails (exit 255) does not stop the others.
    auto analyze = [&](size_t index, int& exitCode, const std::function<int()>& analysis) {
        const auto& mode = modes[index];
        const auto message = runAsAllMode(mode, [&] { exitCode = analysis(); });
        if (exitCode == kToolErrorExit && run.error.empty())
            run.error =
                message.empty() ? "the " + mode.name + " analysis failed (exit 255)" : mode.name + ": " + message;
    };
    analyze(kConn, run.connExit,
            [&] { return connect::runConnWithInputs(session.compilation(), connOpts, connInputs); });
    analyze(kCdc, run.cdcExit, [&] { return cdccli::runCdcWithInputs(session.compilation(), cdcOpts, cdcInputs); });
    analyze(kMetrics, run.metricsExit, [&] {
        return metrics::runMetricsWithCompilation(session.compilation(), metricsOpts,
                                                  metricsOpts.baselineFile.empty() ? nullptr : &baseline);
    });

    const auto summaryPath = root / "svlens_summary.json";
    if (!writeSummary(root, run)) {
        printError("svlens all", "cannot write '" + summaryPath.string() + "'");
        return kToolErrorExit;
    }
    fmt::print("{}Summary written to: {}\n", connOpts.quiet ? "" : "\n", summaryPath.string());
    return std::max({run.connExit, run.cdcExit, run.metricsExit});
}

// ---------------------------------------------------------------------------

int dispatch(const std::vector<std::string>& args) {
    if (args.empty()) {
        printError("svlens", "no mode given (see 'svlens --help')");
        printUsage(stderr);
        return kToolErrorExit;
    }
    const std::string& mode = args.front();
    const std::vector<std::string> rest(args.begin() + 1, args.end());
    if (mode == "-h" || mode == "--help") {
        printUsage(stdout);
        return 0;
    }
    if (mode == "--version") {
        fmt::print("svlens " SVLENS_VERSION "\n");
        return 0;
    }
    if (mode == "help") {
        const std::string topic = rest.empty() ? std::string() : rest.front();
        if (topic.empty())
            printUsage(stdout);
        else if (topic == "conn")
            connect::printConnUsage();
        else if (topic == "cdc")
            cdccli::printCdcUsage();
        else if (topic == "metrics")
            metrics::printMetricsUsage();
        else if (topic == "all" || topic == "both")
            printAllUsage(stdout);
        else {
            printError("svlens", "unknown help topic '" + topic + "' (expected conn, cdc, metrics, or all)");
            printUsage(stderr);
            return kToolErrorExit;
        }
        return 0;
    }
    if (mode == "conn")
        return runSingleMode(kConn, runConnMain, rest);
    if (mode == "cdc")
        return runSingleMode(kCdc, runCdcMain, rest);
    if (mode == "metrics")
        return runSingleMode(kMetrics, runMetricsMain, rest);
    if (mode == "all" || mode == "both")
        return runAllMode(rest);

    printError("svlens", "unknown mode '" + mode + "' (expected conn, cdc, metrics, or all)");
    printUsage(stderr);
    return kToolErrorExit;
}

std::string programName(const std::vector<std::string>& args) {
    if (args.empty())
        return "svlens";
    const auto& mode = args.front();
    if (mode == "conn" || mode == "cdc" || mode == "metrics" || mode == "all")
        return "svlens " + mode;
    return mode == "both" ? "svlens all" : "svlens";
}

} // namespace

int main(int argc, char* argv[]) {
#ifdef SIGPIPE
    // A reader that stops early (`svlens conn ... | head`) must not kill the
    // run: console output then fails quietly, and the reports and the exit
    // code stay what they would have been.
    std::signal(SIGPIPE, SIG_IGN);
#endif
    const std::vector<std::string> args(argv + 1, argv + argc);
    try {
        return dispatch(args);
    } catch (const std::exception& e) {
        printError(programName(args), e.what());
    } catch (...) {
        printError(programName(args), "unexpected internal error");
    }
    return kToolErrorExit;
}
