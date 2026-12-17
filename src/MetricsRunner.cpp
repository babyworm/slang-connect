#include "MetricsRunner.h"
#include "CompilationSession.h"
#include "JsonUtils.h"
#include "metrics/TransformExtractor.h"
#include "metrics/TransformGraph.h"
#include "metrics/BaselineDiff.h"
#include "metrics/ConeAnalyzer.h"
#include "metrics/Normalization.h"

#include <slang/ast/Compilation.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fmt/core.h>
#include <fstream>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace metrics {

namespace {

struct RootResult {
    std::string root_id;
    std::string root_kind;
    ConeSummary cone;
    NormalizationResult norm;
};

struct FfPathResult {
    std::string source_ff;
    std::string dest_ff;
    bool has_comb_logic = false;
    uint32_t comb_signal_count = 0;
    uint32_t normalized_comb_count = 0;
    std::string sync_type = "unknown";
    std::vector<std::string> path;
    bool approximate = false;
    std::string provenance_level; // partial_slice | provenance_backed
};

std::string jsonBool(bool v) { return v ? "true" : "false"; }

// The options that change the measured numbers, recorded in the report's
// `options` and checked against a --baseline's.
std::vector<RunOption> measuredRunOptions(const MetricsCliOptions& opts) {
    return {{"max_depth", "--max-depth", std::to_string(opts.maxDepth)},
            {"max_for_unroll", "--max-for-unroll", std::to_string(opts.maxForUnroll)},
            {"normalize_bit_lanes", "--normalize-bit-lanes", jsonBool(opts.normalizeBitLanes)},
            {"lane_min_width", "--lane-min-width", std::to_string(opts.laneMinWidth)}};
}

using svlens::jsonStr;

// Everything a report writer needs. `results` holds every analyzed root and
// feeds the design-level summary/analysis; `listed` is what --topk keeps.
struct ReportContext {
    const std::string& topModule;
    const std::vector<RootResult>& results;
    const std::vector<const RootResult*>& listed;
    const std::vector<FfPathResult>& ffPaths;
    const TransformGraph& graph;
    const BaselineDiffResult& diff;
    const MetricsCliOptions& opts;
    bool jsonWritten; // markdown points here for --emit-cones / --emit-raw-graph detail

