#include <catch2/catch_test_macros.hpp>
#include "TestHelpersCdc.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/crossing_detector.h"

#include <algorithm>

using namespace sv_cdccheck;

struct CDCPipeline {
    ClockDatabase db;
    std::unique_ptr<FFClassifier> classifier;
    std::vector<FFEdge> edges;
    std::vector<CrossingReport> crossings;

    void run(slang::ast::Compilation& compilation) {
        ClockTreeAnalyzer clockAnalyzer(compilation, db);
        clockAnalyzer.analyze();

        classifier = std::make_unique<FFClassifier>(compilation, db);
        classifier->analyze();

        ConnectivityBuilder connectivity(compilation, classifier->getFFNodes());
        connectivity.analyze();
        edges = connectivity.getEdges();

        CrossingDetector detector(edges, db);
        detector.analyze();
        crossings = detector.getCrossings();
    }
};

TEST_CASE("CDC Connectivity: direct async FF-to-FF crossing is detected", "[cdc][connectivity]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module missing_sync(input logic clk_a, clk_b, rst_n, d);
            logic q_a, q_b;
            always_ff @(posedge clk_a or negedge rst_n) begin
                if (!rst_n) q_a <= 1'b0; else q_a <= d;
            end
            always_ff @(posedge clk_b or negedge rst_n) begin
                if (!rst_n) q_b <= 1'b0; else q_b <= q_a;
            end
        endmodule
    )", "cdc_conn");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);

    REQUIRE(!pipeline.crossings.empty());
    CHECK(pipeline.crossings[0].category == ViolationCategory::Violation);
    CHECK(pipeline.crossings[0].severity == Severity::High);
}

TEST_CASE("CDC Connectivity: nested port chain survives continuous-alias recursion", "[cdc][connectivity]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module alias_leaf(input logic clk_b, rst_n, d_i);
            logic alias_a, alias_b, sink_q;
            assign alias_a = d_i;
            assign alias_b = alias_a;
            always_ff @(posedge clk_b or negedge rst_n)
                if (!rst_n) sink_q <= 1'b0; else sink_q <= alias_b;
        endmodule
        module alias_mid(input logic clk_b, rst_n, d_i);
            alias_leaf u_leaf(.clk_b, .rst_n, .d_i);
        endmodule
        module alias_chain_top(input logic clk_a, clk_b, rst_n, data_i);
            logic source_q;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) source_q <= 1'b0; else source_q <= data_i;
            alias_mid u_mid(.clk_b, .rst_n, .d_i(source_q));
        endmodule
    )",
                                                    "alias_chain_top");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    const bool linked = std::any_of(pipeline.edges.begin(), pipeline.edges.end(), [](const FFEdge& edge) {
        return edge.source && edge.dest && edge.source->hier_path == "alias_chain_top.source_q" &&
               edge.dest->hier_path == "alias_chain_top.u_mid.u_leaf.sink_q";
    });
    CHECK(linked);
}

TEST_CASE("CDC CrossingDetector: unsynchronized bus advice requires a coherent CDC scheme", "[cdc][crossing][wide]") {
    ClockDatabase db;
    auto sourceA = std::make_unique<ClockSource>();
    sourceA->name = "clk_a";
    auto* clkA = db.addSource(std::move(sourceA));
    auto sourceB = std::make_unique<ClockSource>();
    sourceB->name = "clk_b";
    auto* clkB = db.addSource(std::move(sourceB));
    FFNode ffA;
    ffA.hier_path = "top.source_q";
    ffA.width = 8;
    ffA.domain = db.findOrCreateDomain(clkA, Edge::Posedge);
    FFNode ffB;
    ffB.hier_path = "top.dest_q";
    ffB.width = 8;
    ffB.domain = db.findOrCreateDomain(clkB, Edge::Posedge);
    std::vector<FFEdge> edges{{&ffA, &ffB}};
    CrossingDetector busDetector(edges, db);
    busDetector.analyze();
    const auto busCrossings = busDetector.getCrossings();
    REQUIRE(busCrossings.size() == 1);
    CHECK(busCrossings[0].category == ViolationCategory::Violation);
    CHECK(busCrossings[0].recommendation.find("multi-bit") != std::string::npos);
    CHECK(busCrossings[0].recommendation.find("handshake") != std::string::npos);
    CHECK(busCrossings[0].recommendation.find("Insert 2-FF synchronizer") == std::string::npos);

    ffB.width = 1;
    CrossingDetector bitDetector(edges, db);
    bitDetector.analyze();
    const auto bitCrossings = bitDetector.getCrossings();
    REQUIRE(bitCrossings.size() == 1);
    CHECK(bitCrossings[0].category == ViolationCategory::Violation);
    CHECK(bitCrossings[0].recommendation.find("Review the clock relationship") != std::string::npos);
    CHECK(bitCrossings[0].recommendation.find("2-FF") != std::string::npos);
    CHECK(bitCrossings[0].recommendation.find("pulse/toggle") != std::string::npos);
    CHECK(bitCrossings[0].recommendation.find("Insert 2-FF synchronizer") == std::string::npos);
}

TEST_CASE("CDC CrossingDetector: SDC false path excludes timing, not synchronization",
          "[cdc][crossing][sdc][false_path]") {
    ClockDatabase db;
    auto sourceA = std::make_unique<ClockSource>();
    sourceA->name = "clk_a";
    auto* clkA = db.addSource(std::move(sourceA));
    auto sourceB = std::make_unique<ClockSource>();
    sourceB->name = "clk_b";
    auto* clkB = db.addSource(std::move(sourceB));
    FFNode ffA;
    ffA.hier_path = "top.q_a";
    ffA.domain = db.findOrCreateDomain(clkA, Edge::Posedge);
    FFNode ffB;
    ffB.hier_path = "top.q_b";
    ffB.domain = db.findOrCreateDomain(clkB, Edge::Posedge);
    std::vector<FFEdge> edges{{&ffA, &ffB}, {&ffB, &ffA}};

    CrossingDetector detector(edges, db);
    detector.setFalsePaths({{"clk_a", "clk_b", true}});
    detector.analyze();
    const auto crossings = detector.getCrossings();
    REQUIRE(crossings.size() == 2);
    CHECK(crossings[0].category == ViolationCategory::Violation);
    CHECK(crossings[0].severity == Severity::High);
    CHECK_FALSE(crossings[0].waiver.has_value());
    CHECK(crossings[0].rationale.find("set_false_path") != std::string::npos);
    CHECK(crossings[1].category == ViolationCategory::Violation);
    CHECK(crossings[1].rationale.find("set_false_path") == std::string::npos);

    CrossingDetector pinDetector(edges, db);
    pinDetector.setFalsePaths({{"clk_a", "clk_b", false}});
    pinDetector.analyze();
    const auto pinCrossings = pinDetector.getCrossings();
    REQUIRE(pinCrossings.size() == 2);
    CHECK(pinCrossings[0].category == ViolationCategory::Violation);
    CHECK(pinCrossings[0].rationale.find("set_false_path") == std::string::npos);
}

TEST_CASE("CDC CrossingDetector: declared max delay is context, not measured CDC safety",
          "[cdc][crossing][sdc][max_delay]") {
    ClockDatabase db;
    auto sourceA = std::make_unique<ClockSource>();
    sourceA->name = "clk_a";
    auto* clkA = db.addSource(std::move(sourceA));
    auto sourceB = std::make_unique<ClockSource>();
    sourceB->name = "clk_b";
    auto* clkB = db.addSource(std::move(sourceB));
    FFNode ffA;
    ffA.hier_path = "top.q_a";
    ffA.domain = db.findOrCreateDomain(clkA, Edge::Posedge);
    FFNode ffB;
    ffB.hier_path = "top.q_b";
    ffB.domain = db.findOrCreateDomain(clkB, Edge::Posedge);
    std::vector<FFEdge> edges{{&ffA, &ffB}, {&ffB, &ffA}};
    CrossingDetector detector(edges, db);
    detector.setMaxDelays({{5.0, "clk_a", "clk_b", true}});
    detector.analyze();
    const auto crossings = detector.getCrossings();
    REQUIRE(crossings.size() == 2);
    CHECK(crossings[0].category == ViolationCategory::Violation);
    CHECK(crossings[0].sdc_max_delay_constraint_ns == 5.0);
    CHECK(crossings[0].sdc_max_delay_datapath_only);
    CHECK_FALSE(crossings[0].sdc_max_delay_ambiguous);
    CHECK(crossings[0].rationale.find("declared") != std::string::npos);
    CHECK(crossings[1].category == ViolationCategory::Violation);
    CHECK_FALSE(crossings[1].sdc_max_delay_constraint_ns);

    CrossingDetector ambiguous(edges, db);
    ambiguous.setMaxDelays({{5.0, "clk_a", "clk_b", true}, {7.0, "clk_a", "clk_b", true}});
    ambiguous.analyze();
    const auto ambiguousCrossings = ambiguous.getCrossings();
    REQUIRE(ambiguousCrossings.size() == 2);
    CHECK(ambiguousCrossings[0].category == ViolationCategory::Violation);
    CHECK_FALSE(ambiguousCrossings[0].sdc_max_delay_constraint_ns);
    CHECK(ambiguousCrossings[0].sdc_max_delay_ambiguous);

    CrossingDetector combined(edges, db);
    combined.setFalsePaths({{"clk_a", "clk_b", true}});
    combined.setMaxDelays({{5.0, "clk_a", "clk_b", true}});
    combined.analyze();
    const auto combinedCrossings = combined.getCrossings();
    REQUIRE(combinedCrossings.size() == 2);
    CHECK(combinedCrossings[0].category == ViolationCategory::Violation);
    CHECK(combinedCrossings[0].sdc_false_path);
    CHECK(combinedCrossings[0].sdc_max_delay_constraint_ns == 5.0);
    CHECK(combinedCrossings[0].rationale.find("precedence") != std::string::npos);

    auto duplicateA = std::make_unique<ClockSource>();
    duplicateA->name = "clk_a";
    db.addSource(std::move(duplicateA));
    CrossingDetector duplicateName(edges, db);
    duplicateName.setMaxDelays({{5.0, "clk_a", "clk_b", true}});
    duplicateName.analyze();
    const auto duplicateCrossings = duplicateName.getCrossings();
    REQUIRE(duplicateCrossings.size() == 2);
    CHECK_FALSE(duplicateCrossings[0].sdc_max_delay_constraint_ns);
    CHECK(duplicateCrossings[0].sdc_max_delay_ambiguous);
}

