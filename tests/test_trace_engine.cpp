#include <catch2/catch_test_macros.hpp>
#include "ConnectionExtractor.h"
#include "TraceEngine.h"
#include "TestUtils.h"

#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>

using namespace connect;
using slang::ast::ArgumentDirection;
using testutils::makePort;

static ConnectionGraph makeTraceTestGraph() {
    ConnectionGraph graph;
    graph.topModule = "soc_top";

    // Hop 0: cpu.o_addr [32b] -> bus.i_addr [32b]
    PortInfo cpu_out = makePort("soc_top.u_cpu", "o_addr", ArgumentDirection::Out, 32);
    PortInfo bus_in  = makePort("soc_top.u_bus", "i_addr", ArgumentDirection::In, 32);

    // Hop 1: bus.o_mem_addr [24b] -> mem.i_addr [24b]
    PortInfo bus_out = makePort("soc_top.u_bus", "o_mem_addr", ArgumentDirection::Out, 24);
    PortInfo mem_in  = makePort("soc_top.u_mem", "i_addr", ArgumentDirection::In, 24);

    graph.connections.push_back({cpu_out, bus_in});
    graph.connections.push_back({bus_out, mem_in});
    graph.allPorts = {cpu_out, bus_in, bus_out, mem_in};
    return graph;
}

TEST_CASE("TraceEngine fan-out traces through chain", "[TraceEngine]") {
    auto graph = makeTraceTestGraph();
    TraceEngine engine(graph);

    auto hops = engine.traceFanOut("soc_top.u_cpu.o_addr");

    REQUIRE(hops.size() == 2);

    // Depth 0: cpu -> bus
    CHECK(hops[0].depth == 0);
    CHECK(hops[0].connection.source.fullPath() == "soc_top.u_cpu.o_addr");
    CHECK(hops[0].connection.dest.fullPath() == "soc_top.u_bus.i_addr");

    // Depth 1: bus -> mem
    CHECK(hops[1].depth == 1);
    CHECK(hops[1].connection.source.fullPath() == "soc_top.u_bus.o_mem_addr");
    CHECK(hops[1].connection.dest.fullPath() == "soc_top.u_mem.i_addr");
}

TEST_CASE("TraceEngine fan-in traces back to source", "[TraceEngine]") {
    auto graph = makeTraceTestGraph();
    TraceEngine engine(graph);

    auto hops = engine.traceFanIn("soc_top.u_mem.i_addr");

    REQUIRE(hops.size() == 2);

    // Depth 0: bus -> mem (the connection reaching mem)
    CHECK(hops[0].depth == 0);
    CHECK(hops[0].connection.dest.fullPath() == "soc_top.u_mem.i_addr");
    CHECK(hops[0].connection.source.fullPath() == "soc_top.u_bus.o_mem_addr");

    // Depth 1: cpu -> bus (the connection reaching bus)
    CHECK(hops[1].depth == 1);
    CHECK(hops[1].connection.dest.fullPath() == "soc_top.u_bus.i_addr");
    CHECK(hops[1].connection.source.fullPath() == "soc_top.u_cpu.o_addr");
}

TEST_CASE("TraceEngine glob pattern matching works", "[TraceEngine]") {
    auto graph = makeTraceTestGraph();
    TraceEngine engine(graph);

    // Wildcard prefix
    auto hops = engine.traceFanOut("*.u_cpu.o_addr");
    REQUIRE(hops.size() == 2);
    CHECK(hops[0].connection.source.fullPath() == "soc_top.u_cpu.o_addr");

    // Wildcard suffix — all ports of u_cpu (only o_addr is a source)
    auto hops2 = engine.traceFanOut("soc_top.u_cpu.*");
    REQUIRE(hops2.size() == 2);
    CHECK(hops2[0].connection.source.fullPath() == "soc_top.u_cpu.o_addr");
}

TEST_CASE("TraceEngine nonexistent signal returns empty", "[TraceEngine]") {
    auto graph = makeTraceTestGraph();
    TraceEngine engine(graph);

    auto hops = engine.traceFanOut("soc_top.u_nonexistent.o_data");
    CHECK(hops.empty());

    auto hops2 = engine.traceFanIn("soc_top.u_nonexistent.i_data");
    CHECK(hops2.empty());
}

