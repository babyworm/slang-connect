// Usage-review regressions for CDC analysis: SDC source objects that match
// nothing in the design (cdc-18) and trusted synchronizer cells (cdc-01).
#include <catch2/catch_test_macros.hpp>

#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/crossing_detector.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/report_generator.h"
#include "sv-cdccheck/sdc_parser.h"
#include "sv-cdccheck/sync_verifier.h"

#include <slang/ast/Compilation.h>
#include <slang/syntax/SyntaxTree.h>
#include <slang/util/Bag.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <tuple>
#include <vector>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace sv_cdccheck;

namespace {

fs::path writeTemp(const std::string& content, const std::string& suffix) {
    static int counter = 0;
    auto path = fs::temp_directory_path() /
                ("svlens_cdc_usage_analysis_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + suffix);
    std::ofstream(path, std::ios::binary) << content;
    return path;
}

// `top` must outlive the compilation (slang keeps a string_view): pass a literal.
std::unique_ptr<slang::ast::Compilation> compileSV(const std::string& source, const char* top = nullptr) {
    auto tree = slang::syntax::SyntaxTree::fromText(source);
    slang::Bag options;
    if (top) {
        slang::ast::CompilationOptions compilationOptions;
        compilationOptions.topModules.emplace(top);
        options.set(compilationOptions);
    }
    auto compilation = std::make_unique<slang::ast::Compilation>(options);
    compilation->addSyntaxTree(tree);
    compilation->getRoot();
    return compilation;
}

// Clock tree -> FFs -> edges -> crossings -> synchronizer verification with
// `requiredStages`, as svlens cdc runs it.
struct StagePipeline {
    std::unique_ptr<slang::ast::Compilation> compilation;
    ClockDatabase db;
    std::unique_ptr<FFClassifier> classifier;
    std::vector<FFEdge> edges;
    std::vector<CrossingReport> crossings;

    StagePipeline(const std::string& source, const char* top, int requiredStages)
        : compilation(compileSV(source, top)) {
        ClockTreeAnalyzer analyzer(*compilation, db);
        analyzer.analyze();
        classifier = std::make_unique<FFClassifier>(*compilation, db);
        classifier->analyze();
        ConnectivityBuilder connectivity(*compilation, classifier->getFFNodes());
        connectivity.analyze();
        edges = connectivity.getEdges();
        CrossingDetector detector(edges, db);
        detector.analyze();
        crossings = detector.getCrossings();
        SyncVerifier verifier(crossings, classifier->getFFNodes(), edges, &db);
        verifier.setRequiredStages(requiredStages);
        verifier.analyze();
    }
};

// One design per string keeps each case readable; modules outside the --top
// hierarchy are not analyzed (see the "outside --top" test below).
constexpr const char* kFourFF = R"(
    module four_ff_unit(input logic clk_a, clk_b, d, output logic q);
        logic a_q, s1, s2, s3, s4;
        always_ff @(posedge clk_a) a_q <= d;
        always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; s4 <= s3; end
        assign q = s4;
    endmodule
)";

constexpr const char* kShiftSync = R"(
    module shift_sync_unit #(parameter int STAGES = 3)(input logic clk_i, serial_i, output logic serial_o);
        logic [STAGES-1:0] reg_q;
        always_ff @(posedge clk_i) reg_q <= {reg_q[STAGES-2:0], serial_i};
        assign serial_o = reg_q[STAGES-1];
    endmodule
    module shift_top_unit(input logic clk_a, clk_b, d, output logic q);
        logic a_q;
        always_ff @(posedge clk_a) a_q <= d;
        shift_sync_unit #(.STAGES(4)) u_s(.clk_i(clk_b), .serial_i(a_q), .serial_o(q));
    endmodule
)";

constexpr const char* kHandshake = R"(
    module handshake_unit(input logic src_clk, dst_clk, req_in, ack_in);
        logic req_src_q, req_sync_ff1, req_sync_ff2, ack_dst_q, ack_sync_ff1, ack_sync_ff2;
        always_ff @(posedge src_clk) req_src_q <= req_in;
        always_ff @(posedge dst_clk) begin req_sync_ff1 <= req_src_q; req_sync_ff2 <= req_sync_ff1; end
        always_ff @(posedge dst_clk) ack_dst_q <= ack_in ^ req_sync_ff2;
        always_ff @(posedge src_clk) begin ack_sync_ff1 <= ack_dst_q; ack_sync_ff2 <= ack_sync_ff1; end
    endmodule
)";

} // namespace

TEST_CASE("CDC usage: SDC create_clock target typo is named", "[cdc][sdc][usage]") {
    auto compilation = compileSV(R"(
        module sdc_target_top(input logic clk_a, input logic d, output logic q);
            always_ff @(posedge clk_a) q <= d;
        endmodule
    )");
    auto path = writeTemp("create_clock -name a -period 10 [get_ports clk_a]\n"
                          "create_clock -name b -period 10 [get_ports clk_aa]\n",
                          ".sdc");
    auto sdc = SdcParser::parse(path);
    fs::remove(path);
    ClockDatabase db;
    ClockTreeAnalyzer analyzer(*compilation, db);
    analyzer.loadSdc(sdc);
    const auto diagnostics = analyzer.checkSdcTargets();
    REQUIRE(diagnostics.size() == 1);
    CHECK(diagnostics[0].line == 2);
    CHECK(diagnostics[0].message.find("get_ports 'clk_aa' matches no port") != std::string::npos);
}

TEST_CASE("CDC usage: capture inside a registered sync cell is a sync_cell INFO", "[cdc][sync][usage]") {
    auto compilation = compileSV(R"(
        module vendor_sync(input logic clk_i, input logic d_i, output logic q_o);
            always_ff @(posedge clk_i) q_o <= d_i;
        endmodule
        module sync_cell_unit(input logic clk_a, input logic clk_b, input logic d, output logic s);
            logic q_a;
            always_ff @(posedge clk_a) q_a <= d;
            vendor_sync u_sync(.clk_i(clk_b), .d_i(q_a), .q_o(s));
        endmodule
    )");
    ClockDatabase db;
    ClockTreeAnalyzer analyzer(*compilation, db);
    analyzer.analyze();
    FFClassifier classifier(*compilation, db);
    classifier.analyze();
    ConnectivityBuilder connectivity(*compilation, classifier.getFFNodes());
    connectivity.analyze();
    auto edges = connectivity.getEdges();

    auto classify = [&](std::vector<std::string> cells) {
        CrossingDetector detector(edges, db);
        detector.analyze();
        auto crossings = detector.getCrossings();
        SyncVerifier verifier(crossings, classifier.getFFNodes(), edges, &db);
        verifier.setSyncCellInstances(std::move(cells));
        verifier.analyze();
        return crossings;
    };

    auto plain = classify({});
    REQUIRE(plain.size() == 1);
    CHECK(plain[0].category == ViolationCategory::Violation);

    auto trusted = classify({"sync_cell_unit.u_sync"});
    REQUIRE(trusted.size() == 1);
    CHECK(trusted[0].category == ViolationCategory::Info);
    CHECK(trusted[0].sync_type == SyncType::SyncCell);
    CHECK(trusted[0].rationale.find("sync_cell_unit.u_sync") != std::string::npos);
    CHECK(std::string(ReportGenerator::syncTypeName(trusted[0].sync_type)) == "sync_cell");

    // A different instance path with the same prefix text is not trusted.
    auto other = classify({"sync_cell_unit.u_syn"});
    REQUIRE(other.size() == 1);
    CHECK(other[0].category == ViolationCategory::Violation);
}