    bool truncated() const { return listed.size() < results.size(); }
};

std::string ioError(std::string_view what, const fs::path& file) {
    std::string message = fmt::format("{} '{}'", what, file.string());
    if (errno != 0)
        message += fmt::format(": {}", std::strerror(errno));
    return message;
}

bool openReport(std::ofstream& ofs, const fs::path& file, std::string& error) {
    errno = 0;
    ofs.open(file, std::ios::out | std::ios::trunc);
    if (!ofs) {
        error = ioError("cannot write report", file);
        return false;
    }
    return true;
}

// Flushes and closes; a write that failed at any point (disk full, I/O error)
// leaves the stream failed, so it is reported here rather than ignored.
bool closeReport(std::ofstream& ofs, const fs::path& file, std::string& error) {
    if (ofs)
        ofs.flush();
    const bool failed = !ofs;
    ofs.close();
    if (failed || ofs.fail()) {
        error = ioError("failed while writing report", file);
        return false;
    }
    return true;
}

// Unsupported events by kind: the count, the first kMaxExamples details
// (each naming its location and affected roots), and every location and
// affected root of the kind.
constexpr size_t kMaxExamples = 3;
struct UnsupAgg {
    uint32_t count = 0;
    std::vector<std::string> examples;
    std::set<std::string> sourceLocs;
    std::set<std::string> roots;
};

std::map<std::string, UnsupAgg> aggregateUnsupported(const TransformGraph& graph) {
    std::map<std::string, UnsupAgg> agg;
    for (auto& evt : graph.unsupported_events) {
        auto& a = agg[evt.kind];
        a.count++;
        if (a.examples.size() < kMaxExamples && !evt.detail.empty())
            a.examples.push_back(evt.detail);
        if (!evt.source_loc.empty())
            a.sourceLocs.insert(evt.source_loc);
        a.roots.insert(evt.roots.begin(), evt.roots.end());
    }
    return agg;
}

bool writeJsonReport(const fs::path& file, const ReportContext& ctx, std::string& error) {
    const auto& results = ctx.results;
    const auto& ffPaths = ctx.ffPaths;
    const auto& graph = ctx.graph;
    const auto& diff = ctx.diff;
    const auto& opts = ctx.opts;

    std::ofstream ofs;
    if (!openReport(ofs, file, error))
        return false;

    int outputCount = 0;
    int ffdCount = 0;
    uint32_t totalRaw = 0;
    uint32_t totalNorm = 0;
    uint32_t totalLaneGroups = 0; // per-root groups, summed: lanes of different roots stay apart
    uint32_t approxCones = 0;
    uint32_t maxOutputCone = 0;
    uint32_t maxFfdCone = 0;

    // normalization.groups summarizes the group shapes by signature
    std::map<std::string, NormalizationGroup> mergedGroups;

    for (auto& r : results) {
        if (r.root_kind == "output") {
            ++outputCount;
            if (r.cone.raw_node_count > maxOutputCone)
                maxOutputCone = r.cone.raw_node_count;
        } else {
            ++ffdCount;
            if (r.cone.raw_node_count > maxFfdCone)
                maxFfdCone = r.cone.raw_node_count;
        }
        totalRaw += r.cone.raw_node_count;
        totalNorm += r.norm.normalized_count;
        totalLaneGroups += static_cast<uint32_t>(r.norm.groups.size());
        if (r.cone.approximate) ++approxCones;

        for (auto& g : r.norm.groups) {
            auto& mg = mergedGroups[g.signature];
            mg.signature = g.signature;
            mg.multiplicity += g.multiplicity;
            mg.collapsed_from += g.collapsed_from;
            if (mg.representative_width == 0)
                mg.representative_width = g.representative_width;
        }
    }

    const auto unsupportedAgg = aggregateUnsupported(graph);

    ofs << "{\n";
    ofs << "  \"version\": \"" << kReportVersion << "\",\n";
    ofs << "  \"tool_version\": \"" << SVLENS_VERSION << "\",\n";
    ofs << "  \"top\": " << jsonStr(ctx.topModule) << ",\n";

    // run options a baseline must share: the root selection and listing,
    // then every option that changes the measured numbers
    ofs << "  \"options\": {\n";
    ofs << "    \"roots\": " << jsonStr(opts.roots) << ",\n";
    ofs << "    \"topk\": " << std::max(opts.topK, 0);
    for (auto& o : measuredRunOptions(opts))
        ofs << ",\n    \"" << o.key << "\": " << o.value;
    ofs << "\n  },\n";

    // summary (whole design, independent of --topk)
    ofs << "  \"summary\": {\n";
    ofs << "    \"outputs_analyzed\": " << outputCount << ",\n";
    ofs << "    \"ff_d_roots_analyzed\": " << ffdCount << ",\n";
    ofs << "    \"cones_analyzed\": " << results.size() << ",\n";
    ofs << "    \"approximate_cones\": " << approxCones << ",\n";
    ofs << "    \"unsupported_count\": " << graph.unsupported_events.size() << ",\n";
    ofs << "    \"roots_listed\": " << ctx.listed.size() << ",\n";
    ofs << "    \"roots_truncated\": " << jsonBool(ctx.truncated()) << "\n";
    ofs << "  },\n";

    // analysis
    ofs << "  \"analysis\": {\n";
    ofs << "    \"raw_transform_count\": " << totalRaw << ",\n";
    ofs << "    \"normalized_transform_count\": " << totalNorm << ",\n";
    ofs << "    \"repeated_lane_groups\": " << totalLaneGroups << ",\n";
    ofs << "    \"ff_to_ff_paths\": " << ffPaths.size() << ",\n";
    ofs << "    \"max_output_cone\": " << maxOutputCone << ",\n";
    ofs << "    \"max_ffd_cone\": " << maxFfdCone << "\n";
    ofs << "  },\n";

    // roots (limited by --topk)
    const auto& listed = ctx.listed;
    ofs << "  \"roots\": [\n";
    for (size_t i = 0; i < listed.size(); ++i) {
        auto& r = *listed[i];
        ofs << "    {\n";
        ofs << "      \"root_id\": " << jsonStr(r.root_id) << ",\n";
        ofs << "      \"root_kind\": " << jsonStr(r.root_kind) << ",\n";
        ofs << "      \"raw_node_count\": " << r.cone.raw_node_count << ",\n";
        ofs << "      \"logic_depth_est\": " << r.cone.logic_depth_est << ",\n";
        ofs << "      \"max_fanout\": " << r.cone.max_fanout << ",\n";
        ofs << "      \"gate_cost_proxy\": " << r.cone.gate_cost_proxy << ",\n";
        ofs << "      \"normalized_transform_count\": " << r.norm.normalized_count << ",\n";
        ofs << "      \"repeated_lane_group_count\": "
            << static_cast<uint32_t>(r.norm.groups.size()) << ",\n";
        ofs << "      \"source_inputs\": " << r.cone.source_input_count << ",\n";
        ofs << "      \"source_ffs\": " << r.cone.source_ff_count << ",\n";
        ofs << "      \"approximate\": " << jsonBool(r.cone.approximate) << "\n";
        ofs << "    }";
        if (i + 1 < listed.size())
            ofs << ",";
        ofs << "\n";
    }
    ofs << "  ],\n";

    // ff_paths
    ofs << "  \"ff_paths\": [\n";
    for (size_t i = 0; i < ffPaths.size(); ++i) {
        auto& fp = ffPaths[i];
        ofs << "    {\n";
        ofs << "      \"source_ff\": " << jsonStr(fp.source_ff) << ",\n";
        ofs << "      \"dest_ff\": " << jsonStr(fp.dest_ff) << ",\n";
        ofs << "      \"has_comb_logic\": " << jsonBool(fp.has_comb_logic) << ",\n";
        ofs << "      \"comb_signal_count\": " << fp.comb_signal_count << ",\n";
        ofs << "      \"normalized_comb_count\": " << fp.normalized_comb_count << ",\n";
        ofs << "      \"sync_type\": " << jsonStr(fp.sync_type) << ",\n";
        ofs << "      \"path\": [";
        for (size_t j = 0; j < fp.path.size(); ++j) {
            ofs << jsonStr(fp.path[j]);
            if (j + 1 < fp.path.size()) ofs << ", ";
        }
        ofs << "],\n";
        ofs << "      \"approximate\": " << jsonBool(fp.approximate) << ",\n";
        ofs << "      \"provenance_level\": " << jsonStr(fp.provenance_level) << "\n";
        ofs << "    }";
        if (i + 1 < ffPaths.size()) ofs << ",";
        ofs << "\n";
    }
    ofs << "  ],\n";

    // normalization
    ofs << "  \"normalization\": {\n";
    ofs << "    \"enabled\": " << jsonBool(opts.normalizeBitLanes) << ",\n";
    ofs << "    \"lane_min_width\": " << opts.laneMinWidth << ",\n";
    ofs << "    \"groups\": [\n";
    {
        size_t gi = 0;
        for (auto& [sig, g] : mergedGroups) {
            ofs << "      {\n";
            ofs << "        \"signature\": " << jsonStr(g.signature) << ",\n";
            ofs << "        \"multiplicity\": " << g.multiplicity << ",\n";
            ofs << "        \"representative_width\": " << g.representative_width << ",\n";
            ofs << "        \"collapsed_from\": " << g.collapsed_from << "\n";
            ofs << "      }";
            if (gi + 1 < mergedGroups.size()) ofs << ",";
            ofs << "\n";
            ++gi;
        }
    }
    ofs << "    ]\n";
    ofs << "  },\n";

    // unsupported
    ofs << "  \"unsupported\": [\n";
    {
        size_t ui = 0;
        for (auto& [kind, agg] : unsupportedAgg) {
            auto list = [&](const char* key, const auto& items) {
                ofs << ",\n      \"" << key << "\": [";
                size_t n = 0;
                for (auto& item : items)
                    ofs << (n++ ? ", " : "") << jsonStr(item);
                ofs << "]";
            };
            ofs << "    {\n";
            ofs << "      \"kind\": " << jsonStr(kind) << ",\n";
            ofs << "      \"count\": " << agg.count;
            if (!agg.examples.empty())
                list("examples", agg.examples);
            list("source_locs", agg.sourceLocs);
            list("roots", agg.roots);
            ofs << "\n    }";
            if (ui + 1 < unsupportedAgg.size()) ofs << ",";
            ofs << "\n";
            ++ui;
        }
    }
    ofs << "  ]";

    // Baseline diff (if available)
    if (diff.has_baseline) {
        ofs << ",\n  \"baseline_diff\": {\n";
        ofs << "    \"baseline\": " << jsonStr(diff.baseline_path) << ",\n";
        ofs << "    \"warnings\": [";
        for (size_t i = 0; i < diff.warnings.size(); ++i)
            ofs << (i ? ", " : "") << jsonStr(diff.warnings[i]);
        ofs << "],\n";
        ofs << "    \"total_raw_delta\": " << diff.total_raw_delta << ",\n";
        ofs << "    \"total_norm_delta\": " << diff.total_norm_delta << ",\n";
        ofs << "    \"regressions\": " << diff.regressions << ",\n";
        ofs << "    \"improvements\": " << diff.improvements << ",\n";
        ofs << "    \"matched_roots\": " << diff.matched_roots << ",\n";
        ofs << "    \"new_roots\": " << diff.new_roots << ",\n";
        ofs << "    \"removed_roots\": " << diff.removed_roots << ",\n";
        ofs << "    \"root_diffs\": [\n";
        for (size_t i = 0; i < diff.root_diffs.size(); ++i) {
            auto& rd = diff.root_diffs[i];
            ofs << "      {\"root_id\": " << jsonStr(rd.root_id) << ", \"root_kind\": " << jsonStr(rd.root_kind)
                << ", \"raw_delta\": " << rd.raw_delta << ", \"depth_delta\": " << rd.depth_delta
                << ", \"norm_delta\": " << rd.norm_delta << ", \"is_new\": " << jsonBool(rd.is_new)
                << ", \"is_removed\": " << jsonBool(rd.is_removed)
                << ", \"became_approximate\": " << jsonBool(rd.became_approximate)
                << ", \"regression\": " << jsonBool(rd.regression) << ", \"improvement\": " << jsonBool(rd.improvement)
                << "}";
            if (i + 1 < diff.root_diffs.size()) ofs << ",";
            ofs << "\n";
        }
        ofs << "    ]\n";
        ofs << "  }";
    }

    // --emit-cones: per-root node detail
    if (opts.emitCones) {
        ofs << ",\n  \"cone_detail\": [\n";
        for (size_t i = 0; i < listed.size(); ++i) {
            auto& r = *listed[i];
            ofs << "    {\n";
            ofs << "      \"root_id\": " << jsonStr(r.root_id) << ",\n";
            ofs << "      \"nodes\": [\n";
            for (size_t j = 0; j < r.cone.cone_nodes.size(); ++j) {
                auto& node = graph.nodes[r.cone.cone_nodes[j]];
                ofs << "        {\"id\": " << node.id
                    << ", \"op\": " << jsonStr(node.opKindStr())
                    << ", \"detail\": " << jsonStr(node.op_detail)
                    << ", \"width\": " << node.bit_width
                    << ", \"approx\": " << jsonBool(node.approximate) << "}";
                if (j + 1 < r.cone.cone_nodes.size()) ofs << ",";
                ofs << "\n";
            }
            ofs << "      ]\n";
            ofs << "    }";
            if (i + 1 < listed.size())
                ofs << ",";
            ofs << "\n";
        }
        ofs << "  ]";
    }

    // --emit-raw-graph: full transform graph
    if (opts.emitRawGraph) {
        ofs << ",\n  \"raw_graph\": {\n";
        ofs << "    \"node_count\": " << graph.nodes.size() << ",\n";
        ofs << "    \"nodes\": [\n";
        for (size_t i = 0; i < graph.nodes.size(); ++i) {
            auto& node = graph.nodes[i];
            ofs << "      {\"id\": " << node.id
                << ", \"op\": " << jsonStr(node.opKindStr())
                << ", \"detail\": " << jsonStr(node.op_detail)
                << ", \"output\": " << jsonStr(node.output.canonical())
                << ", \"inputs\": [";
            for (size_t k = 0; k < node.inputs.size(); ++k) {
                ofs << jsonStr(node.inputs[k].canonical());
                if (k + 1 < node.inputs.size()) ofs << ", ";
            }
            ofs << "], \"width\": " << node.bit_width
                << ", \"approx\": " << jsonBool(node.approximate)
                << ", \"source_loc\": " << jsonStr(node.source_loc) << "}";
            if (i + 1 < graph.nodes.size()) ofs << ",";
            ofs << "\n";
        }
        ofs << "    ]\n";
        ofs << "  }";
    }

    ofs << "\n}\n";
    return closeReport(ofs, file, error);
}

std::string signedDelta(int32_t v) {
    return fmt::format("{:+d}", v);
}

const char* diffStatus(const RootDiff& rd) {
    if (rd.is_new)
        return rd.regression ? "new (regression)" : "new";
    if (rd.is_removed)
        return "removed (improvement)";
    if (rd.became_approximate)
        return "regression (became approximate)";
    if (rd.regression)
        return "regression";
    if (rd.improvement)
        return "improvement";
    return "changed";
}

bool writeMarkdownReport(const fs::path& file, const ReportContext& ctx, std::string& error) {
    const auto& results = ctx.results;
    const auto& ffPaths = ctx.ffPaths;
    const auto& graph = ctx.graph;
    const auto& diff = ctx.diff;
    const auto& opts = ctx.opts;

    std::ofstream ofs;
    if (!openReport(ofs, file, error))
        return false;

    ofs << "# Metrics Report: " << ctx.topModule << "\n\n";
    ofs << "Schema version: " << kReportVersion << " | Tool: svlens " << SVLENS_VERSION << "\n\n";

    // Summary (whole design, independent of --topk)
    uint32_t totalRaw = 0, totalNorm = 0, approxCones = 0;
    for (auto& r : results) {
        totalRaw += r.cone.raw_node_count;
        totalNorm += r.norm.normalized_count;
        if (r.cone.approximate) ++approxCones;
    }
    ofs << "## Summary\n\n";
    ofs << "| Metric | Value |\n|---|---|\n";
    ofs << "| Root selection | " << opts.roots << " |\n";
    ofs << "| Roots analyzed | " << results.size() << " |\n";
    if (ctx.truncated())
        ofs << "| Roots listed | " << ctx.listed.size() << " (--topk " << opts.topK << ") |\n";
    ofs << "| Raw transforms | " << totalRaw << " |\n";
    ofs << "| Normalized transforms | " << totalNorm << " |\n";
    ofs << "| Approximate cones | " << approxCones << " |\n";
    ofs << "| FF-to-FF paths | " << ffPaths.size() << " |\n";
    ofs << "| Unsupported events | " << graph.unsupported_events.size() << " |\n\n";

    // Roots table (limited by --topk)
    ofs << "## Roots\n\n";
    if (ctx.truncated())
        ofs << "Top " << ctx.listed.size() << " of " << results.size() << " roots by raw transform count (--topk "
            << opts.topK << ").\n\n";
    ofs << "| Root | Kind | Raw | Depth | Max fanout | Gate cost proxy | Normalized | Inputs | FFs | Approx |\n";
    ofs << "|---|---|---|---|---|---|---|---|---|---|\n";
    for (auto* rp : ctx.listed) {
        auto& r = *rp;
        ofs << "| " << r.root_id << " | " << r.root_kind << " | " << r.cone.raw_node_count << " | "
            << r.cone.logic_depth_est << " | " << r.cone.max_fanout << " | " << r.cone.gate_cost_proxy << " | "
            << r.norm.normalized_count << " | " << r.cone.source_input_count << " | " << r.cone.source_ff_count << " | "
            << (r.cone.approximate ? "yes" : "no") << " |\n";
    }
    ofs << "\n";

    // Baseline diff
    if (diff.has_baseline) {
        ofs << "## Baseline Diff\n\n";
        ofs << "Baseline: `" << diff.baseline_path << "`";
        if (opts.failOnRegression)
            ofs << " (--fail-on-regression: exit 2 when Regressions > 0)";
        ofs << "\n\n";
        if (!diff.warnings.empty()) {
            ofs << "Baseline warnings:\n\n";
            for (auto& warning : diff.warnings)
                ofs << "- The baseline " << warning << "\n";
            ofs << "\n";
        }
        ofs << "| Metric | Value |\n|---|---|\n";
        ofs << "| Matched roots | " << diff.matched_roots << " |\n";
        ofs << "| New roots | " << diff.new_roots << " |\n";
        ofs << "| Removed roots | " << diff.removed_roots << " |\n";
        ofs << "| Regressions | " << diff.regressions << " |\n";
        ofs << "| Improvements | " << diff.improvements << " |\n";
        ofs << "| Raw transform delta | " << signedDelta(diff.total_raw_delta) << " |\n";
        ofs << "| Normalized transform delta | " << signedDelta(diff.total_norm_delta) << " |\n\n";

        size_t changed = 0;
        for (auto& rd : diff.root_diffs) {
            if (!rd.is_new && !rd.is_removed && !rd.became_approximate && rd.raw_delta == 0 && rd.depth_delta == 0 &&
                rd.norm_delta == 0)
                continue;
            if (changed++ == 0) {
                ofs << "| Root | Kind | Status | Raw delta | Depth delta | Normalized delta |\n";
                ofs << "|---|---|---|---|---|---|\n";
            }
            ofs << "| " << rd.root_id << " | " << rd.root_kind << " | " << diffStatus(rd) << " | "
                << signedDelta(rd.raw_delta) << " | " << signedDelta(rd.depth_delta) << " | "
                << signedDelta(rd.norm_delta) << " |\n";
        }
        if (changed == 0)
            ofs << "No root changed.\n";
        ofs << "\n";
    }

    // FF paths
    if (!ffPaths.empty()) {
        ofs << "## FF-to-FF Paths\n\n";
        ofs << "| Source | Dest | Comb | Signals | Sync | Provenance |\n";
        ofs << "|---|---|---|---|---|---|\n";
        for (auto& fp : ffPaths) {
            ofs << "| " << fp.source_ff << " | " << fp.dest_ff
                << " | " << (fp.has_comb_logic ? "yes" : "no")
                << " | " << fp.comb_signal_count
                << " | " << fp.sync_type
                << " | " << fp.provenance_level << " |\n";
        }
        ofs << "\n";
    }

    // Unsupported: per kind, the examples with location and affected roots
    if (!graph.unsupported_events.empty()) {
        ofs << "## Unsupported Constructs\n\n";
        ofs << "Approximate roots are lower bounds. Up to " << kMaxExamples
            << " examples per kind, each with its location and the roots it affects:\n\n";
        for (auto& [kind, agg] : aggregateUnsupported(graph)) {
            ofs << "- **" << kind << "**: " << agg.count << (agg.count == 1 ? " occurrence" : " occurrences") << "\n";
            for (auto& ex : agg.examples)
                ofs << "  - " << ex << "\n";
            if (agg.count > agg.examples.size())
                ofs << "  - ... " << agg.count - agg.examples.size() << " more\n";
        }
        ofs << "\n";
    }

    // Detail that only the JSON report carries
    if (opts.emitCones || opts.emitRawGraph) {
        ofs << "## Cone and Graph Detail\n\n";
        const char* what = opts.emitCones && opts.emitRawGraph
                               ? "Per-root cone detail (--emit-cones) and the raw transform graph "
                                 "(--emit-raw-graph) are"
                           : opts.emitCones ? "Per-root cone detail (--emit-cones) is"
                                            : "The raw transform graph (--emit-raw-graph) is";
        ofs << what << " written only to the JSON report";
        if (ctx.jsonWritten)
            ofs << ": see `metrics_report.json` in this directory.\n\n";
        else
            ofs << ". This run used --format md, so it was not written; "
                   "rerun with --format all.\n\n";
    }

    return closeReport(ofs, file, error);
}

// The roots --topk keeps: the N largest raw transform counts, ties broken by
// root_kind then root_id, returned in report order.
std::vector<const RootResult*> selectListedRoots(const std::vector<RootResult>& results, int topK) {
    std::vector<size_t> order(results.size());
    std::iota(order.begin(), order.end(), size_t{0});
    if (topK > 0 && results.size() > static_cast<size_t>(topK)) {
        // results are already in (root_kind, root_id) order, so a stable sort
        // on raw count alone breaks ties deterministically.
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return results[a].cone.raw_node_count > results[b].cone.raw_node_count;
        });
        order.resize(static_cast<size_t>(topK));
        std::sort(order.begin(), order.end());
    }
    std::vector<const RootResult*> listed;
    listed.reserve(order.size());
    for (size_t idx : order)
        listed.push_back(&results[idx]);
    return listed;
}

