#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace metrics {

// metrics_report.json format version written by this svlens.
inline constexpr const char* kReportVersion = "1.3";

// Per-root numbers that the baseline comparison looks at. Roots are matched
// on (root_kind, root_id); repeated keys are paired in report order.
struct RootMetrics {
    std::string root_id;
    std::string root_kind;
    uint32_t raw_node_count = 0;
    uint32_t logic_depth_est = 0;
    uint32_t normalized_transform_count = 0;
    bool approximate = false; // the counts are (or, unrecorded, may be) lower bounds
};

// A run option that changes the measured numbers, as the report's `options`
// records it. A baseline must have been written with the same value.
struct RunOption {
    std::string key;    // member of `options`, e.g. "max_depth"
    std::string option; // command-line option, e.g. "--max-depth"
    std::string value;  // JSON text, e.g. "65536" or "true"
};

// A previous metrics_report.json, validated and reduced to what the diff needs.
struct BaselineReport {
    std::string path;
    std::string version;                        // report format version
    std::string tool_version;                   // svlens version that wrote it; empty when not recorded
    std::string top;                            // the --top module; empty when not recorded
    std::string root_selection;                 // options.roots; empty for reports that predate it
    int64_t topk = 0;                           // options.topk; 0 = every root was listed
    std::map<std::string, std::string> options; // integer and boolean options.* as JSON text
    bool roots_truncated = false;               // summary.roots_truncated, or fewer roots than cones_analyzed
    uint64_t cones_analyzed = 0;                // summary.cones_analyzed (whole design)
    std::vector<RootMetrics> roots;
};

// Reads `path` and checks that it is a complete metrics report. Returns false
// and a one-line reason in `error` when the file is missing, neither a regular
// file nor a pipe (FIFO), empty, not valid JSON, not a metrics report, or
// lists one (root_kind, root_id) more than once (a pre-0.4 baseline).
bool loadBaselineReport(const std::string& path, BaselineReport& out, std::string& error);

// Returns a one-line reason why `baseline` cannot be compared with a run of
// `--top top` that uses `--roots rootSelection` and `runOptions`, or an empty
// string when it can. A baseline written with --topk lists only some roots,
// so every other root would look new; one written with another --max-depth,
// say, measured other cones. An option or top the baseline does not record,
// or an empty `top`, is not checked.
std::string baselineComparabilityError(const BaselineReport& baseline, std::string_view rootSelection,
                                       const std::vector<RunOption>& runOptions = {}, std::string_view top = {});

// One-line warnings about a comparable baseline that cannot be fully trusted:
// another svlens or report version wrote it (cone rules change between
// versions), or it does not record --roots or some of `runOptions`.
std::vector<std::string> baselineWarnings(const BaselineReport& baseline, const std::vector<RunOption>& runOptions);

struct RootDiff {
    std::string root_id;
    std::string root_kind;
    int32_t raw_delta = 0;   // positive = more transforms
    int32_t depth_delta = 0; // positive = deeper logic
    int32_t norm_delta = 0;
    bool is_new = false;         // root didn't exist in baseline
    bool is_removed = false;     // root no longer exists
    bool became_approximate = false; // matched root: exact in the baseline, approximate now
    bool regression = false;         // counts toward --fail-on-regression
    bool improvement = false;
};

// Regression rule (keep in sync with `svlens help metrics`):
//   matched root: regression when raw_delta > 0 or depth_delta > 0, or when
//                 it became approximate (a lower bound cannot show it did
//                 not grow), otherwise improvement when raw_delta < 0 or
//                 depth_delta < 0 and it is exact now (a lower bound that
//                 drops proves nothing);
//   new root:     regression when its raw transform count is > 0;
//   removed root: improvement.
struct BaselineDiffResult {
    bool has_baseline = false;
    std::string baseline_path;
    int32_t total_raw_delta = 0;
    int32_t total_norm_delta = 0;
    uint32_t matched_roots = 0;
    uint32_t regressions = 0;
    uint32_t improvements = 0;
    uint32_t new_roots = 0;
    uint32_t removed_roots = 0;
    std::vector<RootDiff> root_diffs; // current roots in order, then removed roots
    std::vector<std::string> warnings; // baselineWarnings(), also printed to stderr
};

BaselineDiffResult computeBaselineDiff(const BaselineReport& baseline, const std::vector<RootMetrics>& currentRoots);

} // namespace metrics