TEST_CASE("TraceEngine maxDepth limits traversal", "[TraceEngine]") {
    auto graph = makeTraceTestGraph();
    TraceEngine engine(graph);

    // With maxDepth=0, only the initial matches (depth 0)
    auto hops = engine.traceFanOut("soc_top.u_cpu.o_addr", 0);
    REQUIRE(hops.size() == 1);
    CHECK(hops[0].depth == 0);
}

TEST_CASE("TraceEngine cycle detection prevents infinite loops", "[TraceEngine]") {
    ConnectionGraph graph;
    graph.topModule = "top";

    // Create a cycle: a -> b -> a
    PortInfo a_out = makePort("top.a", "o_data", ArgumentDirection::Out, 8);
    PortInfo b_in  = makePort("top.b", "i_data", ArgumentDirection::In, 8);
    PortInfo b_out = makePort("top.b", "o_data", ArgumentDirection::Out, 8);
    PortInfo a_in  = makePort("top.a", "i_data", ArgumentDirection::In, 8);

    graph.connections.push_back({a_out, b_in});
    graph.connections.push_back({b_out, a_in});
    graph.allPorts = {a_out, b_in, b_out, a_in};

    TraceEngine engine(graph);

    auto hops = engine.traceFanOut("top.a.o_data");
    // Should find a->b and b->a, but not loop forever
    REQUIRE(hops.size() == 2);
    CHECK(hops[0].connection.source.fullPath() == "top.a.o_data");
    CHECK(hops[1].connection.source.fullPath() == "top.b.o_data");
}

TEST_CASE("TraceEngine fan-out branching diamond graph", "[TraceEngine]") {
    ConnectionGraph graph;
    graph.topModule = "top";

    // A -> B
    PortInfo a_out = makePort("top.a", "o_data", ArgumentDirection::Out, 8);
    PortInfo b_in  = makePort("top.b", "i_data", ArgumentDirection::In, 8);
    // B -> C
    PortInfo b_out1 = makePort("top.b", "o_left", ArgumentDirection::Out, 8);
    PortInfo c_in   = makePort("top.c", "i_data", ArgumentDirection::In, 8);
    // B -> D
    PortInfo b_out2 = makePort("top.b", "o_right", ArgumentDirection::Out, 8);
    PortInfo d_in   = makePort("top.d", "i_data", ArgumentDirection::In, 8);

    graph.connections.push_back({a_out, b_in});
    graph.connections.push_back({b_out1, c_in});
    graph.connections.push_back({b_out2, d_in});
    graph.allPorts = {a_out, b_in, b_out1, c_in, b_out2, d_in};

    TraceEngine engine(graph);
    auto hops = engine.traceFanOut("top.a.o_data");

    REQUIRE(hops.size() == 3);

    // Depth 0: A -> B
    CHECK(hops[0].depth == 0);
    CHECK(hops[0].connection.source.fullPath() == "top.a.o_data");
    CHECK(hops[0].connection.dest.fullPath() == "top.b.i_data");

    // Depth 1: B -> C and B -> D (order may vary, check both present)
    CHECK(hops[1].depth == 1);
    CHECK(hops[2].depth == 1);

    std::set<std::string> depth1Dests;
    depth1Dests.insert(hops[1].connection.dest.fullPath());
    depth1Dests.insert(hops[2].connection.dest.fullPath());
    CHECK(depth1Dests.count("top.c.i_data") == 1);
    CHECK(depth1Dests.count("top.d.i_data") == 1);
}

TEST_CASE("TraceEngine formatTrace fan-in direction", "[TraceEngine]") {
    auto graph = makeTraceTestGraph();
    TraceEngine engine(graph);

    auto hops = engine.traceFanIn("soc_top.u_mem.i_addr");
    std::string output = TraceEngine::formatTrace(hops, "soc_top.u_mem.i_addr", false);

    CHECK(output.find("Fan-In Trace") != std::string::npos);
    CHECK(output.find("<-") != std::string::npos);
    // Fan-in should NOT use "->" arrows
    // (the "->" substring can appear in width mismatch annotations like "32b→16b",
    //  but the plain ASCII " -> " with spaces should not)
    CHECK(output.find(" -> ") == std::string::npos);
}