void printRunSummary(const MetricsCliOptions& opts, size_t rootCount, size_t listedCount, size_t nodeCount,
                     const BaselineDiffResult& diff, const std::vector<fs::path>& written) {
    std::string topk;
    if (listedCount < rootCount)
        topk = fmt::format("; reports list the top {} (--topk {})", listedCount, opts.topK);
    fmt::print("Metrics analysis complete: {} roots analyzed, {} transform nodes extracted{}\n", rootCount, nodeCount,
               topk);

    if (diff.has_baseline) {
        fmt::print("Baseline comparison: {} regressions, {} improvements, raw delta {} "
                   "vs {} ({} matched, {} new, {} removed roots)\n",
                   diff.regressions, diff.improvements, signedDelta(diff.total_raw_delta), diff.baseline_path,
                   diff.matched_roots, diff.new_roots, diff.removed_roots);
        if (!opts.quiet) {
            constexpr uint32_t kMaxListed = 20;
            uint32_t shown = 0;
            for (auto& rd : diff.root_diffs) {
                if (!rd.regression)
                    continue;
                if (shown++ == kMaxListed) {
                    fmt::print("  ... {} more regressions in the report's baseline diff\n",
                               diff.regressions - kMaxListed);
                    break;
                }
                fmt::print("  regression: {} {}: {}raw {}, depth {}\n", rd.root_kind, rd.root_id,
                           rd.is_new               ? "new root, "
                           : rd.became_approximate ? "became approximate (counts are lower bounds), "
                                                   : "",
                           signedDelta(rd.raw_delta), signedDelta(rd.depth_delta));
            }
        }
    }

    if (!opts.quiet) {
        for (auto& file : written)
            fmt::print("Report: {}\n", file.string());
    }
}