TEST_CASE("CDC CrossingDetector: exclusive clock groups require CDC mode review", "[cdc][crossing][sdc][exclusive]") {
    for (const auto kind :
         {DomainRelationship::Type::PhysicallyExclusive, DomainRelationship::Type::LogicallyExclusive}) {
        ClockDatabase db;
        auto sourceA = std::make_unique<ClockSource>();
        sourceA->name = "clk_a";
        auto* clkA = db.addSource(std::move(sourceA));
        auto sourceB = std::make_unique<ClockSource>();
        sourceB->name = "clk_b";
        auto* clkB = db.addSource(std::move(sourceB));
        db.relationships.push_back({clkA, clkB, kind, /*sdc_declared=*/true});
        FFNode ffA;
        ffA.hier_path = "top.q_a";
        ffA.domain = db.findOrCreateDomain(clkA, Edge::Posedge);
        FFNode ffB;
        ffB.hier_path = "top.q_b";
        ffB.domain = db.findOrCreateDomain(clkB, Edge::Posedge);
        std::vector<FFEdge> edges{{&ffA, &ffB}};

        CrossingDetector detector(edges, db);
        detector.analyze();
        const auto crossings = detector.getCrossings();
        REQUIRE(crossings.size() == 1);
        CHECK(crossings[0].category == ViolationCategory::Caution);
        CHECK(crossings[0].severity == Severity::Medium);
        CHECK_FALSE(crossings[0].waiver.has_value());
        CHECK(crossings[0].rationale.find("mode") != std::string::npos);
    }
}

TEST_CASE("CDC Connectivity: assign chain still creates a crossing", "[cdc][connectivity]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module assign_chain(input logic clk_a, clk_b, rst_n, d);
            logic q_a, wire_mid, q_b;
            always_ff @(posedge clk_a or negedge rst_n) begin
                if (!rst_n) q_a <= 1'b0; else q_a <= d;
            end
            assign wire_mid = q_a;
            always_ff @(posedge clk_b or negedge rst_n) begin
                if (!rst_n) q_b <= 1'b0; else q_b <= wire_mid;
            end
        endmodule
    )", "cdc_assign");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK(!pipeline.crossings.empty());
}

TEST_CASE("CDC Connectivity: same-named sibling data port does not invent a crossing", "[cdc][connectivity][scope]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module source_ip(input logic clk_i, d_i, output logic out_o);
            logic wdata;
            always_ff @(posedge clk_i) wdata <= d_i;
            assign out_o = wdata;
        endmodule
        module sink_ip(input logic clk_i, wdata, output logic q_o);
            always_ff @(posedge clk_i) q_o <= wdata;
        endmodule
        module sibling_data_top(input logic clk_usb_i, clk_main_i, d_i,
                                unrelated_i, output logic q_good, q_bad);
            logic wdata;
            source_ip u_usb(.clk_i(clk_usb_i), .d_i(d_i), .out_o(wdata));
            sink_ip u_good(.clk_i(clk_main_i), .wdata(wdata), .q_o(q_good));
            sink_ip u_bad(.clk_i(clk_main_i), .wdata(unrelated_i), .q_o(q_bad));
        endmodule
    )",
                                                    "sibling_data_top");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool linked = false;
    bool unrelated = false;
    for (const auto& edge : pipeline.edges) {
        if (!edge.source || !edge.dest)
            continue;
        if (edge.source->hier_path == "sibling_data_top.u_usb.wdata" &&
            edge.dest->hier_path == "sibling_data_top.u_good.q_o")
            linked = true;
        if (edge.source->hier_path == "sibling_data_top.u_usb.wdata" &&
            edge.dest->hier_path == "sibling_data_top.u_bad.q_o")
            unrelated = true;
    }
    CHECK(linked);
    CHECK_FALSE(unrelated);
}

TEST_CASE("CDC crossing: fast-to-slow related clocks carry data-stability review hint", "[cdc][timing][cdc08]") {
    ClockDatabase db;
    auto fast = std::make_unique<ClockSource>();
    fast->name = "clk_fast";
    fast->period_ns = 5.0;
    auto* fastSource = db.addSource(std::move(fast));
    auto slow = std::make_unique<ClockSource>();
    slow->name = "clk_slow";
    slow->period_ns = 10.0;
    auto* slowSource = db.addSource(std::move(slow));
    db.relationships.push_back({fastSource, slowSource, DomainRelationship::Type::Divided});

    FFNode fastFf;
    fastFf.hier_path = "top.fast_q";
    fastFf.domain = db.findOrCreateDomain(fastSource, Edge::Posedge);
    FFNode slowFf;
    slowFf.hier_path = "top.slow_q";
    slowFf.domain = db.findOrCreateDomain(slowSource, Edge::Posedge);
    std::vector<FFEdge> edges{{&fastFf, &slowFf}};
    CrossingDetector detector(edges, db);
    detector.analyze();
    const auto crossings = detector.getCrossings();
    REQUIRE(crossings.size() == 1);
    CHECK(crossings[0].category == ViolationCategory::Caution);
    CHECK(crossings[0].recommendation.find("Ac_cdc08") != std::string::npos);

    std::vector<FFEdge> reverse{{&slowFf, &fastFf}};
    CrossingDetector reverseDetector(reverse, db);
    reverseDetector.analyze();
    const auto reverseCrossings = reverseDetector.getCrossings();
    REQUIRE(reverseCrossings.size() == 1);
    CHECK(reverseCrossings[0].recommendation.find("Ac_cdc08") == std::string::npos);

    fastSource->period_ns.reset();
    CrossingDetector unknownPeriodDetector(edges, db);
    unknownPeriodDetector.analyze();
    const auto unknownPeriodCrossings = unknownPeriodDetector.getCrossings();
    REQUIRE(unknownPeriodCrossings.size() == 1);
    CHECK(unknownPeriodCrossings[0].recommendation.find("Ac_cdc08") == std::string::npos);
}

TEST_CASE("CDC crossing: guarded wide capture carries Ac_cdc08 review evidence", "[cdc][timing][cdc08]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module guarded_bus(input logic clk_a, clk_b, rst_n, en_i,
                           input logic [7:0] d_i,
                           output logic [7:0] q_o, q_direct);
            logic [7:0] source_q;
            always_ff @(posedge clk_a) source_q <= d_i;
            always_ff @(posedge clk_b) q_direct <= source_q;
            always_ff @(posedge clk_b or negedge rst_n) begin
                if (!rst_n) q_o <= '0;
                else if (en_i) q_o <= source_q;
            end
        endmodule
    )",
                                                    "guarded_bus");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool found = false;
    bool foundDirect = false;
    for (const auto& crossing : pipeline.crossings) {
        if (crossing.dest_signal == "guarded_bus.q_direct") {
            foundDirect = true;
            CHECK(crossing.recommendation.find("Ac_cdc08") == std::string::npos);
            CHECK(crossing.capture_conditions.empty());
        }
        if (crossing.source_signal != "guarded_bus.source_q" || crossing.dest_signal != "guarded_bus.q_o")
            continue;
        found = true;
        CHECK(crossing.category == ViolationCategory::Violation);
        CHECK(crossing.recommendation.find("Ac_cdc08") != std::string::npos);
        CHECK(std::find(crossing.capture_conditions.begin(), crossing.capture_conditions.end(), "en_i") !=
              crossing.capture_conditions.end());
    }
    CHECK(found);
    CHECK(foundDirect);
}

namespace {

// The crossings into `dest`, by source, sorted.
std::vector<std::string> crossingSources(const CDCPipeline& pipeline, const std::string& dest) {
    std::vector<std::string> sources;
    for (const auto& crossing : pipeline.crossings)
        if (crossing.dest_signal == dest)
            sources.push_back(crossing.source_signal);
    std::sort(sources.begin(), sources.end());
    return sources;
}

const FFEdge* findEdge(const CDCPipeline& pipeline, const std::string& source, const std::string& dest) {
    for (const auto& edge : pipeline.edges)
        if (edge.source && edge.dest && edge.source->hier_path == source && edge.dest->hier_path == dest)
            return &edge;
    return nullptr;
}

} // namespace

