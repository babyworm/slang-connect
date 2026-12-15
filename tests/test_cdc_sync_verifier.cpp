#include <catch2/catch_test_macros.hpp>
#include "TestHelpersCdc.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/crossing_detector.h"
#include "sv-cdccheck/sync_verifier.h"
#include <algorithm>

using namespace sv_cdccheck;

TEST_CASE("CDC SyncVerifier: registered data used as an undeclared clock is Ac_cdc10", "[cdc][cdc10]") {
    ClockDatabase db;
    auto source = std::make_unique<ClockSource>();
    source->name = "src_clk";
    source->origin_signal = "src_clk";
    auto* sourceClock = db.addSource(std::move(source));
    auto* sourceDomain = db.findOrCreateDomain(sourceClock, Edge::Posedge);

    auto dataClock = std::make_unique<ClockSource>();
    dataClock->name = "data_pulse";
    dataClock->origin_signal = "top.data_pulse";
    auto* dataClockPtr = db.addSource(std::move(dataClock));
    auto* dataDomain = db.findOrCreateDomain(dataClockPtr, Edge::Posedge);

    std::vector<std::unique_ptr<FFNode>> nodes;
    auto driver = std::make_unique<FFNode>();
    driver->hier_path = "top.data_pulse";
    driver->domain = sourceDomain;
    nodes.push_back(std::move(driver));
    auto sink = std::make_unique<FFNode>();
    sink->hier_path = "top.sampled_q";
    sink->domain = dataDomain;
    nodes.push_back(std::move(sink));

    std::vector<CrossingReport> crossings;
    std::vector<FFEdge> edges;
    SyncVerifier verifier(crossings, nodes, edges, &db);
    verifier.analyze();

    bool found = false;
    for (const auto& crossing : crossings) {
        if (crossing.rule == "Ac_cdc10") {
            found = true;
            CHECK(crossing.source_signal == "top.data_pulse");
            CHECK(crossing.dest_signal == "top.sampled_q");
            CHECK(crossing.category == ViolationCategory::Caution);
        }
    }
    CHECK(found);

    dataClockPtr->type = ClockSource::Type::Generated;
    crossings.clear();
    SyncVerifier declaredVerifier(crossings, nodes, edges, &db);
    declaredVerifier.analyze();
    for (const auto& crossing : crossings)
        CHECK(crossing.rule != "Ac_cdc10");
}

struct FullPipeline {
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

        SyncVerifier verifier(crossings, classifier->getFFNodes(), edges, &db);
        verifier.analyze();
    }
};

TEST_CASE("CDC Ac_cdc06: exact registered reset source in another domain is reported", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module exact_reset_source(input logic clk_a, clk_b, rst_n, d_i, output logic q_o);
            logic rst_sync_n;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) rst_sync_n <= 1'b0;
                else rst_sync_n <= 1'b1;
            always_ff @(posedge clk_b or negedge rst_sync_n)
                if (!rst_sync_n) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "exact_reset_source");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc06" && crossing.source_signal == "exact_reset_source.rst_sync_n" &&
                 crossing.dest_signal == "exact_reset_source.q_o";
    CHECK(found);
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "exact_reset_source.q_o") {
            REQUIRE(ff->reset);
            REQUIRE(ff->reset->driver_inverted);
            CHECK_FALSE(*ff->reset->driver_inverted);
        }
    }
}

TEST_CASE("CDC Ac_cdc06: contradictory direct and inverted reset aliases stay unresolved",
          "[cdc][cdc06][reset][ambiguous]") {
    ClockDatabase db;
    auto sourceClock = std::make_unique<ClockSource>();
    sourceClock->name = "clk_a";
    auto* sourceDomain = db.findOrCreateDomain(db.addSource(std::move(sourceClock)), Edge::Posedge);
    auto destClock = std::make_unique<ClockSource>();
    destClock->name = "clk_b";
    auto* destDomain = db.findOrCreateDomain(db.addSource(std::move(destClock)), Edge::Posedge);
    db.directed_aliases["top.reset_q"] = {"top.reset_hi"};
    db.reset_inversions["top.reset_q"] = {"top.reset_hi"};

    ResetSignal reset;
    reset.hier_path = "top.reset_hi";
    reset.is_async = true;
    auto driver = std::make_unique<FFNode>();
    driver->hier_path = "top.reset_q";
    driver->domain = sourceDomain;
    auto sink = std::make_unique<FFNode>();
    sink->hier_path = "top.q_o";
    sink->domain = destDomain;
    sink->reset = &reset;
    std::vector<std::unique_ptr<FFNode>> nodes;
    nodes.push_back(std::move(driver));
    nodes.push_back(std::move(sink));
    std::vector<CrossingReport> crossings;
    std::vector<FFEdge> edges;
    SyncVerifier verifier(crossings, nodes, edges, &db);
    verifier.analyze();

    CHECK(reset.driver_ff_path.empty());
    for (const auto& crossing : crossings)
        CHECK(crossing.rule != "Ac_cdc06");
}

TEST_CASE("CDC Ac_cdc06: conditional mux ancestry vetoes an otherwise unique FF guess", "[cdc][cdc06][reset][mux]") {
    ClockDatabase db;
    auto sourceClock = std::make_unique<ClockSource>();
    sourceClock->name = "clk_a";
    auto* sourceDomain = db.findOrCreateDomain(db.addSource(std::move(sourceClock)), Edge::Posedge);
    auto destClock = std::make_unique<ClockSource>();
    destClock->name = "clk_b";
    auto* destDomain = db.findOrCreateDomain(db.addSource(std::move(destClock)), Edge::Posedge);
    db.directed_aliases["top.reset_q"] = {"top.reset_n"};
    db.directed_aliases["top.u_mux.clk_o"] = {"top.reset_n"};
    db.reset_mux_inputs["top.u_mux.clk_o"] = ResetMuxInputs{"top.u_mux.clk0_i", "top.u_mux.clk1_i", "top.u_mux.sel_i"};

    ResetSignal reset;
    reset.hier_path = "top.reset_n";
    reset.is_async = true;
    auto driver = std::make_unique<FFNode>();
    driver->hier_path = "top.reset_q";
    driver->domain = sourceDomain;
    auto sink = std::make_unique<FFNode>();
    sink->hier_path = "top.q_o";
    sink->domain = destDomain;
    sink->reset = &reset;
    std::vector<std::unique_ptr<FFNode>> nodes;
    nodes.push_back(std::move(driver));
    nodes.push_back(std::move(sink));
    std::vector<CrossingReport> crossings;
    std::vector<FFEdge> edges;
    SyncVerifier verifier(crossings, nodes, edges, &db);
    verifier.analyze();

    CHECK(reset.driver_ff_path.empty());
    for (const auto& crossing : crossings)
        CHECK(crossing.rule != "Ac_cdc06");

    // A fixed scan choice is still not a unique FF route if a second driver
    // reaches the reset beside the mux output.
    db.reset_mux_inputs["top.u_mux.clk_o"].selected_input = true;
    crossings.clear();
    SyncVerifier fixedButMultiplyDriven(crossings, nodes, edges, &db);
    fixedButMultiplyDriven.analyze();
    CHECK(reset.driver_ff_path.empty());
    for (const auto& crossing : crossings)
        CHECK(crossing.rule != "Ac_cdc06");

    // One alias hop between the mux and convergence must not hide the
    // selected external reset branch from the FF-driver check.
    db.directed_aliases["top.u_mux.clk_o"] = {"top.route_mid"};
    db.directed_aliases["top.route_mid"] = {"top.reset_n"};
    crossings.clear();
    SyncVerifier indirectCompetition(crossings, nodes, edges, &db);
    indirectCompetition.analyze();
    CHECK(reset.driver_ff_path.empty());
    for (const auto& crossing : crossings)
        CHECK(crossing.rule != "Ac_cdc06");
    db.directed_aliases.erase("top.route_mid");
    db.reset_mux_inputs["top.u_mux.clk_o"].selected_input.reset();

    // The mux may also sit behind one indexed reset-struct field port.
    db.directed_aliases.erase("top.u_mux.clk_o");
    db.reset_selected_aliases["top.u_mux.clk_o"] = {"top.u_box.rst_bus[0]"};
    db.reset_indexed_field_aliases["top.u_box.rst_bus"] = {"top.rst_bus"};
    db.reset_selected_aliases["top.rst_bus[0]"] = {"top.reset_n"};
    crossings.clear();
    SyncVerifier projectedVerifier(crossings, nodes, edges, &db);
    projectedVerifier.analyze();
    CHECK(reset.driver_ff_path.empty());
    for (const auto& crossing : crossings)
        CHECK(crossing.rule != "Ac_cdc06");

    db.reset_mux_inputs["top.u_mux.clk_o"].selected_input = false;
    db.directed_aliases["top.u_mux.clk_o"] = {"top.u_mux.clk0_i"};
    crossings.clear();
    SyncVerifier cyclicFixedMux(crossings, nodes, edges, &db);
    cyclicFixedMux.analyze();
    CHECK(reset.driver_ff_path.empty());
    for (const auto& crossing : crossings)
        CHECK(crossing.rule != "Ac_cdc06");
}

TEST_CASE("CDC Ac_cdc06: one-bit inverted reset alias retains its registered driver", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module inverted_reset_top(input logic clk_a, clk_b, rst_n, d_i, output logic q_o);
            logic reset_q, reset_hi;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) reset_q <= 1'b0;
                else reset_q <= 1'b1;
            assign reset_hi = ~reset_q;
            always_ff @(posedge clk_b or posedge reset_hi)
                if (reset_hi) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "inverted_reset_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    REQUIRE(pipeline.db.reset_inversions.contains("inverted_reset_top.reset_q"));
    CHECK(pipeline.db.reset_inversions.at("inverted_reset_top.reset_q") ==
          std::vector<std::string>{"inverted_reset_top.reset_hi"});
    CHECK_FALSE(pipeline.db.directed_aliases.contains("inverted_reset_top.reset_q"));
    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc06" && crossing.source_signal == "inverted_reset_top.reset_q" &&
                 crossing.dest_signal == "inverted_reset_top.q_o";
    CHECK(found);
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "inverted_reset_top.q_o") {
            REQUIRE(ff->reset);
            CHECK(ff->reset->driver_ff_path == "inverted_reset_top.reset_q");
            REQUIRE(ff->reset->driver_inverted);
            CHECK(*ff->reset->driver_inverted);
        }
    }
}

