// Usage-review regressions for CDC reports: DOT edge styles (cdc-15),
// write failures (cdc-10), non-empty relationships (rs-05), waiver
// provenance and unused waivers (cdc-07, rs-21), the recognized synchronizer
// in Markdown (cdc-19), and the waiver template (rs-12).
#include <catch2/catch_test_macros.hpp>

#include "sv-cdccheck/report_generator.h"
#include "sv-cdccheck/waiver.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace sv_cdccheck;

namespace {

std::string readFile(const fs::path& path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string jsonOf(const ReportGenerator& generator) {
    const auto path = fs::temp_directory_path() / ("svlens_cdc_usage_reports_" + std::to_string(::getpid()) + ".json");
    REQUIRE(generator.generateJSON(path));
    auto text = readFile(path);
    fs::remove(path);
    return text;
}

} // namespace

namespace {

struct DotFixture {
    AnalysisResult result;
    ClockDomain* a = nullptr;
    ClockDomain* b = nullptr;

    DotFixture() {
        auto srcA = std::make_unique<ClockSource>();
        srcA->name = "clk_a";
        auto* pa = result.clock_db.addSource(std::move(srcA));
        a = result.clock_db.findOrCreateDomain(pa, Edge::Posedge);
        auto srcB = std::make_unique<ClockSource>();
        srcB->name = "clk_b";
        auto* pb = result.clock_db.addSource(std::move(srcB));
        b = result.clock_db.findOrCreateDomain(pb, Edge::Posedge);
        result.clock_db.relationships.push_back({pa, pb, DomainRelationship::Type::Asynchronous});
    }

    FFNode* ff(const std::string& path, ClockDomain* domain) {
        auto node = std::make_unique<FFNode>();
        node->hier_path = path;
        node->domain = domain;
        result.ff_nodes.push_back(std::move(node));
        return result.ff_nodes.back().get();
    }