TEST_CASE("CDC Connectivity: logic at a module boundary still reaches the source flops",
          "[cdc][connectivity][hierarchy]") {
    // The name maps follow plain port connections and flop outputs only. A
    // clk_b register capturing the XOR of two clk_a flops was not found at
    // all when the XOR sat in an input port connection, in a two-source
    // assign or `always @*` of the parent, behind the source module's output
    // port, two levels up through a wrapper, or on a generate-for instance's
    // port.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module xb_src(input logic i_clk, input logic [7:0] i_d, output logic [7:0] o_data, o_key);
            always_ff @(posedge i_clk) begin o_data <= i_d; o_key <= ~i_d; end
        endmodule
        module xb_src_mix(input logic i_clk, input logic [7:0] i_d, output logic [7:0] o_mix);
            logic [7:0] data_q, key_q;
            always_ff @(posedge i_clk) begin data_q <= i_d; key_q <= ~i_d; end
            assign o_mix = data_q ^ key_q;
        endmodule
        module xb_uart(input logic i_clk_uart, input logic [7:0] i_data, output logic [7:0] o_rx);
            logic [7:0] data_q;
            always_ff @(posedge i_clk_uart) data_q <= i_data;
            assign o_rx = data_q;
        endmodule
        module xb_wrap(input logic i_clk, input logic [7:0] i_data, output logic [7:0] o_rx);
            xb_uart u_core(.i_clk_uart(i_clk), .i_data(i_data), .o_rx(o_rx));
        endmodule
        module xb_bit(input logic i_clk, i_b, output logic o_q);
            always_ff @(posedge i_clk) o_q <= i_b;
        endmodule

        module xb_port_expr(input logic clk_a, clk_b, input logic [7:0] d, output logic [7:0] rx);
            logic [7:0] data, key;
            xb_src u_bus(.i_clk(clk_a), .i_d(d), .o_data(data), .o_key(key));
            xb_uart u_uart(.i_clk_uart(clk_b), .i_data(data ^ key), .o_rx(rx));
        endmodule
        module xb_parent_assign(input logic clk_a, clk_b, input logic [7:0] d, output logic [7:0] rx);
            logic [7:0] data, key, mix;
            xb_src u_bus(.i_clk(clk_a), .i_d(d), .o_data(data), .o_key(key));
            assign mix = data ^ key;
            xb_uart u_uart(.i_clk_uart(clk_b), .i_data(mix), .o_rx(rx));
        endmodule
        module xb_parent_always(input logic clk_a, clk_b, input logic [7:0] d, output logic [7:0] rx);
            logic [7:0] data, key, mix;
            xb_src u_bus(.i_clk(clk_a), .i_d(d), .o_data(data), .o_key(key));
            always @* mix = data ^ key;
            xb_uart u_uart(.i_clk_uart(clk_b), .i_data(mix), .o_rx(rx));
        endmodule
        module xb_src_comb(input logic clk_a, clk_b, input logic [7:0] d, output logic [7:0] rx);
            logic [7:0] mix;
            xb_src_mix u_bus(.i_clk(clk_a), .i_d(d), .o_mix(mix));
            xb_uart u_uart(.i_clk_uart(clk_b), .i_data(mix), .o_rx(rx));
        endmodule
        module xb_parent_flop(input logic clk_a, clk_b, input logic [7:0] d, output logic [7:0] rx);
            logic [7:0] mix;
            xb_src_mix u_bus(.i_clk(clk_a), .i_d(d), .o_mix(mix));
            always_ff @(posedge clk_b) rx <= mix;
        endmodule
        module xb_wrapped(input logic clk_a, clk_b, input logic [7:0] d, output logic [7:0] rx);
            logic [7:0] data, key;
            xb_src u_bus(.i_clk(clk_a), .i_d(d), .o_data(data), .o_key(key));
            xb_wrap u_uart(.i_clk(clk_b), .i_data(data ^ key), .o_rx(rx));
        endmodule
        module xb_genfor(input logic clk_a, clk_b, input logic [1:0] d, output logic [1:0] q);
            logic [1:0] a_q, k_q;
            always_ff @(posedge clk_a) begin a_q <= d; k_q <= ~d; end
            for (genvar i = 0; i < 2; i++) begin : g_bit
                xb_bit u_s(.i_clk(clk_b), .i_b(a_q[i] ^ k_q[i]), .o_q(q[i]));
            end
        endmodule

        // No crossing: one clock on both sides, or primary inputs only.
        module xb_same_clock(input logic clk_a, input logic [7:0] d, output logic [7:0] rx);
            logic [7:0] data, key;
            xb_src u_bus(.i_clk(clk_a), .i_d(d), .o_data(data), .o_key(key));
            xb_uart u_uart(.i_clk_uart(clk_a), .i_data(data ^ key), .o_rx(rx));
        endmodule
        module xb_inputs(input logic clk_b, input logic [7:0] d, e, output logic [7:0] rx);
            xb_uart u_uart(.i_clk_uart(clk_b), .i_data(d ^ e), .o_rx(rx));
        endmodule
    )",
                                                    "cdc_boundary_logic");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    using Sources = std::vector<std::string>;
    const std::vector<std::pair<std::string, Sources>> expected = {
        {"xb_port_expr.u_uart.data_q", {"xb_port_expr.u_bus.o_data", "xb_port_expr.u_bus.o_key"}},
        {"xb_parent_assign.u_uart.data_q", {"xb_parent_assign.u_bus.o_data", "xb_parent_assign.u_bus.o_key"}},
        {"xb_parent_always.u_uart.data_q", {"xb_parent_always.u_bus.o_data", "xb_parent_always.u_bus.o_key"}},
        {"xb_src_comb.u_uart.data_q", {"xb_src_comb.u_bus.data_q", "xb_src_comb.u_bus.key_q"}},
        {"xb_parent_flop.rx", {"xb_parent_flop.u_bus.data_q", "xb_parent_flop.u_bus.key_q"}},
        {"xb_wrapped.u_uart.u_core.data_q", {"xb_wrapped.u_bus.o_data", "xb_wrapped.u_bus.o_key"}},
    };
    for (const auto& [dest, sources] : expected) {
        INFO(dest);
        CHECK(crossingSources(pipeline, dest) == sources);
        for (const auto& source : sources) {
            INFO(source);
            const auto* edge = findEdge(pipeline, source, dest);
            REQUIRE(edge);
            CHECK(edge->has_comb_logic);
        }
    }

    size_t genfor = 0;
    for (const auto& crossing : pipeline.crossings) {
        if (!crossing.dest_signal.starts_with("xb_genfor."))
            continue;
        ++genfor;
        CHECK(crossing.dest_signal.ends_with(".u_s.o_q"));
        CHECK((crossing.source_signal == "xb_genfor.a_q" || crossing.source_signal == "xb_genfor.k_q"));
    }
    CHECK(genfor == 4);

    for (const auto& crossing : pipeline.crossings) {
        CHECK(crossing.category == ViolationCategory::Violation);
        CHECK_FALSE(crossing.dest_signal.starts_with("xb_same_clock."));
        CHECK_FALSE(crossing.dest_signal.starts_with("xb_inputs."));
    }
    CHECK(findEdge(pipeline, "xb_same_clock.u_bus.o_data", "xb_same_clock.u_uart.data_q"));
    for (const auto& edge : pipeline.edges)
        CHECK_FALSE((edge.dest && edge.dest->hier_path.starts_with("xb_inputs.")));
}

TEST_CASE("CDC Connectivity: a child output landing on a slice of a parent bus is a plain path",
          "[cdc][connectivity][hierarchy]") {
    // An output port connected to a part-select was not mapped to its net,
    // so a flop capturing the bus had no source. Passing bits through is
    // not logic.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module ps_src(input logic i_clk, input logic [7:0] i_d, output logic [7:0] o_data);
            always_ff @(posedge i_clk) o_data <= i_d;
        endmodule
        module ps_top(input logic clk_a, clk_b, input logic [7:0] d, output logic [15:0] q);
            logic [15:0] bus;
            ps_src u_bus(.i_clk(clk_a), .i_d(d), .o_data(bus[7:0]));
            assign bus[15:8] = 8'h00;
            always_ff @(posedge clk_b) q <= bus;
        endmodule
    )",
                                                    "cdc_output_slice");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK(crossingSources(pipeline, "ps_top.q") == std::vector<std::string>{"ps_top.u_bus.o_data"});
    const auto* edge = findEdge(pipeline, "ps_top.u_bus.o_data", "ps_top.q");
    REQUIRE(edge);
    CHECK_FALSE(edge->has_comb_logic);
}

namespace {

// `dest` and the sources crossing into it, sorted.
using Expected = std::vector<std::pair<std::string, std::vector<std::string>>>;

void checkCrossings(const CDCPipeline& pipeline, const Expected& expected) {
    for (const auto& [dest, sources] : expected) {
        INFO(dest);
        CHECK(crossingSources(pipeline, dest) == sources);
    }
}

} // namespace