TEST_CASE("CDC Ac_cdc06: two reset inversions preserve even source polarity", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module double_inverted_reset(input logic clk_a, clk_b, rst_n, d_i, output logic q_o);
            logic reset_q, reset_mid, reset_out;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) reset_q <= 1'b0;
                else reset_q <= 1'b1;
            assign reset_mid = ~reset_q;
            assign reset_out = ~reset_mid;
            always_ff @(posedge clk_b or negedge reset_out)
                if (!reset_out) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "double_inverted_reset");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "double_inverted_reset.q_o") {
            REQUIRE(ff->reset);
            CHECK(ff->reset->driver_ff_path == "double_inverted_reset.reset_q");
            REQUIRE(ff->reset->driver_inverted);
            CHECK_FALSE(*ff->reset->driver_inverted);
        }
    }
}

TEST_CASE("CDC Ac_cdc06: inverted reset follows directed module ports", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module reset_inverter(input logic reset_n, output logic reset_hi);
            assign reset_hi = !reset_n;
        endmodule
        module inverted_reset_port_top(input logic clk_a, clk_b, rst_n, d_i, output logic q_o);
            logic reset_q, reset_hi;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) reset_q <= 1'b0;
                else reset_q <= 1'b1;
            reset_inverter u_inv(.reset_n(reset_q), .reset_hi(reset_hi));
            always_ff @(posedge clk_b or posedge reset_hi)
                if (reset_hi) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "inverted_reset_port_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc06" && crossing.source_signal == "inverted_reset_port_top.reset_q" &&
                 crossing.dest_signal == "inverted_reset_port_top.q_o";
    CHECK(found);
}

TEST_CASE("CDC Ac_cdc06: inverted hierarchical reset source keeps exact child path", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module hier_reset_source(input logic clk_i, rst_n, output logic reset_q);
            always_ff @(posedge clk_i or negedge rst_n)
                if (!rst_n) reset_q <= 1'b0;
                else reset_q <= 1'b1;
        endmodule
        module hier_inverted_reset_top(input logic clk_a, clk_b, rst_n, d_i, output logic q_o);
            logic reset_hi;
            hier_reset_source u_source(.clk_i(clk_a), .rst_n(rst_n), .reset_q());
            hier_reset_source u_other(.clk_i(clk_a), .rst_n(rst_n), .reset_q());
            assign reset_hi = ~u_source.reset_q;
            always_ff @(posedge clk_b or posedge reset_hi)
                if (reset_hi) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "hier_inverted_reset_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool found = false;
    bool unrelated = false;
    for (const auto& crossing : pipeline.crossings) {
        found |= crossing.rule == "Ac_cdc06" && crossing.source_signal == "hier_inverted_reset_top.u_source.reset_q" &&
                 crossing.dest_signal == "hier_inverted_reset_top.q_o";
        unrelated |= crossing.rule == "Ac_cdc06" &&
                     crossing.source_signal == "hier_inverted_reset_top.u_other.reset_q" &&
                     crossing.dest_signal == "hier_inverted_reset_top.q_o";
    }
    CHECK(found);
    CHECK_FALSE(unrelated);
}

TEST_CASE("CDC Ac_cdc06: scalar reset struct field crosses a directed output port", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        typedef struct packed {logic rst_n;} reset_bundle_t;
        module reset_bundle_source(input logic clk_i, ext_rst_n, output reset_bundle_t resets_o);
            always_ff @(posedge clk_i or negedge ext_rst_n)
                if (!ext_rst_n) resets_o.rst_n <= 1'b0;
                else resets_o.rst_n <= 1'b1;
        endmodule
        module reset_bundle_sink(input logic clk_i, rst_n, d_i, output logic q_o);
            always_ff @(posedge clk_i or negedge rst_n)
                if (!rst_n) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
        module reset_bundle_top(input logic clk_a, clk_b, ext_rst_n, d_i, output logic q_o);
            reset_bundle_t bundle;
            reset_bundle_source u_source(.clk_i(clk_a), .ext_rst_n(ext_rst_n), .resets_o(bundle));
            reset_bundle_sink u_sink(.clk_i(clk_b), .rst_n(bundle.rst_n), .d_i(d_i), .q_o(q_o));
        endmodule
    )",
                                                    "reset_bundle_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    const auto outputAlias = pipeline.db.directed_aliases.find("reset_bundle_top.u_source.resets_o.rst_n");
    REQUIRE(outputAlias != pipeline.db.directed_aliases.end());
    CHECK(std::find(outputAlias->second.begin(), outputAlias->second.end(), "reset_bundle_top.bundle.rst_n") !=
          outputAlias->second.end());
    const auto inputAlias = pipeline.db.directed_aliases.find("reset_bundle_top.bundle.rst_n");
    REQUIRE(inputAlias != pipeline.db.directed_aliases.end());
    CHECK(std::find(inputAlias->second.begin(), inputAlias->second.end(), "reset_bundle_top.u_sink.rst_n") !=
          inputAlias->second.end());
    bool sourceFF = false;
    for (const auto& ff : pipeline.classifier->getFFNodes())
        sourceFF |= ff->hier_path == "reset_bundle_top.u_source.resets_o.rst_n";
    CHECK(sourceFF);
    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc06" && crossing.source_signal == "reset_bundle_top.u_source.resets_o.rst_n" &&
                 crossing.dest_signal == "reset_bundle_top.u_sink.q_o";
    CHECK(found);
}

TEST_CASE("CDC Ac_cdc06: constant reset-array element keeps unique vector FF driver", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        typedef struct packed {logic [1:0] rst_n;} reset_array_t;
        module reset_array_source(input logic clk_i, ext_rst_n, output reset_array_t resets_o);
            always_ff @(posedge clk_i or negedge ext_rst_n)
                if (!ext_rst_n) resets_o.rst_n <= 2'b00;
                else resets_o.rst_n <= 2'b11;
        endmodule
        module reset_array_sink(input logic clk_i, rst_n, d_i, output logic q_o);
            always_ff @(posedge clk_i or negedge rst_n)
                if (!rst_n) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
        module reset_array_top(input logic clk_a, clk_b, ext_rst_n, d_i, output logic q_o);
            reset_array_t bundle;
            reset_array_source u_source(.clk_i(clk_a), .ext_rst_n(ext_rst_n), .resets_o(bundle));
            reset_array_sink u_sink(.clk_i(clk_b), .rst_n(bundle.rst_n[1]), .d_i(d_i), .q_o(q_o));
        endmodule
    )",
                                                    "reset_array_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    const auto selectedAlias = pipeline.db.reset_selected_aliases.find("reset_array_top.bundle.rst_n");
    REQUIRE(selectedAlias != pipeline.db.reset_selected_aliases.end());
    CHECK(std::find(selectedAlias->second.begin(), selectedAlias->second.end(), "reset_array_top.u_sink.rst_n") !=
          selectedAlias->second.end());
    CHECK_FALSE(pipeline.db.directed_aliases.contains("reset_array_top.bundle.rst_n"));
    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc06" && crossing.source_signal == "reset_array_top.u_source.resets_o.rst_n" &&
                 crossing.dest_signal == "reset_array_top.u_sink.q_o";
    CHECK(found);
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "reset_array_top.u_sink.q_o") {
            REQUIRE(ff->reset);
            REQUIRE(ff->reset->driver_inverted);
            CHECK_FALSE(*ff->reset->driver_inverted);
        }
    }
}

TEST_CASE("CDC Ac_cdc06: constant-selected scalar reset output keeps its owning FF", "[cdc][cdc06][reset][array]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module selected_reset_source(input logic clk_i, ext_rst_n, output logic rst_sync_n);
            always_ff @(posedge clk_i or negedge ext_rst_n)
                if (!ext_rst_n) rst_sync_n <= 1'b0;
                else rst_sync_n <= 1'b1;
        endmodule
        module selected_reset_sink(input logic clk_i, rst_ni, d_i, output logic q_o);
            always_ff @(posedge clk_i or negedge rst_ni)
                if (!rst_ni) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
        module selected_reset_top(input logic clk_a, clk_c, clk_b, ext_rst_n, d_i, select_i,
                                  output logic q_fixed, q_fixed1, q_dynamic);
            logic [1:0] reset_bus;
            selected_reset_source u_bit0(.clk_i(clk_a), .ext_rst_n(ext_rst_n),
                                         .rst_sync_n(reset_bus[0]));
            selected_reset_source u_bit1(.clk_i(clk_c), .ext_rst_n(ext_rst_n),
                                         .rst_sync_n(reset_bus[1]));
            selected_reset_sink u_fixed(.clk_i(clk_b), .rst_ni(reset_bus[0]),
                                        .d_i(d_i), .q_o(q_fixed));
            selected_reset_sink u_fixed1(.clk_i(clk_b), .rst_ni(reset_bus[1]),
                                         .d_i(d_i), .q_o(q_fixed1));
            selected_reset_sink u_dynamic(.clk_i(clk_b), .rst_ni(reset_bus[select_i]),
                                          .d_i(d_i), .q_o(q_dynamic));
        endmodule
    )",
                                                    "selected_reset_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    const auto outputAlias = pipeline.db.reset_selected_aliases.find("selected_reset_top.u_bit0.rst_sync_n");
    REQUIRE(outputAlias != pipeline.db.reset_selected_aliases.end());
    CHECK(std::find(outputAlias->second.begin(), outputAlias->second.end(), "selected_reset_top.reset_bus[0]") !=
          outputAlias->second.end());
    CHECK_FALSE(pipeline.db.directed_aliases.contains("selected_reset_top.reset_bus[0]"));
    CHECK_FALSE(pipeline.db.root_by_path.contains("selected_reset_top.reset_bus[0]"));
    bool fixedCrossing = false;
    bool fixed1Crossing = false;
    bool dynamicCrossing = false;
    for (const auto& crossing : pipeline.crossings) {
        fixedCrossing |= crossing.rule == "Ac_cdc06" &&
                         crossing.source_signal == "selected_reset_top.u_bit0.rst_sync_n" &&
                         crossing.dest_signal == "selected_reset_top.u_fixed.q_o";
        fixed1Crossing |= crossing.rule == "Ac_cdc06" &&
                          crossing.source_signal == "selected_reset_top.u_bit1.rst_sync_n" &&
                          crossing.dest_signal == "selected_reset_top.u_fixed1.q_o";
        dynamicCrossing |= crossing.rule == "Ac_cdc06" && crossing.dest_signal == "selected_reset_top.u_dynamic.q_o";
    }
    CHECK(fixedCrossing);
    CHECK(fixed1Crossing);
    CHECK_FALSE(dynamicCrossing);
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "selected_reset_top.u_dynamic.q_o") {
            REQUIRE(ff->reset);
            CHECK(ff->reset->driver_ff_path.empty());
        }
    }
}