TEST_CASE("TraceEngine formatTrace empty hops", "[TraceEngine]") {
    std::vector<TraceHop> empty;
    std::string output = TraceEngine::formatTrace(empty, "nonexistent", true);

    CHECK(output.find("no connections found") != std::string::npos);
}

TEST_CASE("TraceEngine formatTrace width mismatch annotation", "[TraceEngine]") {
    // Create a single hop where source width != dest width
    ConnectionGraph graph;
    graph.topModule = "top";

    PortInfo src = makePort("top.a", "o_data", ArgumentDirection::Out, 32);
    PortInfo dst = makePort("top.b", "i_data", ArgumentDirection::In, 16);

    graph.connections.push_back({src, dst});
    graph.allPorts = {src, dst};

    TraceEngine engine(graph);
    auto hops = engine.traceFanOut("top.a.o_data");
    REQUIRE(hops.size() == 1);

    std::string output = TraceEngine::formatTrace(hops, "top.a.o_data", true);

    // Warning symbol (UTF-8 for U+26A0)
    CHECK(output.find("\xe2\x9a\xa0") != std::string::npos);
    // Width info
    CHECK(output.find("32b") != std::string::npos);
    CHECK(output.find("16b") != std::string::npos);
}

TEST_CASE("TraceEngine glob wildcard matches all output ports", "[TraceEngine]") {
    ConnectionGraph graph;
    graph.topModule = "soc_top";

    // cpu has two output ports going to different destinations
    PortInfo cpu_out1 = makePort("soc_top.u_cpu", "o_addr", ArgumentDirection::Out, 32);
    PortInfo bus_in1  = makePort("soc_top.u_bus", "i_addr", ArgumentDirection::In, 32);
    PortInfo cpu_out2 = makePort("soc_top.u_cpu", "o_data", ArgumentDirection::Out, 16);
    PortInfo mem_in   = makePort("soc_top.u_mem", "i_data", ArgumentDirection::In, 16);

    graph.connections.push_back({cpu_out1, bus_in1});
    graph.connections.push_back({cpu_out2, mem_in});
    graph.allPorts = {cpu_out1, bus_in1, cpu_out2, mem_in};

    TraceEngine engine(graph);
    auto hops = engine.traceFanOut("soc_top.u_cpu.*");

    // Should match both output ports of u_cpu as seeds
    REQUIRE(hops.size() >= 2);

    std::set<std::string> sources;
    for (const auto& h : hops) {
        if (h.depth == 0) sources.insert(h.connection.source.fullPath());
    }
    CHECK(sources.count("soc_top.u_cpu.o_addr") == 1);
    CHECK(sources.count("soc_top.u_cpu.o_data") == 1);
}

TEST_CASE("TraceEngine formatTrace produces correct output", "[TraceEngine]") {
    auto graph = makeTraceTestGraph();
    TraceEngine engine(graph);

    auto hops = engine.traceFanOut("soc_top.u_cpu.o_addr");
    std::string output = TraceEngine::formatTrace(hops, "soc_top.u_cpu.o_addr", true);

    // Check header
    CHECK(output.find("Fan-Out Trace") != std::string::npos);
    CHECK(output.find("soc_top.u_cpu.o_addr") != std::string::npos);

    // Check arrow direction (fan-out uses ->)
    CHECK(output.find("->") != std::string::npos);

    // Check width mismatch warning (32b source through 24b dest chain)
    CHECK(output.find("32b") != std::string::npos);
    CHECK(output.find("24b") != std::string::npos);
}

namespace {
ConnectionGraph extractTracePortDeps() {
    auto compiled = testutils::compileFile("sv/trace_port_deps.sv");
    REQUIRE(static_cast<bool>(compiled));
    ConnectionExtractor extractor(*compiled.compilation, "trace_port_deps");
    extractor.setRecordPortDependencies(true);
    return extractor.extract();
}

// The input port paths an output port path may depend on; nullopt when unknown.
std::optional<std::set<std::string>> dependsOn(const ConnectionGraph& graph, const std::string& output) {
    const auto dot = output.rfind('.');
    const auto inst = graph.portDependencies.find(output.substr(0, dot));
    if (inst == graph.portDependencies.end())
        return std::nullopt;
    const auto out = inst->second.outputs.find(output.substr(dot + 1));
    if (out == inst->second.outputs.end())
        return std::nullopt;
    std::set<std::string> inputs;
    for (const auto& [name, bit] : inst->second.inputBit)
        if (out->second[bit / 64] >> (bit % 64) & 1)
            inputs.insert(inst->first + "." + name);
    return inputs;
}

std::vector<std::string> fanOutLines(const ConnectionGraph& graph, const std::string& pattern) {
    std::vector<std::string> lines;
    for (const auto& hop : TraceEngine(graph).traceFanOut(pattern))
        lines.push_back(std::string(static_cast<size_t>(hop.depth) * 2, ' ') + hop.connection.source.fullPath() +
                        " -> " + hop.connection.dest.fullPath());
    return lines;
}
} // namespace