TEST_CASE("CDC Connectivity: a reader of some bits of a net is fed by the drivers of those bits only",
          "[cdc][connectivity][hierarchy]") {
    // The hierarchy walk merged the drivers of every bit of a net: a clk_b
    // flop reading bus[1], which a clk_b flop drives, crossed from the clk_a
    // flop driving bus[0] (a false Ac_cdc01 VIOLATION), and each of two
    // 2-FF synchronizers on bus[0] and bus[1] crossed from both bits (4
    // crossings for 2). A read of a packed struct member was taken for a
    // hierarchical reference and found nothing.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module sl_reg(input logic clk, d, output logic q);
            always_ff @(posedge clk) q <= d;
        endmodule
        module sl_sync2(input logic clk, d, output logic q);
            logic s1;
            always_ff @(posedge clk) begin s1 <= d; q <= s1; end
        endmodule
        typedef struct packed { logic hi; logic lo; } sl_pair_t;

        // Child outputs on two bits of a bus, bit 0 from clk_a and bit 1
        // from clk_b; clk_b readers of bit 1, in the module and in a child.
        module sl_child_bits(input logic clk_a, clk_b, da, db, output logic q, p);
            logic [1:0] bus;
            sl_reg u_a(.clk(clk_a), .d(da), .q(bus[0]));
            sl_reg u_b(.clk(clk_b), .d(db), .q(bus[1]));
            always_ff @(posedge clk_b) q <= bus[1];
            sl_reg u_cap(.clk(clk_b), .d(bus[1]), .q(p));
        endmodule
        // The same with assigns to the two bits.
        module sl_assign_bits(input logic clk_a, clk_b, da, db, output logic q, p);
            logic a_q, b_q;
            logic [1:0] bus;
            always_ff @(posedge clk_a) a_q <= da;
            always_ff @(posedge clk_b) b_q <= db;
            assign bus[0] = a_q;
            assign bus[1] = b_q;
            always_ff @(posedge clk_b) q <= bus[1];
            sl_reg u_cap(.clk(clk_b), .d(bus[1]), .q(p));
        endmodule
        // Each bit of a clk_a bus synchronized on its own: 2 crossings.
        module sl_bus_sync(input logic clk_a, clk_b, da0, da1, output logic [1:0] q);
            logic [1:0] bus;
            sl_reg u_a0(.clk(clk_a), .d(da0), .q(bus[0]));
            sl_reg u_a1(.clk(clk_a), .d(da1), .q(bus[1]));
            sl_sync2 u_s0(.clk(clk_b), .d(bus[0]), .q(q[0]));
            sl_sync2 u_s1(.clk(clk_b), .d(bus[1]), .q(q[1]));
        endmodule
        // Struct members from two domains.
        module sl_struct(input logic clk_a, clk_b, da, db, output logic q_lo, q_hi, p_lo, p_hi);
            sl_pair_t pair;
            sl_reg u_hi(.clk(clk_a), .d(da), .q(pair.hi));
            sl_reg u_lo(.clk(clk_b), .d(db), .q(pair.lo));
            always_ff @(posedge clk_b) q_lo <= pair.lo;
            always_ff @(posedge clk_b) q_hi <= pair.hi;
            sl_reg u_cap_lo(.clk(clk_b), .d(pair.lo), .q(p_lo));
            sl_reg u_cap_hi(.clk(clk_b), .d(pair.hi), .q(p_hi));
        endmodule
        // An LHS concatenation, part-selects and replications; bits from
        // clk_a and clk_c, readers in clk_b.
        module sl_concat(input logic clk_a, clk_b, clk_c, da, dc, output logic q0, q1, q2, q3);
            logic a_q, c_q;
            logic [1:0] cat;
            logic [3:0] part;
            always_ff @(posedge clk_a) a_q <= da;
            always_ff @(posedge clk_c) c_q <= dc;
            assign {cat[1], cat[0]} = {c_q, a_q};
            assign part[1:0] = {2{a_q}};
            assign part[2 +: 2] = {2{c_q}};
            sl_reg u_q0(.clk(clk_b), .d(cat[0]), .q(q0));
            sl_reg u_q1(.clk(clk_b), .d(cat[1]), .q(q1));
            sl_reg u_q2(.clk(clk_b), .d(part[3]), .q(q2));
            sl_reg u_q3(.clk(clk_b), .d(part[1]), .q(q3));
        endmodule
        // A whole net assigned a concatenation (an assign, an always_comb
        // write, a net declaration assignment) and read one bit at a time
        // in the same module; bit 1 is clk_b's.
        module sl_whole(input logic clk_a, clk_b, da, db,
                        output logic w0, w1, c0, c1, n0, n1, x0, x1);
            logic a_q, b_q;
            logic [1:0] w, c;
            logic [3:0] x;
            wire [1:0] n = {b_q, a_q};
            always_ff @(posedge clk_a) a_q <= da;
            always_ff @(posedge clk_b) b_q <= db;
            assign w = {b_q, a_q};
            always_comb c = {b_q, a_q};
            assign x = {{2{b_q}}, 2'(a_q)};
            always_ff @(posedge clk_b) w0 <= w[0];
            always_ff @(posedge clk_b) w1 <= w[1];
            always_ff @(posedge clk_b) c0 <= c[0];
            always_ff @(posedge clk_b) c1 <= c[1];
            always_ff @(posedge clk_b) n0 <= n[0];
            always_ff @(posedge clk_b) n1 <= n[1];
            always_ff @(posedge clk_b) x0 <= x[0];
            always_ff @(posedge clk_b) x1 <= x[3];
        endmodule
    )",
                                                    "cdc_bit_slices");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    checkCrossings(pipeline, {
                                 {"sl_child_bits.q", {}},
                                 {"sl_child_bits.u_cap.q", {}},
                                 {"sl_assign_bits.q", {}},
                                 {"sl_assign_bits.u_cap.q", {}},
                                 {"sl_bus_sync.u_s0.s1", {"sl_bus_sync.u_a0.q"}},
                                 {"sl_bus_sync.u_s1.s1", {"sl_bus_sync.u_a1.q"}},
                                 {"sl_struct.q_lo", {}},
                                 {"sl_struct.q_hi", {"sl_struct.u_hi.q"}},
                                 {"sl_struct.u_cap_lo.q", {}},
                                 {"sl_struct.u_cap_hi.q", {"sl_struct.u_hi.q"}},
                                 {"sl_concat.u_q0.q", {"sl_concat.a_q"}},
                                 {"sl_concat.u_q1.q", {"sl_concat.c_q"}},
                                 {"sl_concat.u_q2.q", {"sl_concat.c_q"}},
                                 {"sl_concat.u_q3.q", {"sl_concat.a_q"}},
                                 {"sl_whole.w0", {"sl_whole.a_q"}},
                                 {"sl_whole.w1", {}},
                                 {"sl_whole.c0", {"sl_whole.a_q"}},
                                 {"sl_whole.c1", {}},
                                 {"sl_whole.n0", {"sl_whole.a_q"}},
                                 {"sl_whole.n1", {}},
                                 {"sl_whole.x0", {"sl_whole.a_q"}},
                                 {"sl_whole.x1", {}},
                             });
    size_t synced = 0;
    for (const auto& crossing : pipeline.crossings)
        synced += crossing.dest_signal.starts_with("sl_bus_sync.");
    CHECK(synced == 2);
    // A slice passes its bits through: no logic in front of the synchronizer.
    for (const auto* edge : {findEdge(pipeline, "sl_bus_sync.u_a0.q", "sl_bus_sync.u_s0.s1"),
                             findEdge(pipeline, "sl_bus_sync.u_a1.q", "sl_bus_sync.u_s1.s1")}) {
        REQUIRE(edge);
        CHECK_FALSE(edge->has_comb_logic);
    }
}

