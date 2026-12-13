#pragma once

#include "CdcRunner.h"
#include "sv-cdccheck/clock_yaml_parser.h"
#include "sv-cdccheck/sdc_parser.h"
#include "sv-cdccheck/types.h"
#include "sv-cdccheck/waiver.h"

#include <optional>
#include <set>
#include <string>
#include <unordered_set>

namespace cdccli {

/// Every user-supplied input file, loaded and validated before analysis.
struct CdcInputs {
    std::optional<sv_cdccheck::SdcConstraints> sdc;
    std::optional<sv_cdccheck::ClockYamlParser> clockYaml;
    sv_cdccheck::WaiverManager waivers;
    std::set<std::string> declaredCells;
    std::unordered_set<std::string> safeMuxCells;  // built-ins + flags + --cdc-config
    std::unordered_set<std::string> safeSyncCells; // built-ins + flags + --cdc-config
};

/// Option checks that do not need the design: --format, --sync-stages, and
/// any parse error. Prints one "svlens cdc: error: ..." line on failure.
/// --top is checked separately because library callers may omit it.
[[nodiscard]] bool checkCdcOptionValues(const CdcCliOptions& opts);

/// Load --sdc, --clock-yaml, --waiver and --cdc-config. A file that cannot be
/// read or parsed is an error (one line naming the option and file).
[[nodiscard]] bool loadCdcInputs(const CdcCliOptions& opts, CdcInputs& inputs);

/// Create the output directory and the parent directories of --dump-graph and
/// --emit-sva. Prints an error and returns false when that is impossible.
[[nodiscard]] bool prepareCdcOutputs(const CdcCliOptions& opts);

sv_cdccheck::AnalysisResult analyzeCdcCompilation(slang::ast::Compilation& compilation, const CdcCliOptions& opts,
                                                  const CdcInputs& inputs);

/// Write the requested reports. Returns false (after printing an error) when
/// any requested file cannot be written.
[[nodiscard]] bool emitCdcReports(const CdcCliOptions& opts, const sv_cdccheck::AnalysisResult& result);

void printCdcSummary(const CdcCliOptions& opts,
                     const sv_cdccheck::AnalysisResult& result);

/// Analysis + reports for already-loaded inputs; returns the exit code.
int runCdcWithInputs(slang::ast::Compilation& compilation, const CdcCliOptions& opts, const CdcInputs& inputs);

} // namespace cdccli
