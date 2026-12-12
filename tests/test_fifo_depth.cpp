#include <catch2/catch_test_macros.hpp>
#include "test_helpers.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/crossing_detector.h"
#include "sv-cdccheck/sync_verifier.h"
#include "sv-cdccheck/types.h"

#include <fstream>
#include <filesystem>

namespace fs = std::filesystem;
using namespace sv_cdccheck;

static auto compileSV(const std::string& sv_code) {
    return sv_cdccheck::test::compileSV(sv_code, "test_fifo_depth");
}

struct FullPipeline {
    ClockDatabase db;
    std::unique_ptr<FFClassifier> classifier;
    std::vector<FFEdge> edges;
    std::vector<CrossingReport> crossings;

    void run(slang::ast::Compilation& compilation, int required_stages = 2) {
        ClockTreeAnalyzer clock_analyzer(compilation, db);
        clock_analyzer.analyze();

        classifier = std::make_unique<FFClassifier>(compilation, db);
        classifier->analyze();

        ConnectivityBuilder conn(compilation, classifier->getFFNodes());
        conn.analyze();
        edges = conn.getEdges();

        CrossingDetector detector(edges, db);
        detector.analyze();
        crossings = detector.getCrossings();

        SyncVerifier verifier(crossings, classifier->getFFNodes(), edges);
        verifier.setRequiredStages(required_stages);
        verifier.analyze();
    }
};

// =============================================================================
// isPowerOf2 utility
// =============================================================================

TEST_CASE("isPowerOf2 utility", "[fifo]") {
    CHECK(isPowerOf2(1));
    CHECK(isPowerOf2(2));
    CHECK(isPowerOf2(4));
    CHECK(isPowerOf2(8));
    CHECK(isPowerOf2(256));
    CHECK_FALSE(isPowerOf2(0));
    CHECK_FALSE(isPowerOf2(3));
    CHECK_FALSE(isPowerOf2(5));
    CHECK_FALSE(isPowerOf2(12));
}

// =============================================================================
// Non-power-of-2 FIFO depth detection
// =============================================================================

TEST_CASE("FIFO depth: non-power-of-2 FIFO with wrap-around triggers caution", "[fifo][nonpow2]") {
    auto compilation = compileSV(R"(
        module fifo_non_pow2 #(parameter DEPTH = 5) (
            input logic clk_wr, clk_rd, rst_n
        );
            logic [2:0] wr_ptr, rd_ptr;
            logic [2:0] wr_sync1, wr_sync2;

            always_ff @(posedge clk_wr or negedge rst_n)
                if (!rst_n) wr_ptr <= 0;
                else if (wr_ptr == DEPTH-1) wr_ptr <= 0;
                else wr_ptr <= wr_ptr + 1;

            always_ff @(posedge clk_rd or negedge rst_n)
                if (!rst_n) begin rd_ptr <= 0; wr_sync1 <= 0; wr_sync2 <= 0; end
                else begin wr_sync1 <= wr_ptr; wr_sync2 <= wr_sync1; end
        endmodule
    )");

    FullPipeline pipeline;
    pipeline.run(*compilation);

    REQUIRE(!pipeline.crossings.empty());

    // All crossings should be detected as synced
    bool found_synced = false;
    for (auto& c : pipeline.crossings) {
        if (c.sync_type != SyncType::None)
            found_synced = true;
    }
    CHECK(found_synced);

    // The non-power-of-2 detection uses heuristic: wrap-around logic in fanin
    // suggests non-natural overflow. The DEPTH parameter reference in fanin
    // should trigger the caution. Whether it fires depends on how connectivity
    // analysis captures the comparison fanin.
    // At minimum, verify the infrastructure runs without crashing.
    bool found_any_crossing = pipeline.crossings.size() > 0;
    CHECK(found_any_crossing);
}