TEST_CASE("CDC Connectivity: combinational writes, net declaration assignments and function calls reach the "
          "source flops",
          "[cdc][connectivity][hierarchy]") {
    // Missed crossings (0 reported): only the first write to a net in an
    // always_comb counted (`mix = '0; if (sel) mix = a ^ b;` read nothing),
    // a net declaration assignment (`wire mix = a ^ b;`) was no driver, and
    // the arguments of a function call were not read.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module cb_src(input logic clk, input logic [7:0] d, output logic [7:0] a, b);
            always_ff @(posedge clk) begin a <= d; b <= ~d; end
        endmodule
        module cb_uart(input logic clk, input logic [7:0] i_data, output logic [7:0] o_rx);
            logic [7:0] rbr;
            always_ff @(posedge clk) rbr <= i_data;
            assign o_rx = rbr;
        endmodule
        // The XOR inside the capturing UART, on its ports.
        module cb_uart_comb(input logic clk, sel, input logic [7:0] i_data, i_key, output logic [7:0] o_rx);
            logic [7:0] mix, rbr;
            always_comb begin
                mix = '0;
                if (sel) mix = i_data ^ i_key;
            end
            always_ff @(posedge clk) rbr <= mix;
            assign o_rx = rbr;
        endmodule
        module cb_uart_netdecl(input logic clk, input logic [7:0] i_data, i_key, output logic [7:0] o_rx);
            logic [7:0] rbr;
            wire [7:0] mix = i_data ^ i_key;
            always_ff @(posedge clk) rbr <= mix;
            assign o_rx = rbr;
        endmodule

        // In one module.
        module cb_flat(input logic clk_a, clk_b, sel, da, db,
                       output logic q_default, q_if, q_case, q_alias, q_wire, q_func, q_func_assign);
            logic a_q, b_q, c_q, m_default, m_if, m_case, m_func;
            function automatic logic mixf(input logic x, y); return x ^ y; endfunction
            always_ff @(posedge clk_a) begin a_q <= da; b_q <= db; end
            always_ff @(posedge clk_b) c_q <= db;
            always_comb begin
                m_default = 1'b0;
                if (sel) m_default = a_q ^ b_q;
            end
            always_comb if (sel) m_if = c_q; else m_if = a_q;
            always_comb case (sel) 1'b0: m_case = c_q; default: m_case = a_q; endcase
            wire w_alias = a_q;
            wire w_xor = a_q ^ b_q;
            assign m_func = mixf(a_q, b_q);
            always_ff @(posedge clk_b) begin
                q_default <= m_default;
                q_if <= m_if;
                q_case <= m_case;
                q_alias <= w_alias;
                q_wire <= w_xor;
                q_func <= mixf(a_q, b_q);
                q_func_assign <= m_func;
            end
        endmodule
        // Through ports: in the capturing child, in the parent.
        module cb_in_uart(input logic clk_a, clk_b, sel, input logic [7:0] d, output logic [7:0] q, p);
            logic [7:0] a, b;
            cb_src u_src(.clk(clk_a), .d(d), .a(a), .b(b));
            cb_uart_comb u_comb(.clk(clk_b), .sel(sel), .i_data(a), .i_key(b), .o_rx(q));
            cb_uart_netdecl u_wire(.clk(clk_b), .i_data(a), .i_key(b), .o_rx(p));
        endmodule
        module cb_in_parent(input logic clk_a, clk_b, sel, input logic [7:0] d, output logic [7:0] q, p, r);
            logic [7:0] a, b, mix;
            function automatic logic [7:0] mixf(input logic [7:0] x, y); return x ^ y; endfunction
            cb_src u_src(.clk(clk_a), .d(d), .a(a), .b(b));
            always_comb begin
                mix = '0;
                if (sel) mix = a ^ b;
            end
            wire [7:0] mix_wire = a ^ b;
            cb_uart u_comb(.clk(clk_b), .i_data(mix), .o_rx(q));
            cb_uart u_wire(.clk(clk_b), .i_data(mix_wire), .o_rx(p));
            cb_uart u_func(.clk(clk_b), .i_data(mixf(a, b)), .o_rx(r));
        endmodule
    )",
                                                    "cdc_comb_netdecl_func");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    const std::vector<std::string> both = {"cb_flat.a_q", "cb_flat.b_q"};
    const std::vector<std::string> in_uart = {"cb_in_uart.u_src.a", "cb_in_uart.u_src.b"};
    const std::vector<std::string> in_parent = {"cb_in_parent.u_src.a", "cb_in_parent.u_src.b"};
    const Expected expected = {
        {"cb_flat.q_default", both},
        {"cb_flat.q_if", {"cb_flat.a_q"}},
        {"cb_flat.q_case", {"cb_flat.a_q"}},
        {"cb_flat.q_alias", {"cb_flat.a_q"}},
        {"cb_flat.q_wire", both},
        {"cb_flat.q_func", both},
        {"cb_flat.q_func_assign", both},
        {"cb_in_uart.u_comb.rbr", in_uart},
        {"cb_in_uart.u_wire.rbr", in_uart},
        {"cb_in_parent.u_comb.rbr", in_parent},
        {"cb_in_parent.u_wire.rbr", in_parent},
        {"cb_in_parent.u_func.rbr", in_parent},
    };
    checkCrossings(pipeline, expected);
    for (const auto& [dest, sources] : expected) {
        // A call in the capturing flop's own block is its fanin, not logic
        // on an edge, as any operator there.
        if (dest == "cb_flat.q_func")
            continue;
        for (const auto& source : sources) {
            INFO(source << " -> " << dest);
            const auto* edge = findEdge(pipeline, source, dest);
            REQUIRE(edge);
            CHECK(edge->has_comb_logic);
        }
    }
    for (const auto& crossing : pipeline.crossings)
        CHECK(crossing.category == ViolationCategory::Violation);
}

TEST_CASE("CDC Connectivity: same-named nets of two generate blocks are two nets",
          "[cdc][connectivity][hierarchy][scope]") {
    // The hierarchy walk keyed nets by name: g1's flop reading g1.t, which
    // a clk_b flop drives, crossed from the clk_a flop driving g0.t (a false
    // Ac_cdc01 VIOLATION).
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module gs_scope(input logic clk_a, clk_b, da, db, output logic q, p);
            logic a_q, b_q;
            always_ff @(posedge clk_a) a_q <= da;
            always_ff @(posedge clk_b) b_q <= db;
            if (1) begin : g0
                logic t, r;
                assign t = a_q;
                always_ff @(posedge clk_b) r <= t;
            end
            if (1) begin : g1
                logic t, r;
                assign t = b_q;
                always_ff @(posedge clk_b) r <= t;
            end
            for (genvar i = 0; i < 2; i++) begin : g_bit
                logic t, r;
                if (i == 0) begin : g_src
                    assign t = a_q;
                end else begin : g_src
                    assign t = b_q;
                end
                always_ff @(posedge clk_b) r <= t;
            end
            assign q = g1.r ^ g_bit[1].r;
            assign p = g0.r ^ g_bit[0].r;
        endmodule
    )",
                                                    "cdc_generate_scope");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    checkCrossings(pipeline, {
                                 {"gs_scope.g0.r", {"gs_scope.a_q"}},
                                 {"gs_scope.g1.r", {}},
                                 {"gs_scope.g_bit[0].r", {"gs_scope.a_q"}},
                                 {"gs_scope.g_bit[1].r", {}},
                             });
    REQUIRE(pipeline.crossings.size() == 2);
}

TEST_CASE("CDC Connectivity: generate loop entries are named by their label and index",
          "[cdc][connectivity][hierarchy][scope]") {
    // A loop entry's path segment was slang's external name for it,
    // genblk<slot>, which every loop shares: g_a[0].r and g_b[0].r were one
    // flop, so oa read a clk_b flop (a false Ac_cdc01 VIOLATION); g_dst[0].r
    // read its own path, so its crossing from g_src[0].r was missed; and
    // hierarchical reads of g_s[2].r and g_s[3].r (entries in slots 0 and 1)
    // found nothing.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module gl_names(input logic clk_a, clk_b, da, db, output logic oa, ob,
                        output logic [1:0] q);
            logic [0:0] wa, wb, w;
            for (genvar i = 0; i < 1; i++) begin : g_a
                logic r;
                always_ff @(posedge clk_a) r <= da;
                assign wa[i] = r;
            end
            for (genvar i = 0; i < 1; i++) begin : g_b
                logic r;
                always_ff @(posedge clk_b) r <= db;
                assign wb[i] = r;
            end
            always_ff @(posedge clk_a) oa <= wa[0];
            always_ff @(posedge clk_b) ob <= wb[0];

            for (genvar i = 0; i < 1; i++) begin : g_src
                logic r;
                always_ff @(posedge clk_a) r <= da;
                assign w[i] = r;
            end
            for (genvar i = 0; i < 1; i++) begin : g_dst
                logic r;
                always_ff @(posedge clk_b) r <= w[i];
            end

            for (genvar i = 2; i < 4; i++) begin : g_s
                logic r;
                always_ff @(posedge clk_a) r <= da;
            end
            for (genvar j = 0; j < 1; j++) begin
                logic u;
                always_ff @(posedge clk_b) u <= g_s[3].r;
                for (genvar k = 1; k < 2; k++) begin : g_in
                    logic v;
                    always_ff @(posedge clk_b) v <= g_s[2].r;
                end
            end
            // A module-scope port written in a loop entry: one flop per
            // entry, under that entry's path.
            for (genvar i = 0; i < 2; i++) begin : g_ch
                always_ff @(posedge clk_b) q[i] <= g_s[i + 2].r;
            end
        endmodule
    )",
                                                    "cdc_generate_loop_names");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    checkCrossings(pipeline, {
                                 {"gl_names.oa", {}},
                                 {"gl_names.ob", {}},
                                 {"gl_names.g_dst[0].r", {"gl_names.g_src[0].r"}},
                                 {"gl_names.genblk6[0].u", {"gl_names.g_s[3].r"}},
                                 {"gl_names.genblk6[0].g_in[1].v", {"gl_names.g_s[2].r"}},
                                 {"gl_names.g_ch[0].q", {"gl_names.g_s[2].r"}},
                                 {"gl_names.g_ch[1].q", {"gl_names.g_s[3].r"}},
                             });
    REQUIRE(pipeline.crossings.size() == 5);

    // A flop declared in its own scope is named as slang's hierarchical path
    // names it.
    size_t q_flops = 0;
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        INFO(ff->hier_path);
        if (ff->hier_path.starts_with("gl_names.g_ch[")) {
            ++q_flops;
            continue;
        }
        CHECK(ff->hier_path == ff->declared_path);
    }
    CHECK(q_flops == 2);
}