TEST_CASE("CDC Ac_cdc06: indexed reset struct port preserves its scalar FF source", "[cdc][cdc06][reset][array]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        typedef struct packed { logic [1:0] rst_n; } projected_reset_t;
        module projected_reset_ff(input logic clk_i, ext_rst_n, output logic q_o);
            always_ff @(posedge clk_i or negedge ext_rst_n)
                if (!ext_rst_n) q_o <= 1'b0;
                else q_o <= 1'b1;
        endmodule
        module projected_reset_source(input logic clk_i, ext_rst_n, output projected_reset_t resets_o);
            projected_reset_ff u_bit(.clk_i(clk_i), .ext_rst_n(ext_rst_n),
                                     .q_o(resets_o.rst_n[0]));
            assign resets_o.rst_n[1] = 1'b1;
        endmodule
        module projected_reset_sink(input logic clk_i, rst_ni, d_i, output logic q_o);
            always_ff @(posedge clk_i or negedge rst_ni)
                if (!rst_ni) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
        module projected_reset_top(input logic clk_a, clk_b, ext_rst_n, d_i, output logic q_o);
            projected_reset_t bundle;
            projected_reset_source u_source(.clk_i(clk_a), .ext_rst_n(ext_rst_n), .resets_o(bundle));
            projected_reset_sink u_sink(.clk_i(clk_b), .rst_ni(bundle.rst_n[0]),
                                        .d_i(d_i), .q_o(q_o));
        endmodule
    )",
                                                    "projected_reset_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    const std::string driver = "projected_reset_top.u_source.u_bit.q_o";
    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc06" && crossing.source_signal == driver &&
                 crossing.dest_signal == "projected_reset_top.u_sink.q_o";
    CHECK(found);
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "projected_reset_top.u_sink.q_o") {
            REQUIRE(ff->reset);
            CHECK(ff->reset->driver_ff_path == driver);
        }
    }
}

TEST_CASE("CDC Ac_cdc06: dynamic reset-array selector does not claim a unique route", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        typedef struct packed {logic [1:0] rst_n;} reset_array_t;
        module dynamic_reset_source(input logic clk_i, ext_rst_n, output reset_array_t resets_o);
            always_ff @(posedge clk_i or negedge ext_rst_n)
                if (!ext_rst_n) resets_o.rst_n <= 2'b00;
                else resets_o.rst_n <= 2'b11;
        endmodule
        module dynamic_reset_sink(input logic clk_i, rst_n, d_i, output logic q_o);
            always_ff @(posedge clk_i or negedge rst_n)
                if (!rst_n) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
        module dynamic_reset_top(input logic clk_a, clk_b, ext_rst_n, d_i, select_i,
                                 output logic q_o);
            reset_array_t bundle;
            dynamic_reset_source u_source(.clk_i(clk_a), .ext_rst_n(ext_rst_n), .resets_o(bundle));
            dynamic_reset_sink u_sink(.clk_i(clk_b), .rst_n(bundle.rst_n[select_i]),
                                      .d_i(d_i), .q_o(q_o));
        endmodule
    )",
                                                    "dynamic_reset_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    CHECK_FALSE(pipeline.db.reset_selected_aliases.contains("dynamic_reset_top.bundle.rst_n"));
    for (const auto& crossing : pipeline.crossings)
        CHECK(crossing.rule != "Ac_cdc06");
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "dynamic_reset_top.u_sink.q_o") {
            REQUIRE(ff->reset);
            CHECK(ff->reset->driver_ff_path.empty());
        }
    }
}

TEST_CASE("CDC Ac_cdc06: duplicate FF paths do not choose a reset driver", "[cdc][cdc06][reset][ambiguous]") {
    ClockDatabase db;
    auto sourceClock = std::make_unique<ClockSource>();
    sourceClock->name = "clk_a";
    auto* sourceDomain = db.findOrCreateDomain(db.addSource(std::move(sourceClock)), Edge::Posedge);
    auto otherClock = std::make_unique<ClockSource>();
    otherClock->name = "clk_c";
    auto* otherDomain = db.findOrCreateDomain(db.addSource(std::move(otherClock)), Edge::Posedge);
    auto destClock = std::make_unique<ClockSource>();
    destClock->name = "clk_b";
    auto* destDomain = db.findOrCreateDomain(db.addSource(std::move(destClock)), Edge::Posedge);
    db.directed_aliases["top.vector_q"] = {"top.rst_n"};

    ResetSignal reset;
    reset.hier_path = "top.rst_n";
    reset.is_async = true;
    std::vector<std::unique_ptr<FFNode>> nodes;
    for (auto* domain : {sourceDomain, otherDomain}) {
        auto ff = std::make_unique<FFNode>();
        ff->hier_path = "top.vector_q";
        ff->domain = domain;
        nodes.push_back(std::move(ff));
    }
    auto sink = std::make_unique<FFNode>();
    sink->hier_path = "top.q_o";
    sink->domain = destDomain;
    sink->reset = &reset;
    nodes.push_back(std::move(sink));
    std::vector<CrossingReport> crossings;
    std::vector<FFEdge> edges;
    SyncVerifier verifier(crossings, nodes, edges, &db);
    verifier.analyze();

    CHECK(reset.driver_ff_path.empty());
    for (const auto& crossing : crossings)
        CHECK(crossing.rule != "Ac_cdc06");
}

TEST_CASE("CDC Ac_cdc06: single-statement always_comb reset inversion is traced", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module procedural_inverted_reset(input logic clk_a, clk_b, rst_n, d_i,
                                         output logic q_o);
            logic reset_q, reset_hi;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) reset_q <= 1'b0;
                else reset_q <= 1'b1;
            always_comb begin
                reset_hi = ~reset_q;
            end
            always_ff @(posedge clk_b or posedge reset_hi)
                if (reset_hi) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "procedural_inverted_reset");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool found = false;
    for (const auto& crossing : pipeline.crossings) {
        if (crossing.rule == "Ac_cdc06" && crossing.source_signal == "procedural_inverted_reset.reset_q" &&
            crossing.dest_signal == "procedural_inverted_reset.q_o") {
            found = true;
            CHECK(crossing.recommendation.find("verify") != std::string::npos);
            CHECK(crossing.recommendation.find("without reset synchronizer") == std::string::npos);
        }
    }
    CHECK(found);
}

TEST_CASE("CDC Ac_cdc06: conditional always_comb reset inversion stays unresolved", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module procedural_conditional_reset(input logic clk_a, clk_b, rst_n, select_i, d_i,
                                            output logic q_o);
            logic reset_q, reset_hi;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) reset_q <= 1'b0;
                else reset_q <= 1'b1;
            always_comb begin
                if (select_i) reset_hi = ~reset_q;
                else reset_hi = 1'b0;
            end
            always_ff @(posedge clk_b or posedge reset_hi)
                if (reset_hi) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "procedural_conditional_reset");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    for (const auto& crossing : pipeline.crossings)
        CHECK(crossing.rule != "Ac_cdc06");
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "procedural_conditional_reset.q_o") {
            REQUIRE(ff->reset);
            CHECK(ff->reset->driver_ff_path.empty());
        }
    }
}

TEST_CASE("CDC Ac_cdc06: overwritten always_comb inversion is not a reset alias", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module overwritten_reset_top(input logic clk_a, clk_b, rst_n, d_i, output logic q_o);
            logic reset_q, reset_hi;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) reset_q <= 1'b0;
                else reset_q <= 1'b1;
            always_comb begin
                reset_hi = ~reset_q;
                reset_hi = 1'b0;
            end
            always_ff @(posedge clk_b or posedge reset_hi)
                if (reset_hi) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "overwritten_reset_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    for (const auto& crossing : pipeline.crossings)
        CHECK(crossing.rule != "Ac_cdc06");
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "overwritten_reset_top.q_o") {
            REQUIRE(ff->reset);
            CHECK(ff->reset->driver_ff_path.empty());
        }
    }
}

TEST_CASE("CDC Ac_cdc06: conditional inverted reset must not guess a driver", "[cdc][cdc06][reset]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module conditional_reset_top(input logic clk_a, clk_b, rst_n, select_i, d_i,
                                     output logic q_o);
            logic reset_a_q, reset_b_q, reset_hi;
            always_ff @(posedge clk_a or negedge rst_n) begin
                if (!rst_n) begin reset_a_q <= 1'b0; reset_b_q <= 1'b0; end
                else begin reset_a_q <= 1'b1; reset_b_q <= d_i; end
            end
            assign reset_hi = select_i ? ~reset_a_q : ~reset_b_q;
            always_ff @(posedge clk_b or posedge reset_hi)
                if (reset_hi) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "conditional_reset_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    for (const auto& crossing : pipeline.crossings)
        CHECK(crossing.rule != "Ac_cdc06");
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "conditional_reset_top.q_o") {
            REQUIRE(ff->reset);
            CHECK(ff->reset->driver_ff_path.empty());
        }
    }
}