TEST_CASE("CDC usage: --sync-stages compares the real chain length", "[cdc][sync][stages][usage]") {
    // detectSyncPattern stops at three flops and reports any self-shift
    // register as two; the requirement must use the counted length instead.
    for (int required = 2; required <= 5; ++required) {
        StagePipeline chain(kFourFF, "four_ff_unit", required);
        REQUIRE(chain.crossings.size() == 1);
        const auto& c = chain.crossings[0];
        // The label follows the count (it was three_ff for this 4-FF chain).
        CHECK(c.sync_type == SyncType::NFF);
        CHECK(c.sync_stages == std::optional<int>{4});
        if (required <= 4) {
            CHECK(c.category == ViolationCategory::Info);
            CHECK(c.id == "INFO-1");
        } else {
            CHECK(c.category == ViolationCategory::Violation);
            CHECK(c.id == "VIOLATION-1");
            CHECK(c.rule == "Ac_cdc01");
            CHECK(c.recommendation.find("Synchronizer has 4 stages but 5 are required") != std::string::npos);
        }

        StagePipeline shift(kShiftSync, "shift_top_unit", required);
        REQUIRE(shift.crossings.size() == 1);
        CHECK(shift.crossings[0].sync_type == SyncType::NFF); // was two_ff for STAGES=4
        CHECK(shift.crossings[0].sync_stages == std::optional<int>{4});
        CHECK(shift.crossings[0].category == (required <= 4 ? ViolationCategory::Info : ViolationCategory::Violation));
    }
}

TEST_CASE("CDC usage: a short handshake chain is a VIOLATION that says why", "[cdc][sync][stages][usage]") {
    StagePipeline ok(kHandshake, "handshake_unit", 2);
    REQUIRE(ok.crossings.size() == 2);
    for (const auto& c : ok.crossings) {
        CHECK(c.sync_type == SyncType::Handshake);
        CHECK(c.category == ViolationCategory::Info);
    }

    // The handshake phase runs after the stage check and used to replace the
    // recommendation, leaving a VIOLATION that only said "Handshake
    // synchronizer detected.".
    StagePipeline strict(kHandshake, "handshake_unit", 3);
    REQUIRE(strict.crossings.size() == 2);
    std::vector<std::string> ids;
    for (const auto& c : strict.crossings) {
        CHECK(c.sync_type == SyncType::Handshake);
        CHECK(c.sync_stages == std::optional<int>{2});
        CHECK(c.category == ViolationCategory::Violation);
        CHECK(c.rule == "Ac_cdc01");
        CHECK(c.recommendation.starts_with("[Ac_cdc01] Synchronizer has 2 stages but 3 are required"));
        CHECK(c.recommendation.find("Handshake synchronizer detected.") != std::string::npos);
        ids.push_back(c.id);
    }
    std::sort(ids.begin(), ids.end());
    CHECK(ids == std::vector<std::string>{"VIOLATION-1", "VIOLATION-2"});
}

TEST_CASE("CDC usage: a stage shortfall keeps the crossing's more specific rule", "[cdc][sync][stages][usage]") {
    // --sync-stages used to rewrite Ac_cdc02/Ac_cdc04 to Ac_cdc01, so a
    // rule-keyed waiver or SARIF consumer saw a different rule per setting.
    constexpr const char* kCombBeforeSync = R"(
        module comb_unit(input logic clk_a, clk_b, d, en);
            logic q_a, g, s1, s2;
            always_ff @(posedge clk_a) q_a <= d;
            assign g = q_a & en;
            always_ff @(posedge clk_b) begin s1 <= g; s2 <= s1; end
        endmodule
    )";
    constexpr const char* kWideBus = R"(
        module bus_unit(input logic clk_a, clk_b, input logic [3:0] d);
            logic [3:0] data_a, s1, s2;
            always_ff @(posedge clk_a) data_a <= d;
            always_ff @(posedge clk_b) begin s1 <= data_a; s2 <= s1; end
        endmodule
    )";
    for (const auto& [source, top, rule] :
         {std::tuple{kCombBeforeSync, "comb_unit", "Ac_cdc02"}, std::tuple{kWideBus, "bus_unit", "Ac_cdc04"}}) {
        INFO(top);
        StagePipeline relaxed(source, top, 2);
        REQUIRE(relaxed.crossings.size() == 1);
        CHECK(relaxed.crossings[0].category == ViolationCategory::Caution);
        CHECK(relaxed.crossings[0].rule == rule);

        StagePipeline strict(source, top, 3);
        REQUIRE(strict.crossings.size() == 1);
        const auto& c = strict.crossings[0];
        CHECK(c.category == ViolationCategory::Violation);
        CHECK(c.id == "VIOLATION-1");
        CHECK(c.rule == rule);
        CHECK(c.recommendation.starts_with("[Ac_cdc01] Synchronizer has 2 stages but 3 are required"));
        CHECK(c.recommendation.find(std::string("[") + rule) != std::string::npos);
    }
}

TEST_CASE("CDC usage: sync_type names the counted chain length", "[cdc][sync][stages][usage]") {
    constexpr const char* kShiftSync3 = R"(
        module shift3_sync #(parameter int STAGES = 2)(input logic clk_i, serial_i, output logic serial_o);
            logic [STAGES-1:0] reg_q;
            always_ff @(posedge clk_i) reg_q <= {reg_q[STAGES-2:0], serial_i};
            assign serial_o = reg_q[STAGES-1];
        endmodule
        module shift3_top(input logic clk_a, clk_b, d, output logic q);
            logic a_q;
            always_ff @(posedge clk_a) a_q <= d;
            shift3_sync #(.STAGES(3)) u_s(.clk_i(clk_b), .serial_i(a_q), .serial_o(q));
        endmodule
    )";
    StagePipeline shift3(kShiftSync3, "shift3_top", 2);
    REQUIRE(shift3.crossings.size() == 1);
    CHECK(shift3.crossings[0].sync_type == SyncType::ThreeFF);
    CHECK(shift3.crossings[0].sync_stages == std::optional<int>{3});

    CHECK(flopChainSyncType(2) == SyncType::TwoFF);
    CHECK(flopChainSyncType(3) == SyncType::ThreeFF);
    CHECK(flopChainSyncType(7) == SyncType::NFF);
    CHECK(isFlopChainSync(SyncType::NFF));
    CHECK_FALSE(isFlopChainSync(SyncType::GrayCode));
    CHECK(std::string(ReportGenerator::syncTypeName(SyncType::NFF)) == "n_ff");
}