TEST_CASE("CDC Connectivity: a variable written in generate blocks is read outside them by bits",
          "[cdc][connectivity][hierarchy][scope]") {
    // A flop is named by the scope that writes it (g_lo[0].v), and a read of
    // v elsewhere looked only for gw_bits.v: every crossing below was missed.
    // Each reader is fed by the flops writing the bits it reads.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module gw_bits(input logic clk_a, clk_b, clk_c, da, db, e,
                       output logic oa, ob, oc, ow, og, op);
            logic [1:0] v;
            logic p;
            for (genvar i = 0; i < 1; i++) begin : g_lo
                always_ff @(posedge clk_a) v[0] <= da;
            end
            for (genvar i = 0; i < 1; i++) begin : g_hi
                always_ff @(posedge clk_c) v[1] <= db;
            end
            if (1) begin : g_if
                always_ff @(posedge clk_a) p <= e;
            end
            always_ff @(posedge clk_b) oa <= v[0];
            always_ff @(posedge clk_b) ob <= v[1];
            always_ff @(posedge clk_b) oc <= v;
            always_ff @(posedge clk_c) ow <= v[1];
            always_ff @(posedge clk_b) op <= p;
            if (1) begin : g_rd
                always_ff @(posedge clk_b) og <= v[1];
            end
        endmodule
    )",
                                                    "cdc_generate_written_var");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    checkCrossings(pipeline, {
                                 {"gw_bits.oa", {"gw_bits.g_lo[0].v"}},
                                 {"gw_bits.ob", {"gw_bits.g_hi[0].v"}},
                                 {"gw_bits.oc", {"gw_bits.g_hi[0].v", "gw_bits.g_lo[0].v"}},
                                 {"gw_bits.ow", {}},
                                 {"gw_bits.op", {"gw_bits.g_if.p"}},
                                 {"gw_bits.g_rd.og", {"gw_bits.g_hi[0].v"}},
                             });
    REQUIRE(pipeline.crossings.size() == 6);
}

TEST_CASE("CDC Connectivity: a generate scope reading a variable it also writes takes each bit from its writer",
          "[cdc][connectivity][hierarchy][scope]") {
    // g_rw writes q[2], so its flop is g_rw.q, and a read of q in g_rw, in
    // a scope inside it or through a module assign found that flop by name:
    // z <= q[0] crossed from nothing (exit 0). Only the bits a scope writes
    // come from its own flop.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module gw_self(input logic clk_a, clk_b, input logic [2:0] d,
                       output logic z, zs, zw, zn, za, output logic [1:0] r);
            logic [2:0] q;
            logic w;
            assign w = q[0];
            for (genvar i = 0; i < 2; i++) begin : g_w
                always_ff @(posedge clk_a) q[i] <= d[i];
            end
            if (1) begin : g_rw
                always_ff @(posedge clk_b) begin
                    q[2] <= d[2];
                    z <= q[0];
                    zs <= q[2];
                    zw <= ^q;
                    za <= w;
                end
                if (1) begin : g_in
                    always_ff @(posedge clk_b) zn <= q[1];
                end
            end
            for (genvar i = 0; i < 2; i++) begin : g_l
                if (i == 0) begin : g_a
                    always_ff @(posedge clk_a) r[0] <= d[0];
                end else begin : g_b
                    always_ff @(posedge clk_b) r[1] <= r[0];
                end
            end
        endmodule
    )",
                                                    "cdc_generate_self_written_var");
    REQUIRE(compiled);

    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    checkCrossings(pipeline, {
                                 {"gw_self.g_rw.z", {"gw_self.g_w[0].q"}},
                                 {"gw_self.g_rw.zs", {}},
                                 {"gw_self.g_rw.zw", {"gw_self.g_w[0].q", "gw_self.g_w[1].q"}},
                                 {"gw_self.g_rw.g_in.zn", {"gw_self.g_w[1].q"}},
                                 {"gw_self.g_rw.za", {"gw_self.g_w[0].q"}},
                                 {"gw_self.g_l[1].g_b.r", {"gw_self.g_l[0].g_a.r"}},
                             });
    REQUIRE(pipeline.crossings.size() == 6);
}

TEST_CASE("CDC Connectivity: the hierarchy walk resolves wide and deep cones shared by many readers",
          "[cdc][connectivity][hierarchy]") {
    // Each reader was walked on its own within 4096 steps: a source flop
    // behind more nets than that was missed (no crossing), and readers of a
    // shared cone walked it again each (a 5000-instance design took 23 s
    // against 5.6 s before the walk). Resolutions are now kept for the run,
    // on a stack of the walk's own.
    constexpr int kWide = 5000;
    constexpr int kDeep = 5000;
    constexpr int kReaders = 16;
    std::string sv = "module wc_cap(input logic clk, d, output logic q);\n"
                     "    always_ff @(posedge clk) q <= d;\n"
                     "endmodule\n"
                     "module wc_top(input logic clk_a, clk_b, da, db, input logic [4999:0] pin,\n"
                     "              output logic [15:0] q, output logic p);\n"
                     "    logic a_q, b_q, mix;\n"
                     "    always_ff @(posedge clk_a) begin a_q <= da; b_q <= db; end\n";
    // Wide: the XOR of 5000 nets from primary inputs, then of a_q.
    for (int i = 0; i < kWide; ++i)
        sv += "    logic w" + std::to_string(i) + ";\n    assign w" + std::to_string(i) + " = pin[" +
              std::to_string(i) + "];\n";
    sv += "    assign mix = ^{";
    for (int i = 0; i < kWide; ++i)
        sv += "w" + std::to_string(i) + ", ";
    sv += "a_q};\n";
    for (int k = 0; k < kReaders; ++k)
        sv += "    wc_cap u_cap" + std::to_string(k) + "(.clk(clk_b), .d(mix), .q(q[" + std::to_string(k) + "]));\n";
    // Deep: a chain of 5000 assigns from b_q.
    sv += "    logic c0;\n    assign c0 = b_q;\n";
    for (int i = 1; i < kDeep; ++i)
        sv += "    logic c" + std::to_string(i) + ";\n    assign c" + std::to_string(i) + " = c" +
              std::to_string(i - 1) + " ^ pin[" + std::to_string(i) + "];\n";
    sv += "    wc_cap u_deep(.clk(clk_b), .d(c" + std::to_string(kDeep - 1) + "), .q(p));\n";
    sv += "endmodule\n";

    auto compiled = testutils::cdc::compileInlineSV(sv, "cdc_wide_cone");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    for (int k = 0; k < kReaders; ++k) {
        const auto dest = "wc_top.u_cap" + std::to_string(k) + ".q";
        INFO(dest);
        CHECK(crossingSources(pipeline, dest) == std::vector<std::string>{"wc_top.a_q"});
    }
    CHECK(crossingSources(pipeline, "wc_top.u_deep.q") == std::vector<std::string>{"wc_top.b_q"});
    CHECK(pipeline.crossings.size() == kReaders + 1);
}

namespace {
// Upper and lower nibbles originate in A and B respectively. Reading a
// selected nibble must not pull in the other clock through an alias.
void checkPackedCaptures(const std::string& writes) {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        typedef struct packed { logic [3:0] hi, lo; } pair_t;
        module bridge(input pair_t i, output wire [7:0] o);
            assign o = i;
        endmodule
        module probe(input logic clk_a, clk_b, clk_c, input logic [7:0] d);
            pair_t s;
    )" + writes + R"(
            wire [7:0] w, p;
            assign w = s;
            bridge u(s, p);
            logic [7:0] full, copied, passed;
            logic [3:0] upper, lower, upper_wire, lower_port, same, other;
            always_ff @(posedge clk_c) begin
                full <= s;
                copied <= w;
                passed <= p;
                upper <= s.hi;
                lower <= s[3:0];
                upper_wire <= w[7:4];
                lower_port <= p[3:0];
            end
            always_ff @(posedge clk_a) same <= s.hi;
            always_ff @(posedge clk_b) other <= s.hi;
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    std::vector<std::string> actual;
    for (const auto& crossing : pipeline.crossings)
        actual.push_back(crossing.dest_signal + ":" + crossing.source_domain->canonical_name);
    std::sort(actual.begin(), actual.end());
    CHECK(actual == std::vector<std::string>{"probe.copied:clk_a", "probe.copied:clk_b", "probe.full:clk_a",
                                             "probe.full:clk_b", "probe.lower:clk_b", "probe.lower_port:clk_b",
                                             "probe.other:clk_a", "probe.passed:clk_a", "probe.passed:clk_b",
                                             "probe.upper:clk_a", "probe.upper_wire:clk_a"});
}
} // namespace

TEST_CASE("CDC Connectivity: whole reads of clocked struct fields reach each field's flop",
          "[cdc][connectivity][packed-capture]") {
    checkPackedCaptures(R"(
        always_ff @(posedge clk_a) s.hi <= d[7:4];
        always_ff @(posedge clk_b) s.lo <= d[3:0];
    )");
}

TEST_CASE("CDC Connectivity: a field written in pieces still supplies the whole struct once",
          "[cdc][connectivity][packed-capture]") {
    checkPackedCaptures(R"(
        always_ff @(posedge clk_a) begin
            s.hi[3:2] <= d[7:6];
            s.hi[1:0] <= d[5:4];
        end
        always_ff @(posedge clk_b) s.lo <= d[3:0];
    )");
}

TEST_CASE("CDC Connectivity: combinational field writes use the offset within the field",
          "[cdc][connectivity][packed-capture]") {
    checkPackedCaptures(R"(
        logic [3:0] a, b;
        always_ff @(posedge clk_a) a <= d[7:4];
        always_ff @(posedge clk_b) b <= d[3:0];
        always_comb begin
            s.hi = a;
            s.lo = b;
        end
    )");
}

