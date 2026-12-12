#pragma once

#include "ConnRunner.h"
#include "ConventionChecker.h"
#include "ExpectChecker.h"
#include "GraphDiff.h"
#include "ReportGenerator.h"
#include "UserChecker.h"
#include "WaiverFilter.h"

#include <optional>
#include <string>
#include <vector>

namespace connect {

// User-facing diagnostics: "svlens conn: error: ..." / "svlens conn: warning: ...".
void printConnError(const std::string& message);
void printConnWarning(const std::string& message);

// Every input file named on the command line, loaded and validated.
struct ConnInputs {
    WaiverFilter waivers;
    std::optional<ExpectSpec> expect;
    std::optional<ConventionRules> convention; // set when convention checking is on
    std::optional<std::vector<UserRule>> userRules;
    std::optional<DiffInput> baseline; // --diff baseline
};

// Load and validate --waiver, --expect, --convention, --user-rules and the
// --diff baseline before any analysis or report writing. On the first
// problem prints "svlens conn: error: ..." and returns false.
[[nodiscard]] bool loadConnInputs(const ConnCliOptions& opts, ConnInputs& inputs);

bool buildConnectionGraph(slang::ast::Compilation& compilation,
                          const ConnCliOptions& opts,
                          ConnectionGraph& graph);

std::vector<Issue> runConnCheckers(const ConnCliOptions& opts, const ConnectionGraph& graph, const ConnInputs& inputs);
// Convenience overload that loads the input files itself; throws
// std::runtime_error when one of them is invalid.
std::vector<Issue> runConnCheckers(const ConnCliOptions& opts,
                                   const ConnectionGraph& graph);

// Writes the requested reports (and the stdout table unless --quiet).
// Returns false, after printing an error, if any report could not be written.
[[nodiscard]] bool generateConnReports(const ConnCliOptions& opts, const ReportData& data);
void printConnInterfaceSummary(const ConnCliOptions& opts, const ReportData& data);
void printConnDiff(const ReportData& data);
void printConnSummaryLine(const ReportData& data);
void printConnClockResetTopology(const ReportData& data);
void runConnSignalTrace(const ConnCliOptions& opts, const ReportData& data);

// Findings that count toward the exit code: active issues at or above
// --fail-on, plus diff regressions with --fail-on-diff. Waived never count.
size_t countConnFindings(const ConnCliOptions& opts, const ReportData& data);

} // namespace connect