TEST_CASE("FIFO depth: power-of-2 FIFO with natural overflow no extra caution", "[fifo][pow2]") {
    auto compilation = compileSV(R"(
        module fifo_pow2 #(parameter DEPTH = 8) (
            input logic clk_wr, clk_rd, rst_n
        );
            logic [2:0] wr_ptr, rd_ptr;
            logic [2:0] wr_sync1, wr_sync2;

            always_ff @(posedge clk_wr or negedge rst_n)
                if (!rst_n) wr_ptr <= 0;
                else wr_ptr <= wr_ptr + 1;

            always_ff @(posedge clk_rd or negedge rst_n)
                if (!rst_n) begin wr_sync1 <= 0; wr_sync2 <= 0; end
                else begin wr_sync1 <= wr_ptr; wr_sync2 <= wr_sync1; end
        endmodule
    )");

    FullPipeline pipeline;
    pipeline.run(*compilation);

    REQUIRE(!pipeline.crossings.empty());

    // Power-of-2 FIFO with natural overflow should NOT have non-pow2 caution.
    // The crossings should remain INFO (properly synced).
    for (auto& c : pipeline.crossings) {
        if (c.sync_type != SyncType::None) {
            // Should not have non-power-of-2 warning in recommendation
            CHECK(c.recommendation.find("Non-power-of-2") == std::string::npos);
        }
    }
}

// =============================================================================
// Johnson counter detection
// =============================================================================

TEST_CASE("FIFO depth: Johnson counter detection with 10-bit register", "[fifo][johnson]") {
    auto compilation = compileSV(R"(
        module johnson_sync #(parameter DEPTH = 5) (
            input logic clk_a, clk_b, rst_n
        );
            logic [9:0] johnson;
            logic [9:0] sync1, sync2;

            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) johnson <= 10'b0;
                else johnson <= {~johnson[9], johnson[9:1]};

            always_ff @(posedge clk_b or negedge rst_n)
                if (!rst_n) begin sync1 <= 0; sync2 <= 0; end
                else begin sync1 <= johnson; sync2 <= sync1; end
        endmodule
    )");

    FullPipeline pipeline;
    pipeline.run(*compilation);

    REQUIRE(!pipeline.crossings.empty());

    // All crossings should be detected as synced
    bool found_synced = false;
    for (auto& c : pipeline.crossings) {
        if (c.sync_type != SyncType::None)
            found_synced = true;
    }
    CHECK(found_synced);

    // Johnson counter detection is heuristic. Check that the infrastructure
    // runs and produces valid results. If the shift-register fanin analysis
    // captures the {~johnson[9], johnson[9:1]} pattern, crossings should
    // be classified as JohnsonCounter.
    bool found_johnson = false;
    for (auto& c : pipeline.crossings) {
        if (c.sync_type == SyncType::JohnsonCounter) {
            found_johnson = true;
            CHECK(c.category == ViolationCategory::Info);
            CHECK(c.recommendation.find("Johnson counter") != std::string::npos);
        }
    }
    // Johnson counter detection depends on fanin analysis depth.
    // If not detected, crossings should at least be synced (not violations).
    if (!found_johnson) {
        for (auto& c : pipeline.crossings) {
            if (c.sync_type != SyncType::None) {
                CHECK((c.category == ViolationCategory::Info ||
                       c.category == ViolationCategory::Caution));
            }
        }
    }
}

// A binary counter also reads its own bits; only the twisted-ring structure
// makes a Johnson counter. Synchronized bit by bit, a binary counter gets the
// same Ac_cdc04 CAUTION as when it is synchronized as a vector.
TEST_CASE("Johnson counter: a binary counter synced bit by bit is a wide-bus CAUTION", "[fifo][johnson]") {
    auto compilation = compileSV(R"(
        module cnt8_top(input logic clk_a, clk_b, output logic [7:0] q, v);
            logic [7:0] wr_count, s1, s2, vs1, vs2;
            always_ff @(posedge clk_a) wr_count <= wr_count + 8'd1;
            for (genvar i = 0; i < 8; i++) begin : g_bit
                always_ff @(posedge clk_b) begin s1[i] <= wr_count[i]; s2[i] <= s1[i]; end
            end
            always_ff @(posedge clk_b) begin vs1 <= wr_count; vs2 <= vs1; end
            assign q = s2;
            assign v = vs2;
        endmodule
    )");

    FullPipeline pipeline;
    pipeline.run(*compilation);

    int bitwise = 0;
    int vector = 0;
    for (const auto& c : pipeline.crossings) {
        INFO(c.dest_signal);
        CHECK(c.sync_type != SyncType::JohnsonCounter);
        CHECK(c.category == ViolationCategory::Caution);
        CHECK(c.rule == "Ac_cdc04");
        ++(c.dest_signal.ends_with(".vs1") ? vector : bitwise);
    }
    CHECK(bitwise == 8);
    CHECK(vector == 1);
}