TEST_CASE("CDC Connectivity: different clocks writing disjoint slices are order independent",
          "[cdc][connectivity][packed-capture]") {
    const std::string upper = "always_ff @(posedge clk_a) s[7:4] <= d[7:4];\n";
    const std::string lower = "always_ff @(posedge clk_b) s[3:0] <= d[3:0];\n";
    SECTION("upper first") {
        checkPackedCaptures(upper + lower);
    }
    SECTION("lower first") {
        checkPackedCaptures(lower + upper);
    }
}

TEST_CASE("CDC Connectivity: indexed and mixed packed writes preserve field clock domains",
          "[cdc][connectivity][packed-capture]") {
    SECTION("indexed part selects") {
        checkPackedCaptures(R"(
            always_ff @(posedge clk_a) s[4 +: 4] <= d[7:4];
            always_ff @(posedge clk_b) s[3 -: 4] <= d[3:0];
        )");
    }
    SECTION("field and part select") {
        checkPackedCaptures(R"(
            always_ff @(posedge clk_a) s.hi <= d[7:4];
            always_ff @(posedge clk_b) s[3:0] <= d[3:0];
        )");
    }
}

TEST_CASE("CDC Connectivity: a partial packed write does not drive untouched bits",
          "[cdc][connectivity][packed-capture]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module sparse(input logic clk_a, clk_b, clk_c, input logic [7:0] d);
            struct packed { logic [3:0] hi, lo; } s;
            logic [7:0] whole;
            logic [3:0] lower;
            logic high, low;
            always_ff @(posedge clk_a) s[7:4] <= d[7:4];
            always_ff @(posedge clk_b) s.lo[1:0] <= d[1:0];
            always_ff @(posedge clk_c) begin
                whole <= s;
                lower <= s.lo;
                high <= s.lo[3];
                low <= s.lo[0];
            end
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK(crossingSources(pipeline, "sparse.whole") == std::vector<std::string>{"sparse.s.lo[1:0]", "sparse.s[7:4]"});
    CHECK(crossingSources(pipeline, "sparse.lower") == std::vector<std::string>{"sparse.s.lo[1:0]"});
    CHECK(crossingSources(pipeline, "sparse.high").empty());
    CHECK(crossingSources(pipeline, "sparse.low") == std::vector<std::string>{"sparse.s.lo[1:0]"});
}

TEST_CASE("CDC Connectivity: generated nested selects keep the generating scope's flop name",
          "[cdc][connectivity][packed-capture]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module generated(input logic clk_a, clk_b, d, output logic q);
            logic [1:0][1:0] v;
            for (genvar i = 0; i < 2; i++) begin : g
                always_ff @(posedge clk_a) v[i][0] <= d;
            end
            always_ff @(posedge clk_b) q <= v[1][0];
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK(crossingSources(pipeline, "generated.q") == std::vector<std::string>{"generated.g[1].v"});
}

TEST_CASE("CDC Connectivity: runtime bit and fixed-width part selects depend on their index",
          "[cdc][connectivity][dynamic-capture]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module dyn_read(input logic clk_a, clk_b, clk_i, clk_c, input logic [7:0] d);
            logic [7:0] v;
            logic [2:0] idx;
            localparam logic [7:0] LUT = 8'h35;
            logic bit_q, field_q, constant_q, lookup_q;
            logic [1:0] up_q, down_q;
            struct packed { logic [3:0] hi, lo; } s;
            always_ff @(posedge clk_a) v[7:4] <= d[7:4];
            always_ff @(posedge clk_b) v[3:0] <= d[3:0];
            always_ff @(posedge clk_i) idx <= d[2:0];
            assign s = v;
            always_ff @(posedge clk_c) begin
                bit_q <= v[idx];
                up_q <= v[idx +: 2];
                down_q <= v[idx -: 2];
                field_q <= s.hi[idx[1:0]];
                constant_q <= v[0];
                lookup_q <= LUT[idx];
            end
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    for (auto dest : {"dyn_read.bit_q", "dyn_read.up_q", "dyn_read.down_q"}) {
        INFO(dest);
        CHECK(crossingSources(pipeline, dest) ==
              std::vector<std::string>{"dyn_read.idx", "dyn_read.v[3:0]", "dyn_read.v[7:4]"});
    }
    CHECK(crossingSources(pipeline, "dyn_read.field_q") == std::vector<std::string>{"dyn_read.idx", "dyn_read.v[7:4]"});
    CHECK(crossingSources(pipeline, "dyn_read.constant_q") == std::vector<std::string>{"dyn_read.v[3:0]"});
    CHECK(crossingSources(pipeline, "dyn_read.lookup_q") == std::vector<std::string>{"dyn_read.idx"});
}

TEST_CASE("CDC Connectivity: runtime write selectors feed the addressed FF and combinational mux",
          "[cdc][connectivity][dynamic-capture]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module dyn_write(input logic clk_a, clk_b, clk_i, clk_c, input logic [7:0] d);
            logic [7:0] v, w, copied;
            struct packed {logic [3:0] hi, lo;} s;
            logic [2:0] idx;
            logic a, q;
            always_ff @(posedge clk_i) idx <= d[2:0];
            always_ff @(posedge clk_a) a <= d[7];
            always_ff @(posedge clk_b) v[idx] <= a;
            always_ff @(posedge clk_a) s.hi[idx[1:0]] <= d[4];
            always_ff @(posedge clk_b) s.lo[idx[1:0] +: 2] <= d[1:0];
            always_ff @(posedge clk_c) copied <= s;
            always_comb begin
                w = '0;
                w[idx +: 2] = {a, a};
            end
            always_ff @(posedge clk_c) q <= w[3];
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    const std::vector<std::string> expected{"dyn_write.a", "dyn_write.idx"};
    CHECK(crossingSources(pipeline, "dyn_write.v") == expected);
    CHECK(crossingSources(pipeline, "dyn_write.q") == expected);
    CHECK(crossingSources(pipeline, "dyn_write.s.hi") == std::vector<std::string>{"dyn_write.idx"});
    CHECK(crossingSources(pipeline, "dyn_write.s.lo") == std::vector<std::string>{"dyn_write.idx"});
    CHECK(crossingSources(pipeline, "dyn_write.copied") ==
          std::vector<std::string>{"dyn_write.s.hi", "dyn_write.s.lo"});
}

TEST_CASE("CDC Connectivity: indexed struct array reads keep the selected member and both lanes",
          "[cdc][connectivity][dynamic-capture]") {
    for (auto decl : {"pair_t [1:0] rows;", "pair_t rows [0:1];"}) {
        INFO(decl);
        auto compiled = testutils::cdc::compileInlineSV(R"(
        typedef struct packed {logic [3:0] hi, lo;} pair_t;
        module dyn_rows(input logic clk_a, clk_b, clk_i, clk_c, clk_x, input logic [7:0] d);
            )" + std::string(decl) + R"(
            logic idx;
            logic [3:0] high, fixed_q;
            logic [1:0] data;
            always_ff @(posedge clk_i) idx <= d[0];
            always_ff @(posedge clk_a) rows[0].hi <= d[3:0];
            always_ff @(posedge clk_b) rows[1].hi <= d[7:4];
            always_ff @(posedge clk_x) rows[0].lo <= d[7:4];
            always_ff @(posedge clk_c) begin
                high <= rows[idx].hi;
                fixed_q <= rows[0].hi;
                data <= rows[idx].hi[idx +: 2];
            end
        endmodule
    )");
        REQUIRE(compiled);
        CDCPipeline pipeline;
        pipeline.run(*compiled.compilation);
        const std::vector<std::string> expected{"dyn_rows.idx", "dyn_rows.rows[0].hi", "dyn_rows.rows[1].hi"};
        CHECK(crossingSources(pipeline, "dyn_rows.high") == expected);
        CHECK(crossingSources(pipeline, "dyn_rows.data") == expected);
        CHECK(crossingSources(pipeline, "dyn_rows.fixed_q") == std::vector<std::string>{"dyn_rows.rows[0].hi"});
    }
}

TEST_CASE("CDC Connectivity: fixed rows with dynamic writes retain separate source clocks",
          "[cdc][connectivity][dynamic-capture]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module dyn_bank(input logic clk_a, clk_b, clk_i, clk_c, input logic [7:0] d);
            logic [1:0][7:0] rows;
            logic [2:0] idx;
            logic [15:0] whole;
            logic [7:0] top_row;
            always_ff @(posedge clk_i) idx <= d[2:0];
            always_ff @(posedge clk_a) rows[0][idx] <= d[0];
            always_ff @(posedge clk_b) rows[1][idx -: 2] <= d[3:2];
            always_ff @(posedge clk_c) begin
                whole <= rows;
                top_row <= rows[1];
            end
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK(crossingSources(pipeline, "dyn_bank.whole") ==
          std::vector<std::string>{"dyn_bank.rows[0]", "dyn_bank.rows[1]"});
    CHECK(crossingSources(pipeline, "dyn_bank.top_row") == std::vector<std::string>{"dyn_bank.rows[1]"});
    CHECK(crossingSources(pipeline, "dyn_bank.rows[0]") == std::vector<std::string>{"dyn_bank.idx"});
    CHECK(crossingSources(pipeline, "dyn_bank.rows[1]") == std::vector<std::string>{"dyn_bank.idx"});
}

