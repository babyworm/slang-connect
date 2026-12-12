#include "ConnRunnerUtils.h"

#include "CheckerRunner.h"
#include "ClockResetAnalyzer.h"
#include "CommonCli.h"
#include "ConnectionExtractor.h"
#include "CsvReport.h"
#include "DanglingChecker.h"
#include "DotReport.h"
#include "GlobUtil.h"
#include "InterfaceGrouper.h"
#include "HtmlReport.h"
#include "TraceEngine.h"
#include "JsonReport.h"
#include "MarkdownReport.h"
#include "ProtocolChecker.h"
#include "SynthesizabilityChecker.h"
#include "TableReport.h"
#include "TypeChecker.h"
#include "UndrivenChecker.h"
#include "WidthChecker.h"

#include <filesystem>
#include <fmt/core.h>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <system_error>

namespace fs = std::filesystem;

namespace connect {

void printConnError(const std::string& message) {
    fmt::print(stderr, "svlens conn: error: {}\n", message);
}

void printConnWarning(const std::string& message) {
    fmt::print(stderr, "svlens conn: warning: {}\n", message);
}

namespace {

// True when the glob names at least one port of the design. A pattern
// that names none is almost always a typo.
bool patternMatchesPort(const ConnectionGraph& graph, const std::string& pattern) {
    for (const auto& port : graph.allPorts)
        if (globMatch(pattern, port.fullPath()))
            return true;
    for (const auto& conn : graph.connections)
        if (globMatch(pattern, conn.source.fullPath()) || globMatch(pattern, conn.dest.fullPath()))
            return true;
    return false;
}

} // namespace

bool loadConnInputs(const ConnCliOptions& opts, ConnInputs& inputs) {
    try {
        std::set<std::string> userRuleIds;
        if (!opts.userRulesFile.empty()) {
            inputs.userRules = loadUserRules(opts.userRulesFile);
            for (const auto& rule : *inputs.userRules)
                userRuleIds.insert(rule.id);
        }
        // Waiver types may name --user-rules checker ids, so load those first.
        if (!opts.waiverFile.empty())
            inputs.waivers = WaiverFilter(opts.waiverFile, userRuleIds);
        if (!opts.expectFile.empty())
            inputs.expect = loadExpectSpec(opts.expectFile);
        if (opts.checkConvention)
            inputs.convention =
                opts.conventionFile.empty() ? ConventionRules{} : loadConventionRules(opts.conventionFile);
        if (!opts.diffFile.empty())
            inputs.baseline = loadDiffInputFromJson(opts.diffFile);
    } catch (const std::exception& e) {
        printConnError(e.what());
        return false;
    }
    return true;
}

bool buildConnectionGraph(slang::ast::Compilation& compilation,
                          const ConnCliOptions& opts,
                          ConnectionGraph& graph) {
    ConnectionExtractor extractor(compilation, opts.topModule, opts.depth, !opts.userRulesFile.empty());
    extractor.setRecordPortDependencies(!opts.traceSignal.empty());
    graph = extractor.extract();

    if (graph.allPorts.empty())
        printConnWarning(fmt::format("no ports found for top module '{}'", opts.topModule));
    return true;
}

std::vector<Issue> runConnCheckers(const ConnCliOptions& opts, const ConnectionGraph& graph, const ConnInputs& inputs) {
    CheckerRunner runner;
    if (opts.checkWidth)
        runner.addChecker(std::make_unique<WidthChecker>());
    if (opts.checkType)
        runner.addChecker(std::make_unique<TypeChecker>());
    if (opts.checkDangling)
        runner.addChecker(std::make_unique<DanglingChecker>());
    if (opts.checkUndriven)
        runner.addChecker(std::make_unique<UndrivenChecker>());
    if (opts.checkProtocol)
        runner.addChecker(std::make_unique<ProtocolChecker>());
    if (opts.checkSynth)
        runner.addChecker(std::make_unique<SynthesizabilityChecker>());
    if (inputs.convention)
        runner.addChecker(std::make_unique<ConventionChecker>(*inputs.convention));
    if (inputs.userRules)
        runner.addChecker(std::make_unique<UserChecker>(*inputs.userRules));
    if (inputs.expect) {
        runner.addChecker(std::make_unique<ExpectChecker>(*inputs.expect));
        // A forbidden rule passes when nothing matches, so a typo in it
        // would pass silently; say so, like --trace does.
        for (size_t i = 0; i < inputs.expect->forbidden.size(); ++i) {
            const auto& rule = inputs.expect->forbidden[i];
            for (const auto& [key, pattern] : {std::pair{"from", &rule.from}, std::pair{"to", &rule.to}})
                if (!patternMatchesPort(graph, *pattern))
                    printConnWarning(fmt::format("--expect '{}': 'forbidden' entry #{} '{}' pattern '{}' matched "
                                                 "no ports, so the rule can never fail",
                                                 opts.expectFile, i + 1, key, *pattern));
        }
    }

    return runner.runAll(graph);
}

std::vector<Issue> runConnCheckers(const ConnCliOptions& opts, const ConnectionGraph& graph) {
    ConnInputs inputs;
    if (!loadConnInputs(opts, inputs))
        throw std::runtime_error("invalid conn input file");
    return runConnCheckers(opts, graph, inputs);
}

namespace {

bool ensureOutputDirectory(const std::string& outputDir) {
    if (const auto error = commoncli::createOutputDirectory(outputDir); !error.empty()) {
        printConnError(error);
        return false;
    }
    return true;
}

template <typename Generator>
bool writeReportFile(const std::string& outputDir, const std::string& filename, const ReportData& data) {
    const auto path = fs::path(outputDir) / filename;
    std::ofstream ofs(path);
    if (!ofs) {
        printConnError(fmt::format("cannot write report '{}'", path.string()));
        return false;
    }
    Generator gen;
    gen.generate(data, ofs);
    ofs.close();
    if (!ofs) {
        printConnError(fmt::format("failed while writing report '{}'", path.string()));
        return false;
    }
    return true;
}

std::string shortInstanceName(const std::string& path) {
    const auto dotPos = path.rfind('.');
    return dotPos != std::string::npos ? path.substr(dotPos + 1) : path;
}

} // namespace

bool generateConnReports(const ConnCliOptions& opts, const ReportData& data) {
    const bool all = opts.format == "all";
    if ((opts.format == "table" || all) && !opts.quiet) {
        TableReportGenerator tableGen;
        tableGen.generate(data, std::cout);
    }
    if (opts.format == "table")
        return true;
    if (!ensureOutputDirectory(opts.outputDir))
        return false;
    // Attempt every requested file even after a failure so each problem is
    // reported once; the caller turns any failure into exit 255.
    bool ok = true;
    if (opts.format == "json" || all)
        ok &= writeReportFile<JsonReportGenerator>(opts.outputDir, "connect_report.json", data);
    if (opts.format == "md" || all)
        ok &= writeReportFile<MarkdownReportGenerator>(opts.outputDir, "connect_report.md", data);
    if (opts.format == "csv" || all)
        ok &= writeReportFile<CsvReportGenerator>(opts.outputDir, "connection_matrix.csv", data);
    if (opts.format == "dot" || all)
        ok &= writeReportFile<DotReportGenerator>(opts.outputDir, "connectivity.dot", data);
    if (opts.format == "html" || all)
        ok &= writeReportFile<HtmlReportGenerator>(opts.outputDir, "connect_report.html", data);
    return ok;
}

void printConnInterfaceSummary(const ConnCliOptions& opts, const ReportData& data) {
    if (opts.format != "table" && opts.format != "all")
        return;

    InterfaceGrouper grouper;
    auto groups = grouper.classify(data.graph);
    if (!groups.empty()) {
        fmt::print("\n=== Interface Summary ===\n");
        for (const auto& g : groups) {
            fmt::print("  {:16s}: {} {} ({} signals, prefix: {})\n", shortInstanceName(g.instancePath), g.protocol,
                       g.role, g.matchedPorts.size(), g.prefix);
        }
        fmt::print("\n");
    }
}

void printConnDiff(const ReportData& data) {
    if (!data.diff)
        return;
    const auto& diff = data.diff->result;
    if (diff.empty()) {
        fmt::print("\nDiff: no connectivity or issue changes vs {}.\n", data.diff->baselinePath);
        return;
    }
    fmt::print("\n=== Connectivity Diff vs {} ===\n", data.diff->baselinePath);
    for (const auto& c : diff.added)
        fmt::print("  + ADDED:    {} -> {}  [{}]\n", c.source, c.dest, c.status);
    for (const auto& c : diff.removed)
        fmt::print("  - REMOVED:  {} -> {}  [was: {}]\n", c.source, c.dest, c.status);
    for (const auto& c : diff.changed)
        fmt::print("  ~ CHANGED:  {} -> {}  status: {} -> {}{}\n", c.source, c.dest, c.oldStatus, c.newStatus,
                   c.oldWidths == c.newWidths ? "" : fmt::format("  widths: {}, now {}", c.oldWidths, c.newWidths));
    for (const auto& d : diff.issuesAdded)
        fmt::print("  + NEW:      {} {} {}  {}\n", d.severity, d.type, d.port, d.detail);
    for (const auto& d : diff.issuesResolved)
        fmt::print("  - RESOLVED: {} {} {}  {}\n", d.severity, d.type, d.port, d.detail);
    fmt::print("  Total: connections +{} -{} ~{}, issues +{} -{}\n", diff.added.size(), diff.removed.size(),
               diff.changed.size(), diff.issuesAdded.size(), diff.issuesResolved.size());
}

void printConnSummaryLine(const ReportData& data) {
    std::string line = fmt::format("svlens conn: {}: Connections: {}  Errors: {}  Warnings: {}  Info: {}  Waived: {}",
                                   data.topModule, data.graph.connections.size(), data.errorCount(), data.warnCount(),
                                   data.infoCount(), data.waived.size());
    if (data.diff) {
        const auto& d = data.diff->result;
        line += fmt::format("  Diff: connections +{} -{} ~{}, issues +{} -{}", d.added.size(), d.removed.size(),
                            d.changed.size(), d.issuesAdded.size(), d.issuesResolved.size());
    }
    fmt::print("{}\n", line);
}

void printConnClockResetTopology(const ReportData& data) {
    ClockResetAnalyzer analyzer;
    auto topo = analyzer.analyze(data.graph);

    auto printGroups = [](const auto& groups) {
        for (const auto& [portName, instances] : groups) {
            fmt::print("  {} ->", portName);
            for (size_t i = 0; i < instances.size(); ++i) {
                if (i > 0)
                    fmt::print(",");
                fmt::print(" {}", shortInstanceName(instances[i]));
            }
            fmt::print("\n");
        }
    };

    fmt::print("\n=== Clock Topology ===\n");
    printGroups(topo.clockGroups);
    fmt::print("\n=== Reset Topology ===\n");
    printGroups(topo.resetGroups);

    if (!topo.warnings.empty()) {
        fmt::print("\n=== Clock/Reset Warnings ===\n");
        for (const auto& inst : topo.warnings) {
            fmt::print("  ⚠ {} ({}): has clock input but no reset port detected\n", inst, shortInstanceName(inst));
        }
    }
    fmt::print("\n");
}

void runConnSignalTrace(const ConnCliOptions& opts, const ReportData& data) {
    if (opts.traceSignal.empty())
        return;

    // Say so instead of printing the same "(no connections found)" a real
    // leaf port gets.
    if (!patternMatchesPort(data.graph, opts.traceSignal)) {
        printConnWarning(fmt::format("--trace pattern '{}' matched no ports", opts.traceSignal));
        fmt::print("\n=== Trace: {} ===\n  (pattern matched no ports)\n", opts.traceSignal);
        return;
    }

    TraceEngine traceEngine(data.graph);
    auto fanOutHops = traceEngine.traceFanOut(opts.traceSignal);
    fmt::print("\n{}", TraceEngine::formatTrace(fanOutHops, opts.traceSignal, true));
    auto fanInHops = traceEngine.traceFanIn(opts.traceSignal);
    fmt::print("\n{}", TraceEngine::formatTrace(fanInHops, opts.traceSignal, false));
}

size_t countConnFindings(const ConnCliOptions& opts, const ReportData& data) {
    size_t counted = 0;
    if (opts.failOn != "none") {
        const auto threshold = opts.failOn == "error"  ? Issue::Severity::ERROR
                               : opts.failOn == "warn" ? Issue::Severity::WARN
                                                       : Issue::Severity::INFO;
        // Severity enum order is ERROR < WARN < INFO.
        for (const auto& issue : data.active)
            if (static_cast<int>(issue.severity) <= static_cast<int>(threshold))
                ++counted;
    }
    if (opts.failOnDiff && data.diff)
        counted += data.diff->result.regressionCount();
    return counted;
}

} // namespace connect