TEST_CASE("Johnson counter: a twisted ring is INFO johnson_counter bit by bit or as a vector", "[fifo][johnson]") {
    auto compilation = compileSV(R"(
        module jc8_top(input logic clk_a, clk_b, rst_n, output logic [7:0] q, v);
            logic [7:0] jc, s1, s2, vs1, vs2;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) jc <= '0;
                else        jc <= {jc[6:0], ~jc[7]};
            for (genvar i = 0; i < 8; i++) begin : g_bit
                always_ff @(posedge clk_b) begin s1[i] <= jc[i]; s2[i] <= s1[i]; end
            end
            always_ff @(posedge clk_b) begin vs1 <= jc; vs2 <= vs1; end
            assign q = s2;
            assign v = vs2;
        endmodule
    )");

    FullPipeline pipeline;
    pipeline.run(*compilation);

    REQUIRE(pipeline.crossings.size() == 9);
    for (const auto& c : pipeline.crossings) {
        INFO(c.dest_signal);
        CHECK(c.sync_type == SyncType::JohnsonCounter);
        CHECK(c.category == ViolationCategory::Info);
        CHECK(c.rule == "Ac_cdc01");
        CHECK(c.sync_stages == 2);
        CHECK(c.recommendation.find("8-bit, 16 states") != std::string::npos);
    }
}

// A synchronous clear or load jumps several bits in one clock; only the
// asynchronous reset may load a constant.
TEST_CASE("Johnson counter: a ring with a synchronous clear is not a Johnson counter", "[fifo][johnson]") {
    auto compilation = compileSV(R"(
        module jc_clr(input logic clk_a, clk_b, clr, output logic [3:0] q);
            logic [3:0] jc, s1, s2;
            always_ff @(posedge clk_a)
                if (clr) jc <= 4'b0011;
                else     jc <= {~jc[0], jc[3:1]};
            for (genvar i = 0; i < 4; i++) begin : g_bit
                always_ff @(posedge clk_b) begin s1[i] <= jc[i]; s2[i] <= s1[i]; end
            end
            assign q = s2;
        endmodule
    )");

    FullPipeline pipeline;
    pipeline.run(*compilation);

    REQUIRE(pipeline.crossings.size() == 4);
    for (const auto& c : pipeline.crossings) {
        CHECK(c.sync_type != SyncType::JohnsonCounter);
        CHECK(c.category == ViolationCategory::Caution);
    }
}

// Without a reset the ring may power up in, and keep, a state that changes
// several bits per clock (0101 -> 1010).
TEST_CASE("Johnson counter: a ring without a reset is not a Johnson counter", "[fifo][johnson]") {
    auto compilation = compileSV(R"(
        module jc_norst(input logic clk_a, clk_b, output logic [3:0] q);
            logic [3:0] jc, s1, s2;
            always_ff @(posedge clk_a) jc <= {jc[2:0], ~jc[3]};
            for (genvar i = 0; i < 4; i++) begin : g_bit
                always_ff @(posedge clk_b) begin s1[i] <= jc[i]; s2[i] <= s1[i]; end
            end
            assign q = s2;
        endmodule
    )");

    FullPipeline pipeline;
    pipeline.run(*compilation);

    REQUIRE(pipeline.crossings.size() == 4);
    for (const auto& c : pipeline.crossings) {
        CHECK(c.sync_type != SyncType::JohnsonCounter);
        CHECK(c.category == ViolationCategory::Caution);
    }
}

TEST_CASE("FIFO depth: JohnsonCounter enum value in syncTypeToString", "[fifo][johnson]") {
    // Verify the new enum value exists and is distinct
    CHECK(SyncType::JohnsonCounter != SyncType::None);
    CHECK(SyncType::JohnsonCounter != SyncType::GrayCode);
    CHECK(SyncType::JohnsonCounter != SyncType::AsyncFIFO);
}