TEST_CASE("CDC Ac_cdc06: same reset leaf in sibling is not a driver", "[cdc][cdc06][reset][scope]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module unrelated_reset_source(input logic clk_i, rst_n, output logic rst_sync_n);
            always_ff @(posedge clk_i or negedge rst_n)
                if (!rst_n) rst_sync_n <= 1'b0;
                else rst_sync_n <= 1'b1;
        endmodule
        module unrelated_reset_sink(input logic clk_i, rst_sync_n, d_i, output logic q_o);
            always_ff @(posedge clk_i or negedge rst_sync_n)
                if (!rst_sync_n) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
        module unrelated_reset_top(input logic clk_a, clk_b, rst_n, d_i, output logic q_o);
            logic unused_reset;
            unrelated_reset_source u_source(.clk_i(clk_a), .rst_n(rst_n), .rst_sync_n(unused_reset));
            unrelated_reset_sink u_sink(.clk_i(clk_b), .rst_sync_n(rst_n), .d_i(d_i), .q_o(q_o));
        endmodule
    )",
                                                    "unrelated_reset_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool falseMatch = false;
    for (const auto& crossing : pipeline.crossings)
        falseMatch |= crossing.rule == "Ac_cdc06" && crossing.dest_signal == "unrelated_reset_top.u_sink.q_o";
    CHECK_FALSE(falseMatch);
}

TEST_CASE("CDC Ac_cdc06: directed cross-instance reset driver is reported", "[cdc][cdc06][reset][alias]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module aliased_reset_source(input logic clk_i, rst_n, output logic rst_sync_n);
            always_ff @(posedge clk_i or negedge rst_n)
                if (!rst_n) rst_sync_n <= 1'b0;
                else rst_sync_n <= 1'b1;
        endmodule
        module aliased_reset_sink(input logic clk_i, rst_sync_n, d_i, output logic q_o);
            always_ff @(posedge clk_i or negedge rst_sync_n)
                if (!rst_sync_n) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
        module aliased_reset_top(input logic clk_a, clk_b, rst_n, d_i, output logic q_o);
            logic generated_reset, routed_reset;
            aliased_reset_source u_source(.clk_i(clk_a), .rst_n(rst_n), .rst_sync_n(generated_reset));
            assign routed_reset = generated_reset;
            aliased_reset_sink u_sink(.clk_i(clk_b), .rst_sync_n(routed_reset), .d_i(d_i), .q_o(q_o));
        endmodule
    )",
                                                    "aliased_reset_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc06" && crossing.source_signal == "aliased_reset_top.u_source.rst_sync_n" &&
                 crossing.dest_signal == "aliased_reset_top.u_sink.q_o";
    CHECK(found);
    const FFNode* source = nullptr;
    const FFNode* sink = nullptr;
    for (const auto& ff : pipeline.classifier->getFFNodes()) {
        if (ff->hier_path == "aliased_reset_top.u_source.rst_sync_n")
            source = ff.get();
        if (ff->hier_path == "aliased_reset_top.u_sink.q_o")
            sink = ff.get();
    }
    REQUIRE(source);
    REQUIRE(sink);
    REQUIRE(sink->reset);
    CHECK(sink->reset->driver_ff_path == source->hier_path);
    CHECK(sink->reset->source_domain == source->domain->canonical_name);
}

TEST_CASE("CDC Ac_cdc06: data 2FF does not synchronize a separate reset use", "[cdc][cdc06][reset][data_sync]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module reset_data_sync_top(input logic clk_a, clk_b, rst_n, d_i, output logic q_o);
            logic rst_sync_n, sync1, sync2;
            always_ff @(posedge clk_a or negedge rst_n)
                if (!rst_n) rst_sync_n <= 1'b0;
                else rst_sync_n <= 1'b1;
            always_ff @(posedge clk_b or negedge rst_n)
                if (!rst_n) begin sync1 <= 1'b0; sync2 <= 1'b0; end
                else begin sync1 <= rst_sync_n; sync2 <= sync1; end
            always_ff @(posedge clk_b or negedge rst_sync_n)
                if (!rst_sync_n) q_o <= 1'b0;
                else q_o <= d_i;
        endmodule
    )",
                                                    "reset_data_sync_top");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc06" && crossing.dest_signal == "reset_data_sync_top.q_o";
    CHECK(found);
}

TEST_CASE("CDC Ac_cdc06: ambiguous reset aliases do not choose an arbitrary FF", "[cdc][cdc06][reset][ambiguous]") {
    ClockDatabase db;
    auto sourceClock = std::make_unique<ClockSource>();
    sourceClock->name = "clk_a";
    auto* sourceDomain = db.findOrCreateDomain(db.addSource(std::move(sourceClock)), Edge::Posedge);
    auto destClock = std::make_unique<ClockSource>();
    destClock->name = "clk_b";
    auto* destDomain = db.findOrCreateDomain(db.addSource(std::move(destClock)), Edge::Posedge);
    db.directed_aliases["top.a.reset_q"] = {"top.shared_reset"};
    db.directed_aliases["top.b.reset_q"] = {"top.shared_reset"};
    db.directed_aliases["top.shared_reset"] = {"top.sink.rst_n"};

    ResetSignal reset;
    reset.hier_path = "top.sink.rst_n";
    reset.is_async = true;
    std::vector<std::unique_ptr<FFNode>> nodes;
    for (const auto& path : {"top.a.reset_q", "top.b.reset_q"}) {
        auto node = std::make_unique<FFNode>();
        node->hier_path = path;
        node->domain = sourceDomain;
        nodes.push_back(std::move(node));
    }
    auto sink = std::make_unique<FFNode>();
    sink->hier_path = "top.sink.q_o";
    sink->domain = destDomain;
    sink->reset = &reset;
    nodes.push_back(std::move(sink));

    std::vector<CrossingReport> crossings;
    std::vector<FFEdge> edges;
    SyncVerifier verifier(crossings, nodes, edges, &db);
    verifier.analyze();
    bool found = false;
    for (const auto& crossing : crossings)
        found |= crossing.rule == "Ac_cdc06";
    CHECK_FALSE(found);
    CHECK(reset.driver_ff_path.empty());
}

TEST_CASE("CDC SyncVerifier: RTL registered data clock emits Ac_cdc10", "[cdc][cdc10][integration]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module registered_data_clock(input logic src_clk, rst_n, data_i, payload_i);
            logic data_pulse, sampled_q;
            always_ff @(posedge src_clk or negedge rst_n)
                if (!rst_n) data_pulse <= 1'b0;
                else data_pulse <= data_i;
            always_ff @(posedge data_pulse or negedge rst_n)
                if (!rst_n) sampled_q <= 1'b0;
                else sampled_q <= payload_i;
        endmodule
    )");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc10";
    CHECK(found);
}

TEST_CASE("CDC SyncVerifier: an unrelated same-named FF is not a clock driver", "[cdc][cdc10][scope]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module producer(input logic clk_i, data_i, output logic data_sig);
            always_ff @(posedge clk_i) data_sig <= data_i;
        endmodule
        module unrelated_data_clock(input logic clk_i, data_sig, data_i);
            logic unused, sampled_q;
            producer u_other(.clk_i(clk_i), .data_i(data_i), .data_sig(unused));
            always_ff @(posedge data_sig) sampled_q <= data_i;
        endmodule
    )",
                                                    "unrelated_data_clock");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    for (const auto& crossing : pipeline.crossings)
        CHECK(crossing.rule != "Ac_cdc10");
}

TEST_CASE("CDC SyncVerifier: connected child FF output used as clock is Ac_cdc10", "[cdc][cdc10][scope]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module pulse_source(input logic clk_i, data_i, output logic data_sig);
            always_ff @(posedge clk_i) data_sig <= data_i;
        endmodule
        module connected_data_clock(input logic clk_i, data_i);
            logic data_sig, sampled_q;
            pulse_source u_source(.clk_i(clk_i), .data_i(data_i), .data_sig(data_sig));
            always_ff @(posedge data_sig) sampled_q <= data_i;
        endmodule
    )",
                                                    "connected_data_clock");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    bool found = false;
    for (const auto& crossing : pipeline.crossings)
        found |= crossing.rule == "Ac_cdc10" && crossing.source_signal == "connected_data_clock.u_source.data_sig" &&
                 crossing.dest_signal == "connected_data_clock.sampled_q";
    CHECK(found);
}

TEST_CASE("CDC SyncVerifier: unsynchronized crossing remains VIOLATION", "[cdc][sync]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module no_sync(input logic clk_a, clk_b, rst_n, d);
            logic q_a, q_b;
            always_ff @(posedge clk_a or negedge rst_n) begin
                if (!rst_n) q_a <= 1'b0; else q_a <= d;
            end
            always_ff @(posedge clk_b or negedge rst_n) begin
                if (!rst_n) q_b <= 1'b0; else q_b <= q_a;
            end
        endmodule
    )", "cdc_sync_none");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    REQUIRE(!pipeline.crossings.empty());
    CHECK(pipeline.crossings[0].sync_type == SyncType::None);
    CHECK(pipeline.crossings[0].category == ViolationCategory::Violation);
}

TEST_CASE("CDC SyncVerifier: 2-FF synchronizer is recognized", "[cdc][sync]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module two_ff_sync(input logic clk_a, clk_b, rst_n, d);
            logic q_a, sync1, sync2;
            always_ff @(posedge clk_a or negedge rst_n) begin
                if (!rst_n) q_a <= 1'b0; else q_a <= d;
            end
            always_ff @(posedge clk_b or negedge rst_n) begin
                if (!rst_n) begin sync1 <= 1'b0; sync2 <= 1'b0; end
                else begin sync1 <= q_a; sync2 <= sync1; end
            end
        endmodule
    )", "cdc_sync_twoff");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    bool foundTwoFF = false;
    for (const auto& crossing : pipeline.crossings) {
        if (crossing.sync_type == SyncType::TwoFF) {
            foundTwoFF = true;
            CHECK(crossing.category == ViolationCategory::Info);
        }
    }
    CHECK(foundTwoFF);
}