TEST_CASE("CDC Connectivity: an index on a port is a mux input even with one data flop",
          "[cdc][connectivity][dynamic-capture]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module sink(input logic clk, d, output logic q);
            always_ff @(posedge clk) q <= d;
        endmodule
        module dyn_port(input logic clk_a, clk_i, clk_c, input logic [7:0] d, output logic q);
            logic [7:0] data;
            logic [2:0] idx;
            always_ff @(posedge clk_a) data <= d;
            always_ff @(posedge clk_i) idx <= d[2:0];
            sink u(clk_c, data[idx], q);
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK(crossingSources(pipeline, "dyn_port.u.q") == std::vector<std::string>{"dyn_port.data", "dyn_port.idx"});
}

TEST_CASE("CDC Connectivity: a read of a dual-port memory sees both dynamic writers",
          "[cdc][connectivity][dynamic-capture]") {
    const std::string a = "always @(posedge clk_a) mem[wa] <= a;\n";
    const std::string b = "always @(posedge clk_b) mem[wb] <= b;\n";
    for (const auto& writes : {a + b, b + a}) {
        INFO(writes);
        auto compiled = testutils::cdc::compileInlineSV(R"(
            module dual(input logic clk_a, clk_b, clk_c, input logic [1:0] wa, wb, ra,
                        input logic a, b, output logic q, qa, lone_q);
                logic mem[0:3], lone[0:3];
        )" + writes + R"(
                always @(posedge clk_a) lone[wa] <= a;
                always_ff @(posedge clk_c) q <= mem[ra];
                always_ff @(posedge clk_a) qa <= mem[ra];
                always_ff @(posedge clk_c) lone_q <= lone[ra];
            endmodule
        )");
        REQUIRE(compiled);
        CDCPipeline pipeline;
        pipeline.run(*compiled.compilation);
        CHECK(crossingSources(pipeline, "dual.q") == std::vector<std::string>{"dual.mem[wa]", "dual.mem[wb]"});
        CHECK(crossingSources(pipeline, "dual.qa") == std::vector<std::string>{"dual.mem[wb]"});
        CHECK(crossingSources(pipeline, "dual.lone_q") == std::vector<std::string>{"dual.lone"});
    }
}

TEST_CASE("CDC Connectivity: byte-masked ports count a shared data and address source once",
          "[cdc][connectivity][dynamic-capture]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module masked(input logic clk_a, clk_b, clk_i, clk_c, input logic [7:0] d, output logic [7:0] q);
            logic [7:0] mem[0:3], payload;
            always_ff @(posedge clk_i) payload <= d;
            wire [1:0] wa = payload[1:0];
            wire [1:0] wb = d[1:0];
            always @(posedge clk_a)
                for (int i = 0; i < 2; ++i) mem[wa][4*i +: 4] <= payload[4*i +: 4];
            always @(posedge clk_b)
                for (int i = 0; i < 2; ++i) mem[wb][4*i +: 4] <= d[4*i +: 4];
            always_ff @(posedge clk_c) q <= mem[d[3:2]];
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK(crossingSources(pipeline, "masked.q") == std::vector<std::string>{"masked.mem[wa]", "masked.mem[wb]"});
    CHECK(crossingSources(pipeline, "masked.mem[wa]") == std::vector<std::string>{"masked.payload"});
    CHECK(pipeline.crossings.size() == 3);
}

TEST_CASE("CDC Connectivity: a fixed byte lane shared by dynamic memory ports retains both clocks",
          "[cdc][connectivity][dynamic-capture]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module lanes(input logic clk_a, clk_b, clk_c, input logic [1:0] wa, wb, ra,
                     input logic [3:0] a, b, output logic [3:0] q);
            logic [7:0] mem[0:3];
            always @(posedge clk_a) mem[wa][3:0] <= a;
            always @(posedge clk_b) mem[wb][3:0] <= b;
            always_ff @(posedge clk_c) q <= mem[ra][3:0];
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK(crossingSources(pipeline, "lanes.q") == std::vector<std::string>{"lanes.mem[wa][3:0]", "lanes.mem[wb][3:0]"});
}

TEST_CASE("CDC Connectivity: fixed memory rows retain their clocks in either write order",
          "[cdc][connectivity][row-clocks]") {
    const std::string a = "always_ff @(posedge clk_a) mem[0] <= d[3:0];\n";
    const std::string b = "always_ff @(posedge clk_b) mem[1] <= d[7:4];\n";
    for (const auto& writes : {a + b, b + a}) {
        INFO(writes);
        auto compiled = testutils::cdc::compileInlineSV(R"(
            module rows(input logic clk_a, clk_b, sel, input logic [7:0] d,
                        output logic [3:0] fixed_q, indexed_q, local_q);
                logic [3:0] mem[0:1];
        )" + writes + R"(
                always_ff @(posedge clk_b) begin
                    fixed_q <= mem[0];
                    indexed_q <= mem[sel];
                    local_q <= mem[1];
                end
            endmodule
        )");
        REQUIRE(compiled);
        CDCPipeline pipeline;
        pipeline.run(*compiled.compilation);
        CHECK(crossingSources(pipeline, "rows.fixed_q") == std::vector<std::string>{"rows.mem[0]"});
        CHECK(crossingSources(pipeline, "rows.indexed_q") == std::vector<std::string>{"rows.mem[0]"});
        CHECK(crossingSources(pipeline, "rows.local_q").empty());
    }
}

TEST_CASE("CDC Connectivity: a copied array row retains only the selected field's clocks",
          "[cdc][connectivity][row-clocks]") {
    for (auto decl : {"pair_t [1:0] mem;", "pair_t mem[0:1];"}) {
        INFO(decl);
        auto compiled = testutils::cdc::compileInlineSV(R"(
            typedef struct packed { logic [3:0] hi, lo; } pair_t;
            module copied(input logic clk_a, clk_b, clk_c, sel, input logic [7:0] d,
                          output logic [3:0] fixed_q, indexed_q);
        )" + std::string(decl) + R"(
                always_ff @(posedge clk_a) mem[0].hi <= d[3:0];
                always_ff @(posedge clk_b) mem[1].hi <= d[7:4];
                always_ff @(posedge clk_b) mem[0].lo <= d[7:4];
                always_ff @(posedge clk_a) mem[1].lo <= d[3:0];
                wire pair_t fixed_row = mem[0];
                wire pair_t indexed_row = mem[sel];
                always_ff @(posedge clk_c) begin
                    fixed_q <= fixed_row.hi;
                    indexed_q <= indexed_row.hi;
                end
            endmodule
        )");
        REQUIRE(compiled);
        CDCPipeline pipeline;
        pipeline.run(*compiled.compilation);
        CHECK(crossingSources(pipeline, "copied.fixed_q") == std::vector<std::string>{"copied.mem[0].hi"});
        CHECK(crossingSources(pipeline, "copied.indexed_q") ==
              std::vector<std::string>{"copied.mem[0].hi", "copied.mem[1].hi"});
    }
}

TEST_CASE("CDC Connectivity: the same slice of different rows has distinct drivers",
          "[cdc][connectivity][row-clocks]") {
    for (auto decl : {"logic [1:0][7:0] mem;", "logic [7:0] mem[0:1];"}) {
        INFO(decl);
        auto compiled = testutils::cdc::compileInlineSV(R"(
            module lanes(input logic clk_a, clk_b, clk_c, sel, input logic [7:0] d,
                         output logic [3:0] high, low, other, indexed_q);
        )" + std::string(decl) + R"(
                always_ff @(posedge clk_a) begin
                    mem[0][7:4] <= d[7:4];
                    mem[1][3:0] <= d[3:0];
                end
                always_ff @(posedge clk_b) begin
                    mem[1][7:4] <= d[3:0];
                    mem[0][3:0] <= d[7:4];
                end
                always_ff @(posedge clk_c) begin
                    high <= mem[0][7:4];
                    low <= mem[0][3:0];
                    other <= mem[1][7:4];
                    indexed_q <= mem[sel][7:4];
                end
            endmodule
        )");
        REQUIRE(compiled);
        CDCPipeline pipeline;
        pipeline.run(*compiled.compilation);
        CHECK(crossingSources(pipeline, "lanes.high") == std::vector<std::string>{"lanes.mem[0][7:4]"});
        CHECK(crossingSources(pipeline, "lanes.low") == std::vector<std::string>{"lanes.mem[0][3:0]"});
        CHECK(crossingSources(pipeline, "lanes.other") == std::vector<std::string>{"lanes.mem[1][7:4]"});
        CHECK(crossingSources(pipeline, "lanes.indexed_q") ==
              std::vector<std::string>{"lanes.mem[0][7:4]", "lanes.mem[1][7:4]"});
    }
}

TEST_CASE("CDC Connectivity: split writes to a field in a fixed array row keep both slices",
          "[cdc][connectivity][row-clocks]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        typedef struct packed {logic [3:0] hi, lo;} pair_t;
        module fields(input logic clk_a, clk_b, input logic [3:0] d, output logic [3:0] q);
            pair_t mem[0:1];
            always_ff @(posedge clk_a) mem[0].hi[3:2] <= d[3:2];
            always_ff @(posedge clk_b) mem[0].hi[1:0] <= d[1:0];
            always_ff @(posedge clk_b) q <= mem[0].hi;
        endmodule
    )");
    REQUIRE(compiled);
    CDCPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK(crossingSources(pipeline, "fields.q") == std::vector<std::string>{"fields.mem[0].hi[3:2]"});
}