TEST_CASE("Extractor records which inputs each output can depend on", "[TraceEngine][N3]") {
    const auto graph = extractTracePortDeps();
    auto inputsOf = [&](const std::string& output) {
        const auto inputs = dependsOn(graph, "trace_port_deps." + output);
        REQUIRE(inputs);
        return *inputs;
    };
    using Set = std::set<std::string>;
    CHECK(inputsOf("u_mid.o_b1") == Set{"trace_port_deps.u_mid.i_a"});
    CHECK(inputsOf("u_mid.o_b2") == Set{"trace_port_deps.u_mid.i_b"});
    CHECK(inputsOf("u_reg.o_b1").count("trace_port_deps.u_reg.i_a") == 1);
    CHECK(inputsOf("u_reg.o_b1").count("trace_port_deps.u_reg.i_b") == 0);
    CHECK(inputsOf("u_reg.o_b2") == Set{"trace_port_deps.u_reg.i_b"});
    CHECK(inputsOf("u_wrap.u_in.o_y") == Set{"trace_port_deps.u_wrap.u_in.i_x"});
    CHECK(inputsOf("u_wrap.o_a") == Set{"trace_port_deps.u_wrap.i_a"});
    CHECK(inputsOf("u_wrap.o_b") == Set{"trace_port_deps.u_wrap.i_b"});
    CHECK(inputsOf("u_src.o_a").empty());
    // Not modeled (gate primitive): unknown, so the trace follows them.
    CHECK_FALSE(dependsOn(graph, "trace_port_deps.u_prim.o_a"));
    CHECK_FALSE(dependsOn(graph, "trace_port_deps.u_prim.o_b"));
    // A net a child drives through an inout is not fully modeled.
    CHECK_FALSE(dependsOn(graph, "trace_port_deps.u_iow.o_a"));
    // The module's own inout, written from i_a inside (a pad loopback).
    CHECK(inputsOf("u_iox.o_a") == Set{"trace_port_deps.u_iox.i_a", "trace_port_deps.u_iox.io_x"});
    // Two child outputs with different input sets stay apart in the wrapper.
    CHECK(inputsOf("u_wmid.o_1") == Set{"trace_port_deps.u_wmid.i_a"});
    CHECK(inputsOf("u_wmid.o_2") == Set{"trace_port_deps.u_wmid.i_b"});
}

TEST_CASE("TraceEngine fan-out follows only outputs that depend on the reached input", "[TraceEngine][N3]") {
    const auto graph = extractTracePortDeps();
    const auto lines = fanOutLines(graph, "*.u_src.o_a");
    auto has = [&](const std::string& line) { return std::find(lines.begin(), lines.end(), line) != lines.end(); };
    CHECK(has("  trace_port_deps.u_mid.o_b1 -> trace_port_deps.u_m1.i_x"));
    CHECK_FALSE(has("  trace_port_deps.u_mid.o_b2 -> trace_port_deps.u_m2.i_x"));
    CHECK(has("  trace_port_deps.u_reg.o_b1 -> trace_port_deps.u_r1.i_x"));
    CHECK_FALSE(has("  trace_port_deps.u_reg.o_b2 -> trace_port_deps.u_r2.i_x"));
    CHECK(has("  trace_port_deps.u_wrap.o_a -> trace_port_deps.u_w1.i_x"));
    CHECK_FALSE(has("  trace_port_deps.u_wrap.o_b -> trace_port_deps.u_w2.i_x"));
    CHECK(has("  trace_port_deps.u_prim.o_a -> trace_port_deps.u_p1.i_x"));
    CHECK(has("  trace_port_deps.u_prim.o_b -> trace_port_deps.u_p2.i_x"));
    CHECK(has("  trace_port_deps.u_iox.o_a -> trace_port_deps.u_ix.i_x"));

    // Fan-in from u_r2 goes back through u_reg.i_b only, not i_a or clk.
    std::set<std::string> fanIn;
    for (const auto& hop : TraceEngine(graph).traceFanIn("trace_port_deps.u_r2.i_x"))
        fanIn.insert(hop.connection.dest.fullPath());
    CHECK(fanIn == std::set<std::string>{"trace_port_deps.u_r2.i_x", "trace_port_deps.u_reg.i_b"});
    fanIn.clear();
    for (const auto& hop : TraceEngine(graph).traceFanIn("trace_port_deps.u_ix.i_x"))
        fanIn.insert(hop.connection.dest.fullPath());
    CHECK(fanIn.count("trace_port_deps.u_iox.i_a") == 1);
}