// Round 7 sync_verifier::findNextFF relaxation lock: the strict
// `source_leaf == fanin[0]` check was dropped so cross-instance
// 2-FF chains (where dest reads its local port `d_i` while source's
// leaf is the upstream instance's `q_o`) classify as TwoFF. The
// safety net is the conjunction of (1) `!has_comb_logic`, (2)
// FFEdge built via port-aware resolveToFFs, (3) `fanin.size() <= 1`.
// The next three test cases lock those three pillars individually.

TEST_CASE("CDC SyncVerifier: cross-instance 2-FF chain classifies as TwoFF",
          "[cdc][sync][cross_inst]") {
    // Pillar 1: positive case. Two flop_w submodule instances form
    // the sync chain. The dest's fanin is its local port name
    // `d_i`, which differs from the source's leaf `q_o`. The pre-
    // Round 7 strict name check rejected this edge; the relaxation
    // accepts it.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module xinst (input logic ca, cb, rstn, d);
            logic q_a;
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) q_a <= 1'b0; else q_a <= d;
            xinst_flop u1 (.clk(cb), .rstn, .d_i(q_a));
        endmodule
        module xinst_flop (input logic clk, rstn, d_i);
            logic s1, s2;
            always_ff @(posedge clk or negedge rstn)
                if (!rstn) s1 <= 1'b0; else s1 <= d_i;
            always_ff @(posedge clk or negedge rstn)
                if (!rstn) s2 <= 1'b0; else s2 <= s1;
        endmodule
    )", "cdc_xinst");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    bool foundTwoFF = false;
    for (const auto& c : pipeline.crossings)
        if (c.sync_type == SyncType::TwoFF) foundTwoFF = true;
    CHECK(foundTwoFF);
}

TEST_CASE("CDC SyncVerifier: a downstream copy cannot prove a missing combinational bit route",
          "[cdc][sync][structural]") {
    // The counter and the response register share their physical clock.
    // When tracing reaches its limit, the request may only enable the
    // counter. Copying the transaction ID cannot synchronize that request.
    ClockDatabase db;
    std::vector<std::unique_ptr<FFNode>> nodes;
    for (auto name : {"request", "source_q", "err_source"}) {
        auto ff = std::make_unique<FFNode>();
        ff->hier_path = name;
        nodes.push_back(std::move(ff));
    }
    auto* a = db.addSource(std::make_unique<ClockSource>());
    auto* b = db.addSource(std::make_unique<ClockSource>());
    a->name = "clk_a";
    b->name = "clk_b";
    nodes[0]->fanin_signals = {"d"};
    nodes[1]->fanin_signals = {"source_d"};
    nodes[2]->fanin_signals = {"source_q"};
    for (auto& node : nodes)
        node->fanin_populated = true;
    nodes[0]->domain = db.findOrCreateDomain(a, Edge::Posedge);
    nodes[1]->domain = nodes[2]->domain = db.findOrCreateDomain(b, Edge::Posedge);
    std::vector<FFEdge> edges(2);
    edges[0].source = nodes[0].get();
    edges[0].dest = edges[1].source = nodes[1].get();
    edges[0].has_comb_logic = true;
    edges[0].bit_mapping_missing = true;
    edges[1].dest = nodes[2].get();
    edges[1].bit_routes.push_back({0, 1, 0, 1, false, true});
    CrossingDetector detector(edges, db);
    detector.analyze();
    auto crossings = detector.getCrossings();
    SyncVerifier verifier(crossings, nodes, edges, &db);
    verifier.analyze();
    REQUIRE(crossings.size() == 1);
    CHECK(crossings.front().category == ViolationCategory::Violation);
    CHECK(crossings.front().sync_type == SyncType::None);
    CHECK(crossings.front().rationale.find("unresolved bit mapping") != std::string::npos);
}

TEST_CASE("CDC SyncVerifier: comb logic before sync still blocks TwoFF",
          "[cdc][sync][comb_guard]") {
    // Pillar 2: even with the relaxed name check, an edge with
    // `has_comb_logic == true` (e.g., AND/XOR between two FFs)
    // must NOT graduate to TwoFF. q_b is no synchronizer at all, so the
    // crossing stays an Ac_cdc01 VIOLATION whose recommendation also names
    // the logic (Ac_cdc02); it used to be downgraded to a CAUTION, which
    // svlens cdc does not count in its exit code without --strict.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module comb_block (input logic ca, cb, rstn, d, e);
            logic q_a, mid, q_b;
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) q_a <= 1'b0; else q_a <= d;
            assign mid = q_a & e; // combinational gate before sync
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) q_b <= 1'b0; else q_b <= mid;
        endmodule
    )", "cdc_comb_guard");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    REQUIRE(!pipeline.crossings.empty());
    // No flop-chain label at all: a stage count past two would relabel a
    // misread chain three_ff or n_ff, which a TwoFF-only check misses.
    bool anyFlopChain = false;
    for (const auto& c : pipeline.crossings)
        if (isFlopChainSync(c.sync_type))
            anyFlopChain = true;
    CHECK_FALSE(anyFlopChain);

    REQUIRE(pipeline.crossings.size() == 1);
    const auto& crossing = pipeline.crossings[0];
    CHECK(crossing.category == ViolationCategory::Violation);
    CHECK(crossing.severity == Severity::High);
    CHECK(crossing.id == "VIOLATION-1");
    CHECK(crossing.rule == "Ac_cdc01");
    CHECK(crossing.recommendation.starts_with("[Ac_cdc01]"));
    CHECK(crossing.recommendation.find("[Ac_cdc02, Ac_glitch01]") != std::string::npos);
}

TEST_CASE("CDC SyncVerifier: same-instance pulse sync graduates to PulseSync",
          "[cdc][sync][pulse]") {
    // Lock the same-instance baseline: toggle in src domain → 2-FF
    // sync in dst domain → XOR(synced, synced_d1) → registered
    // output FF. The XOR + delayed copy is the textbook pulse sync
    // edge detector. The detector requires a REGISTERED consumer of
    // the XOR output (fanin >= 2 on a downstream FF).
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module pulse_si (input logic ca, cb, rstn, pulse_in);
            logic toggle_a, s1, s2, s3, pulse_q;
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) toggle_a <= 1'b0;
                else if (pulse_in) toggle_a <= ~toggle_a;
            always_ff @(posedge cb or negedge rstn) begin
                if (!rstn) begin s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; end
                else begin s1 <= toggle_a; s2 <= s1; s3 <= s2; end
            end
            // Registered XOR consumer -- required for pulse detection
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) pulse_q <= 1'b0;
                else       pulse_q <= s2 ^ s3;
        endmodule
    )", "cdc_pulse_si");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    bool foundPulse = false;
    for (const auto& c : pipeline.crossings)
        if (c.sync_type == SyncType::PulseSync) foundPulse = true;
    CHECK(foundPulse);
}

TEST_CASE("CDC SyncVerifier: pulse sync with renamed XOR inputs graduates to PulseSync",
          "[cdc][sync][pulse][rename]") {
    // RED test for sync_verifier.cpp:595 -- the previous strict
    // `f == last_leaf` name match in detectPulseSyncPattern broke
    // the moment the last sync stage's output got renamed via a
    // continuous assign before being consumed by the XOR. The
    // FFEdge graph still carries the structural truth (s3 feeds
    // pulse_q via the comb XOR), so the relaxation removes the
    // name match and trusts the FFEdge.
    //
    // Same module / same domain (no cross-instance clock unification
    // needed); the only added wrinkle is `assign synced_alias = s2;`
    // and `assign delayed_alias = s3;` which renames the sync
    // outputs before the XOR. pulse_q's fanin reads
    // [synced_alias, delayed_alias], NOT [s2, s3]. The
    // post-relaxation detector classifies this as PulseSync.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module pulse_renamed (input logic ca, cb, rstn, pulse_in);
            logic toggle_a, s1, s2, s3;
            logic synced_alias, delayed_alias;
            logic pulse_q;
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) toggle_a <= 1'b0;
                else if (pulse_in) toggle_a <= ~toggle_a;
            always_ff @(posedge cb or negedge rstn) begin
                if (!rstn) begin s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; end
                else begin s1 <= toggle_a; s2 <= s1; s3 <= s2; end
            end
            assign synced_alias  = s2;
            assign delayed_alias = s3;
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) pulse_q <= 1'b0;
                else       pulse_q <= synced_alias ^ delayed_alias;
        endmodule
    )", "cdc_pulse_renamed");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    bool foundPulse = false;
    for (const auto& c : pipeline.crossings)
        if (c.sync_type == SyncType::PulseSync) foundPulse = true;
    CHECK(foundPulse);
}

TEST_CASE("CDC SyncVerifier: param-only-reset FF must NOT pose as sync stage",
          "[cdc][sync][empty_fanin]") {
    // Code-reviewer Round 8 Finding #3 (MEDIUM). After the
    // parameter-fanin filter landed in collectReferencedSignals,
    // a flip-flop whose only non-reset assignment is `q <= P`
    // (where P is a parameter) ends up with EMPTY fanin_signals.
    // The relaxed findNextFF accepts edge->dest with empty fanin
    // unconditionally, which would falsely classify a parameter-
    // driven downstream FF as a sync stage. The fix uses
    // fanin_populated to distinguish "no fanin walked" (library-
    // cell stub: accept) from "fanin walked but everything was
    // filtered" (suspicious: reject).
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module empty_fanin_top #(parameter logic INIT_VAL = 1'b0)
            (input logic ca, cb, rstn, d);
            logic q_a, fake_sync;
            // Genuine cross-domain source.
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) q_a <= 1'b0; else q_a <= d;
            // Destination FF whose ONLY runtime assignment is to a
            // parameter. fanin_signals will be empty after the
            // parameter filter. Without fanin_populated, findNextFF
            // would incorrectly accept this as a sync stage.
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) fake_sync <= INIT_VAL;
                else       fake_sync <= INIT_VAL;
        endmodule
    )", "cdc_empty_fanin");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // The fake_sync FF must NOT be classified as a sync stage of
    // a crossing from q_a (no FFEdge from q_a feeds fake_sync, so
    // there should be NO crossing reported here). At minimum no
    // crossing must be classified as a flop chain (two_ff, three_ff or
    // n_ff) for q_a.
    bool falseFlopChain = false;
    for (const auto& c : pipeline.crossings) {
        if (isFlopChainSync(c.sync_type))
            falseFlopChain = true;
    }
    CHECK_FALSE(falseFlopChain);
}