TEST_CASE("CDC usage: the counted chain ends at a width change or a fan-out", "[cdc][sync][stages][usage]") {
    // The count used to run through every single-source flop after the
    // synchronizer, so a bit of the synchronized value read by an observer
    // flop (fixture 50) or the delay flop of an edge detector counted as
    // more stages: the label grew and --sync-stages accepted a 2-FF sync.
    constexpr const char* kObserved = R"(
        module observed_unit(input logic clk_a, clk_b, input logic [3:0] d);
            logic [3:0] gray_a, s1, s2;
            logic o1, o2;
            always_ff @(posedge clk_a) gray_a <= d;
            always_ff @(posedge clk_b) begin s1 <= gray_a; s2 <= s1; end
            always_ff @(posedge clk_b) begin o1 <= s2[0]; o2 <= o1; end
        endmodule
    )";
    constexpr const char* kEdgeDetect = R"(
        module edge_unit(input logic clk_a, clk_b, d, e, output logic x);
            logic a_q, s1, s2, s2_d, rise_q;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s2_d <= s2; end
            always_ff @(posedge clk_b) rise_q <= s2 & e;
            assign x = rise_q ^ s2_d;
        endmodule
    )";
    // A fan-out at the last stage is the synchronizer's output, as usual.
    constexpr const char* kThreeThenFanout = R"(
        module three_unit(input logic clk_a, clk_b, d, e, output logic x);
            logic a_q, s1, s2, s3, f1, f2;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; end
            always_ff @(posedge clk_b) begin f1 <= s3; f2 <= s3 & e; end
            assign x = f1 ^ f2;
        endmodule
    )";
    for (const auto& [source, top, stages] :
         {std::tuple{kObserved, "observed_unit", 2}, std::tuple{kEdgeDetect, "edge_unit", 2},
          std::tuple{kThreeThenFanout, "three_unit", 3}}) {
        INFO(top);
        StagePipeline relaxed(source, top, 2);
        REQUIRE(relaxed.crossings.size() == 1);
        CHECK(relaxed.crossings[0].sync_type == flopChainSyncType(stages));
        CHECK(relaxed.crossings[0].sync_stages == std::optional<int>{stages});

        StagePipeline strict(source, top, stages + 1);
        REQUIRE(strict.crossings.size() == 1);
        CHECK(strict.crossings[0].category == ViolationCategory::Violation);
        CHECK(strict.crossings[0].recommendation.starts_with("[Ac_cdc01] Synchronizer has " + std::to_string(stages) +
                                                             " stages but " + std::to_string(stages + 1)));
    }
}

namespace {

// Source flop in clk_a, then `core` instantiated in clk_b on it, then `tail`
// (statements in the top, reading the core output `s`).
std::string shiftDesign(const std::string& top, const std::string& core, const std::string& tail) {
    return core + "\nmodule " + top + "(input logic clk_a, clk_b, rst_n, en, d, output logic q);\n" +
           "  logic a_q, s, o1, o2;\n"
           "  always_ff @(posedge clk_a) a_q <= d;\n"
           "  core u_c (.clk_i(clk_b), .rst_ni(rst_n), .en_i(en), .serial_i(a_q), .s_o(s));\n" +
           tail + "\nendmodule\n";
}

// pulp common_cells sync.sv with 3 stages.
constexpr const char* kShiftCore = R"(
module core(input logic clk_i, rst_ni, en_i, serial_i, output logic s_o);
  logic [2:0] reg_q;
  always_ff @(posedge clk_i, negedge rst_ni)
    if (!rst_ni) reg_q <= '0;
    else         reg_q <= {reg_q[1:0], serial_i};
  assign s_o = reg_q[2];
endmodule
)";

} // namespace

TEST_CASE("CDC usage: a flop after a shift-register synchronizer is one more stage", "[cdc][sync][stages][usage]") {
    // 15fb787 compared the next flop's width with the shift register's width,
    // which is its stage count, not a bus width, so the 1-bit flop reading
    // reg_q[2] ended the chain: three_ff/3, and --sync-stages 4 failed a
    // 4-flop synchronizer. The flops in series are reg_q[0], reg_q[1],
    // reg_q[2] and out: four stages.
    const auto shiftOut =
        shiftDesign("shift_out_top", kShiftCore, "  always_ff @(posedge clk_b) o1 <= s;\n  assign q = o1;");
    for (int required = 2; required <= 5; ++required) {
        StagePipeline run(shiftOut, "shift_out_top", required);
        REQUIRE(run.crossings.size() == 1);
        CHECK(run.crossings[0].sync_type == SyncType::NFF);
        CHECK(run.crossings[0].sync_stages == std::optional<int>{4});
        CHECK(run.crossings[0].category == (required <= 4 ? ViolationCategory::Info : ViolationCategory::Violation));
    }

    // The other shift-register spellings count the same way.
    constexpr const char* kReverseCore = R"(
module core(input logic clk_i, rst_ni, en_i, serial_i, output logic s_o);
  logic [3:0] reg_q;
  always_ff @(posedge clk_i) reg_q <= {serial_i, reg_q[3:1]};
  assign s_o = reg_q[0];
endmodule
)";
    constexpr const char* kPerBitCore = R"(
module core(input logic clk_i, rst_ni, en_i, serial_i, output logic s_o);
  logic [2:0] sync_q;
  always_ff @(posedge clk_i or negedge rst_ni)
    if (!rst_ni) sync_q <= '0;
    else begin sync_q[0] <= serial_i; sync_q[1] <= sync_q[0]; sync_q[2] <= sync_q[1]; end
  assign s_o = sync_q[2];
endmodule
)";
    // Two 2-bit elements per stage: the packed outer range holds the stages.
    constexpr const char* kTwoDimCore = R"(
module core(input logic clk_i, rst_ni, en_i, serial_i, output logic s_o);
  logic [2:0][1:0] reg_q;
  always_ff @(posedge clk_i) reg_q <= {reg_q[1:0], serial_i, serial_i};
  assign s_o = reg_q[2][0];
endmodule
)";
    for (const auto& [core, stages] :
         {std::pair{kReverseCore, 4}, std::pair{kPerBitCore, 3}, std::pair{kTwoDimCore, 3}}) {
        INFO(core);
        StagePipeline run(shiftDesign("shift_style_top", core, "  assign q = s;"), "shift_style_top", 2);
        REQUIRE(run.crossings.size() == 1);
        CHECK(run.crossings[0].sync_stages == std::optional<int>{stages});
    }
}

TEST_CASE("CDC usage: only pure pass-through flops are counted as stages", "[cdc][sync][stages][usage]") {
    // The count used to take in any single-source flop of the same width after
    // the first two stages, and the full width of any self-shift register, so
    // a functional register after a 2-FF chain made it three_ff and an 8-bit
    // deserializer was an 8-stage n_ff.
    constexpr const char* kEnabledAfter = R"(
        module en_after(input logic clk_a, clk_b, en, d, output logic q);
            logic a_q, s1, s2, r;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; end
            always_ff @(posedge clk_b) if (en) r <= s2;
            assign q = r;
        endmodule
    )";
    constexpr const char* kInvertingAfter = R"(
        module inv_after(input logic clk_a, clk_b, d, output logic q);
            logic a_q, s1, s2, r;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; r <= ~s2; end
            assign q = r;
        endmodule
    )";
    // A reset or clear to a constant does not stop the chain.
    constexpr const char* kSyncReset = R"(
        module srst_three(input logic clk_a, clk_b, srst, d, output logic q);
            logic a_q, s1, s2, s3;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b)
                if (srst) begin s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; end
                else begin s1 <= a_q; s2 <= s1; s3 <= s2; end
            assign q = s3;
        endmodule
    )";
    constexpr const char* kDeserializerCore = R"(