TEST_CASE("TraceEngine lists each hop right after the hop that reached it", "[TraceEngine][N3]") {
    ConnectionGraph graph;
    graph.topModule = "top";
    const auto aOut = makePort("top.a", "o_x", ArgumentDirection::Out);
    const auto bIn = makePort("top.b", "i_x", ArgumentDirection::In);
    const auto bOut = makePort("top.b", "o_y", ArgumentDirection::Out);
    const auto cIn = makePort("top.c", "i_y", ArgumentDirection::In);
    const auto dIn = makePort("top.d", "i_x", ArgumentDirection::In);
    // a.o_x feeds b and d; b's output is connected first, before a -> d.
    graph.connections = {{bOut, cIn}, {aOut, bIn}, {aOut, dIn}};
    graph.allPorts = {aOut, bIn, bOut, cIn, dIn};

    CHECK(fanOutLines(graph, "top.a.o_x") == std::vector<std::string>{
                                                 "top.a.o_x -> top.b.i_x",
                                                 "  top.b.o_y -> top.c.i_y",
                                                 "top.a.o_x -> top.d.i_x",
                                             });
}

TEST_CASE("Port dependence summaries of a wide always_comb stay small", "[TraceEngine][M2]") {
    // One always_comb writes every output, so each of the kPorts outputs can
    // depend on all kPorts inputs, in the module and again in its wrapper.
    // Storing that as per-pair path strings took ~250 MB at this size; bit
    // sets take kPorts * kPorts / 8 bytes per instance.
    constexpr int kPorts = 1200;
    std::string ports;
    for (int k = 0; k < kPorts; ++k)
        ports += (k ? ", " : "") + std::string("input logic i_") + std::to_string(k);
    for (int k = 0; k < kPorts; ++k)
        ports += ", output logic o_" + std::to_string(k);
    std::string sv = "module tpd_wide(" + ports + ");\n  always_comb begin\n";
    for (int k = 0; k < kPorts; ++k)
        sv += "    o_" + std::to_string(k) + " = i_" + std::to_string(k) + " ^ i_" +
              std::to_string((k * 7 + 1) % kPorts) + ";\n";
    sv += "  end\nendmodule\nmodule tpd_wrap_wide(" + ports + ");\n  tpd_wide u_wide(.*);\nendmodule\n";
    sv += "module tpd_wide_top(input logic [" + std::to_string(kPorts - 1) + ":0] d, output logic [" +
          std::to_string(kPorts - 1) + ":0] q);\n  tpd_wrap_wide u_wrap(";
    for (int k = 0; k < kPorts; ++k)
        sv += (k ? ", " : "") + std::string(".i_") + std::to_string(k) + "(d[" + std::to_string(k) + "])";
    for (int k = 0; k < kPorts; ++k)
        sv += ", .o_" + std::to_string(k) + "(q[" + std::to_string(k) + "])";
    sv += ");\nendmodule\n";

    const auto dir = std::filesystem::temp_directory_path() / ("svlens_trace_wide_" + std::to_string(::getpid()));
    std::filesystem::create_directories(dir);
    const auto path = (dir / "wide.sv").string();
    std::ofstream(path) << sv;
    auto compiled = testutils::compileFile(path);
    std::filesystem::remove_all(dir);
    REQUIRE(static_cast<bool>(compiled));

    rusage before{};
    rusage after{};
    getrusage(RUSAGE_SELF, &before);
    ConnectionExtractor extractor(*compiled.compilation, "tpd_wide_top");
    extractor.setRecordPortDependencies(true);
    const auto graph = extractor.extract();
    getrusage(RUSAGE_SELF, &after);
    // Peak resident growth (ctest runs each test case in its own process).
#ifdef __APPLE__
    constexpr long kBytesPerUnit = 1; // ru_maxrss is in bytes on macOS
#else
    constexpr long kBytesPerUnit = 1024; // and in KB on Linux
#endif
    const long growthKb = (after.ru_maxrss - before.ru_maxrss) * kBytesPerUnit / 1024;
    INFO("peak growth KB " << growthKb);
#if defined(__SANITIZE_ADDRESS__)
    constexpr bool kAsan = true; // shadow memory and quarantine inflate the peak
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
    constexpr bool kAsan = true;
#else
    constexpr bool kAsan = false;
#endif
#else
    constexpr bool kAsan = false;
#endif
    if (!kAsan)
        CHECK(growthKb < 64 * 1024);
    CHECK(graph.portDependencies.size() == 2);
    // Every output of the one always_comb, and of the wrapper through it, can
    // depend on every input.
    for (const auto* output : {"tpd_wide_top.u_wrap.u_wide.o_5", "tpd_wide_top.u_wrap.o_5"}) {
        INFO(output);
        const auto inputs = dependsOn(graph, output);
        REQUIRE(inputs);
        CHECK(inputs->size() == static_cast<size_t>(kPorts));
    }
}