TEST_CASE("CDC SyncVerifier: multi-hop delay tap pulse sync graduates to PulseSync",
          "[cdc][sync][pulse_multihop]") {
    // Round 10 US-803: a 4-stage sync chain (s1->s2->s3->s4) where
    // the XOR taps `s4` and a delayed `s4_d` register that lives
    // TWO hops downstream of last_sync (which is s4 in the chain).
    // Pre-fix: the forward extension only walks ONE hop, so s4_d
    // is missed and chain_inputs stays at 1 -> classification falls
    // back to TwoFF/ThreeFF instead of PulseSync. With multi-hop
    // BFS, both s4_d (2 hops from s4) and the XOR consumer are
    // visible, and chain_inputs reaches 2.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module pulse_mh (input logic ca, cb, rstn, pulse_in);
            logic toggle_a, s1, s2, s3, s4, s4_d, pulse_q;
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) toggle_a <= 1'b0;
                else if (pulse_in) toggle_a <= ~toggle_a;
            // 4-stage sync chain
            always_ff @(posedge cb or negedge rstn) begin
                if (!rstn) begin
                    s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; s4 <= 1'b0;
                end else begin
                    s1 <= toggle_a; s2 <= s1; s3 <= s2; s4 <= s3;
                end
            end
            // s4_d sits 2 hops downstream of s4 (s4 -> s4_d via
            // single-fanin no-comb edge). Walking only one hop
            // from last_sync misses this.
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) s4_d <= 1'b0; else s4_d <= s4;
            // XOR edge detector consumes BOTH s4 and the deeper
            // delayed copy.
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) pulse_q <= 1'b0;
                else       pulse_q <= s4 ^ s4_d;
        endmodule
    )", "cdc_pulse_mh");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    bool foundPulse = false;
    for (const auto& c : pipeline.crossings)
        if (c.sync_type == SyncType::PulseSync) foundPulse = true;
    CHECK(foundPulse);
}

TEST_CASE("CDC: hier-ref into generate-array (gen_blk[i].sub.q) is detected",
          "[cdc][sync][gen_array_href]") {
    // Round 10 US-802: parent reads `u_top.gen_blk[1].sub.q` -- a
    // hierarchical reference INTO a generate-array entry. The
    // architect noted a potential format mismatch between
    // getHierarchicalPath() (e.g. "gen_blk[1].sub") and the
    // ff_classifier's entry_path (e.g. "gen_blk.gen_blk[1]").
    // Lock the desired behavior: the cross-domain read must produce
    // a CDC crossing in the report.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module gar_top (input logic ca, cb, rst_n, d);
            logic q_dst;
            gar_sub u_sub (.clk_i(ca), .rst_ni(rst_n), .d_i(d));
            // Hierarchical read into a generate-array entry.
            always_ff @(posedge cb or negedge rst_n)
                if (!rst_n) q_dst <= 1'b0;
                else        q_dst <= u_sub.gen_blk[1].q_inner;
        endmodule
        module gar_sub (input logic clk_i, rst_ni, d_i);
            for (genvar i = 0; i < 4; i++) begin : gen_blk
                logic q_inner;
                always_ff @(posedge clk_i or negedge rst_ni)
                    if (!rst_ni) q_inner <= 1'b0;
                    else         q_inner <= d_i;
            end
        endmodule
    )", "cdc_gen_array_href");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // The crossing u_sub.gen_blk[1].q_inner -> q_dst must be
    // detected. Domain identity uses ca on the source side and
    // cb on the dest side after clock unification.
    bool found = false;
    for (const auto& c : pipeline.crossings) {
        bool src_is_gen = c.source_signal.ends_with(".u_sub.gen_blk[1].q_inner");
        bool dst_is_q_dst = c.dest_signal.find(".q_dst") != std::string::npos;
        if (src_is_gen && dst_is_q_dst) found = true;
    }
    CHECK(found);
}

TEST_CASE("CDC: multi-level genvar + shift-register sync chain detected end-to-end",
          "[cdc][sync][genvar_multi_level]") {
    // Round 10 US-801: a 2-level instance hierarchy where the parent
    // module wraps a sub-module that contains a genvar for-block of
    // shift-register synchronizers. Mirrors the structural shape of
    // pulp-platform/common_cells/src/cdc_fifo_gray.sv (without the
    // FFLARN macros so the test is self-contained).
    //
    // After Round 9 clock unification + hierarchical-port handling,
    // the cross-domain crossing src_clk -> sync FFs in dst domain
    // is detected for each genvar bit, and the shift-register
    // sync.sv idiom is recognized as a multi-FF synchronizer.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module gv_top (input logic src_clk_i, dst_clk_i, rst_n,
                       input logic [3:0] data_in);
            logic [3:0] data_src_q;
            always_ff @(posedge src_clk_i or negedge rst_n)
                if (!rst_n) data_src_q <= '0; else data_src_q <= data_in;
            gv_dst u_dst (.clk_i(dst_clk_i), .rst_ni(rst_n),
                          .async_data(data_src_q));
        endmodule
        module gv_dst (input logic clk_i, rst_ni, input logic [3:0] async_data);
            for (genvar i = 0; i < 4; i++) begin : g_sync
                gv_shift #(.STAGES(2)) u_sync
                    (.clk_i, .rst_ni, .serial_i(async_data[i]));
            end
        endmodule
        module gv_shift #(parameter int STAGES = 2)
                         (input logic clk_i, rst_ni, serial_i);
            logic [STAGES-1:0] reg_q;
            always_ff @(posedge clk_i or negedge rst_ni)
                if (!rst_ni) reg_q <= '0;
                else         reg_q <= {reg_q[STAGES-2:0], serial_i};
        endmodule
    )", "cdc_gv_multi");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // At least 4 cross-domain crossings (one per genvar bit).
    // sync_type may be gray_code, johnson_counter, or two_ff
    // depending on the shift-register signature -- accept any
    // recognised sync. The KEY invariant is that the crossing IS
    // detected (not lost in domain unification merge).
    int crossingsToSync = 0;
    for (const auto& c : pipeline.crossings) {
        if (c.sync_type != SyncType::None &&
            c.source_signal.find("data_src_q") != std::string::npos)
            crossingsToSync++;
    }
    CHECK(crossingsToSync >= 4);
}

TEST_CASE("CDC clock_tree: shadowed `clk` names in different submodules must NOT merge",
          "[cdc][clock][shadow_dedup]") {
    // Silent-failure-hunter Round 9 Finding #3 (HIGH).
    // Top has TWO independent submodules, each receiving a
    // separately-driven clock that is locally named `clk` in the
    // parent expression. With name-only de-dup the second
    // unification call would reuse the first ClockSource and
    // collapse two physically distinct domains into one,
    // suppressing real CDC crossings between them. The fix uses
    // an instance-qualified key so the two `clk`s stay distinct.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module shadow_dedup_top (input logic ck_a, ck_b, rst_n, d);
            logic clk_a_local, clk_b_local;
            // Each "clk_x_local" is a SEPARATE physical clock that
            // happens to share the local name `clk` in the parent
            // expression of the submodule instantiation.
            assign clk_a_local = ck_a;
            assign clk_b_local = ck_b;
            sub_clk_dedup u_a (.clk(clk_a_local), .rstn(rst_n), .d_i(d));
            sub_clk_dedup u_b (.clk(clk_b_local), .rstn(rst_n), .d_i(u_a.q));
        endmodule
        module sub_clk_dedup (input logic clk, rstn, d_i);
            logic q;
            always_ff @(posedge clk or negedge rstn)
                if (!rstn) q <= 1'b0; else q <= d_i;
        endmodule
    )", "cdc_shadow_dedup");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // u_a.q and u_b.q must be in DIFFERENT domains. The crossing
    // u_a.q -> u_b.q must be reported as a CDC crossing.
    bool foundCrossing = false;
    for (const auto& c : pipeline.crossings) {
        if (c.source_signal.find("u_a.q") != std::string::npos &&
            c.dest_signal.find("u_b.q") != std::string::npos) {
            foundCrossing = true;
        }
    }
    CHECK(foundCrossing);
}

TEST_CASE("CDC clock_tree: plain `always` block must NOT trigger clock unification",
          "[cdc][clock][port_clock_neg]") {
    // Code-reviewer Round 8 Finding #2 (HIGH) sub-issue 1.
    // isPortUsedAsClock currently scans both AlwaysFF AND plain
    // Always blocks. A simulation/library helper such as a memory
    // model often uses `always @(*)` or `always @(posedge phi)` for
    // non-synthesizable purposes. Promoting `phi` to a ClockSource
    // via port-driven unification leaks phantom domains into the
    // CDC analysis. Restrict the scan to AlwaysFF only.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module port_clock_neg_top (input logic ca, phi, rst_n, d);
            logic q_a;
            always_ff @(posedge ca or negedge rst_n)
                if (!rst_n) q_a <= 1'b0; else q_a <= d;
            sub_helper u_helper (.tap(phi), .x(q_a));
        endmodule
        // Plain `always` block (NOT always_ff). Models a behavioral
        // monitor / memory testbench helper. Should NOT cause
        // `phi` to be auto-registered as a clock source on the
        // parent side.
        module sub_helper (input logic tap, x);
            logic captured;
            always @(posedge tap)
                captured = x;
        endmodule
    )", "cdc_port_clock_neg");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // The only legitimate clock domain is `ca`. `phi` MUST NOT be
    // auto-registered.
    bool foundPhiDomain = false;
    for (const auto& src : pipeline.db.sources) {
        if (src->name == "phi") foundPhiDomain = true;
    }
    CHECK_FALSE(foundPhiDomain);
}