// Extraction, analysis, report writing and the regression gate. `baseline`
// was loaded and checked by the caller (null when no --baseline was given).
int runMetricsAnalysis(slang::ast::Compilation& compilation, const MetricsCliOptions& opts,
                       const BaselineReport* baseline) {
    auto* topInst = compilation.getRoot().topInstances.empty()
                        ? nullptr
                        : compilation.getRoot().topInstances[0];

    for (auto* inst : compilation.getRoot().topInstances) {
        if (inst->name == opts.topModule) {
            topInst = inst;
            break;
        }
    }

    if (!topInst || topInst->name != opts.topModule) {
        printMetricsError(fmt::format("top module '{}' not found in the elaborated design", opts.topModule));
        return commoncli::kToolErrorExit;
    }

    if (const auto error = commoncli::createOutputDirectory(opts.outputDir); !error.empty()) {
        printMetricsError(error);
        return commoncli::kToolErrorExit;
    }

    // Step 1: Extract transformation graph
    TransformExtractor extractor(compilation, opts.topModule, opts.maxForUnroll);
    TransformGraph graph = extractor.extract();

    // Step 2: Analyze and normalize the cone of each selected root, and of
    // every register's ff_d root (FF-to-FF paths need them all).
    ConeAnalyzer coneAnalyzer(graph, opts.maxDepth);

    std::vector<RootResult> results;
    std::vector<RootResult> ffdForPathsOnly; // ff_d roots that --roots leaves out
    for (auto& root : graph.roots) {
        const bool isOutput = (root.kind == ValueRef::Port);
        const bool isFfD = (root.kind == ValueRef::FfDSink);
        const bool selected =
            opts.roots == "all" || (opts.roots == "outputs" && isOutput) || (opts.roots == "ffd" && isFfD);
        if (!selected && !isFfD)
            continue;

        RootResult rr;
        rr.root_id = root.base_name;
        rr.root_kind = isOutput ? "output" : "ff_d";
        rr.cone = coneAnalyzer.analyzeCone(root);
        rr.norm = normalizeCone(graph, rr.cone.cone_nodes, opts.normalizeBitLanes, opts.laneMinWidth);
        (selected ? results : ffdForPathsOnly).push_back(std::move(rr));
    }

    // Sort results for deterministic output: root_kind, then root_id.
    std::stable_sort(results.begin(), results.end(), [](const RootResult& a, const RootResult& b) {
        if (a.root_kind != b.root_kind)
            return a.root_kind < b.root_kind;
        return a.root_id < b.root_id;
    });

    // Step 3: a cone cut by --max-depth is approximate; say where and which
    // roots, like any other cause of an approximate cone.
    {
        std::map<std::string, std::vector<std::string>> cutRoots; // cut location -> roots
        for (const auto* list : {&results, &ffdForPathsOnly})
            for (auto& r : *list)
                if (r.cone.depth_limited)
                    cutRoots[graph.nodes[static_cast<size_t>(r.cone.depth_cut_node)].source_loc].push_back(
                        r.root_kind + ":" + r.root_id);
        for (auto& [loc, roots] : cutRoots) {
            UnsupportedEvent evt;
            evt.kind = "depth_limit";
            evt.source_loc = loc;
            evt.detail = fmt::format("cone cut at --max-depth {} logic levels", opts.maxDepth);
            evt.roots = roots;
            finishUnsupportedDetail(evt);
            graph.unsupported_events.push_back(std::move(evt));
        }
    }

    // Step 4: FF-to-FF paths. A register's ff_d cone reaches the Q outputs
    // of the registers that feed it, including its D root itself when it
    // is another register's Q (q2 <= q1). Registers are matched by the Q
    // signal's hierarchical path.
    std::vector<FfPathResult> ffPaths;
    {
        std::unordered_map<std::string, const RootResult*> ffdCone; // register -> its cone
        for (const auto* list : {&results, &ffdForPathsOnly})
            for (auto& r : *list)
                if (r.root_kind == "ff_d")
                    ffdCone.emplace(r.root_id, &r);
        std::unordered_map<std::string, std::string> ffByQ; // Q hier_path -> register
        for (auto& ff : graph.flip_flops)
            ffByQ.emplace(ff.q_ref.hier_path, ff.name);

        for (auto& destFf : graph.flip_flops) {
            auto coneIt = ffdCone.find(destFf.name);
            if (coneIt == ffdCone.end())
                continue;
            const ConeSummary& dCone = coneIt->second->cone;
            for (auto& q : dCone.source_ffs) {
                auto src = ffByQ.find(q);
                if (src == ffByQ.end())
                    continue;
                FfPathResult fp;
                fp.source_ff = src->second;
                fp.dest_ff = destFf.name;
                // Per source register: a logic level on some path from its
                // Q to the D. Wiring (renames, selects, concatenations) is
                // not logic.
                fp.has_comb_logic = dCone.source_ffs_through_logic.count(q) > 0;
                fp.comb_signal_count = dCone.raw_node_count;
                fp.normalized_comb_count = coneIt->second->norm.normalized_count;
                fp.path = dCone.signal_chain;
                fp.approximate = dCone.approximate;
                fp.sync_type = dCone.approximate ? "unknown" : fp.has_comb_logic ? "combinational" : "direct";
                fp.provenance_level = dCone.approximate ? "partial_slice" : "provenance_backed";
                ffPaths.push_back(std::move(fp));
            }
        }

        // Sort for deterministic output: source_ff, dest_ff
        std::sort(ffPaths.begin(), ffPaths.end(),
                  [](const FfPathResult& a, const FfPathResult& b) {
                      if (a.source_ff != b.source_ff) return a.source_ff < b.source_ff;
                      return a.dest_ff < b.dest_ff;
                  });
    }

    // Step 5: --topk limits the listed roots only; summary and analysis
    // aggregates keep describing every analyzed root.
    const std::vector<const RootResult*> listed = selectListedRoots(results, opts.topK);

    // Step 6: Baseline diff (always against every analyzed root)
    BaselineDiffResult diff;
    if (baseline) {
        std::vector<RootMetrics> currentRoots;
        currentRoots.reserve(results.size());
        for (auto& r : results)
            currentRoots.push_back({r.root_id, r.root_kind, r.cone.raw_node_count, r.cone.logic_depth_est,
                                    r.norm.normalized_count, r.cone.approximate});
        diff = computeBaselineDiff(*baseline, currentRoots);
        diff.warnings = baselineWarnings(*baseline, measuredRunOptions(opts));
    }

    // Step 7: Write reports. A failed write is a tool error: no "Report:"
    // line is printed for it and the run exits 255.
    std::vector<fs::path> written;
    std::string error;
    ReportContext ctx{opts.topModule, results, listed, ffPaths, graph, diff, opts, wantsJsonReport(opts)};
    if (wantsJsonReport(opts)) {
        auto file = fs::path(opts.outputDir) / "metrics_report.json";
        if (!writeJsonReport(file, ctx, error)) {
            printMetricsError(error);
            return commoncli::kToolErrorExit;
        }
        written.push_back(file);
    }
    if (wantsMarkdownReport(opts)) {
        auto file = fs::path(opts.outputDir) / "metrics_report.md";
        if (!writeMarkdownReport(file, ctx, error)) {
            printMetricsError(error);
            return commoncli::kToolErrorExit;
        }
        written.push_back(file);
    }

    printRunSummary(opts, results.size(), listed.size(), graph.nodes.size(), diff, written);

    if (diff.has_baseline && diff.regressions > 0 && opts.failOnRegression) {
        fmt::print(stderr,
                   "svlens metrics: {} root(s) regressed vs baseline '{}' "
                   "(--fail-on-regression, exit 2)\n",
                   diff.regressions, diff.baseline_path);
        return 2;
    }
    return 0;
}

} // anonymous namespace