module core(input logic clk_i, rst_ni, en_i, serial_i, output logic [7:0] s_o);
  logic [7:0] sr_q;
  always_ff @(posedge clk_i) sr_q <= {sr_q[6:0], serial_i};
  assign s_o = sr_q;
endmodule
)";
    constexpr const char* kEnabledShiftCore = R"(
module core(input logic clk_i, rst_ni, en_i, serial_i, output logic s_o);
  logic [3:0] sr_q;
  always_ff @(posedge clk_i) if (en_i) sr_q <= {sr_q[2:0], serial_i};
  assign s_o = sr_q[3];
endmodule
)";
    constexpr const char* kXorCore = R"(
module core(input logic clk_i, rst_ni, en_i, serial_i, output logic s_o);
  logic [3:0] acc_q;
  always_ff @(posedge clk_i) acc_q <= acc_q ^ {3'b0, serial_i};
  assign s_o = acc_q[3];
endmodule
)";
    // Its first stage also leaves the module: not a synchronizer.
    constexpr const char* kTappedCore = R"(
module core(input logic clk_i, rst_ni, en_i, serial_i, output logic s_o);
  logic [2:0] reg_q;
  logic tap_q;
  always_ff @(posedge clk_i) reg_q <= {reg_q[1:0], serial_i};
  always_ff @(posedge clk_i) tap_q <= reg_q[0];
  assign s_o = reg_q[2] ^ tap_q;
endmodule
)";
    // A shift register that is itself an output port is read in the parent,
    // where its module cannot tell which bits are used.
    constexpr const char* kPortRegister = R"(
        module port_shift(input logic clk_i, serial_i, output logic [2:0] sync_q);
            always_ff @(posedge clk_i) sync_q <= {sync_q[1:0], serial_i};
        endmodule
        module port_shift_top(input logic clk_a, clk_b, d, output logic q);
            logic a_q;
            logic [2:0] v;
            always_ff @(posedge clk_a) a_q <= d;
            port_shift u_p(.clk_i(clk_b), .serial_i(a_q), .sync_q(v));
            assign q = ^v;
        endmodule
    )";
    const std::string deserializer = shiftDesign("deser_top", kDeserializerCore, "  assign q = ^s;");
    const std::string enabledShift = shiftDesign("en_shift_top", kEnabledShiftCore, "  assign q = s;");
    const std::string xorFeedback = shiftDesign("xor_top", kXorCore, "  assign q = s;");
    for (int stages : {2, 3}) {
        StagePipeline run(xorFeedback, "xor_top", stages);
        REQUIRE(run.crossings.size() == 1);
        CHECK(run.crossings[0].sync_type == SyncType::None);
        CHECK_FALSE(run.crossings[0].sync_stages);
        CHECK(run.crossings[0].category == ViolationCategory::Violation);
    }
    const std::string tapped = shiftDesign("tap_top", kTappedCore, "  assign q = s;");
    // After a shift-register synchronizer: a plain flop counts, then an
    // enabled one ends the chain; an inverting flop ends it at once.
    const std::string shiftThenEnabled =
        shiftDesign("shift_en_top", kShiftCore,
                    "  always_ff @(posedge clk_b) o1 <= s;\n  always_ff @(posedge clk_b) if (en) o2 <= o1;\n"
                    "  assign q = o2;");
    const std::string shiftThenInverted =
        shiftDesign("shift_inv_top", kShiftCore, "  always_ff @(posedge clk_b) o1 <= ~s;\n  assign q = o1;");
    for (const auto& [source, top, stages] :
         {std::tuple{std::string(kEnabledAfter), "en_after", 2},
          std::tuple{std::string(kInvertingAfter), "inv_after", 2},
          std::tuple{std::string(kSyncReset), "srst_three", 3}, std::tuple{deserializer, "deser_top", 2},
          std::tuple{enabledShift, "en_shift_top", 2}, std::tuple{tapped, "tap_top", 2},
          std::tuple{std::string(kPortRegister), "port_shift_top", 2}, std::tuple{shiftThenEnabled, "shift_en_top", 4},
          std::tuple{shiftThenInverted, "shift_inv_top", 3}}) {
        INFO(top);
        StagePipeline relaxed(source, top, 2);
        REQUIRE(relaxed.crossings.size() == 1);
        CHECK(relaxed.crossings[0].sync_type == flopChainSyncType(stages));
        CHECK(relaxed.crossings[0].sync_stages == std::optional<int>{stages});

        StagePipeline strict(source, top, stages + 1);
        REQUIRE(strict.crossings.size() == 1);
        CHECK(strict.crossings[0].category == ViolationCategory::Violation);
    }
}