TEST_CASE("CDC clock_tree: clock_rst_n style port stays a reset (not a clock)",
          "[cdc][clock][reset_filter]") {
    // Code-reviewer Round 8 Finding #2 (HIGH) sub-issue 2.
    // A port literally named `clk_rst_n` (clock-domain reset, name
    // contains `rst`) used in `negedge clk_rst_n` of an always_ff
    // sensitivity must NOT be auto-registered as a clock. The
    // current isPortUsedAsClock filter rejects on isResetName
    // alone, but if the heuristic ever changes (e.g., to favour
    // clock-pattern over reset-pattern when both match), this
    // test guards the desired behavior.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module reset_filter_top (input logic clk, clk_rst_n, d);
            logic q;
            sub_filter u_sub (.clk_i(clk), .reset_n(clk_rst_n), .d_i(d));
        endmodule
        module sub_filter (input logic clk_i, reset_n, d_i);
            logic q;
            always_ff @(posedge clk_i or negedge reset_n)
                if (!reset_n) q <= 1'b0; else q <= d_i;
        endmodule
    )", "cdc_reset_filter");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    bool foundResetClock = false;
    for (const auto& src : pipeline.db.sources) {
        if (src->name == "clk_rst_n") foundResetClock = true;
    }
    CHECK_FALSE(foundResetClock);
}

TEST_CASE("CDC SyncVerifier: synced AND local_en into downstream FF is NOT PulseSync",
          "[cdc][sync][pulse_neg]") {
    // Code-reviewer Round 8 Finding #1 (HIGH). After dropping the
    // strict `f == last_leaf` membership check in
    // detectPulseSyncPattern, any downstream FF with fanin.size()>=2
    // would be silently graduated to PulseSync regardless of whether
    // the second fanin is a delayed copy of the synced output. This
    // fixture exercises the false-positive path: a properly synced
    // signal feeds a downstream FF that ALSO takes a same-domain
    // local enable -- absolutely NOT a pulse synchronizer. The
    // detector must keep the underlying TwoFF / ThreeFF / Caution
    // classification, NOT reclassify as PulseSync.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module pulse_fp (input logic ca, cb, rstn, d, local_en);
            logic toggle_a, s1, s2, gated_q, en_q;
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) toggle_a <= 1'b0;
                else       toggle_a <= d;
            always_ff @(posedge cb or negedge rstn) begin
                if (!rstn) begin s1 <= 1'b0; s2 <= 1'b0; en_q <= 1'b0; end
                else begin s1 <= toggle_a; s2 <= s1; en_q <= local_en; end
            end
            // s2 (synced) AND en_q (local enable, NOT a delayed copy)
            // -- NOT a pulse-sync XOR edge detector.
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) gated_q <= 1'b0;
                else       gated_q <= s2 & en_q;
        endmodule
    )", "cdc_pulse_fp");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    bool falsePulseClassification = false;
    for (const auto& c : pipeline.crossings)
        if (c.sync_type == SyncType::PulseSync) falsePulseClassification = true;
    CHECK_FALSE(falsePulseClassification);
}

TEST_CASE("CDC: hierarchical reference cross-domain read is detected",
          "[cdc][sync][hier_ref]") {
    // Lock the hierarchical-reference fix: when a parent module
    // reads a sub-module's internal FF via a hierarchical access
    // (`u_sync.q`), the connectivity tracker must still build the
    // FFEdge from the source FF inside the submodule to the parent's
    // dest FF. Before the fix, only the LEAF name "q" was recorded
    // in fanin, so findFFByName couldn't disambiguate which `q`
    // (multiple submodules can share the same internal name) and
    // dropped the edge silently. After the fix, HierarchicalValue
    // expressions push the FULL hierarchical path
    // (`href_top.u_sync.q`) so output_map's direct lookup hits.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module href_top (input logic ca, cb, rst_n, d);
            logic q_a, q_dst;
            always_ff @(posedge ca or negedge rst_n)
                if (!rst_n) q_a <= 1'b0; else q_a <= d;
            sub_clk u_sync (.clk_i(ca), .rst_ni(rst_n), .d_i(q_a));
            always_ff @(posedge cb or negedge rst_n)
                if (!rst_n) q_dst <= 1'b0;
                else        q_dst <= u_sync.q;
        endmodule
        module sub_clk (input logic clk_i, rst_ni, d_i);
            logic q;
            always_ff @(posedge clk_i or negedge rst_ni)
                if (!rst_ni) q <= 1'b0; else q <= d_i;
        endmodule
    )", "cdc_href");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // u_sync.q (in ca) -> q_dst (in cb) MUST appear as a crossing.
    bool found = false;
    for (const auto& c : pipeline.crossings) {
        if (c.source_signal.find("u_sync.q") != std::string::npos &&
            c.dest_signal.find(".q_dst") != std::string::npos) {
            found = true;
        }
    }
    CHECK(found);
}

TEST_CASE("CDC: hierarchical reference SAME domain read is NOT a crossing",
          "[cdc][sync][hier_ref]") {
    // Paired negative: a parent module reads u_sync.q via
    // hierarchical access but BOTH FFs are clocked by the same
    // physical clock (cb). After clock unification + hierarchical
    // ref tracking, the resulting FFEdge is intra-domain and must
    // NOT be reported as a CDC crossing.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module href_neg_top (input logic cb, rst_n, d);
            logic q_dst;
            href_neg_sub u_sync (.clk_i(cb), .rst_ni(rst_n), .d_i(d));
            always_ff @(posedge cb or negedge rst_n)
                if (!rst_n) q_dst <= 1'b0;
                else        q_dst <= u_sync.q;
        endmodule
        module href_neg_sub (input logic clk_i, rst_ni, d_i);
            logic q;
            always_ff @(posedge clk_i or negedge rst_ni)
                if (!rst_ni) q <= 1'b0; else q <= d_i;
        endmodule
    )", "cdc_href_neg");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // No cross-domain crossing should be reported.
    CHECK(pipeline.crossings.empty());
}

TEST_CASE("CDC SyncVerifier: cross-instance clock unification via port mapping",
          "[cdc][sync][clk_unify]") {
    // Without an SDC, the auto-clock detector currently treats the
    // submodule's `clk_i` port as a brand-new ClockSource because
    // FFClassifier's path 3 creates a fresh source for any
    // unmatched sensitivity signal. This means an FF inside the
    // submodule (clocked by clk_i, which is wired to parent's
    // `clk_b`) ends up in a different domain than parent FFs that
    // also use `clk_b` -- producing spurious cross-domain
    // crossings inside what is actually a single domain.
    //
    // Lock the desired behavior: only TWO domains should exist
    // (clk_a, clk_b), and the only crossing reported should be
    // q_a (clk_a) -> u_sync.q (clk_b) -- NOT u_sync.q -> q_dst.
    // Use port names that DO NOT match the isClockName heuristic
    // ("ca"/"cb"/"sub_clk_i"/...) so autoDetectClockPorts misses
    // them. Without unification, the submodule's `clk_i` (which IS
    // a clock-named port) becomes a fresh ClockSource via
    // FFClassifier's path 3, completely separate from the parent's
    // `cb`-driven clock domain. The test locks that the unification
    // happens via PORT BINDING (.clk_i(cb)) regardless of whether
    // the parent expression's name matches isClockName.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module clk_unify_top (input logic ca, cb, rst_n, d);
            logic q_a, q_dst, sync_out;
            always_ff @(posedge ca or negedge rst_n)
                if (!rst_n) q_a <= 1'b0; else q_a <= d;
            sub_clk u_sync (.clk_i(cb), .rst_ni(rst_n),
                            .d_i(q_a), .q_o(sync_out));
            always_ff @(posedge cb or negedge rst_n)
                if (!rst_n) q_dst <= 1'b0; else q_dst <= sync_out;
        endmodule
        module sub_clk (input logic clk_i, rst_ni, d_i,
                        output logic q_o);
            logic q;
            always_ff @(posedge clk_i or negedge rst_ni)
                if (!rst_ni) q <= 1'b0; else q <= d_i;
            assign q_o = q;
        endmodule
    )", "cdc_clk_unify");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // Only u_sync.q (in clk_b domain after unification) reads from
    // q_a (in clk_a). The chain u_sync.q -> q_dst is intra-clk_b
    // and must NOT appear as a CDC crossing.
    bool found_intra_clkb = false;
    for (const auto& c : pipeline.crossings) {
        bool src_is_sub = c.source_signal.find("u_sync.q") != std::string::npos;
        bool dst_is_top_qdst = c.dest_signal.find(".q_dst") != std::string::npos;
        if (src_is_sub && dst_is_top_qdst) {
            found_intra_clkb = true;
        }
    }
    CHECK_FALSE(found_intra_clkb);
}

TEST_CASE("CDC SyncVerifier: parameterized reset value does not break TwoFF detection",
          "[cdc][sync][param_reset]") {
    // Regression lock for the parameter-fanin bug. The OpenTitan
    // prim_flop pattern is `q_o <= ResetValue` (parameter), and
    // before the fix `ResetValue` was being collected into
    // fanin_signals as a runtime signal. This inflated
    // fanin.size() to 2 and silently broke 2-FF sync detection
    // for every OpenTitan-style synchronizer that parameterizes
    // its reset value -- including prim_fifo_async,
    // prim_pulse_sync, and any IP that uses prim_flop_2sync.
    //
    // After the fix in collectReferencedSignals (filtering
    // SymbolKind::Parameter / TypeParameter / EnumValue),
    // fanin.size() = 1 (`d_i` only) and the sync chain is
    // recognized correctly.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module pf_top (input logic ca, cb, rstn, d);
            logic q_a, q_sync;
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) q_a <= 1'b0; else q_a <= d;
            pf2sync_param u_sync (.clk_i(cb), .rst_ni(rstn),
                                  .d_i(q_a), .q_o(q_sync));
        endmodule
        module pf2sync_param #(
            parameter logic ResetValue = 1'b0
        ) (input logic clk_i, rst_ni, d_i, output logic q_o);
            logic d_o, intq;
            always_comb d_o = d_i;
            pflop_param #(.ResetValue(ResetValue))
                u_sync_1 (.clk_i, .rst_ni, .d_i(d_o), .q_o(intq));
            pflop_param #(.ResetValue(ResetValue))
                u_sync_2 (.clk_i, .rst_ni, .d_i(intq), .q_o);
        endmodule
        module pflop_param #(
            parameter logic ResetValue = 1'b0
        ) (input logic clk_i, rst_ni, d_i, output logic q_o);
            always_ff @(posedge clk_i or negedge rst_ni)
                if (!rst_ni) q_o <= ResetValue;  // parameter fanin
                else         q_o <= d_i;
        endmodule
    )", "cdc_param_reset");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    bool foundTwoFF = false;
    for (const auto& c : pipeline.crossings)
        if (c.sync_type == SyncType::TwoFF) foundTwoFF = true;
    CHECK(foundTwoFF);
}