TEST_CASE("TraceEngine keeps disjoint packed fields separate across a port", "[TraceEngine][lanes]") {
    auto compiled = testutils::compileFile("sv/trace_lane_split.sv");
    REQUIRE(static_cast<bool>(compiled));
    ConnectionExtractor extractor(*compiled.compilation, "trace_lane_split");
    extractor.setRecordPortDependencies(true);
    const auto graph = extractor.extract();
    TraceEngine engine(graph);
    const auto out = TraceEngine::formatTrace(engine.traceFanOut("*.u.d"), "*.u.d", true);
    CHECK(out.find("m.lo") != std::string::npos);
    CHECK(out.find("kh.d") == std::string::npos);
    CHECK(out.find("⚠") == std::string::npos);

    const auto in = TraceEngine::formatTrace(engine.traceFanIn("*.kh.d"), "*.kh.d", false);
    CHECK(in.find("m.i") != std::string::npos);
    CHECK(in.find(".h.d") != std::string::npos);
    CHECK(in.find(".u.d") == std::string::npos);
    CHECK(in.find("⚠") == std::string::npos);
}

TEST_CASE("TraceEngine propagates a slice through a full bus and a struct copy", "[TraceEngine][lanes]") {
    auto compiled = testutils::compileFile("sv/trace_lane_split.sv");
    REQUIRE(static_cast<bool>(compiled));
    ConnectionExtractor extractor(*compiled.compilation, "trace_copy_chain");
    extractor.setRecordPortDependencies(true);
    const auto graph = extractor.extract();
    TraceEngine engine(graph);
    const auto out = TraceEngine::formatTrace(engine.traceFanOut("*.u.d"), "*.u.d", true);
    CHECK(out.find("p.o[3:0]") != std::string::npos);
    CHECK(out.find("m.lo") != std::string::npos);
    CHECK(out.find("kh.d") == std::string::npos);
    const auto in = TraceEngine::formatTrace(engine.traceFanIn("*.kh.d"), "*.kh.d", false);
    CHECK(in.find("p.o[7:4]") != std::string::npos);
    CHECK(in.find(".h.d") != std::string::npos);
    CHECK(in.find(".u.d") == std::string::npos);
}

TEST_CASE("TraceEngine retains distinct slices of the same port pair", "[TraceEngine][lanes]") {
    ConnectionGraph graph;
    const auto src = makePort("t.src", "d", ArgumentDirection::Out, 8);
    const auto dst = makePort("t.dst", "d", ArgumentDirection::In, 8);
    for (const auto low : {0, 4, 0})
        graph.connections.push_back(
            {src, dst, ConnectionKind::Direct, BitRange{low, low + 3}, BitRange{4 - low, 7 - low}});
    CHECK(TraceEngine(graph).traceFanOut("t.src.d").size() == 2);
    CHECK(TraceEngine(graph).traceFanIn("t.dst.d").size() == 2);
}