TEST_CASE("CDC usage: a stage left out of an async reset or written bit by bit still counts",
          "[cdc][sync][stages][usage]") {
    // The pass-through rule required both branches of the reset `if` to write
    // a stage and took only whole-variable copies, so a 3-FF chain whose last
    // flop is left out of the shared async reset branch, or is written one bit
    // at a time, became two_ff and a VIOLATION at --sync-stages 3.
    // A flop left out of the async reset branch holds only while the reset is
    // asserted, as a flop reset to a constant does; a bit copied from the same
    // bit of the previous stage is a pass-through bit.
    constexpr const char* kDesigns = R"(
        module partial_rst3 (input logic clk_a, clk_b, rst_n, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
          always_ff @(posedge clk_b or negedge rst_n)
            if (!rst_n) begin s1 <= 1'b0; s2 <= 1'b0; end
            else        begin s1 <= a_q;  s2 <= s1;   s3 <= s2; end
          assign q = s3;
        endmodule
        module rst_order3 (input logic clk_a, clk_b, rst_n, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b or negedge rst_n)
            if (rst_n) begin s1 <= a_q; s2 <= s1; s3 <= s2; end
            else       begin s1 <= 1'b0; s2 <= 1'b0; end
          assign q = s3;
        endmodule
        module rst_high3 (input logic clk_a, clk_b, rst, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b or posedge rst)
            if (rst == 1'b1) begin s1 <= 1'b0; s2 <= 1'b0; end
            else             begin s1 <= a_q;  s2 <= s1;   s3 <= s2; end
          assign q = s3;
        endmodule
        module perbit3 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3[0] <= s2[0]; s3[1] <= s2[1]; end
          assign q = s3;
        endmodule
        module vec1_3 (input logic clk_a, clk_b, d, output logic q);
          logic a_q; logic [0:0] s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3[0] <= s2[0]; end
          assign q = s3[0];
        endmodule
        module bit_rst3 (input logic clk_a, clk_b, rst_n, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; end
          always_ff @(posedge clk_b or negedge rst_n)
            if (!rst_n) begin s3[0] <= 1'b0; s3[1] <= 1'b0; end
            else begin s3[0] <= s2[0]; s3[1] <= s2[1]; end
          assign q = s3;
        endmodule
        module slice3 (input logic clk_a, clk_b, input logic [3:0] d, output logic [3:0] q);
          logic [3:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3[3:2] <= s2[3:2]; s3[1:0] <= s2[1:0]; end
          assign q = s3;
        endmodule
        // Not stages: an enable after the reset test, a copy made only in
        // reset, swapped bits, a bit never written, an enabled bit, a bit
        // tied to a constant.
        module rst_en2 (input logic clk_a, clk_b, rst_n, en, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; end
          always_ff @(posedge clk_b or negedge rst_n)
            if (!rst_n) s3 <= 1'b0;
            else if (en) s3 <= s2;
          assign q = s3;
        endmodule
        module rst_only2 (input logic clk_a, clk_b, rst_n, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; end
          always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) s3 <= s2;
          assign q = s3;
        endmodule
        module bit_swap2 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3[0] <= s2[1]; s3[1] <= s2[0]; end
          assign q = s3;
        endmodule
        module bit_part2 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3[0] <= s2[0]; end
          assign q = s3;
        endmodule
        module bit_en2 (input logic clk_a, clk_b, en, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3[0] <= s2[0]; if (en) s3[1] <= s2[1]; end
          assign q = s3;
        endmodule
        module bit_tie2 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3[0] <= s2[0]; s3[1] <= 1'b0; end
          assign q = s3;
        endmodule
    )";
    for (const auto& [top, stages] :
         {std::pair{"partial_rst3", 3}, std::pair{"rst_order3", 3}, std::pair{"rst_high3", 3}, std::pair{"perbit3", 3},
          std::pair{"vec1_3", 3}, std::pair{"bit_rst3", 3}, std::pair{"slice3", 3}, std::pair{"rst_en2", 2},
          std::pair{"rst_only2", 2}, std::pair{"bit_swap2", 2}, std::pair{"bit_part2", 2}, std::pair{"bit_en2", 2},
          std::pair{"bit_tie2", 2}}) {
        INFO(top);
        StagePipeline relaxed(kDesigns, top, 2);
        REQUIRE(relaxed.crossings.size() == 1);
        CHECK(relaxed.crossings[0].sync_type == flopChainSyncType(stages));
        CHECK(relaxed.crossings[0].sync_stages == std::optional<int>{stages});

        StagePipeline exact(kDesigns, top, stages);
        REQUIRE(exact.crossings.size() == 1);
        CHECK(exact.crossings[0].category != ViolationCategory::Violation);

        StagePipeline strict(kDesigns, top, stages + 1);
        REQUIRE(strict.crossings.size() == 1);
        CHECK(strict.crossings[0].category == ViolationCategory::Violation);
    }
}

TEST_CASE("CDC usage: an Ac_cdc12 hint carries the chain's stage count, not its requirement",
          "[cdc][sync][stages][usage]") {
    // The quasi-static hint copied sync_type without sync_stages, so it read
    // n_ff with no N and lost its stage-transfer assertion.
    constexpr const char* kQuasiStatic = R"(
        module quasi_unit(input logic clk_a, clk_b, d);
            logic cfg_mode_q, s1, s2, s3, s4;
            always_ff @(posedge clk_a) cfg_mode_q <= d;
            always_ff @(posedge clk_b) begin s1 <= cfg_mode_q; s2 <= s1; s3 <= s2; s4 <= s3; end
        endmodule
    )";
    auto hint = [](const std::vector<CrossingReport>& crossings) {
        const auto it = std::find_if(crossings.begin(), crossings.end(),
                                     [](const CrossingReport& c) { return c.rule == "Ac_cdc12"; });
        REQUIRE(it != crossings.end());
        return *it;
    };
    StagePipeline relaxed(kQuasiStatic, "quasi_unit", 2);
    REQUIRE(relaxed.crossings.size() == 2);
    for (const auto& c : relaxed.crossings) {
        CHECK(c.sync_type == SyncType::NFF);
        CHECK(c.sync_stages == std::optional<int>{4});
    }

    // The crossing's own record carries --sync-stages; the hint repeating it
    // stays INFO, so one short chain is one VIOLATION.
    StagePipeline strict(kQuasiStatic, "quasi_unit", 5);
    REQUIRE(strict.crossings.size() == 2);
    CHECK(std::count_if(strict.crossings.begin(), strict.crossings.end(),
                        [](const CrossingReport& c) { return c.category == ViolationCategory::Violation; }) == 1);
    const auto quasi = hint(strict.crossings);
    CHECK(quasi.category == ViolationCategory::Info);
    CHECK(quasi.sync_stages == std::optional<int>{4});
}

TEST_CASE("CDC usage: a parameter-selected clock is not an Ac_cdc05 mux", "[cdc][clock_mux][usage]") {
    constexpr const char* designs = R"(
        module sel_cell #(parameter bit USE_B = 1'b0)(input logic clk_a, clk_b, sel, output logic clk_o);
            assign clk_o = USE_B ? clk_b : clk_a;
        endmodule
        module rt_cell(input logic clk_a, clk_b, sel, output logic clk_o);
            assign clk_o = sel ? clk_b : clk_a;
        endmodule
        module static_child(input logic clk_a, clk_b, sel, d, output logic q);
            logic clk_m;
            sel_cell #(.USE_B(1'b1)) u_sel(.clk_a(clk_a), .clk_b(clk_b), .sel(sel), .clk_o(clk_m));
            always_ff @(posedge clk_m) q <= d;
        endmodule
        module static_local #(parameter bit USE_B = 1'b0)(input logic clk_a, clk_b, d, output logic q);
            logic clk_m;
            assign clk_m = USE_B ? clk_b : clk_a;
            always_ff @(posedge clk_m) q <= d;
        endmodule
        module runtime_child(input logic clk_a, clk_b, sel, d, output logic q);
            logic clk_m;
            rt_cell u_sel(.clk_a(clk_a), .clk_b(clk_b), .sel(sel), .clk_o(clk_m));
            always_ff @(posedge clk_m) q <= d;
        endmodule
    )";
    auto unsafeClocks = [&](const char* top) {
        auto compilation = compileSV(designs, top);
        ClockDatabase db;
        ClockTreeAnalyzer analyzer(*compilation, db);
        analyzer.analyze();
        analyzer.detectUnsafeCombClocks();
        size_t unsafe = 0;
        for (const auto& source : db.sources)
            unsafe += source->is_unsafe_comb_clock ? 1 : 0;
        return unsafe;
    };
    CHECK(unsafeClocks("static_child") == 0);
    CHECK(unsafeClocks("static_local") == 0);
    CHECK(unsafeClocks("runtime_child") == 1);
}

TEST_CASE("CDC usage: SDC targets inside generate-for entries resolve", "[cdc][sdc][usage]") {
    auto compilation = compileSV(R"(
        module gen_pin_cell(input logic clk_i, output logic clk_o);
            assign clk_o = clk_i;
        endmodule
        module gen_pin_top(input logic clk_a, clk_b, output logic [1:0] gclk);
            for (genvar i = 0; i < 2; i++) begin : g_cg
                gen_pin_cell u_cg(.clk_i(i == 0 ? clk_a : clk_b), .clk_o(gclk[i]));
            end
            gen_pin_cell u_arr[1:0] (.clk_i({clk_a, clk_b}), .clk_o());
        endmodule
    )");
    auto path = writeTemp("create_clock -name a -period 10 [get_pins g_cg[0]/u_cg/clk_o]\n"
                          "create_clock -name b -period 10 [get_pins g_cg[1].u_cg/clk_o]\n"
                          "create_clock -name c -period 10 [get_pins u_arr[1]/clk_o]\n"
                          "create_clock -name d -period 10 [get_pins g_cg[2]/u_cg/clk_o]\n"
                          "create_clock -name e -period 10 [get_pins g_cg[0]/u_nope/clk_o]\n"
                          "create_clock -name f -period 10 [get_pins u_arr[7]/clk_o]\n"
                          "create_clock -name g -period 10 [get_pins g_cg[N]/u_cg/clk_o]\n",
                          ".sdc");
    auto sdc = SdcParser::parse(path);
    fs::remove(path);
    ClockDatabase db;
    ClockTreeAnalyzer analyzer(*compilation, db);
    analyzer.loadSdc(sdc);
    std::vector<size_t> lines;
    for (const auto& diagnostic : analyzer.checkSdcTargets())
        lines.push_back(diagnostic.line);
    // Lines 1-3 exist; 4-6 name a missing entry, instance, or element; line 7
    // uses a symbolic index that cannot be checked statically.
    CHECK(lines == std::vector<size_t>{4, 5, 6});
}

TEST_CASE("CDC usage: modules outside the --top hierarchy are not analyzed", "[cdc][top][usage]") {
    // slang also elaborates every module nothing instantiates, as a
    // placeholder instance next to the top. Its flops showed up with
    // empty-prefix paths ('.a_q -> .b_q', a VIOLATION), its clock port
    // became a design clock, and its crossing made the real synchronizer an
    // Ac_cdc03 reconvergence CAUTION.
    constexpr const char* kTopAndSpare = R"(
        module scoped_top(input logic clk_a, clk_b, d, output logic q);
            logic a_q, s1, s2;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; end
            assign q = s2;
        endmodule
        module scoped_spare(input logic clk_a, clk_b, clk_x, d, output logic q);
            logic a_q, b_q, x_q;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b) b_q <= a_q;
            always_ff @(posedge clk_x) x_q <= b_q;
            assign q = x_q;
        endmodule
    )";
    StagePipeline scoped(kTopAndSpare, "scoped_top", 2);
    REQUIRE(scoped.classifier->getFFNodes().size() == 3);
    for (const auto& ff : scoped.classifier->getFFNodes())
        CHECK(ff->hier_path.starts_with("scoped_top."));
    CHECK(std::none_of(scoped.db.sources.begin(), scoped.db.sources.end(),
                       [](const auto& source) { return source->name == "clk_x"; }));
    REQUIRE(scoped.crossings.size() == 1);
    CHECK(scoped.crossings[0].source_signal == "scoped_top.a_q");
    CHECK(scoped.crossings[0].sync_type == SyncType::TwoFF);
    CHECK(scoped.crossings[0].category == ViolationCategory::Info);
    CHECK(scoped.crossings[0].rule == "Ac_cdc01");
}

namespace {

// Counts `top` at --sync-stages 2, its exact count and one more, as the
// stage tests above do: the count, and a VIOLATION only past it.
void checkStageCount(const std::string& source, const char* top, int stages) {
    INFO(top);
    StagePipeline relaxed(source, top, 2);
    REQUIRE(relaxed.crossings.size() == 1);
    CHECK(relaxed.crossings[0].sync_type == flopChainSyncType(stages));
    CHECK(relaxed.crossings[0].sync_stages == std::optional<int>{stages});

    StagePipeline exact(source, top, stages);
    REQUIRE(exact.crossings.size() == 1);
    CHECK(exact.crossings[0].category != ViolationCategory::Violation);

    StagePipeline strict(source, top, stages + 1);
    REQUIRE(strict.crossings.size() == 1);
    CHECK(strict.crossings[0].category == ViolationCategory::Violation);
}

const FFNode& ffNamed(const StagePipeline& run, const std::string& path) {
    const auto& nodes = run.classifier->getFFNodes();
    const auto it = std::find_if(nodes.begin(), nodes.end(), [&](const auto& ff) { return ff->hier_path == path; });
    REQUIRE(it != nodes.end());
    return **it;
}

} // namespace

TEST_CASE("CDC usage: the last write to each bit decides whether a flop is a stage", "[cdc][sync][stages][usage]") {
    // plain_capture took any copy of a bit as a pass-through even when a
    // later write in the same pass overrode it, so `s3 <= s2; s3[0] <= 1'b0;`
    // counted three_ff/3 (and the stage-transfer assertion claimed
    // s3 == $past(s2), false whenever s2[0] is 1). A write through a dynamic
    // index after the copy was ignored the same way.
    constexpr const char* kDesigns = R"(
        module lww_tie2 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; s3[0] <= 1'b0; end
          assign q = s3;
        endmodule
        module lww_dyn2 (input logic clk_a, clk_b, sel, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; s3[sel] <= 1'b0; end
          assign q = s3;
        endmodule
        module lww_swap2 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; s3[0] <= s2[1]; end
          assign q = s3;
        endmodule
        module lww_hold2 (input logic clk_a, clk_b, en, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; if (en) s3 <= s2; else s3 <= s3; end
          assign q = s3;
        endmodule
        // A stage left out of the synchronous reset branch holds while the
        // reset is asserted, as an enabled flop does: not counted.
        module srst_tail2 (input logic clk_a, clk_b, srst, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b)
            if (srst) begin s1 <= 1'b0; s2 <= 1'b0; end
            else      begin s1 <= a_q;  s2 <= s1;   s3 <= s2; end
          assign q = s3;
        endmodule
        // Still stages: the copy is the last write, a later write only on a
        // clear (a synchronous clear), and a clear and a copy in two ifs on
        // the same 1-bit signal.
        module lww_restore3 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3[0] <= 1'b0; s3 <= s2; end
          assign q = s3;
        endmodule
        module lww_clear3 (input logic clk_a, clk_b, clr, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; if (clr) s3 <= 1'b0; end
          assign q = s3;
        endmodule
        module two_ifs3 (input logic clk_a, clk_b, srst, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; if (srst) s3 <= 1'b0; if (!srst) s3 <= s2; end
          assign q = s3;
        endmodule
    )";
    for (const auto& [top, stages] :
         {std::pair{"lww_tie2", 2}, std::pair{"lww_dyn2", 2}, std::pair{"lww_swap2", 2}, std::pair{"lww_hold2", 2},
          std::pair{"srst_tail2", 2}, std::pair{"lww_restore3", 3}, std::pair{"lww_clear3", 3},
          std::pair{"two_ifs3", 3}})
        checkStageCount(kDesigns, top, stages);

    StagePipeline tie(kDesigns, "lww_tie2", 2);
    CHECK_FALSE(ffNamed(tie, "lww_tie2.s3").plain_capture);
    CHECK(ffNamed(tie, "lww_tie2.s3").copy_conditions.empty());
}

TEST_CASE("CDC usage: stages written in case statements and constant-bound loops are counted",
          "[cdc][sync][stages][usage]") {
    // Case statements and loops were not walked, so a flop written only in
    // one was not found at all and a 3-FF chain ending in one was two_ff.
    constexpr const char* kDesigns = R"(
        module case3 (input logic clk_a, clk_b, input logic [1:0] m, input logic d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; end
          always_ff @(posedge clk_b)
            case (m)
              2'd0:    s3 <= 1'b0;
              default: s3 <= s2;
            endcase
          assign q = s3;
        endmodule
        module case_param3 #(parameter int MODE = 1)
            (input logic clk_a, clk_b, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; end
          always_ff @(posedge clk_b)
            case (MODE)
              0:       s3 <= 1'b0;
              default: s3 <= s2;
            endcase
          assign q = s3;
        endmodule
        module loop3 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1;
            for (int i = 0; i < 2; i++) s3[i] <= s2[i];
          end
          assign q = s3;
        endmodule
        module loop_v2001_3 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          integer i;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1;
            for (i = 0; i < 2; i = i + 1) s3[i] <= s2[i];
          end
          assign q = s3;
        endmodule
        module foreach3 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1;
            foreach (s3[i]) s3[i] <= s2[i];
          end
          assign q = s3;
        endmodule
        // Not stages: no default (no item may match and the flop holds), an
        // item that writes nothing, a loop that misses a bit, a loop that
        // moves bits, a loop bound by a signal, a loop left by break.
        module case_nodefault2 (input logic clk_a, clk_b, input logic [1:0] m, input logic d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; end
          always_ff @(posedge clk_b)
            case (m)
              2'd0: s3 <= 1'b0;
              2'd1: s3 <= s2;
            endcase
          assign q = s3;
        endmodule
        module case_hold2 (input logic clk_a, clk_b, input logic [1:0] m, input logic d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; end
          always_ff @(posedge clk_b)
            case (m)
              2'd0: ;
              default: s3 <= s2;
            endcase
          assign q = s3;
        endmodule
        module loop_partial2 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1;
            for (int i = 0; i < 1; i++) s3[i] <= s2[i];
          end
          assign q = s3;
        endmodule
        module loop_swap2 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1;
            for (int i = 0; i < 2; i++) s3[i] <= s2[1 - i];
          end
          assign q = s3;
        endmodule
        module loop_dyn2 (input logic clk_a, clk_b, input logic [1:0] n, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1;
            for (int i = 0; i < n; i++) s3[i] <= s2[i];
          end
          assign q = s3;
        endmodule
        module loop_break2 (input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
          logic [1:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1;
            for (int i = 0; i < 2; i++) begin s3[i] <= s2[i]; if (i == 1) break; end
          end
          assign q = s3;
        endmodule
        // A break in a loop that does not write the stage leaves only that
        // loop: the stage still copies on every edge.
        module other_break3 (input logic clk_a, clk_b, input logic [3:0] m, input logic d, output logic q,
                             output logic [2:0] n);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1; s3 <= s2;
            n <= 3'd0;
            for (int i = 0; i < 4; i++) begin if (m[i]) break; n <= 3'(i + 1); end
          end
          assign q = s3;
        endmodule
    )";
    for (const auto& [top, stages] :
         {std::pair{"case3", 3}, std::pair{"case_param3", 3}, std::pair{"loop3", 3}, std::pair{"loop_v2001_3", 3},
          std::pair{"foreach3", 3}, std::pair{"case_nodefault2", 2}, std::pair{"case_hold2", 2},
          std::pair{"loop_partial2", 2}, std::pair{"loop_swap2", 2}, std::pair{"loop_dyn2", 2},
          std::pair{"loop_break2", 2}, std::pair{"other_break3", 3}})
        checkStageCount(kDesigns, top, stages);

    // A crossing into a flop written only in a case item or a loop is found.
    constexpr const char* kMissing = R"(
        module case_missing (input logic clk_a, clk_b, input logic [1:0] m, input logic d, output logic q);
          logic a_q, r;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b)
            case (m)
              2'd0:    r <= 1'b0;
              default: r <= a_q;
            endcase
          assign q = r;
        endmodule
        module loop_missing (input logic clk_a, clk_b, input logic [3:0] d, output logic [3:0] q);
          logic [3:0] a_q, r;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) for (int i = 0; i < 4; i++) r[i] <= a_q[i];
          assign q = r;
        endmodule
    )";
    for (const char* top : {"case_missing", "loop_missing"}) {
        INFO(top);
        StagePipeline run(kMissing, top, 2);
        REQUIRE(run.crossings.size() == 1);
        CHECK(run.crossings[0].dest_signal == std::string(top) + ".r");
        CHECK(run.crossings[0].sync_type == SyncType::None);
        CHECK(run.crossings[0].category == ViolationCategory::Violation);
    }
}

TEST_CASE("CDC usage: calls in a stage's block and loops at the iteration limit", "[cdc][sync][stages][usage]") {
    // A call that only reads a flop ($display) took it for a write, so the
    // stage was not counted; a user task (whose body is not walked) was not
    // taken for one, so a stage it holds was counted. A loop of exactly the
    // walk's iteration limit (1024) was given up on.
    constexpr const char* kDesigns = R"(
        module display3 (input logic clk_a, clk_b, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; $display("%b", s3); end
          assign q = s3;
        endmodule
        module task_hold2 (input logic clk_a, clk_b, stall, d, output logic q);
          logic a_q, s1, s2, s3;
          task automatic hold_s3();
            s3 <= s3;
          endtask
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; if (stall) hold_s3(); end
          assign q = s3;
        endmodule
        module loop1024_3 (input logic clk_a, clk_b, input logic [1023:0] d, output logic [1023:0] q);
          logic [1023:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1;
            for (int i = 0; i < 1024; i++) s3[i] <= s2[i];
          end
          assign q = s3;
        endmodule
        module loop1025_2 (input logic clk_a, clk_b, input logic [1024:0] d, output logic [1024:0] q);
          logic [1024:0] a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            s1 <= a_q; s2 <= s1;
            for (int i = 0; i < 1025; i++) s3[i] <= s2[i];
          end
          assign q = s3;
        endmodule
    )";
    for (const auto& [top, stages] :
         {std::pair{"display3", 3}, std::pair{"task_hold2", 2}, std::pair{"loop1024_3", 3}, std::pair{"loop1025_2", 2}})
        checkStageCount(kDesigns, top, stages);

    StagePipeline display(kDesigns, "display3", 3);
    CHECK(ffNamed(display, "display3.s3").plain_capture);
    StagePipeline task(kDesigns, "task_hold2", 2);
    CHECK_FALSE(ffNamed(task, "task_hold2.s3").plain_capture);
}

TEST_CASE("CDC usage: a stage records the synchronous reset levels under which it copies",
          "[cdc][sync][stages][usage]") {
    // FFNode::copy_conditions feeds the stage-transfer assertion's
    // antecedent. A shared synchronous reset gave no assertion at all.
    constexpr const char* kDesigns = R"(
        module srst3 (input logic clk_a, clk_b, srst, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b)
            if (srst) begin s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; end
            else      begin s1 <= a_q;  s2 <= s1;   s3 <= s2;   end
          assign q = s3;
        endmodule
        module mixed3 (input logic clk_a, clk_b, rst_n, srst_n, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b or negedge rst_n)
            if (!rst_n)           begin s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; end
            else if (srst_n == 0) begin s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; end
            else                  begin s1 <= a_q;  s2 <= s1;   s3 <= s2;   end
          assign q = s3;
        endmodule
        module blocking3 (input logic clk_a, clk_b, clr_in, d, output logic q);
          logic a_q, s1, s2, s3, clr_now;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b) begin
            clr_now = clr_in;
            s1 <= a_q; s2 <= s1;
            if (clr_now) s3 <= 1'b0; else s3 <= s2;
          end
          assign q = s3;
        endmodule
        module por3 (input logic clk_a, clk_b, por_n, d, output logic q);
          logic a_q, s1, s2, s3;
          always_ff @(posedge clk_a) a_q <= d;
          always_ff @(posedge clk_b or negedge por_n)
            if (!por_n) begin s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; end
            else        begin s1 <= a_q;  s2 <= s1;   s3 <= s2;   end
          assign q = s3;
        endmodule
    )";
    using Levels = std::vector<std::vector<SignalLevel>>;
    StagePipeline srst(kDesigns, "srst3", 3);
    REQUIRE(srst.crossings.size() == 1);
    CHECK(srst.crossings[0].sync_stages == std::optional<int>{3});
    for (const char* stage : {"srst3.s2", "srst3.s3"}) {
        INFO(stage);
        CHECK(ffNamed(srst, stage).plain_capture);
        CHECK(ffNamed(srst, stage).copy_conditions == Levels{{SignalLevel{"srst3.srst", false}}});
    }

    // The asynchronous reset is left to `disable iff`; the synchronous one
    // is a level.
    StagePipeline mixed(kDesigns, "mixed3", 3);
    REQUIRE(mixed.crossings.size() == 1);
    CHECK(mixed.crossings[0].sync_stages == std::optional<int>{3});
    CHECK(ffNamed(mixed, "mixed3.s3").copy_conditions == Levels{{SignalLevel{"mixed3.srst_n", true}}});

    // A condition the block itself sets with a blocking assignment is not
    // the value sampled at the edge: the stage counts, its copy cannot be
    // stated.
    StagePipeline blocking(kDesigns, "blocking3", 3);
    REQUIRE(blocking.crossings.size() == 1);
    CHECK(blocking.crossings[0].sync_stages == std::optional<int>{3});
    CHECK(ffNamed(blocking, "blocking3.s3").plain_capture);
    CHECK(ffNamed(blocking, "blocking3.s3").copy_conditions.empty());
    CHECK(ffNamed(blocking, "blocking3.s2").copy_conditions == Levels{{}});

    // por_n is no reset by name, but it is an event of the sensitivity
    // list: it acts between clock edges, so no level sampled at the edge
    // selects the copy (an antecedent `por_n |=>` would fail when por_n
    // falls during an attempt). The stages count; their copy is not stated.
    StagePipeline por(kDesigns, "por3", 3);
    REQUIRE(por.crossings.size() == 1);
    CHECK(por.crossings[0].sync_stages == std::optional<int>{3});
    for (const char* stage : {"por3.s2", "por3.s3"}) {
        INFO(stage);
        CHECK(ffNamed(por, stage).plain_capture);
        CHECK(ffNamed(por, stage).copy_conditions.empty());
    }
}

TEST_CASE("CDC usage: a write to a struct member after the copy overrides the member", "[cdc][sync][stages][usage]") {
    // `s3 <= s2; s3.a <= 1'b0;` ties member a off as `s3[1] <= 1'b0` does,
    // but the stage walk did not see member writes: s3 counted as a third
    // stage (three_ff/3, no VIOLATION at --sync-stages 3) and the
    // stage-transfer assertion claimed s3 == $past(s2). The same for a
    // member copied from another flop.
    constexpr const char* kDesigns = R"(
        typedef struct packed { logic a; logic b; } mo_pair_t;
        module mo_const (input logic clk_a, clk_b, input mo_pair_t d, output mo_pair_t q);
            mo_pair_t a_q, s1, s2, s3;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; s3.a <= 1'b0; end
            assign q = s3;
        endmodule
        module mo_other (input logic clk_a, clk_b, input mo_pair_t d, e, output mo_pair_t q);
            mo_pair_t a_q, s1, s2, s3, x;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b) x <= e;
            always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3 <= s2; s3.a <= x.a; end
            assign q = s3;
        endmodule
        // Still a stage: the whole copy is the last write.
        module mo_first (input logic clk_a, clk_b, input mo_pair_t d, output mo_pair_t q);
            mo_pair_t a_q, s1, s2, s3;
            always_ff @(posedge clk_a) a_q <= d;
            always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; s3.a <= 1'b0; s3 <= s2; end
            assign q = s3;
        endmodule
    )";
    checkStageCount(kDesigns, "mo_const", 2);
    checkStageCount(kDesigns, "mo_other", 2);
    checkStageCount(kDesigns, "mo_first", 3);
    for (const auto* top : {"mo_const", "mo_other"}) {
        INFO(top);
        StagePipeline run(kDesigns, top, 2);
        CHECK_FALSE(ffNamed(run, std::string(top) + ".s3").plain_capture);
    }
}

TEST_CASE("CDC usage: a stage in a block that writes many flops is walked to its end", "[cdc][sync][stages][usage]") {
    // A flop's walk visited every statement of its block, the writes of
    // every other flop included, and gave up at its step limit: s3 below,
    // copied in a 1000-iteration loop next to 100 other flops, was no stage
    // (two_ff/2), and a 2000-flop case statement took 30 s against 0.4 s.
    // A flop's walk now visits only the statements of each statement list
    // and case statement that may write it.
    std::string sv = "module wide_loop(input logic clk_a, clk_b, input logic [99:0] d, output logic q);\n"
                     "    logic a_q, s1, s2, s3;\n";
    for (int k = 0; k < 100; ++k)
        sv += "    logic f" + std::to_string(k) + ";\n";
    sv += "    always_ff @(posedge clk_a) a_q <= d[0];\n"
          "    always_ff @(posedge clk_b) begin\n"
          "        s1 <= a_q;\n"
          "        s2 <= s1;\n"
          "        for (int i = 0; i < 1000; i++) begin\n"
          "            s3 <= s2;\n";
    for (int k = 0; k < 100; ++k)
        sv += "            f" + std::to_string(k) + " <= d[" + std::to_string(k) + "];\n";
    sv += "        end\n"
          "    end\n"
          "    assign q = s3;\n"
          "endmodule\n";
    checkStageCount(sv, "wide_loop", 3);
}