TEST_CASE("CDC SyncVerifier: multi-fanin dest blocks TwoFF",
          "[cdc][sync][multi_fanin]") {
    // Pillar 3: the relaxation accepts cross-name fanin only when
    // `fanin.size() <= 1`. If the dest FF reads two signals in
    // its always_ff body, it is NOT a single sync stage and
    // findNextFF must reject it.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module multi_fanin (input logic ca, cb, rstn, d, e);
            logic q_a, q_e, sync1, sync2;
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) q_a <= 1'b0; else q_a <= d;
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) q_e <= 1'b0; else q_e <= e;
            // sync1 has TWO fanin (q_a from src + q_e from same dst
            // domain) -- this is NOT a clean 2-FF chain.
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) sync1 <= 1'b0; else sync1 <= q_a | q_e;
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) sync2 <= 1'b0; else sync2 <= sync1;
        endmodule
    )", "cdc_multi_fanin");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // The q_a -> sync1 edge must NOT be classified as TwoFF
    // because sync1's fanin contains both q_a and q_e.
    REQUIRE(!pipeline.crossings.empty());
    bool foundQaTwoFF = false;
    for (const auto& c : pipeline.crossings) {
        if (!isFlopChainSync(c.sync_type))
            continue; // two_ff, three_ff or n_ff
        if (c.source_signal.find("q_a") != std::string::npos)
            foundQaTwoFF = true;
    }
    CHECK_FALSE(foundQaTwoFF);
}

TEST_CASE("CDC SyncVerifier: 1-bit XOR self-feedback is NOT a TwoFF chain",
          "[cdc][sync][self_feedback]") {
    // Round 35 US-35F: the self-shift TwoFF heuristic at
    // sync_verifier.cpp:96-110 was over-eager. Any FF whose own
    // leaf appears in fanin_signals was classified as TwoFF, even
    // when the underlying RHS was XOR feedback (`q <= q ^ data`)
    // rather than a canonical shift-register concat. A 1-bit FF
    // can never be a multi-stage shift register, so width >= 2 is
    // a necessary structural condition for the self-shift idiom.
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module self_xor (input logic ca, cb, rstn, d);
            logic q_a, q_b;
            always_ff @(posedge ca or negedge rstn)
                if (!rstn) q_a <= 1'b0; else q_a <= d;
            // 1-bit XOR feedback: NOT a shift register, just
            // accumulator-style storage. fanin = {q_a, q_b}.
            always_ff @(posedge cb or negedge rstn)
                if (!rstn) q_b <= 1'b0; else q_b <= q_b ^ q_a;
        endmodule
    )", "cdc_self_xor");
    REQUIRE(compiled);

    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);

    // The q_a -> q_b edge must NOT be classified as TwoFF: q_b is
    // 1-bit and the self-shift heuristic should reject because no
    // 1-bit signal can host a shift-register chain.
    REQUIRE(!pipeline.crossings.empty());
    bool foundFalseTwoFF = false;
    for (const auto& c : pipeline.crossings) {
        if (isFlopChainSync(c.sync_type) && // two_ff, three_ff or n_ff
            c.source_signal.find("q_a") != std::string::npos)
            foundFalseTwoFF = true;
    }
    CHECK_FALSE(foundFalseTwoFF);
}

TEST_CASE("CDC SyncVerifier: using a first stage as an address is not a second data stage", "[cdc][sync][structural]") {
    for (const std::string statement : {"q <= data[s1];", "q <= bus[s1 +: 2];", "q[s1] <= data[0];"}) {
        INFO(statement);
        auto compiled = testutils::cdc::compileInlineSV(R"(
            module address(input logic clk_a, clk_b, d, input logic [7:0] bus, output logic [1:0] q);
                logic src, s1;
                logic [1:0] data;
                always_ff @(posedge clk_a) src <= d;
                always_ff @(posedge clk_b) begin
                    data <= bus[1:0];
                    s1 <= src;
        )" + statement + R"(
                end
            endmodule
        )",
                                                        "address");
        REQUIRE(compiled);
        FullPipeline pipeline;
        pipeline.run(*compiled.compilation);
        REQUIRE(pipeline.crossings.size() == 1);
        const auto& crossing = pipeline.crossings.front();
        CHECK(crossing.dest_signal == "address.s1");
        CHECK(crossing.category == ViolationCategory::Violation);
        CHECK(crossing.sync_type == SyncType::None);
        CHECK_FALSE(crossing.sync_stages);
    }
}

TEST_CASE("CDC SyncVerifier: XOR feedback is neither a shift nor a synchronized enable", "[cdc][sync][structural]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module accumulator(input logic clk_a, clk_b, d, output logic [1:0] q);
            logic src;
            always_ff @(posedge clk_a) src <= d;
            always_ff @(posedge clk_b) q <= q ^ {2{src}};
        endmodule
    )",
                                                    "accumulator");
    REQUIRE(compiled);
    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    REQUIRE(pipeline.crossings.size() == 1);
    CHECK(pipeline.crossings[0].sync_type == SyncType::None);
    CHECK(pipeline.crossings[0].category == ViolationCategory::Violation);
}

TEST_CASE("CDC SyncVerifier: a second input at capture does not prove a synchronized enable",
          "[cdc][sync][structural]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module merged(input logic clk_a, clk_b, din, mask, output logic q);
            logic src, s1;
            always_ff @(posedge clk_a) src <= din;
            always_ff @(posedge clk_b) begin
                s1 <= src ^ mask;
                q <= s1;
            end
        endmodule
    )",
                                                    "merged");
    REQUIRE(compiled);
    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    REQUIRE(pipeline.crossings.size() == 1);
    CHECK(pipeline.crossings[0].sync_type == SyncType::None);
    CHECK(pipeline.crossings[0].category == ViolationCategory::Violation);
}

TEST_CASE("CDC SyncVerifier: a copied register cannot synchronize its write enable or index",
          "[cdc][sync][structural]") {
    for (const std::string statement : {"if (src) s1 <= d;", "s1 <= bus[src];"}) {
        INFO(statement);
        auto compiled = testutils::cdc::compileInlineSV(R"(
            module controlled(input logic clk_a, clk_b, d, input logic [1:0] bus, output logic q);
                logic src, s1;
                always_ff @(posedge clk_a) src <= d;
                always_ff @(posedge clk_b) begin
        )" + statement + R"(
                    q <= s1;
                end
            endmodule
        )",
                                                        "controlled");
        REQUIRE(compiled);
        FullPipeline pipeline;
        pipeline.run(*compiled.compilation);
        REQUIRE(pipeline.crossings.size() == 1);
        CHECK(pipeline.crossings[0].category == ViolationCategory::Violation);
        CHECK(pipeline.crossings[0].sync_type == SyncType::None);
    }
}

TEST_CASE("CDC SyncVerifier: handshake names cannot hide fanout or unrelated chains", "[cdc][sync][structural]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
        module pairs(input logic clk_a, clk_b, a, b, c, output logic q, aux, seen, status);
            logic frequency, packet, s1, rx1;
            logic req, req1, req2, ack, ack1, ack2;
            always_ff @(posedge clk_a) begin
                frequency <= a;
                rx1 <= packet;
                seen <= rx1;
                req <= b;
                ack1 <= ack;
                ack2 <= ack1;
            end
            always_ff @(posedge clk_b) begin
                packet <= c;
                s1 <= frequency;
                q <= s1;
                aux <= s1;
                req1 <= req;
                req2 <= req1;
                ack <= req2;
            end
            assign status = ack2;
        endmodule
    )",
                                                    "pairs");
    REQUIRE(compiled);
    FullPipeline pipeline;
    pipeline.run(*compiled.compilation);
    REQUIRE(pipeline.crossings.size() == 4);
    for (const auto& crossing : pipeline.crossings) {
        INFO(crossing.source_signal);
        if (crossing.source_signal == "pairs.req" || crossing.source_signal == "pairs.ack") {
            CHECK(crossing.sync_type == SyncType::Handshake);
        } else {
            CHECK(crossing.sync_type == SyncType::TwoFF);
            if (crossing.source_signal == "pairs.frequency") {
                CHECK(crossing.category == ViolationCategory::Caution);
                CHECK(crossing.rule == "Ac_cdc05");
            }
        }
    }
}

TEST_CASE("CDC SyncVerifier: a bus name does not establish a handshake", "[cdc][sync][structural]") {
    for (const std::string name : {"packet", "frequency", "req_bus"}) {
        INFO(name);
        auto compiled = testutils::cdc::compileInlineSV(
            "module bus_sync(input logic clk_a, clk_b, input logic [7:0] d, output logic [7:0] q);"
            "logic [7:0] stage, " +
                name + "; always_ff @(posedge clk_a) " + name +
                " <= d; always_ff @(posedge clk_b) begin stage <= " + name + "; q <= stage; end endmodule",
            "bus_sync");
        REQUIRE(compiled);
        FullPipeline pipeline;
        pipeline.run(*compiled.compilation);
        REQUIRE(pipeline.crossings.size() == 1);
        CHECK(pipeline.crossings[0].category == ViolationCategory::Caution);
        CHECK(pipeline.crossings[0].rule == "Ac_cdc04");
    }
}