bool loadBaselineForRun(const MetricsCliOptions& opts, BaselineReport& baseline) {
    if (opts.failOnRegression && opts.baselineFile.empty()) {
        printMetricsError("--fail-on-regression requires --baseline <metrics_report.json>");
        return false;
    }
    if (opts.baselineFile.empty())
        return true;
    std::string error;
    if (!loadBaselineReport(opts.baselineFile, baseline, error)) {
        printMetricsError(fmt::format("--baseline '{}': {}", opts.baselineFile, error));
        return false;
    }
    const auto runOptions = measuredRunOptions(opts);
    if (auto why = baselineComparabilityError(baseline, opts.roots, runOptions, opts.topModule); !why.empty()) {
        printMetricsError(fmt::format("--baseline '{}' {}", opts.baselineFile, why));
        return false;
    }
    for (auto& warning : baselineWarnings(baseline, runOptions))
        printMetricsWarning(fmt::format("--baseline '{}' {}", opts.baselineFile, warning));
    return true;
}

int runMetricsWithCompilation(slang::ast::Compilation& compilation, const MetricsCliOptions& opts,
                              const BaselineReport* baseline) {
    return runMetricsAnalysis(compilation, opts, baseline);
}

int runMetricsWithCompilation(slang::ast::Compilation& compilation, const MetricsCliOptions& opts) {
    BaselineReport baseline;
    if (!loadBaselineForRun(opts, baseline))
        return commoncli::kToolErrorExit;
    return runMetricsAnalysis(compilation, opts, opts.baselineFile.empty() ? nullptr : &baseline);
}

} // namespace metrics

int runMetricsMain(int argc, char* argv[]) {
    std::vector<std::string> compilationArgs;
    auto opts = metrics::parseMetricsArgs(argc, argv, compilationArgs);

    if (opts.showHelp) {
        metrics::printMetricsUsage();
        return 0;
    }
    if (opts.showVersion) {
        fmt::print("svlens metrics " SVLENS_VERSION "\n");
        return 0;
    }
    // The options (-o included) and then --baseline, before compiling: a bad
    // one should not cost a full elaboration.
    if (!metrics::validateMetricsOptions(opts) || !metrics::checkMetricsInputFiles(opts))
        return commoncli::kToolErrorExit;
    metrics::BaselineReport baseline;
    if (!metrics::loadBaselineForRun(opts, baseline))
        return commoncli::kToolErrorExit;

    svlens::CompilationSession session;
    std::string error;
    if (!session.compile(compilationArgs, &error)) {
        metrics::printMetricsError(error);
        return commoncli::kToolErrorExit;
    }

    return metrics::runMetricsAnalysis(session.compilation(), opts, opts.baselineFile.empty() ? nullptr : &baseline);
}