    void crossing(const std::string& id, ViolationCategory category, SyncType sync, FFNode* src, FFNode* dst) {
        FFEdge edge;
        edge.source = src;
        edge.dest = dst;
        result.edges.push_back(edge);
        CrossingReport report;
        report.id = id;
        report.category = category;
        report.sync_type = sync;
        report.source_signal = src->hier_path;
        report.dest_signal = dst->hier_path;
        report.source_domain = src->domain;
        report.dest_domain = dst->domain;
        report.rule = "Ac_cdc01";
        result.crossings.push_back(report);
    }
};

} // namespace

TEST_CASE("CDC usage: repeated crossings keep clock roots distinct per edge and report", "[cdc][report][lineage]") {
    DotFixture fx;
    auto& db = fx.result.clock_db;
    auto* falling = db.findOrCreateDomain(fx.b->source, Edge::Negedge);
    auto* src = fx.ff("top.src", fx.b);
    auto* dst = fx.ff("top.dst", falling);
    // A large alias set and many crossings expose a per-crossing net walk.
    for (int i = 0; i < 4096; ++i) {
        auto net = std::make_unique<ClockNet>();
        net->hier_path = "top.clk_" + std::to_string(i);
        net->source = fx.b->source;
        db.root_by_path[net->hier_path] = fx.a->source;
        db.addNet(std::move(net));
    }
    db.root_by_path["top.other"] = fx.b->source;
    for (int i = 0; i < 1024; ++i)
        fx.crossing("INFO-" + std::to_string(i), ViolationCategory::Info, SyncType::None, src, dst);

    ReportGenerator generator(fx.result);
    auto checkRoots = [&](const std::string& source) {
        const auto json = jsonOf(generator);
        const std::string fields = R"("source_root_domain": ")" + source + R"(", "dest_root_domain": "clk_b")";
        size_t count = 0;
        for (auto at = json.find(fields); at != std::string::npos; at = json.find(fields, at + fields.size()))
            ++count;
        CHECK(count == fx.result.crossings.size());
    };
    checkRoots("clk_a");
    // Conflicting roots make only the rising-edge domain ambiguous.
    db.root_by_path["top.clk_4095"] = fx.b->source;
    checkRoots("");
}

TEST_CASE("CDC usage: DOT paints only unsynchronized crossings red", "[cdc][report][dot][usage]") {
    DotFixture fx;
    fx.crossing("VIOLATION-1", ViolationCategory::Violation, SyncType::None, fx.ff("top.a_q", fx.a),
                fx.ff("top.b_q", fx.b));
    fx.crossing("INFO-1", ViolationCategory::Info, SyncType::TwoFF, fx.ff("top.a_s", fx.a), fx.ff("top.sync1", fx.b));
    ReportGenerator generator(fx.result);
    const auto path = fs::temp_directory_path() / ("svlens_usage_" + std::to_string(::getpid()) + ".dot");
    REQUIRE(generator.generateDOT(path));
    const auto dot = readFile(path);
    fs::remove(path);
    CHECK(dot.find("top_a_q -> top_b_q [color=red") != std::string::npos);
    CHECK(dot.find("top_a_s -> top_sync1 [color=darkgreen, label=\"sync: two_ff\"]") != std::string::npos);
    CHECK(dot.find("top_a_s -> top_sync1 [color=red") == std::string::npos);
}

TEST_CASE("CDC usage: report writers return false when the file cannot be written", "[cdc][report][usage]") {
    DotFixture fx;
    ReportGenerator generator(fx.result);
    const auto dir = fs::temp_directory_path() / ("svlens_usage_dir_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    CHECK_FALSE(generator.generateJSON(dir));
    CHECK_FALSE(generator.generateMarkdown(dir));
    CHECK_FALSE(generator.generateHTML(dir));
    CHECK_FALSE(generator.generateSDC(dir));
    CHECK_FALSE(generator.generateDOT(dir));
    CHECK_FALSE(generator.generateWaiverTemplate(dir));
    fs::remove_all(dir);
}

TEST_CASE("CDC usage: relationship is never empty in JSON", "[cdc][report][usage]") {
    DotFixture fx;
    auto* dst = fx.ff("top.q", fx.b);
    CrossingReport clockMux;
    clockMux.id = "VIOLATION-CLKMUX-1";
    clockMux.category = ViolationCategory::Violation;
    clockMux.rule = "Ac_cdc05";
    clockMux.source_signal = "top.clk_mux";
    clockMux.dest_signal = dst->hier_path;
    clockMux.dest_domain = fx.b;
    fx.result.crossings.push_back(clockMux);
    CrossingReport resetPair;
    resetPair.id = "CAUTION-1";
    resetPair.category = ViolationCategory::Caution;
    resetPair.rule = "Ac_cdc06";
    resetPair.source_signal = "top.rst_q";
    resetPair.dest_signal = "top.q";
    resetPair.source_domain = fx.a;
    resetPair.dest_domain = fx.b;
    fx.result.crossings.push_back(resetPair);

    ReportGenerator generator(fx.result);
    CHECK(generator.relationshipFor(fx.result.crossings[0]) == "not_applicable");
    CHECK(generator.relationshipFor(fx.result.crossings[1]) == "asynchronous");
    CHECK(jsonOf(generator).find("\"relationship\": \"\"") == std::string::npos);
}

TEST_CASE("CDC usage: waived crossings carry provenance; Markdown shows the synchronizer",
          "[cdc][report][waiver][usage]") {
    DotFixture fx;
    fx.crossing("WAIVED-1", ViolationCategory::Waived, SyncType::None, fx.ff("top.a_q", fx.a), fx.ff("top.b_q", fx.b));
    WaiverRecord waiver;
    waiver.id = "W-7";
    waiver.crossing = "top.a_q -> top.b_*";
    waiver.reason = "quasi-static";
    waiver.owner = "alice";
    waiver.original_id = "VIOLATION-1";
    waiver.original_category = ViolationCategory::Violation;
    fx.result.crossings[0].waiver = waiver;
    fx.crossing("INFO-1", ViolationCategory::Info, SyncType::TwoFF, fx.ff("top.a_s", fx.a), fx.ff("top.s1", fx.b));
    WaiverRecord unused;
    unused.id = "W-STALE";
    unused.pattern = "top.gone.*";
    unused.reason = "old";
    fx.result.unused_waivers.push_back(unused);

    ReportGenerator generator(fx.result);
    const auto json = jsonOf(generator);
    CHECK(json.find("\"waiver\": {\"id\": \"W-7\", \"source\": \"waiver_file\", \"crossing\": "
                    "\"top.a_q -> top.b_*\", \"reason\": \"quasi-static\", \"owner\": \"alice\"") != std::string::npos);
    CHECK(json.find("\"original_id\": \"VIOLATION-1\"") != std::string::npos);
    CHECK(json.find("\"unused_waivers\": [{\"waiver_id\": \"W-STALE\"") != std::string::npos);

    const auto path = fs::temp_directory_path() / ("svlens_usage_" + std::to_string(::getpid()) + ".md");
    REQUIRE(generator.generateMarkdown(path));
    const auto md = readFile(path);
    fs::remove(path);
    CHECK(md.find("### VIOLATION-1") == std::string::npos);
    CHECK(md.find("### WAIVED-1: clk_a -> clk_b") != std::string::npos);
    CHECK(md.find("- Waived by: W-7: quasi-static (alice); was VIOLATION-1\n") != std::string::npos);
    CHECK(md.find("- Synchronizer: two_ff (recognized)") != std::string::npos);
    CHECK(md.find("- Synchronizer: none recognized") != std::string::npos);
    CHECK(md.find("## Unused Waivers") != std::string::npos);
}

TEST_CASE("CDC usage: waiver template cannot waive until reviewed; --strict adds CAUTIONs",
          "[cdc][report][waiver][usage]") {
    DotFixture fx;
    fx.crossing("VIOLATION-1", ViolationCategory::Violation, SyncType::None, fx.ff("top.a_q", fx.a),
                fx.ff("top.b_q", fx.b));
    fx.crossing("CAUTION-1", ViolationCategory::Caution, SyncType::None, fx.ff("top.a_c", fx.a),
                fx.ff("top.b_c", fx.b));
    ReportGenerator generator(fx.result);
    const auto path = fs::temp_directory_path() / ("svlens_usage_tmpl_" + std::to_string(::getpid()) + ".yaml");

    REQUIRE(generator.generateWaiverTemplate(path, /*includeCautions=*/false));
    WaiverManager plain;
    CHECK_FALSE(plain.loadFile(path.string()));
    CHECK(plain.error().find("empty 'reason'") != std::string::npos);
    CHECK(readFile(path).find("top.a_c") == std::string::npos);

    REQUIRE(generator.generateWaiverTemplate(path, /*includeCautions=*/true));
    CHECK(readFile(path).find("crossing: \"top.a_c -> top.b_c\"") != std::string::npos);
    fs::remove(path);
}
