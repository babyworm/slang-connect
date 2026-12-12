#include <catch2/catch_test_macros.hpp>
#include "AnalysisEngine.h"
#include "ConnectionExtractor.h"
#include "TestUtils.h"
#include "UndrivenChecker.h"
#include "WidthChecker.h"

#include <fmt/format.h>

#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/ParameterSymbols.h>

#include <algorithm>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>

using namespace connect;
using testutils::compileFile;

TEST_CASE("Extractor: guarded binary constants retain real four-state influence", "[extractor][guard][four-state]") {
    auto result = compileFile("sv/guarded_selector_semantics.sv");
    REQUIRE(result);
    const slang::ast::InstanceSymbol* top = nullptr;
    for (const auto* instance : result.compilation->getRoot().topInstances) {
        if (instance->name == "guarded_selector_semantics")
            top = instance;
    }
    REQUIRE(top);
    auto parameter = [&](std::string_view name) -> const slang::ConstantValue& {
        for (const auto& member : top->body.members()) {
            if (member.kind == slang::ast::SymbolKind::Parameter && member.name == name)
                return member.as<slang::ast::ParameterSymbol>().getValue();
        }
        FAIL("missing semantic reference parameter");
        throw std::runtime_error("missing semantic reference parameter");
    };
    for (const auto* name : {"BinaryZero", "BinaryOne", "BinaryMax", "UnknownHighLowZero"}) {
        const auto& value = parameter(name);
        REQUIRE(value.isInteger());
        CHECK(value.integer().as<uint64_t>() == 0);
    }
    CHECK(parameter("MultipleOne").integer().as<uint64_t>() == 1);
    for (const auto* name : {"UnknownLow", "HighImpedanceLow", "UnknownHighLowOne"}) {
        const auto& value = parameter(name);
        REQUIRE(value.isInteger());
        CHECK(value.integer().hasUnknown());
    }

    ConnectionExtractor extractor(*result.compilation, "guarded_selector_semantics");
    const auto graph = extractor.extract();
    for (const auto* sink : {"u_single", "u_multiple"}) {
        bool found = false;
        for (const auto& connection : graph.connections) {
            if (connection.source.fullPath() != "guarded_selector_semantics.u_source.value_o" ||
                connection.dest.fullPath() != std::string("guarded_selector_semantics.") + sink + ".value_i")
                continue;
            CHECK(connection.kind == ConnectionKind::Approximate);
            if (connection.sourceBits && connection.destBits && connection.sourceBits->low == 0 &&
                connection.sourceBits->high == 0 && connection.destBits->low == 0 && connection.destBits->high == 0)
                found = true;
        }
        CHECK(found);
    }
}

TEST_CASE("Extractor: clean design has connections and all ports") {
    auto result = compileFile("sv/clean_design.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "clean_top");
    auto graph = extractor.extract();
    CHECK(graph.topModule == "clean_top");
    CHECK(graph.connections.size() >= 2);  // o_data->i_data, o_valid->i_valid
    CHECK(graph.allPorts.size() >= 4);     // 2 outputs + 2 inputs
}

TEST_CASE("Extractor: width mismatch captures port widths") {
    auto result = compileFile("sv/width_mismatch.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "width_mismatch_top");
    auto graph = extractor.extract();
    CHECK(!graph.allPorts.empty());
    bool found32 = false;
    for (auto& port : graph.allPorts) {
        if (port.portName == "o_data" && port.width == 32) found32 = true;
    }
    CHECK(found32);
}

TEST_CASE("Extractor: dangling output port is in allPorts") {
    auto result = compileFile("sv/dangling_output.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "dangling_top");
    auto graph = extractor.extract();
    bool foundDebug = false;
    for (auto& port : graph.allPorts) {
        if (port.portName == "o_debug") foundDebug = true;
    }
    CHECK(foundDebug);
}

TEST_CASE("Extractor: undriven input port is in allPorts") {
    auto result = compileFile("sv/undriven_input.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "undriven_top");
    auto graph = extractor.extract();
    bool foundConfig = false;
    for (auto& port : graph.allPorts) {
        if (port.portName == "i_config") foundConfig = true;
    }
    CHECK(foundConfig);
}

TEST_CASE("Extractor: member access and fixed concatenation preserve field positions") {
    auto result = compileFile("sv/member_access_and_concat.sv");
    REQUIRE(result);

    ConnectionExtractor extractor(*result.compilation, "member_concat_top");
    auto graph = extractor.extract();

    bool foundMemberAccessConnection = false;
    size_t aggregateEdges = 0;

    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() == "member_concat_top.u_prod.o_valid" &&
            conn.dest.fullPath() == "member_concat_top.u_cons.i_valid") {
            foundMemberAccessConnection = true;
            CHECK(conn.kind == ConnectionKind::Direct);
        }

        if (conn.dest.fullPath() == "member_concat_top.u_cons.i_bus") {
            aggregateEdges++;
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 3);
            const bool high = conn.source.portName == "o_hi";
            CHECK((high || conn.source.portName == "o_lo"));
            CHECK(conn.destBits->low == (high ? 4 : 0));
            CHECK(conn.destBits->high == (high ? 7 : 3));
        }
    }

    CHECK(foundMemberAccessConnection);
    CHECK(aggregateEdges == 2);

    WidthChecker checker;
    CHECK(checker.check(graph).empty());
}

TEST_CASE("Extractor: interface modport ports preserve a bus-level connection", "[extractor][interface][modport]") {
    auto result = compileFile("sv/interface_modport.sv");
    REQUIRE(result);

    ConnectionExtractor extractor(*result.compilation, "interface_modport");
    auto graph = extractor.extract();

    // With per-signal expansion, we should have per-signal connections
    // through the interface (data, valid from master->slave; ready from slave->master)
    REQUIRE(graph.connections.size() >= 1);
}

TEST_CASE("Extractor: scalar modport bridge follows assignment direction", "[extractor][interface][modport]") {
    auto result = compileFile("sv/interface_modport.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_modport_bridge");
    const auto graph = extractor.extract();

    auto hasEdge = [&](const std::string& source, const std::string& dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest)
                return true;
        }
        return false;
    };
    for (const auto& member : {"data", "valid"}) {
        const std::string signal(member);
        CHECK(
            hasEdge("interface_modport_bridge.u_prod.bus." + signal, "interface_modport_bridge.u_cons.bus." + signal));
        CHECK_FALSE(hasEdge("interface_modport_bridge.u_bridge.out_bus." + signal,
                            "interface_modport_bridge.u_bridge.in_bus." + signal));
    }
    CHECK(hasEdge("interface_modport_bridge.u_cons.bus.ready", "interface_modport_bridge.u_prod.bus.ready"));
    CHECK_FALSE(
        hasEdge("interface_modport_bridge.u_bridge.in_bus.ready", "interface_modport_bridge.u_bridge.out_bus.ready"));
}

TEST_CASE("Extractor: sole always_comb copy preserves direct lanes", "[extractor][procedural]") {
    auto result = compileFile("sv/procedural_glue.sv");
    REQUIRE(result);

    ConnectionExtractor extractor(*result.compilation, "procedural_glue_top");
    auto graph = extractor.extract();

    bool foundDirectProceduralConnection = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() == "procedural_glue_top.u_prod.o_data" &&
            conn.dest.fullPath() == "procedural_glue_top.u_cons.i_data") {
            foundDirectProceduralConnection = true;
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
        }
    }

    CHECK(foundDirectProceduralConnection);
}

TEST_CASE("Extractor: simple module port copies preserve a directed multi-stage path", "[extractor][ports]") {
    auto result = compileFile("sv/port_alias_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "port_alias_forward_top");
    const auto graph = extractor.extract();

    auto hasEdge = [&](const std::string& source, const std::string& dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest && conn.kind == ConnectionKind::Direct)
                return true;
        }
        return false;
    };
    CHECK(hasEdge("port_alias_forward_top.u_source.data_o", "port_alias_forward_top.u_sink.data_i"));
    CHECK_FALSE(hasEdge("port_alias_forward_top.u_unrelated.data_o", "port_alias_forward_top.u_sink.data_i"));
    CHECK_FALSE(hasEdge("port_alias_forward_top.u_glue0.data_o", "port_alias_forward_top.u_glue0.data_i"));
}

TEST_CASE("Extractor: a registered module output is not a combinational port copy", "[extractor][ports]") {
    auto result = compileFile("sv/port_alias_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "port_alias_registered_top");
    const auto graph = extractor.extract();

    bool sourceToRegister = false;
    bool registerToSink = false;
    for (const auto& conn : graph.connections) {
        sourceToRegister |= conn.source.fullPath() == "port_alias_registered_top.u_source.data_o" &&
                            conn.dest.fullPath() == "port_alias_registered_top.u_register.data_i";
        registerToSink |= conn.source.fullPath() == "port_alias_registered_top.u_register.data_o" &&
                          conn.dest.fullPath() == "port_alias_registered_top.u_sink.data_i";
        CHECK_FALSE((conn.source.fullPath() == "port_alias_registered_top.u_source.data_o" &&
                     conn.dest.fullPath() == "port_alias_registered_top.u_sink.data_i"));
    }
    CHECK(sourceToRegister);
    CHECK(registerToSink);
}

TEST_CASE("Extractor: same-scope FF does not alias data input to registered output", "[extractor][ports]") {
    auto result = compileFile("sv/port_alias_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "same_scope_ff_barrier_top");
    const auto graph = extractor.extract();

    for (const auto& conn : graph.connections) {
        CHECK_FALSE((conn.source.fullPath() == "same_scope_ff_barrier_top.u_source.data_o" &&
                     conn.dest.fullPath() == "same_scope_ff_barrier_top.u_sink.data_i"));
    }
}

TEST_CASE("Extractor: packed struct array fields preserve module-port lane orientation",
          "[extractor][ports][bit_flow]") {
    auto result = compileFile("sv/packed_struct_array_member_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "packed_struct_array_member_top");
    const auto graph = extractor.extract();
    const std::string top = "packed_struct_array_member_top.";

    auto findEdge = [&](const std::string& source, const std::string& dest) -> const Connection* {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == top + source && conn.dest.fullPath() == top + dest)
                return &conn;
        }
        return nullptr;
    };
    for (const auto& [source, dest] : {
             std::pair{"u_source0.data_o", "u_desc.u_sink0.data_i"},
             std::pair{"u_source1.data_o", "u_desc.u_sink1.data_i"},
             std::pair{"u_source0.data_o", "u_asc.u_sink1.data_i"},
             std::pair{"u_source1.data_o", "u_asc.u_sink0.data_i"},
         }) {
        const auto* edge = findEdge(source, dest);
        REQUIRE(edge);
        CHECK(edge->kind == ConnectionKind::Direct);
        REQUIRE(edge->sourceBits);
        REQUIRE(edge->destBits);
        CHECK(edge->sourceBits->low == 0);
        CHECK(edge->sourceBits->high == 7);
        CHECK(edge->destBits->low == 0);
        CHECK(edge->destBits->high == 7);
    }
    CHECK_FALSE(findEdge("u_source0.data_o", "u_desc.u_sink1.data_i"));
    CHECK_FALSE(findEdge("u_source1.data_o", "u_desc.u_sink0.data_i"));
    CHECK_FALSE(findEdge("u_source0.data_o", "u_asc.u_sink0.data_i"));
    CHECK_FALSE(findEdge("u_source1.data_o", "u_asc.u_sink1.data_i"));
    for (const auto& [source, dest] : {
             std::pair{"u_valid0.valid_o", "u_desc.u_vsink0.valid_i"},
             std::pair{"u_valid1.valid_o", "u_desc.u_vsink1.valid_i"},
             std::pair{"u_valid0.valid_o", "u_asc.u_vsink1.valid_i"},
             std::pair{"u_valid1.valid_o", "u_asc.u_vsink0.valid_i"},
         }) {
        const auto* edge = findEdge(source, dest);
        REQUIRE(edge);
        CHECK(edge->kind == ConnectionKind::Direct);
        REQUIRE(edge->sourceBits);
        REQUIRE(edge->destBits);
        CHECK(edge->sourceBits->low == 0);
        CHECK(edge->sourceBits->high == 0);
        CHECK(edge->destBits->low == 0);
        CHECK(edge->destBits->high == 0);
    }
    CHECK_FALSE(findEdge("u_valid0.valid_o", "u_desc.u_vsink1.valid_i"));
    CHECK_FALSE(findEdge("u_valid1.valid_o", "u_desc.u_vsink0.valid_i"));
    CHECK_FALSE(findEdge("u_valid0.valid_o", "u_asc.u_vsink0.valid_i"));
    CHECK_FALSE(findEdge("u_valid1.valid_o", "u_asc.u_vsink1.valid_i"));
    CHECK_FALSE(findEdge("u_source0.data_o", "u_desc.u_vsink0.valid_i"));
    CHECK_FALSE(findEdge("u_source1.data_o", "u_desc.u_vsink1.valid_i"));
    CHECK_FALSE(findEdge("u_valid0.valid_o", "u_desc.u_sink0.data_i"));
    CHECK_FALSE(findEdge("u_valid1.valid_o", "u_desc.u_sink1.data_i"));
}

TEST_CASE("Extractor: whole packed struct port joins its nested field lanes", "[extractor][ports][bit_flow]") {
    auto result = compileFile("sv/packed_struct_array_member_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "plain_struct_port_forward_top");
    const auto graph = extractor.extract();
    const std::string top = "plain_struct_port_forward_top.";
    bool data = false;
    bool high = false;
    bool low = false;
    bool bit = false;
    bool valid = false;
    for (const auto& conn : graph.connections) {
        const auto source = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        if (source == top + "u_data.data_o" && dest == top + "u_forward.u_data.data_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            data = true;
        }
        if (source == top + "u_valid.valid_o" && dest == top + "u_forward.u_valid.valid_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 0);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 0);
            valid = true;
        }
        if (source == top + "u_data.data_o" && dest == top + "u_forward.u_high.data_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 4);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 3);
            high = true;
        }
        if (source == top + "u_data.data_o" && dest == top + "u_forward.u_low.data_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 3);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 3);
            low = true;
        }
        if (source == top + "u_data.data_o" && dest == top + "u_forward.u_bit.valid_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 5);
            CHECK(conn.sourceBits->high == 5);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 0);
            bit = true;
        }
        CHECK_FALSE((source == top + "u_data.data_o" && dest == top + "u_forward.u_valid.valid_i"));
        CHECK_FALSE((source == top + "u_valid.valid_o" && dest == top + "u_forward.u_data.data_i"));
    }
    CHECK(data);
    CHECK(high);
    CHECK(low);
    CHECK(bit);
    CHECK(valid);
}

TEST_CASE("Extractor: ascending packed-struct field slices retain ordinal lanes", "[extractor][ports][bit_flow]") {
    auto result = compileFile("sv/packed_struct_array_member_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "plain_struct_ascending_top");
    const auto graph = extractor.extract();
    const std::string source = "plain_struct_ascending_top.u_data.data_o";
    const std::string base = "plain_struct_ascending_top.u_forward.";
    bool high = false;
    bool low = false;
    bool bit = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != source || !conn.sourceBits || !conn.destBits)
            continue;
        if (conn.dest.fullPath() == base + "u_high.data_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == 4);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 3);
            high = true;
        }
        if (conn.dest.fullPath() == base + "u_low.data_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 3);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 3);
            low = true;
        }
        if (conn.dest.fullPath() == base + "u_bit.valid_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == 5);
            CHECK(conn.sourceBits->high == 5);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 0);
            bit = true;
        }
    }
    CHECK(high);
    CHECK(low);
    CHECK(bit);
}

TEST_CASE("Extractor: runtime packed struct array member index cannot claim a direct lane",
          "[extractor][ports][bit_flow]") {
    auto result = compileFile("sv/packed_struct_array_member_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "packed_struct_array_member_dynamic_top");
    const auto graph = extractor.extract();
    CHECK(std::any_of(graph.allPorts.begin(), graph.allPorts.end(), [](const PortInfo& port) {
        return port.fullPath() == "packed_struct_array_member_dynamic_top.u_sink.data_i";
    }));
    bool source0 = false;
    bool source1 = false;
    bool selector = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() != "packed_struct_array_member_dynamic_top.u_sink.data_i")
            continue;
        CHECK(conn.kind == ConnectionKind::Approximate);
        CHECK(conn.source.fullPath() != "packed_struct_array_member_dynamic_top.u_valid0.valid_o");
        CHECK(conn.source.fullPath() != "packed_struct_array_member_dynamic_top.u_valid1.valid_o");
        if (conn.source.fullPath() == "packed_struct_array_member_dynamic_top.u_select.valid_o") {
            CHECK_FALSE(conn.sourceBits);
            CHECK_FALSE(conn.destBits);
            selector = true;
            continue;
        }
        if (conn.source.fullPath() != "packed_struct_array_member_dynamic_top.u_source0.data_o" &&
            conn.source.fullPath() != "packed_struct_array_member_dynamic_top.u_source1.data_o")
            continue;
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.sourceBits->low == 0);
        CHECK(conn.sourceBits->high == 7);
        CHECK(conn.destBits->low == 0);
        CHECK(conn.destBits->high == 7);
        source0 |= conn.source.fullPath() == "packed_struct_array_member_dynamic_top.u_source0.data_o";
        source1 |= conn.source.fullPath() == "packed_struct_array_member_dynamic_top.u_source1.data_o";
    }
    CHECK(source0);
    CHECK(source1);
    CHECK(selector);

    bool valid0 = false;
    bool valid1 = false;
    bool validSelector = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() != "packed_struct_array_member_dynamic_top.u_vsink.valid_i")
            continue;
        CHECK(conn.kind == ConnectionKind::Approximate);
        const auto source = conn.source.fullPath();
        CHECK(source != "packed_struct_array_member_dynamic_top.u_source0.data_o");
        CHECK(source != "packed_struct_array_member_dynamic_top.u_source1.data_o");
        if (source == "packed_struct_array_member_dynamic_top.u_select.valid_o") {
            CHECK_FALSE(conn.sourceBits);
            CHECK_FALSE(conn.destBits);
            validSelector = true;
            continue;
        }
        if (source != "packed_struct_array_member_dynamic_top.u_valid0.valid_o" &&
            source != "packed_struct_array_member_dynamic_top.u_valid1.valid_o")
            continue;
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.sourceBits->low == 0);
        CHECK(conn.sourceBits->high == 0);
        CHECK(conn.destBits->low == 0);
        CHECK(conn.destBits->high == 0);
        valid0 |= source == "packed_struct_array_member_dynamic_top.u_valid0.valid_o";
        valid1 |= source == "packed_struct_array_member_dynamic_top.u_valid1.valid_o";
    }
    CHECK(valid0);
    CHECK(valid1);
    CHECK(validSelector);
}

TEST_CASE("Extractor: nested packed struct array address reaches only its decoder lane",
          "[extractor][ports][bit_flow]") {
    auto result = compileFile("sv/packed_struct_array_member_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "packed_nested_struct_array_member_top");
    const auto graph = extractor.extract();
    const std::string top = "packed_nested_struct_array_member_top.";
    for (int source = 0; source < 2; ++source) {
        const auto sourcePath = top + "u_source" + std::to_string(source) + ".data_o";
        for (int lane = 0; lane < 2; ++lane) {
            const auto destPath = top + "u_forward.u_decode" + std::to_string(lane) + ".addr_i";
            bool found = false;
            for (const auto& conn : graph.connections) {
                if (conn.source.fullPath() != sourcePath || conn.dest.fullPath() != destPath)
                    continue;
                if (source != lane) {
                    FAIL("packed address crossed into the wrong decoder lane");
                }
                CHECK(conn.kind == ConnectionKind::Direct);
                REQUIRE(conn.sourceBits);
                REQUIRE(conn.destBits);
                CHECK(conn.sourceBits->low == 0);
                CHECK(conn.sourceBits->high == 7);
                CHECK(conn.destBits->low == 0);
                CHECK(conn.destBits->high == 7);
                found = true;
            }
            if (source == lane)
                CHECK(found);
        }
    }
}

TEST_CASE("Extractor: nested packed-struct array field slices keep their lane", "[extractor][ports][bit_flow]") {
    auto result = compileFile("sv/packed_struct_array_member_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "packed_nested_struct_array_member_top");
    const auto graph = extractor.extract();
    const std::string top = "packed_nested_struct_array_member_top.";
    bool high0 = false;
    bool low1 = false;
    for (const auto& conn : graph.connections) {
        const auto source = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        if (dest != top + "u_forward.u_high0.data_i" && dest != top + "u_forward.u_low1.data_i")
            continue;
        CHECK_FALSE((source == top + "u_source1.data_o" && dest == top + "u_forward.u_high0.data_i"));
        CHECK_FALSE((source == top + "u_source0.data_o" && dest == top + "u_forward.u_low1.data_i"));
        if (source == top + "u_source0.data_o" && dest == top + "u_forward.u_high0.data_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 4);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 3);
            high0 = true;
        }
        if (source == top + "u_source1.data_o" && dest == top + "u_forward.u_low1.data_i") {
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 3);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 3);
            low1 = true;
        }
    }
    CHECK(high0);
    CHECK(low1);
}

TEST_CASE("Extractor: runtime packed vector index retains both data candidates and its selector",
          "[extractor][ports][bit_flow]") {
    auto result = compileFile("sv/packed_struct_array_member_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "packed_vector_dynamic_top");
    const auto graph = extractor.extract();
    const std::string top = "packed_vector_dynamic_top.";
    bool source0 = false;
    bool source1 = false;
    bool selector = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() != top + "u_sink.data_i")
            continue;
        CHECK(conn.kind == ConnectionKind::Approximate);
        if (conn.source.fullPath() == top + "u_select.valid_o") {
            CHECK_FALSE(conn.sourceBits);
            CHECK_FALSE(conn.destBits);
            selector = true;
            continue;
        }
        if (conn.source.fullPath() != top + "u_source0.data_o" && conn.source.fullPath() != top + "u_source1.data_o")
            continue;
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.sourceBits->low == 0);
        CHECK(conn.sourceBits->high == 7);
        CHECK(conn.destBits->low == 0);
        CHECK(conn.destBits->high == 7);
        source0 |= conn.source.fullPath() == top + "u_source0.data_o";
        source1 |= conn.source.fullPath() == top + "u_source1.data_o";
    }
    CHECK(source0);
    CHECK(source1);
    CHECK(selector);
}

TEST_CASE("Extractor: runtime packed vector input-port expression retains candidates and control",
          "[extractor][ports][bit_flow]") {
    auto result = compileFile("sv/packed_struct_array_member_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "packed_vector_dynamic_port_top");
    const auto graph = extractor.extract();
    const std::string top = "packed_vector_dynamic_port_top.";
    bool source0 = false;
    bool source1 = false;
    bool selector = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() != top + "u_sink.data_i")
            continue;
        CHECK(conn.kind == ConnectionKind::Approximate);
        if (conn.source.fullPath() == top + "u_select.valid_o") {
            CHECK_FALSE(conn.sourceBits);
            CHECK_FALSE(conn.destBits);
            selector = true;
            continue;
        }
        if (conn.source.fullPath() != top + "u_source0.data_o" && conn.source.fullPath() != top + "u_source1.data_o")
            continue;
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.sourceBits->low == 0);
        CHECK(conn.sourceBits->high == 7);
        CHECK(conn.destBits->low == 0);
        CHECK(conn.destBits->high == 7);
        source0 |= conn.source.fullPath() == top + "u_source0.data_o";
        source1 |= conn.source.fullPath() == top + "u_source1.data_o";
    }
    CHECK(source0);
    CHECK(source1);
    CHECK(selector);
}

TEST_CASE("Extractor: runtime packed struct input ports keep data and valid candidates separate",
          "[extractor][ports][bit_flow]") {
    auto result = compileFile("sv/packed_struct_array_member_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "packed_struct_array_member_dynamic_top");
    const auto graph = extractor.extract();
    const std::string top = "packed_struct_array_member_dynamic_top.";
    std::set<std::string> dataSources;
    std::set<std::string> validSources;
    for (const auto& conn : graph.connections) {
        const auto source = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        if (dest != top + "u_port_sink.data_i" && dest != top + "u_port_vsink.valid_i")
            continue;
        CHECK(conn.kind == ConnectionKind::Approximate);
        if (source == top + "u_select.valid_o") {
            CHECK_FALSE(conn.sourceBits);
            CHECK_FALSE(conn.destBits);
            (dest == top + "u_port_sink.data_i" ? dataSources : validSources).insert(source);
            continue;
        }
        if (!conn.sourceBits || !conn.destBits)
            continue;
        if (dest == top + "u_port_sink.data_i") {
            CHECK((source == top + "u_source0.data_o" || source == top + "u_source1.data_o"));
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            dataSources.insert(source);
        } else {
            CHECK((source == top + "u_valid0.valid_o" || source == top + "u_valid1.valid_o"));
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 0);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 0);
            validSources.insert(source);
        }
    }
    CHECK(dataSources ==
          std::set<std::string>{top + "u_source0.data_o", top + "u_source1.data_o", top + "u_select.valid_o"});
    CHECK(validSources ==
          std::set<std::string>{top + "u_valid0.valid_o", top + "u_valid1.valid_o", top + "u_select.valid_o"});
}

TEST_CASE("Extractor: sole unconditional combinational assignment preserves direct lanes",
          "[extractor][procedural][slice]") {
    auto result = compileFile("sv/procedural_exact_glue.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "procedural_exact_glue");
    const auto graph = extractor.extract();

    const std::string source = "procedural_exact_glue.u_source.data_o";
    auto hasConnection = [&](const std::string& dest, ConnectionKind kind, int64_t sourceLow, int64_t sourceHigh,
                             int64_t destLow, int64_t destHigh) {
        return std::any_of(graph.connections.begin(), graph.connections.end(), [&](const Connection& conn) {
            return conn.source.fullPath() == source && conn.dest.fullPath() == dest && conn.kind == kind &&
                   conn.sourceBits && conn.destBits && conn.sourceBits->low == sourceLow &&
                   conn.sourceBits->high == sourceHigh && conn.destBits->low == destLow &&
                   conn.destBits->high == destHigh;
        });
    };
    const std::string top = "procedural_exact_glue.";
    CHECK(hasConnection(top + "u_whole.data_i", ConnectionKind::Direct, 0, 7, 0, 7));
    CHECK(hasConnection(top + "u_high.data_i", ConnectionKind::Direct, 4, 7, 0, 3));

    bool coarseExact = false;
    bool legacyApproximate = false;
    bool overwrittenApproximate = false;
    bool conditionalApproximate = false;
    bool compoundApproximate = false;
    bool unsafeExact = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != source)
            continue;
        const auto dest = conn.dest.fullPath();
        if (dest == top + "u_whole.data_i" || dest == top + "u_high.data_i")
            coarseExact |= conn.kind == ConnectionKind::Approximate || !conn.sourceBits || !conn.destBits;
        if (dest == top + "u_low.data_i") {
            legacyApproximate |= conn.kind == ConnectionKind::Approximate;
            unsafeExact |= conn.kind == ConnectionKind::Direct;
        }
        if (dest == top + "u_overwritten.data_i") {
            overwrittenApproximate |= conn.kind == ConnectionKind::Approximate;
            unsafeExact |= conn.kind == ConnectionKind::Direct;
        }
        if (dest == top + "u_conditional.data_i") {
            conditionalApproximate |= conn.kind == ConnectionKind::Approximate;
            unsafeExact |= conn.kind == ConnectionKind::Direct;
        }
        if (dest == top + "u_compound.data_i") {
            compoundApproximate |= conn.kind == ConnectionKind::Approximate;
            unsafeExact |= conn.kind == ConnectionKind::Direct;
        }
    }
    CHECK_FALSE(coarseExact);
    CHECK(legacyApproximate);
    CHECK(overwrittenApproximate);
    CHECK(conditionalApproximate);
    CHECK(compoundApproximate);
    CHECK_FALSE(unsafeExact);
}

TEST_CASE("Extractor: procedural mux dependencies stay directed", "[extractor][procedural][mux]") {
    auto result = compileFile("sv/procedural_mux_glue.sv");
    REQUIRE(result);

    ConnectionExtractor extractor(*result.compilation, "procedural_mux_glue_top");
    auto graph = extractor.extract();

    auto hasEdge = [&](std::string_view source, std::string_view dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest) {
                CHECK(conn.kind == ConnectionKind::Approximate);
                return true;
            }
        }
        return false;
    };

    for (auto sink : {"u_mux", "u_case", "u_ternary", "u_legacy"}) {
        const std::string dest = std::string("procedural_mux_glue_top.") + sink + ".i_data";
        CHECK(hasEdge("procedural_mux_glue_top.u_a.o_data", dest));
        CHECK(hasEdge("procedural_mux_glue_top.u_b.o_data", dest));
        CHECK(hasEdge("procedural_mux_glue_top.u_select.o_select", dest));
    }

    CHECK_FALSE(hasEdge("procedural_mux_glue_top.u_b.o_data", "procedural_mux_glue_top.u_tap.i_data"));
    for (auto sink : {"u_mux", "u_case"}) {
        for (auto source : {"u_a", "u_b"}) {
            const std::string sourcePath = std::string("procedural_mux_glue_top.") + source + ".o_data";
            const std::string destPath = std::string("procedural_mux_glue_top.") + sink + ".i_data";
            CHECK(std::any_of(graph.connections.begin(), graph.connections.end(), [&](const Connection& conn) {
                return conn.source.fullPath() == sourcePath && conn.dest.fullPath() == destPath &&
                       conn.kind == ConnectionKind::Approximate && conn.sourceBits && conn.destBits &&
                       conn.sourceBits->low == 0 && conn.sourceBits->high == 7 && conn.destBits->low == 0 &&
                       conn.destBits->high == 7;
            }));
        }
    }
}

TEST_CASE("Extractor: guarded procedural copies retain selected source lanes as may-flow",
          "[extractor][procedural][mux][slice]") {
    auto result = compileFile("sv/procedural_branch_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "procedural_branch_slices");
    const auto graph = extractor.extract();
    const std::string top = "procedural_branch_slices.";

    auto hasRangedMayFlow = [&](const std::string& source, const std::string& dest, int64_t low, int64_t high) {
        bool found = false;
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() != top + source || conn.dest.fullPath() != top + dest)
                continue;
            CHECK(conn.kind == ConnectionKind::Approximate);
            if (!conn.sourceBits && !conn.destBits)
                continue; // coarse may-flow remains for transitive unsupported paths
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == low);
            CHECK(conn.sourceBits->high == high);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 3);
            found = true;
        }
        return found;
    };
    CHECK(hasRangedMayFlow("u_a.data_o", "u_selected.data_i", 4, 7));
    CHECK(hasRangedMayFlow("u_b.data_o", "u_selected.data_i", 0, 3));
    CHECK(hasRangedMayFlow("u_b.data_o", "u_decoded.data_i", 4, 7));
    CHECK(hasRangedMayFlow("u_a.data_o", "u_decoded.data_i", 0, 3));

    for (const auto& dest : {"u_selected.data_i", "u_decoded.data_i"}) {
        const bool selectInfluence =
            std::any_of(graph.connections.begin(), graph.connections.end(), [&](const Connection& conn) {
                return conn.source.fullPath() == top + "u_select.select_o" && conn.dest.fullPath() == top + dest &&
                       conn.kind == ConnectionKind::Approximate;
            });
        CHECK(selectInfluence);
    }
}

TEST_CASE("Extractor: constant procedural if excludes the inactive source", "[extractor][procedural][constant]") {
    auto result = compileFile("sv/procedural_branch_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "procedural_branch_slices");
    const auto graph = extractor.extract();
    const std::string top = "procedural_branch_slices.";
    bool selected = false;
    bool inactive = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() != top + "u_constant.data_i")
            continue;
        if (conn.source.fullPath() == top + "u_b.data_o") {
            selected = true;
            CHECK(conn.kind == ConnectionKind::Approximate);
        }
        inactive |= conn.source.fullPath() == top + "u_a.data_o";
    }
    CHECK(selected);
    CHECK_FALSE(inactive);
}

TEST_CASE("Extractor: constant procedural case excludes the inactive source", "[extractor][procedural][constant]") {
    auto result = compileFile("sv/procedural_branch_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "procedural_branch_slices");
    const auto graph = extractor.extract();
    const std::string top = "procedural_branch_slices.";
    bool selected = false;
    bool inactive = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() != top + "u_constant_case.data_i")
            continue;
        selected |= conn.source.fullPath() == top + "u_b.data_o";
        inactive |= conn.source.fullPath() == top + "u_a.data_o";
    }
    CHECK(selected);
    CHECK_FALSE(inactive);
}

TEST_CASE("Extractor: constant parameter excludes a nested case branch", "[extractor][procedural][constant]") {
    auto result = compileFile("sv/procedural_branch_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "procedural_branch_slices");
    const auto graph = extractor.extract();
    const std::string top = "procedural_branch_slices.";
    bool selected = false;
    bool inactive = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() != top + "u_nested.data_i")
            continue;
        selected |= conn.source.fullPath() == top + "u_b.data_o";
        inactive |= conn.source.fullPath() == top + "u_a.data_o";
    }
    CHECK(selected);
    CHECK_FALSE(inactive);
}

TEST_CASE("Extractor: constant wildcard cases and arithmetic if exclude inactive sources",
          "[extractor][procedural][constant]") {
    auto result = compileFile("sv/procedural_branch_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "procedural_branch_slices");
    const auto graph = extractor.extract();
    const std::string top = "procedural_branch_slices.";
    for (const auto* sink : {"u_casez.data_i", "u_casex.data_i", "u_computed_if.data_i"}) {
        bool selected = false;
        bool inactive = false;
        for (const auto& conn : graph.connections) {
            if (conn.dest.fullPath() != top + sink)
                continue;
            selected |= conn.source.fullPath() == top + "u_b.data_o";
            inactive |= conn.source.fullPath() == top + "u_a.data_o";
        }
        CHECK(selected);
        CHECK_FALSE(inactive);
    }
}

TEST_CASE("Extractor: runtime wildcard cases keep both possible sources", "[extractor][procedural][mux]") {
    auto result = compileFile("sv/procedural_branch_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "procedural_branch_slices");
    const auto graph = extractor.extract();
    const std::string top = "procedural_branch_slices.";
    for (const auto* sink : {"u_runtime_casez.data_i", "u_runtime_casex.data_i"}) {
        bool sourceA = false;
        bool sourceB = false;
        for (const auto& conn : graph.connections) {
            if (conn.dest.fullPath() != top + sink)
                continue;
            sourceA |= conn.source.fullPath() == top + "u_a.data_o" && conn.kind == ConnectionKind::Approximate;
            sourceB |= conn.source.fullPath() == top + "u_b.data_o" && conn.kind == ConnectionKind::Approximate;
        }
        CHECK(sourceA);
        CHECK(sourceB);
    }
}

TEST_CASE("Extractor: generated procedural mux and assign reach parent-scope ports",
          "[extractor][procedural][generate]") {
    auto result = compileFile("sv/procedural_generate_mux.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "procedural_generate_mux_top");
    const auto graph = extractor.extract();

    auto hasEdge = [&](const std::string& source, const std::string& dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest)
                return true;
        }
        return false;
    };
    CHECK(hasEdge("procedural_generate_mux_top.u_a.data_o", "procedural_generate_mux_top.u_out.data_i"));
    CHECK(hasEdge("procedural_generate_mux_top.u_b.data_o", "procedural_generate_mux_top.u_out.data_i"));
    CHECK(hasEdge("procedural_generate_mux_top.u_a.data_o", "procedural_generate_mux_top.u_tap.data_i"));
    CHECK_FALSE(hasEdge("procedural_generate_mux_top.u_b.data_o", "procedural_generate_mux_top.u_tap.data_i"));
}

TEST_CASE("Extractor: generated local nets do not merge sibling lanes", "[extractor][procedural][generate]") {
    auto result = compileFile("sv/procedural_generate_local.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "procedural_generate_local_top");
    const auto graph = extractor.extract();

    auto hasEdge = [&](const std::string& source, const std::string& dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest)
                return true;
        }
        return false;
    };
    const std::string a = "procedural_generate_local_top.u_a.data_o";
    const std::string b = "procedural_generate_local_top.u_b.data_o";
    const std::string lane0 = "procedural_generate_local_top.g_lane[0].u_sink.data_i";
    const std::string lane1 = "procedural_generate_local_top.g_lane[1].u_sink.data_i";
    CHECK(hasEdge(a, lane0));
    CHECK(hasEdge(b, lane1));
    CHECK_FALSE(hasEdge(a, lane1));
    CHECK_FALSE(hasEdge(b, lane0));
}

TEST_CASE("Extractor: modport members feed procedural mux output", "[extractor][procedural][modport]") {
    auto result = compileFile("sv/procedural_modport_mux.sv");
    REQUIRE(result);

    ConnectionExtractor extractor(*result.compilation, "procedural_modport_mux_top");
    auto graph = extractor.extract();

    auto hasEdge = [&](std::string_view source, std::string_view dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest)
                return true;
        }
        return false;
    };

    CHECK(hasEdge("procedural_modport_mux_top.u_a.bus.data", "procedural_modport_mux_top.u_out.i_data"));
    CHECK(hasEdge("procedural_modport_mux_top.u_b.bus.data", "procedural_modport_mux_top.u_out.i_data"));
    CHECK_FALSE(hasEdge("procedural_modport_mux_top.u_b.bus.data", "procedural_modport_mux_top.u_tap.i_data"));
}

TEST_CASE("Extractor: whole-interface ports connect used members by direction", "[extractor][interface][whole]") {
    auto result = compileFile("sv/interface_whole_port.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_port");
    const auto graph = extractor.extract();

    bool forwardData = false;
    bool reverseData = false;
    bool forwardValid = false;
    bool crossedInstances = false;
    for (const auto& conn : graph.connections) {
        const auto src = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        forwardData |= src == "interface_whole_port.u_prod.bus.data" && dest == "interface_whole_port.u_cons.bus.data";
        reverseData |= src == "interface_whole_port.u_cons.bus.data" && dest == "interface_whole_port.u_prod.bus.data";
        forwardValid |=
            src == "interface_whole_port.u_prod.bus.valid" && dest == "interface_whole_port.u_cons.bus.valid";
        crossedInstances |=
            src == "interface_whole_port.u_prod.bus.data" && dest == "interface_whole_port.u_other_cons.bus.data";
    }
    CHECK(forwardData);
    CHECK_FALSE(reverseData);
    CHECK_FALSE(forwardValid); // consumer never reads valid
    CHECK_FALSE(crossedInstances);
}

TEST_CASE("Extractor: whole-interface member slices connect only overlapping bits",
          "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_slices");
    const auto graph = extractor.extract();

    bool lowRange = false;
    bool broadOrHighRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_slices.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_slices.u_reader.bus.data")
            continue;
        if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 0 && conn.sourceBits->high == 7 &&
            conn.destBits->low == 0 && conn.destBits->high == 7)
            lowRange = true;
        else
            broadOrHighRange = true;
    }
    CHECK(lowRange);
    CHECK_FALSE(broadOrHighRange);
}

TEST_CASE("Extractor: indexed whole-interface slices map the same member lanes through a modport",
          "[extractor][interface][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_indexed_slices");
    const auto graph = extractor.extract();

    int matching = 0;
    for (const auto& connection : graph.connections) {
        if (connection.source.fullPath() != "interface_indexed_slices.u_writer.bus.data" ||
            connection.dest.fullPath() != "interface_indexed_slices.u_reader.bus.data")
            continue;
        REQUIRE(connection.sourceBits);
        REQUIRE(connection.destBits);
        CHECK(connection.kind == ConnectionKind::Direct);
        CHECK(connection.sourceBits->low == 4);
        CHECK(connection.sourceBits->high == 11);
        CHECK(connection.destBits->low == 4);
        CHECK(connection.destBits->high == 11);
        ++matching;
    }
    CHECK(matching == 1);
}

TEST_CASE("Extractor: high whole-interface slice keeps member bit ordinals", "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_high_slices");
    const auto graph = extractor.extract();

    bool highRange = false;
    bool broadOrLowRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_high_slices.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_high_slices.u_reader.bus.data")
            continue;
        if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 8 && conn.sourceBits->high == 15 &&
            conn.destBits->low == 8 && conn.destBits->high == 15)
            highRange = true;
        else
            broadOrLowRange = true;
    }
    CHECK(highRange);
    CHECK_FALSE(broadOrLowRange);
}

TEST_CASE("Extractor: computed whole-interface slice read stays approximate", "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_expr_slices");
    const auto graph = extractor.extract();

    size_t approximateRanges = 0;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_expr_slices.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_expr_slices.u_reader.bus.data")
            continue;
        CHECK(conn.kind == ConnectionKind::Approximate);
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.sourceBits->low == 0);
        CHECK(conn.sourceBits->high == 7);
        CHECK(conn.destBits->low == 0);
        CHECK(conn.destBits->high == 7);
        ++approximateRanges;
    }
    CHECK(approximateRanges == 1);
}

TEST_CASE("Extractor: computed member reads keep disjoint input slices", "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_pair_expr_slices");
    const auto graph = extractor.extract();

    bool lowRange = false;
    bool highRange = false;
    bool broadRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_pair_expr_slices.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_pair_expr_slices.u_reader.bus.data")
            continue;
        CHECK(conn.kind == ConnectionKind::Approximate);
        if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 0 && conn.sourceBits->high == 3 &&
            conn.destBits->low == 0 && conn.destBits->high == 3)
            lowRange = true;
        else if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 8 && conn.sourceBits->high == 11 &&
                 conn.destBits->low == 8 && conn.destBits->high == 11)
            highRange = true;
        else
            broadRange = true;
    }
    CHECK(lowRange);
    CHECK(highRange);
    CHECK_FALSE(broadRange);
}

TEST_CASE("Extractor: procedural guard reads only the selected interface bit", "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_guard_slices");
    const auto graph = extractor.extract();

    bool selectedBit = false;
    bool broadRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_guard_slices.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_guard_slices.u_reader.bus.data")
            continue;
        if (conn.kind == ConnectionKind::Approximate && conn.sourceBits && conn.destBits && conn.sourceBits->low == 2 &&
            conn.sourceBits->high == 2 && conn.destBits->low == 2 && conn.destBits->high == 2)
            selectedBit = true;
        else
            broadRange = true;
    }
    CHECK(selectedBit);
    CHECK_FALSE(broadRange);
}

TEST_CASE("Extractor: ascending whole-interface slice uses ordinal port bits", "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_ascending_slices");
    const auto graph = extractor.extract();

    bool ascendingRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_ascending_slices.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_ascending_slices.u_reader.bus.data")
            continue;
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.sourceBits->low == 8);
        CHECK(conn.sourceBits->high == 15);
        CHECK(conn.destBits->low == 8);
        CHECK(conn.destBits->high == 15);
        ascendingRange = true;
    }
    CHECK(ascendingRange);
}

TEST_CASE("Extractor: modport driver reaches whole-interface member slices", "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_mixed_slice");
    const auto graph = extractor.extract();

    bool lowRange = false;
    bool highRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_mixed_slice.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_mixed_slice.u_reader.bus.data")
            continue;
        if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 0 && conn.sourceBits->high == 7 &&
            conn.destBits->low == 0 && conn.destBits->high == 7)
            lowRange = true;
        if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 8 && conn.sourceBits->high == 15 &&
            conn.destBits->low == 8 && conn.destBits->high == 15)
            highRange = true;
    }
    CHECK(lowRange);
    CHECK(highRange);
}

TEST_CASE("Extractor: whole-interface slice driver reaches a modport reader", "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_reverse_mixed_slice");
    const auto graph = extractor.extract();

    bool lowRange = false;
    bool broadOrHighRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_reverse_mixed_slice.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_reverse_mixed_slice.u_reader.bus.data")
            continue;
        if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 0 && conn.sourceBits->high == 7 &&
            conn.destBits->low == 0 && conn.destBits->high == 7)
            lowRange = true;
        else
            broadOrHighRange = true;
    }
    CHECK(lowRange);
    CHECK_FALSE(broadOrHighRange);
}

TEST_CASE("Extractor: nested whole-interface slice forwarding preserves bit range",
          "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_nested_slices");
    const auto graph = extractor.extract();

    bool lowRange = false;
    bool broadOrHighRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_nested_slices.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_nested_slices.u_wrap.u_leaf.bus.data")
            continue;
        if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 0 && conn.sourceBits->high == 7 &&
            conn.destBits->low == 0 && conn.destBits->high == 7)
            lowRange = true;
        else
            broadOrHighRange = true;
    }
    CHECK(lowRange);
    CHECK_FALSE(broadOrHighRange);
}

TEST_CASE("Extractor: whole-interface slice bridge maps distinct source and destination bits",
          "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_slice_bridge");
    const auto graph = extractor.extract();

    bool mappedRange = false;
    bool unrelatedRange = false;
    bool crossedInterfaces = false;
    for (const auto& conn : graph.connections) {
        crossedInterfaces |= (conn.source.fullPath() == "interface_whole_slice_bridge.u_writer.bus.data" &&
                              conn.dest.fullPath() == "interface_whole_slice_bridge.u_other_reader.bus.data") ||
                             (conn.source.fullPath() == "interface_whole_slice_bridge.u_other_writer.bus.data" &&
                              conn.dest.fullPath() == "interface_whole_slice_bridge.u_reader.bus.data");
        if (conn.source.fullPath() != "interface_whole_slice_bridge.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_slice_bridge.u_reader.bus.data")
            continue;
        if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 8 && conn.sourceBits->high == 15 &&
            conn.destBits->low == 0 && conn.destBits->high == 7)
            mappedRange = true;
        else
            unrelatedRange = true;
    }
    CHECK(mappedRange);
    CHECK_FALSE(unrelatedRange);
    CHECK_FALSE(crossedInterfaces);
}

TEST_CASE("Extractor: two whole-interface slice bridges preserve end-to-end bit range",
          "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_slice_chain");
    const auto graph = extractor.extract();

    bool mappedRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_slice_chain.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_slice_chain.u_reader.bus.data")
            continue;
        CHECK(conn.kind == ConnectionKind::Direct);
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.sourceBits->low == 8);
        CHECK(conn.sourceBits->high == 15);
        CHECK(conn.destBits->low == 8);
        CHECK(conn.destBits->high == 15);
        mappedRange = true;
    }
    CHECK(mappedRange);
}

TEST_CASE("Extractor: conditional whole-interface slice forwarding stays approximate",
          "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_branch_bridge");
    const auto graph = extractor.extract();

    bool mappedRange = false;
    bool directRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "interface_whole_branch_bridge.u_writer.bus.data" ||
            conn.dest.fullPath() != "interface_whole_branch_bridge.u_reader.bus.data")
            continue;
        if (conn.sourceBits && conn.destBits && conn.sourceBits->low == 8 && conn.sourceBits->high == 15 &&
            conn.destBits->low == 0 && conn.destBits->high == 7)
            mappedRange = true;
        directRange |= conn.kind == ConnectionKind::Direct;
    }
    CHECK(mappedRange);
    CHECK_FALSE(directRange);
}

TEST_CASE("Extractor: ternary whole-interface slice forwarding retains both may-flow sources",
          "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_mux_bridge");
    const auto graph = extractor.extract();

    bool sourceA = false;
    bool sourceB = false;
    bool directRange = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() != "interface_whole_mux_bridge.u_reader.bus.data" ||
            (conn.source.fullPath() != "interface_whole_mux_bridge.u_writer_a.bus.data" &&
             conn.source.fullPath() != "interface_whole_mux_bridge.u_writer_b.bus.data"))
            continue;
        if (!conn.sourceBits || !conn.destBits || conn.sourceBits->low != 8 || conn.sourceBits->high != 15 ||
            conn.destBits->low != 0 || conn.destBits->high != 7)
            continue;
        sourceA |= conn.source.fullPath() == "interface_whole_mux_bridge.u_writer_a.bus.data";
        sourceB |= conn.source.fullPath() == "interface_whole_mux_bridge.u_writer_b.bus.data";
        directRange |= conn.kind == ConnectionKind::Direct;
    }
    CHECK(sourceA);
    CHECK(sourceB);
    CHECK_FALSE(directRange);
}

TEST_CASE("Extractor: constant ternary interface slice forwards only the selected source",
          "[extractor][interface][whole][slice]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_const_mux_bridge");
    const auto graph = extractor.extract();

    bool selectedSource = false;
    bool unselectedSource = false;
    bool unselectedInputPort = false;
    for (const auto& conn : graph.connections) {
        unselectedInputPort |= conn.source.fullPath() == "interface_whole_const_mux_bridge.u_writer_b.bus.data" &&
                               conn.dest.fullPath() == "interface_whole_const_mux_bridge.u_bridge.in_b.data";
        if (conn.dest.fullPath() != "interface_whole_const_mux_bridge.u_reader.bus.data")
            continue;
        if (conn.source.fullPath() == "interface_whole_const_mux_bridge.u_writer_a.bus.data") {
            selectedSource = true;
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 8);
            CHECK(conn.sourceBits->high == 15);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
        }
        unselectedSource |= conn.source.fullPath() == "interface_whole_const_mux_bridge.u_writer_b.bus.data";
    }
    CHECK(selectedSource);
    CHECK_FALSE(unselectedSource);
    CHECK_FALSE(unselectedInputPort);
}

TEST_CASE("Extractor: constant procedural if excludes the inactive whole-interface input",
          "[extractor][interface][whole][procedural][constant]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_const_if_bridge");
    const auto graph = extractor.extract();

    const std::string top = "interface_whole_const_if_bridge.";
    bool selected = false;
    bool inactive = false;
    bool inactiveInputPort = false;
    for (const auto& conn : graph.connections) {
        inactiveInputPort |=
            conn.source.fullPath() == top + "u_writer_a.bus.data" && conn.dest.fullPath() == top + "u_bridge.in_a.data";
        if (conn.dest.fullPath() != top + "u_reader.bus.data")
            continue;
        selected |= conn.source.fullPath() == top + "u_writer_b.bus.data";
        inactive |= conn.source.fullPath() == top + "u_writer_a.bus.data";
    }
    CHECK(selected);
    CHECK_FALSE(inactive);
    CHECK_FALSE(inactiveInputPort);
}

TEST_CASE("Extractor: constant procedural case excludes the inactive whole-interface input",
          "[extractor][interface][whole][procedural][constant]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_const_case_bridge");
    const auto graph = extractor.extract();

    const std::string top = "interface_whole_const_case_bridge.";
    bool selected = false;
    bool inactive = false;
    bool inactiveInputPort = false;
    for (const auto& conn : graph.connections) {
        inactiveInputPort |=
            conn.source.fullPath() == top + "u_writer_a.bus.data" && conn.dest.fullPath() == top + "u_bridge.in_a.data";
        if (conn.dest.fullPath() != top + "u_reader.bus.data")
            continue;
        selected |= conn.source.fullPath() == top + "u_writer_b.bus.data";
        inactive |= conn.source.fullPath() == top + "u_writer_a.bus.data";
    }
    CHECK(selected);
    CHECK_FALSE(inactive);
    CHECK_FALSE(inactiveInputPort);
}

TEST_CASE("Extractor: constant casez excludes the inactive whole-interface input",
          "[extractor][interface][whole][procedural][constant]") {
    auto result = compileFile("sv/interface_whole_slices.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_const_casez_bridge");
    const auto graph = extractor.extract();

    const std::string top = "interface_whole_const_casez_bridge.";
    bool selected = false;
    bool inactive = false;
    bool inactiveInputPort = false;
    for (const auto& conn : graph.connections) {
        inactiveInputPort |=
            conn.source.fullPath() == top + "u_writer_a.bus.data" && conn.dest.fullPath() == top + "u_bridge.in_a.data";
        if (conn.dest.fullPath() != top + "u_reader.bus.data")
            continue;
        selected |= conn.source.fullPath() == top + "u_writer_b.bus.data";
        inactive |= conn.source.fullPath() == top + "u_writer_a.bus.data";
    }
    CHECK(selected);
    CHECK_FALSE(inactive);
    CHECK_FALSE(inactiveInputPort);
}

TEST_CASE("Extractor: ordinary ternary bus forwards both sources approximately", "[extractor][bit_flow][ternary]") {
    auto result = compileFile("sv/ternary_bit_flow.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "ternary_bit_flow");
    const auto graph = extractor.extract();

    bool sourceA = false;
    bool sourceB = false;
    bool selector = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() != "ternary_bit_flow.u_sink.data_i")
            continue;
        if (conn.source.fullPath() == "ternary_bit_flow.u_select.select_o") {
            CHECK(conn.kind == ConnectionKind::Approximate);
            CHECK_FALSE(conn.sourceBits);
            CHECK_FALSE(conn.destBits);
            selector = true;
            continue;
        }
        if (conn.source.fullPath() != "ternary_bit_flow.u_a.data_o" &&
            conn.source.fullPath() != "ternary_bit_flow.u_b.data_o")
            continue;
        CHECK(conn.kind == ConnectionKind::Approximate);
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.sourceBits->low == 0);
        CHECK(conn.sourceBits->high == 7);
        CHECK(conn.destBits->low == 0);
        CHECK(conn.destBits->high == 7);
        sourceA |= conn.source.fullPath() == "ternary_bit_flow.u_a.data_o";
        sourceB |= conn.source.fullPath() == "ternary_bit_flow.u_b.data_o";
    }
    CHECK(sourceA);
    CHECK(sourceB);
    CHECK(selector);
}

TEST_CASE("Extractor: ternary selector in a concatenation affects only its output part",
          "[extractor][bit_flow][ternary]") {
    auto result = compileFile("sv/ternary_bit_flow.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "ternary_concat_control_top");
    const auto graph = extractor.extract();

    bool high = false;
    bool low = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "ternary_concat_control_top.u_select.select_o")
            continue;
        if (conn.dest.fullPath() == "ternary_concat_control_top.u_high.data_i") {
            CHECK(conn.kind == ConnectionKind::Approximate);
            CHECK_FALSE(conn.sourceBits);
            CHECK_FALSE(conn.destBits);
            high = true;
        }
        low |= conn.dest.fullPath() == "ternary_concat_control_top.u_low.data_i";
    }
    CHECK(high);
    CHECK_FALSE(low);
}

TEST_CASE("Extractor: generated-scope whole-interface member use stays directed", "[extractor][interface][whole]") {
    auto result = compileFile("sv/interface_whole_generate.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_generate");
    const auto graph = extractor.extract();

    bool forwardData = false;
    bool reverseData = false;
    bool crossedInstances = false;
    bool unusedValid = false;
    for (const auto& conn : graph.connections) {
        const auto src = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        forwardData |=
            src == "interface_whole_generate.u_prod.bus.data" && dest == "interface_whole_generate.u_cons.bus.data";
        reverseData |=
            src == "interface_whole_generate.u_cons.bus.data" && dest == "interface_whole_generate.u_prod.bus.data";
        crossedInstances |= src == "interface_whole_generate.u_prod.bus.data" &&
                            dest == "interface_whole_generate.u_other_cons.bus.data";
        unusedValid |= dest == "interface_whole_generate.u_cons.bus.valid";
    }
    CHECK(forwardData);
    CHECK_FALSE(reverseData);
    CHECK_FALSE(crossedInstances);
    CHECK_FALSE(unusedValid);
}

TEST_CASE("Extractor: nested whole-interface forwarding reaches leaf members", "[extractor][interface][whole]") {
    auto result = compileFile("sv/interface_whole_forward.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_whole_forward");
    const auto graph = extractor.extract();

    bool reachedLeaf = false;
    bool crossedInstances = false;
    for (const auto& conn : graph.connections) {
        const auto src = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        reachedLeaf |= src == "interface_whole_forward.u_prod.bus.data" &&
                       dest == "interface_whole_forward.u_wrap.u_leaf.bus.data";
        crossedInstances |= src == "interface_whole_forward.u_prod.bus.data" &&
                            dest == "interface_whole_forward.u_other_wrap.u_leaf.bus.data";
    }
    CHECK(reachedLeaf);
    CHECK_FALSE(crossedInstances);
}

TEST_CASE("Extractor: modport connections create interface links", "[extractor][modport]") {
    auto result = compileFile("sv/interface_modport.sv");
    REQUIRE(result);

    ConnectionExtractor extractor(*result.compilation, "interface_modport");
    auto graph = extractor.extract();

    // Round 30 US-R05: modport-expanded connections now include both
    // the legacy Approximate edge (keyed by scope::ifaceInst.signal)
    // AND a new Direct edge (keyed by the underlying signal's
    // absolute hier path) so consumer-side modport member access can
    // rendezvous on the same key. The test ensures interface links
    // are still produced; per-edge kind is no longer asserted here
    // because both kinds coexist by design.
    bool foundInterfaceLink = false;
    bool foundApproximate = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.instancePath == "interface_modport.u_prod" &&
            conn.dest.instancePath == "interface_modport.u_cons") {
            foundInterfaceLink = true;
            if (conn.kind == ConnectionKind::Approximate)
                foundApproximate = true;
        }
    }

    CHECK(foundInterfaceLink);
    // Legacy Approximate edge preserved -- the abs-path Direct entry
    // is additive, not a replacement.
    CHECK(foundApproximate);
}

TEST_CASE("Extractor: AXI-lite-style modport channels preserve direction and isolation",
          "[extractor][interface][axi]") {
    auto result = compileFile("sv/interface_axi_lite.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_axi_lite");
    const auto graph = extractor.extract();

    auto hasEdge = [&](const std::string& source, const std::string& dest, bool directOnly = false) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest &&
                (!directOnly || conn.kind == ConnectionKind::Direct))
                return true;
        }
        return false;
    };
    for (const auto& member : {"awaddr", "awprot", "awvalid", "wdata", "wstrb", "wvalid", "bready", "araddr", "arprot",
                               "arvalid", "rready"}) {
        INFO(member);
        CHECK(hasEdge("interface_axi_lite.u_mgr_a.bus." + std::string(member),
                      "interface_axi_lite.u_sub_a.bus." + std::string(member), true));
        CHECK(hasEdge("interface_axi_lite.u_mgr_b.bus." + std::string(member),
                      "interface_axi_lite.u_sub_b.bus." + std::string(member), true));
        CHECK_FALSE(hasEdge("interface_axi_lite.u_sub_a.bus." + std::string(member),
                            "interface_axi_lite.u_mgr_a.bus." + std::string(member)));
        CHECK_FALSE(hasEdge("interface_axi_lite.u_mgr_a.bus." + std::string(member),
                            "interface_axi_lite.u_sub_b.bus." + std::string(member)));
        CHECK_FALSE(hasEdge("interface_axi_lite.u_mgr_b.bus." + std::string(member),
                            "interface_axi_lite.u_sub_a.bus." + std::string(member)));
    }
    for (const auto& member : {"awready", "wready", "bresp", "bvalid", "arready", "rdata", "rresp", "rvalid"}) {
        INFO(member);
        CHECK(hasEdge("interface_axi_lite.u_sub_a.bus." + std::string(member),
                      "interface_axi_lite.u_mgr_a.bus." + std::string(member), true));
        CHECK(hasEdge("interface_axi_lite.u_sub_b.bus." + std::string(member),
                      "interface_axi_lite.u_mgr_b.bus." + std::string(member), true));
        CHECK_FALSE(hasEdge("interface_axi_lite.u_mgr_a.bus." + std::string(member),
                            "interface_axi_lite.u_sub_a.bus." + std::string(member)));
        CHECK_FALSE(hasEdge("interface_axi_lite.u_sub_a.bus." + std::string(member),
                            "interface_axi_lite.u_mgr_b.bus." + std::string(member)));
        CHECK_FALSE(hasEdge("interface_axi_lite.u_sub_b.bus." + std::string(member),
                            "interface_axi_lite.u_mgr_a.bus." + std::string(member)));
    }
    CHECK_FALSE(hasEdge("interface_axi_lite.u_sub_a.bus.bresp", "interface_axi_lite.u_mgr_a.bus.rresp"));
    CHECK_FALSE(hasEdge("interface_axi_lite.u_sub_a.bus.rresp", "interface_axi_lite.u_mgr_a.bus.bresp"));
    CHECK_FALSE(hasEdge("interface_axi_lite.u_mgr_a.bus.awprot", "interface_axi_lite.u_sub_a.bus.arprot"));
    CHECK_FALSE(hasEdge("interface_axi_lite.u_mgr_a.bus.arprot", "interface_axi_lite.u_sub_a.bus.awprot"));
}

TEST_CASE("Extractor: parameterized interface-array elements do not cross-connect", "[extractor][interface][array]") {
    auto result = compileFile("sv/interface_array_modport.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_array_modport");
    const auto graph = extractor.extract();

    auto hasEdge = [&](const std::string& source, const std::string& dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest)
                return true;
        }
        return false;
    };
    CHECK(hasEdge("interface_array_modport.u_w0.bus.data", "interface_array_modport.u_r0.bus.data"));
    CHECK(hasEdge("interface_array_modport.u_w1.bus.data", "interface_array_modport.u_r1.bus.data"));
    CHECK_FALSE(hasEdge("interface_array_modport.u_w0.bus.data", "interface_array_modport.u_r1.bus.data"));
    CHECK_FALSE(hasEdge("interface_array_modport.u_w1.bus.data", "interface_array_modport.u_r0.bus.data"));
    bool foundParameterizedWidth = false;
    for (const auto& port : graph.allPorts) {
        if (port.fullPath() == "interface_array_modport.u_w0.bus.data") {
            foundParameterizedWidth = true;
            CHECK(port.width == 12);
        }
    }
    CHECK(foundParameterizedWidth);
}

TEST_CASE("Extractor: whole modport arrays bind every descending interface lane", "[extractor][interface][array]") {
    auto result = compileFile("sv/interface_array_modport.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_array_forward_top");
    const auto graph = extractor.extract();

    auto hasEdge = [&](const std::string& source, const std::string& dest, bool directOnly = false) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest &&
                (!directOnly || conn.kind == ConnectionKind::Direct))
                return true;
        }
        return false;
    };
    for (int lane = 0; lane < 2; ++lane) {
        const std::string index = std::to_string(lane);
        const std::string other = std::to_string(1 - lane);
        for (const auto& member : {"data", "valid"}) {
            const std::string signal(member);
            INFO("lane " << lane << " member " << signal);
            const std::string writer = "interface_array_forward_top.u_w" + index + ".bus." + signal;
            const std::string input = "interface_array_forward_top.u_bridge.in_bus[" + index + "]." + signal;
            const std::string output = "interface_array_forward_top.u_bridge.out_bus[" + index + "]." + signal;
            const std::string reader = "interface_array_forward_top.u_r" + index + ".bus." + signal;
            CHECK(hasEdge(writer, input, true));
            CHECK(hasEdge(output, reader, true));
            CHECK(hasEdge(writer, reader, true));
            CHECK_FALSE(hasEdge(output, input));
            CHECK_FALSE(hasEdge(writer, "interface_array_forward_top.u_bridge.in_bus[" + other + "]." + signal));
            CHECK_FALSE(hasEdge("interface_array_forward_top.u_bridge.out_bus[" + other + "]." + signal, reader));
            CHECK_FALSE(hasEdge(writer, "interface_array_forward_top.u_r" + other + ".bus." + signal));
        }
    }
}

TEST_CASE("Extractor: whole modport arrays map opposite index directions positionally",
          "[extractor][interface][array]") {
    auto result = compileFile("sv/interface_array_modport.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_array_reversed_top");
    const auto graph = extractor.extract();

    auto hasEdge = [&](const std::string& source, const std::string& dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest && conn.kind == ConnectionKind::Direct)
                return true;
        }
        return false;
    };
    for (int lane = 0; lane < 2; ++lane) {
        const std::string writer = "interface_array_reversed_top.u_w" + std::to_string(lane) + ".bus.data";
        const std::string expected = "interface_array_reversed_top.u_tap.buses[" + std::to_string(1 - lane) + "].data";
        const std::string wrong = "interface_array_reversed_top.u_tap.buses[" + std::to_string(lane) + "].data";
        INFO("source lane " << lane);
        CHECK(hasEdge(writer, expected));
        CHECK_FALSE(hasEdge(writer, wrong));
    }
}

TEST_CASE("Extractor: multidimensional modport arrays retain each lane", "[extractor][interface][array]") {
    auto result = compileFile("sv/interface_array_modport.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_array_matrix_top");
    const auto graph = extractor.extract();

    auto hasDirectEdge = [&](const std::string& source, const std::string& dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest && conn.kind == ConnectionKind::Direct)
                return true;
        }
        return false;
    };
    for (int row = 0; row < 2; ++row) {
        for (int column = 0; column < 2; ++column) {
            const std::string writer =
                "interface_array_matrix_top.u_w" + std::to_string(row) + std::to_string(column) + ".bus.data";
            const std::string expected = "interface_array_matrix_top.u_tap.buses[" + std::to_string(row) + "][" +
                                         std::to_string(column) + "].data";
            const std::string wrong = "interface_array_matrix_top.u_tap.buses[" + std::to_string(1 - row) + "][" +
                                      std::to_string(column) + "].data";
            INFO("matrix lane " << row << "," << column);
            CHECK(hasDirectEdge(writer, expected));
            CHECK_FALSE(hasDirectEdge(writer, wrong));
        }
    }
}

TEST_CASE("Extractor: generated interface-array lanes keep elaborated indexes", "[extractor][interface][array]") {
    auto result = compileFile("sv/interface_array_generate.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "interface_array_generate");
    const auto graph = extractor.extract();

    auto hasEdge = [&](const std::string& source, const std::string& dest) {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest)
                return true;
        }
        return false;
    };
    const std::string w0 = "interface_array_generate.g_lane[0].u_w.bus.data";
    const std::string r0 = "interface_array_generate.g_lane[0].u_r.bus.data";
    const std::string w1 = "interface_array_generate.g_lane[1].u_w.bus.data";
    const std::string r1 = "interface_array_generate.g_lane[1].u_r.bus.data";
    CHECK(hasEdge(w0, r0));
    CHECK(hasEdge(w1, r1));
    CHECK_FALSE(hasEdge(w0, r1));
    CHECK_FALSE(hasEdge(w1, r0));
}

TEST_CASE("Extractor: overlapping port slices retain exact ordinal bit ranges", "[extractor][slice]") {
    auto result = compileFile("sv/slice_overlap_ports.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "slice_overlap_top");
    const auto graph = extractor.extract();

    const Connection* low = nullptr;
    const Connection* high = nullptr;
    const Connection* bit = nullptr;
    bool crossedOther = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "slice_overlap_top.u_src.o_data")
            continue;
        if (conn.dest.fullPath() == "slice_overlap_top.u_low.i_data")
            low = &conn;
        if (conn.dest.fullPath() == "slice_overlap_top.u_high.i_data")
            high = &conn;
        if (conn.dest.fullPath() == "slice_overlap_top.u_bit.i_data")
            bit = &conn;
        crossedOther |= conn.dest.fullPath() == "slice_overlap_top.u_other.i_data";
    }
    REQUIRE(low);
    REQUIRE(high);
    REQUIRE(bit);
    REQUIRE(low->sourceBits);
    REQUIRE(low->destBits);
    CHECK(low->sourceBits->low == 0);
    CHECK(low->sourceBits->high == 3);
    CHECK(low->destBits->low == 0);
    CHECK(low->destBits->high == 3);
    REQUIRE(high->sourceBits);
    REQUIRE(high->destBits);
    CHECK(high->sourceBits->low == 4);
    CHECK(high->sourceBits->high == 7);
    CHECK(high->destBits->low == 0);
    CHECK(high->destBits->high == 3);
    REQUIRE(bit->sourceBits);
    REQUIRE(bit->destBits);
    CHECK(bit->sourceBits->low == 5);
    CHECK(bit->sourceBits->high == 5);
    CHECK(bit->destBits->low == 0);
    CHECK(bit->destBits->high == 0);
    CHECK_FALSE(crossedOther);
    WidthChecker checker;
    CHECK(checker.check(graph).empty());
}

TEST_CASE("Extractor: disjoint partial drivers map only their byte lanes", "[extractor][slice]") {
    auto result = compileFile("sv/slice_partial_drivers.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "slice_partial_drivers_top");
    const auto graph = extractor.extract();

    const Connection* low = nullptr;
    const Connection* high = nullptr;
    bool wrongLowSink = false;
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() == "slice_partial_drivers_top.u_full.i_data") {
            if (conn.source.fullPath() == "slice_partial_drivers_top.u_low.o_data")
                low = &conn;
            if (conn.source.fullPath() == "slice_partial_drivers_top.u_high.o_data")
                high = &conn;
        }
        wrongLowSink |= conn.source.fullPath() == "slice_partial_drivers_top.u_high.o_data" &&
                        conn.dest.fullPath() == "slice_partial_drivers_top.u_low_sink.i_data";
    }
    REQUIRE(low);
    REQUIRE(high);
    REQUIRE(low->destBits);
    REQUIRE(high->destBits);
    CHECK(low->destBits->low == 0);
    CHECK(low->destBits->high == 3);
    CHECK(high->destBits->low == 4);
    CHECK(high->destBits->high == 7);
    CHECK_FALSE(wrongLowSink);
    WidthChecker checker;
    CHECK(checker.check(graph).empty());
}

TEST_CASE("Extractor: ascending declared ranges map ordinal port bits correctly", "[extractor][slice]") {
    auto result = compileFile("sv/slice_ascending.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "slice_ascending_top");
    const auto graph = extractor.extract();

    const Connection* high = nullptr;
    const Connection* low = nullptr;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "slice_ascending_top.u_src.o_data")
            continue;
        if (conn.dest.fullPath() == "slice_ascending_top.u_high.i_data")
            high = &conn;
        if (conn.dest.fullPath() == "slice_ascending_top.u_low.i_data")
            low = &conn;
    }
    REQUIRE(high);
    REQUIRE(low);
    REQUIRE(high->sourceBits);
    REQUIRE(low->sourceBits);
    CHECK(high->sourceBits->low == 4);
    CHECK(high->sourceBits->high == 7);
    CHECK(low->sourceBits->low == 0);
    CHECK(low->sourceBits->high == 3);
}

TEST_CASE("Extractor: dynamic index rendezvous is never a direct connection", "[extractor][slice][dynamic]") {
    auto result = compileFile("sv/dynamic_index_ports.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "dynamic_index_top");
    const auto graph = extractor.extract();
    bool foundApproximate = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() == "dynamic_index_top.u_src.o_data" &&
            conn.dest.fullPath() == "dynamic_index_top.u_sink.i_data") {
            foundApproximate = true;
            CHECK(conn.kind == ConnectionKind::Approximate);
        }
    }
    CHECK(foundApproximate);
}

TEST_CASE("Extractor: dynamic unpacked-array write reaches each possible consumer conservatively",
          "[extractor][slice][dynamic]") {
    auto result = compileFile("sv/dynamic_array_write.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "dynamic_array_write_top");
    const auto graph = extractor.extract();

    bool zero = false;
    bool one = false;
    bool portDynamic = false;
    for (const auto& conn : graph.connections) {
        const auto source = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        if (source == "dynamic_array_write_top.u_source.o_data" &&
            (dest == "dynamic_array_write_top.u_zero.i_data" || dest == "dynamic_array_write_top.u_one.i_data")) {
            CHECK(conn.kind == ConnectionKind::Approximate);
            if (!conn.sourceBits)
                continue;
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            zero |= dest == "dynamic_array_write_top.u_zero.i_data";
            one |= dest == "dynamic_array_write_top.u_one.i_data";
        }
        if (source == "dynamic_array_write_top.u_port_source.o_data" &&
            dest == "dynamic_array_write_top.u_port_dynamic.i_data") {
            CHECK(conn.kind == ConnectionKind::Approximate);
            CHECK_FALSE(conn.sourceBits);
            portDynamic = true;
        }
    }
    CHECK(zero);
    CHECK(one);
    CHECK(portDynamic);
}

TEST_CASE("Extractor: concatenations preserve positional bit flow through chains", "[extractor][slice][concat]") {
    auto result = compileFile("sv/concat_bit_flow.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "concat_bit_flow_top");
    const auto graph = extractor.extract();

    auto findEdge = [&](const std::string& source, const std::string& dest) -> const Connection* {
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() == source && conn.dest.fullPath() == dest)
                return &conn;
        }
        return nullptr;
    };
    const std::string top = "concat_bit_flow_top.";
    CHECK(findEdge(top + "u_a.o_data", top + "u_pair_hi.i_data"));
    CHECK(findEdge(top + "u_b.o_data", top + "u_pair_lo.i_data"));
    CHECK_FALSE(findEdge(top + "u_a.o_data", top + "u_pair_lo.i_data"));
    CHECK_FALSE(findEdge(top + "u_b.o_data", top + "u_pair_hi.i_data"));
    const auto* proceduralHigh = findEdge(top + "u_a.o_data", top + "u_procedural_hi.i_data");
    const auto* proceduralLow = findEdge(top + "u_b.o_data", top + "u_procedural_lo.i_data");
    REQUIRE(proceduralHigh);
    REQUIRE(proceduralLow);
    CHECK(proceduralHigh->kind == ConnectionKind::Approximate);
    CHECK(proceduralLow->kind == ConnectionKind::Approximate);
    CHECK_FALSE(findEdge(top + "u_a.o_data", top + "u_procedural_lo.i_data"));
    CHECK_FALSE(findEdge(top + "u_b.o_data", top + "u_procedural_hi.i_data"));
    const auto* selectHigh = findEdge(top + "u_select.o_select", top + "u_selected_hi.i_data");
    const auto* selectLow = findEdge(top + "u_select.o_select", top + "u_selected_lo.i_data");
    REQUIRE(selectHigh);
    REQUIRE(selectLow);
    CHECK(selectHigh->kind == ConnectionKind::Approximate);
    CHECK(selectLow->kind == ConnectionKind::Approximate);
    CHECK_FALSE(findEdge(top + "u_select.o_select", top + "u_pair_hi.i_data"));
    const auto* arithmeticA = findEdge(top + "u_a.o_data", top + "u_arithmetic_hi.i_data");
    const auto* arithmeticB = findEdge(top + "u_b.o_data", top + "u_arithmetic_hi.i_data");
    REQUIRE(arithmeticA);
    REQUIRE(arithmeticB);
    CHECK(arithmeticA->kind == ConnectionKind::Approximate);
    CHECK(arithmeticB->kind == ConnectionKind::Approximate);
    CHECK(findEdge(top + "u_a.o_data", top + "u_arithmetic_lo.i_data"));
    CHECK_FALSE(findEdge(top + "u_b.o_data", top + "u_arithmetic_lo.i_data"));

    const auto* high = findEdge(top + "u_wide.o_data", top + "u_wide_hi.i_data");
    const auto* low = findEdge(top + "u_wide.o_data", top + "u_wide_lo.i_data");
    const auto* chainedHigh = findEdge(top + "u_wide.o_data", top + "u_chained_hi.i_data");
    const auto* chainedLow = findEdge(top + "u_wide.o_data", top + "u_chained_lo.i_data");
    const auto* chainedAlias = findEdge(top + "u_wide.o_data", top + "u_chained_alias.i_data");
    REQUIRE(high);
    REQUIRE(low);
    REQUIRE(chainedHigh);
    REQUIRE(chainedLow);
    REQUIRE(chainedAlias);
    REQUIRE(high->sourceBits);
    REQUIRE(low->sourceBits);
    CHECK(high->sourceBits->low == 4);
    CHECK(high->sourceBits->high == 7);
    CHECK(low->sourceBits->low == 0);
    CHECK(low->sourceBits->high == 3);
    CHECK_FALSE(findEdge(top + "u_wide.o_data", top + "u_pair_hi.i_data"));

    const auto* assembledHigh = findEdge(top + "u_a.o_data", top + "u_assembled.i_data");
    const auto* assembledLow = findEdge(top + "u_b.o_data", top + "u_assembled.i_data");
    REQUIRE(assembledHigh);
    REQUIRE(assembledLow);
    REQUIRE(assembledHigh->destBits);
    REQUIRE(assembledLow->destBits);
    CHECK(assembledHigh->destBits->low == 4);
    CHECK(assembledHigh->destBits->high == 7);
    CHECK(assembledLow->destBits->low == 0);
    CHECK(assembledLow->destBits->high == 3);

    size_t reversedBits = 0;
    bool mappedFirst = false;
    bool mappedLast = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != top + "u_wide.o_data" || conn.dest.fullPath() != top + "u_reversed.i_data" ||
            !conn.sourceBits || !conn.destBits)
            continue;
        ++reversedBits;
        mappedFirst |= conn.sourceBits->low == 0 && conn.destBits->low == 7;
        mappedLast |= conn.sourceBits->low == 7 && conn.destBits->low == 0;
    }
    CHECK(reversedBits == 8);
    CHECK(mappedFirst);
    CHECK(mappedLast);

    const auto* unequalHigh = findEdge(top + "u_wide.o_data", top + "u_unequal_hi.i_data");
    const auto* unequalLow = findEdge(top + "u_wide.o_data", top + "u_unequal_lo.i_data");
    REQUIRE(unequalHigh);
    REQUIRE(unequalLow);
    REQUIRE(unequalHigh->sourceBits);
    REQUIRE(unequalLow->sourceBits);
    CHECK(unequalHigh->sourceBits->low == 6);
    CHECK(unequalHigh->sourceBits->high == 7);
    CHECK(unequalLow->sourceBits->low == 0);
    CHECK(unequalLow->sourceBits->high == 5);

    const auto* constantHigh = findEdge(top + "u_wide.o_data", top + "u_constant_hi.i_data");
    const auto* constantLow = findEdge(top + "u_wide.o_data", top + "u_constant_lo.i_data");
    REQUIRE(constantHigh);
    REQUIRE(constantLow);
    REQUIRE(constantHigh->destBits);
    CHECK(constantHigh->destBits->low == 2);
    CHECK(constantHigh->destBits->high == 3);
}

TEST_CASE("Extractor: bounded bit-flow gaps retain scope and source location", "[extractor][slice][gap]") {
    auto result = compileFile("sv/bit_flow_gaps.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "bit_flow_gaps_top");
    const auto graph = extractor.extract();

    CHECK(graph.bitFlowGapCount == 1);
    CHECK(graph.bitFlowGapReasons.at("width_limit") == 1);
    CHECK_FALSE(graph.bitFlowGapReasons.contains("unresolved_source_range"));
    REQUIRE(graph.bitFlowGaps.size() == 1);
    CHECK(graph.bitFlowGaps[0].scopePath == "bit_flow_gaps_top");
    CHECK(graph.bitFlowGaps[0].reason == "width_limit");
    CHECK(graph.bitFlowGaps[0].lhsWidth == 4097);
    CHECK(graph.bitFlowGaps[0].rhsWidth == 4097);
    CHECK(graph.bitFlowGaps[0].location.valid());
    std::set<int64_t> candidateBits;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() == "bit_flow_gaps_top.u_wide_source.o_data" &&
            conn.dest.fullPath() == "bit_flow_gaps_top.u_wide_sink.i_data") {
            CHECK_FALSE(conn.sourceBits);
            CHECK_FALSE(conn.destBits);
        }
        if (conn.source.fullPath() == "bit_flow_gaps_top.u_bit_source.o_data" &&
            conn.dest.fullPath() == "bit_flow_gaps_top.u_bit_sink.i_data") {
            CHECK(conn.kind == ConnectionKind::Approximate);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == conn.sourceBits->high);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 0);
            candidateBits.insert(conn.sourceBits->low);
        }
    }
    CHECK(candidateBits == std::set<int64_t>{0, 1, 2, 3, 4, 5, 6, 7});
}

TEST_CASE("Extractor: constant unpacked-array elements retain positional bit flow", "[extractor][slice][array]") {
    auto result = compileFile("sv/unpacked_array_element.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "unpacked_array_element_top");
    const auto graph = extractor.extract();

    bool foundExact = false;
    bool dynamicFromSource = false;
    bool dynamicFromOther = false;
    bool crossedElements = false;
    bool foundWholeArrayPort = false;
    bool redundantCoarseRow = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() == "unpacked_array_element_top.u_whole.o_data" &&
            conn.dest.fullPath() == "unpacked_array_element_top.u_whole_sink.i_data") {
            CHECK(conn.kind == ConnectionKind::Approximate);
            foundWholeArrayPort = true;
        }
        if (conn.source.fullPath() == "unpacked_array_element_top.u_other.o_data" &&
            conn.dest.fullPath() == "unpacked_array_element_top.u_copied.i_data")
            crossedElements = true;
        if (conn.dest.fullPath() == "unpacked_array_element_top.u_dynamic.i_data") {
            CHECK(conn.kind == ConnectionKind::Approximate);
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            if (conn.source.fullPath() == "unpacked_array_element_top.u_source.o_data")
                dynamicFromSource = conn.kind == ConnectionKind::Approximate;
            if (conn.source.fullPath() == "unpacked_array_element_top.u_other.o_data")
                dynamicFromOther = conn.kind == ConnectionKind::Approximate;
        }
        if (conn.source.fullPath() != "unpacked_array_element_top.u_source.o_data")
            continue;
        if (conn.dest.fullPath() == "unpacked_array_element_top.u_copied.i_data" && !conn.sourceBits && !conn.destBits)
            redundantCoarseRow = true;
        if (conn.dest.fullPath() == "unpacked_array_element_top.u_copied.i_data" && conn.sourceBits && conn.destBits) {
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            foundExact = true;
        }
    }
    CHECK(foundExact);
    CHECK(dynamicFromSource);
    CHECK(dynamicFromOther);
    CHECK_FALSE(crossedElements);
    CHECK(foundWholeArrayPort);
    CHECK_FALSE(redundantCoarseRow);
    CHECK_FALSE(graph.bitFlowGapReasons.contains("unresolved_source_range"));
}

TEST_CASE("Extractor: packed selections inside unpacked elements keep their owning element",
          "[extractor][slice][array]") {
    auto result = compileFile("sv/mixed_array_selection.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "mixed_array_top");
    const auto graph = extractor.extract();

    const std::string left = "mixed_array_top.u_left.o_data";
    const std::string right = "mixed_array_top.u_right.o_data";
    auto hasExact = [&](const std::string& source, const std::string& dest, int64_t first, int64_t last) {
        bool found = false;
        for (const auto& conn : graph.connections) {
            if (conn.source.fullPath() != source || conn.dest.fullPath() != dest || !conn.sourceBits || !conn.destBits)
                continue;
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == first);
            CHECK(conn.sourceBits->high == last);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == last - first);
            found = true;
        }
        return found;
    };
    CHECK(hasExact(left, "mixed_array_top.u_left_hi.i_data", 4, 7));
    CHECK(hasExact(right, "mixed_array_top.u_right_lo.i_data", 0, 3));
    CHECK(hasExact(left, "mixed_array_top.u_left_bit.i_bit", 6, 6));
    CHECK(hasExact(right, "mixed_array_top.u_chain.i_data", 4, 7));
    CHECK(hasExact("mixed_array_top.u_multi.o_data", "mixed_array_top.u_multi_hi.i_data", 4, 7));
    CHECK(hasExact("mixed_array_top.u_struct.o_data", "mixed_array_top.u_struct_hi.i_data", 4, 7));

    auto hasApprox = [&](const std::string& source, const std::string& dest) {
        return std::any_of(graph.connections.begin(), graph.connections.end(), [&](const Connection& conn) {
            return conn.source.fullPath() == source && conn.dest.fullPath() == dest &&
                   conn.kind == ConnectionKind::Approximate && conn.sourceBits && conn.destBits;
        });
    };
    CHECK(hasApprox(left, "mixed_array_top.u_dynamic_outer.i_bit"));
    CHECK(hasApprox(right, "mixed_array_top.u_dynamic_outer.i_bit"));
    CHECK(hasApprox(left, "mixed_array_top.u_dynamic_inner.i_data"));
    CHECK_FALSE(hasApprox(right, "mixed_array_top.u_dynamic_inner.i_data"));
    CHECK(hasApprox("mixed_array_top.u_struct.o_data", "mixed_array_top.u_struct_dynamic.i_data"));
    CHECK_FALSE(hasApprox("mixed_array_top.u_other_field.o_data", "mixed_array_top.u_struct_dynamic.i_data"));
    CHECK_FALSE(hasApprox("mixed_array_top.u_other_lane.o_data", "mixed_array_top.u_dynamic_fixed_lane.i_data"));

    for (const auto& conn : graph.connections) {
        const auto source = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        CHECK_FALSE((source == right && dest == "mixed_array_top.u_dynamic_inner.i_data"));
        CHECK_FALSE(
            (source == "mixed_array_top.u_other_field.o_data" && dest == "mixed_array_top.u_struct_dynamic.i_data"));
        CHECK_FALSE(
            (source == "mixed_array_top.u_other_lane.o_data" && dest == "mixed_array_top.u_dynamic_fixed_lane.i_data"));
        CHECK_FALSE(
            (source == "mixed_array_top.u_bank_extra.o_data" &&
             (dest == "mixed_array_top.u_dynamic_outer.i_bit" || dest == "mixed_array_top.u_dynamic_inner.i_data")));
    }

    std::set<std::pair<std::string, int64_t>> dynamic;
    for (const auto& conn : graph.connections) {
        const auto source = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        if (dest == "mixed_array_top.u_dynamic_outer.i_bit" || dest == "mixed_array_top.u_dynamic_inner.i_data" ||
            dest == "mixed_array_top.u_struct_dynamic.i_data") {
            CHECK(conn.kind == ConnectionKind::Approximate);
            if (conn.sourceBits) {
                REQUIRE(conn.destBits);
                CHECK(conn.destBits->low == 0);
                CHECK(conn.destBits->high == (dest.ends_with(".i_bit") ? 0 : 3));
                CHECK(conn.sourceBits->width() == conn.destBits->width());
                dynamic.emplace(source, conn.sourceBits->low);
            }
        }
        CHECK_FALSE((source == left && dest == "mixed_array_top.u_right_lo.i_data"));
        CHECK_FALSE((source == right &&
                     (dest == "mixed_array_top.u_left_hi.i_data" || dest == "mixed_array_top.u_left_bit.i_bit")));
    }
    CHECK(dynamic == std::set<std::pair<std::string, int64_t>>{
                         {left, 6}, {right, 6}, {left, 0}, {left, 4}, {"mixed_array_top.u_struct.o_data", 4}});
}

TEST_CASE("Extractor: packed-struct array elements retain ordinal bit flow", "[extractor][slice][struct]") {
    auto result = compileFile("sv/packed_struct_array_element.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "packed_struct_array_top");
    const auto graph = extractor.extract();

    bool exactCopied = false;
    bool exactOther = false;
    bool exactAscending = false;
    bool exactWholePort = false;
    bool exactWholeAscendingPort = false;
    bool crossedElement = false;
    std::set<std::string> dynamicCandidates;
    bool directDynamic = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() == "packed_struct_array_top.u_other.o_data" &&
            conn.dest.fullPath() == "packed_struct_array_top.u_copied.i_data")
            crossedElement = true;
        if (conn.source.fullPath() == "packed_struct_array_top.u_source.o_data" &&
            conn.dest.fullPath() == "packed_struct_array_top.u_other_copied.i_data")
            crossedElement = true;
        if (conn.source.fullPath() == "packed_struct_array_top.u_ascending_other.o_data" &&
            conn.dest.fullPath() == "packed_struct_array_top.u_ascending_copied.i_data")
            crossedElement = true;
        if (conn.dest.fullPath() == "packed_struct_array_top.u_selected.i_data" && conn.sourceBits && conn.destBits) {
            directDynamic |= conn.kind == ConnectionKind::Direct;
            CHECK(conn.kind == ConnectionKind::Approximate);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            dynamicCandidates.insert(conn.source.fullPath());
        }
        if (conn.source.fullPath() == "packed_struct_array_top.u_source.o_data" &&
            conn.dest.fullPath() == "packed_struct_array_top.u_copied.i_data" && conn.sourceBits && conn.destBits) {
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            exactCopied = true;
        }
        if (conn.source.fullPath() == "packed_struct_array_top.u_other.o_data" &&
            conn.dest.fullPath() == "packed_struct_array_top.u_other_copied.i_data" && conn.sourceBits &&
            conn.destBits) {
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            exactOther = true;
        }
        if (conn.source.fullPath() == "packed_struct_array_top.u_ascending.o_data" &&
            conn.dest.fullPath() == "packed_struct_array_top.u_ascending_copied.i_data" && conn.sourceBits &&
            conn.destBits) {
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == 0);
            CHECK(conn.sourceBits->high == 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            exactAscending = true;
        }
        if (conn.source.fullPath() == "packed_struct_array_top.u_whole.o_data" &&
            conn.dest.fullPath() == "packed_struct_array_top.u_whole_copied.i_data" && conn.sourceBits &&
            conn.destBits) {
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == 8);
            CHECK(conn.sourceBits->high == 15);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            exactWholePort = true;
        }
        if (conn.source.fullPath() == "packed_struct_array_top.u_whole_ascending.o_data" &&
            conn.dest.fullPath() == "packed_struct_array_top.u_whole_ascending_copied.i_data" && conn.sourceBits &&
            conn.destBits) {
            CHECK(conn.kind == ConnectionKind::Direct);
            CHECK(conn.sourceBits->low == 8);
            CHECK(conn.sourceBits->high == 15);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            exactWholeAscendingPort = true;
        }
    }
    CHECK(exactCopied);
    CHECK(exactOther);
    CHECK(exactAscending);
    CHECK(exactWholePort);
    CHECK(exactWholeAscendingPort);
    CHECK_FALSE(crossedElement);
    CHECK_FALSE(directDynamic);
    CHECK(dynamicCandidates ==
          std::set<std::string>{"packed_struct_array_top.u_source.o_data", "packed_struct_array_top.u_other.o_data"});
}

TEST_CASE("Extractor: nested packed-array elements map distinct ordinal lanes", "[extractor][slice][packed]") {
    auto result = compileFile("sv/nested_packed_array.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "nested_packed_array_top");
    const auto graph = extractor.extract();

    bool high = false;
    bool low = false;
    bool bit = false;
    bool chain = false;
    bool ascending = false;
    bool crossed = false;
    std::set<int64_t> dynamicCandidateLows;
    bool dynamicDirect = false;
    for (const auto& conn : graph.connections) {
        const auto source = conn.source.fullPath();
        const auto dest = conn.dest.fullPath();
        if (dest == "nested_packed_array_top.u_dynamic.i_data" && conn.sourceBits && conn.destBits) {
            dynamicDirect |= conn.kind == ConnectionKind::Direct;
            CHECK(conn.kind == ConnectionKind::Approximate);
            CHECK(conn.sourceBits->high == conn.sourceBits->low + 7);
            CHECK(conn.destBits->low == 0);
            CHECK(conn.destBits->high == 7);
            dynamicCandidateLows.insert(conn.sourceBits->low);
        }
        if (!conn.sourceBits || !conn.destBits)
            continue;
        if (source == "nested_packed_array_top.u_source.o_data" && dest == "nested_packed_array_top.u_high.i_data") {
            high |= conn.kind == ConnectionKind::Direct && conn.sourceBits->low == 40 && conn.sourceBits->high == 47 &&
                    conn.destBits->low == 0 && conn.destBits->high == 7;
            crossed |= conn.sourceBits->low != 40 || conn.sourceBits->high != 47;
        }
        if (source == "nested_packed_array_top.u_source.o_data" && dest == "nested_packed_array_top.u_low.i_data") {
            low |= conn.kind == ConnectionKind::Direct && conn.sourceBits->low == 8 && conn.sourceBits->high == 15 &&
                   conn.destBits->low == 0 && conn.destBits->high == 7;
            crossed |= conn.sourceBits->low != 8 || conn.sourceBits->high != 15;
        }
        if (source == "nested_packed_array_top.u_source.o_data" && dest == "nested_packed_array_top.u_bit.i_bit") {
            bit |= conn.kind == ConnectionKind::Direct && conn.sourceBits->low == 43 && conn.sourceBits->high == 43 &&
                   conn.destBits->low == 0 && conn.destBits->high == 0;
            crossed |= conn.sourceBits->low != 43 || conn.sourceBits->high != 43;
        }
        if (source == "nested_packed_array_top.u_source.o_data" && dest == "nested_packed_array_top.u_chain.i_data") {
            chain |= conn.kind == ConnectionKind::Direct && conn.sourceBits->low == 40 && conn.sourceBits->high == 47 &&
                     conn.destBits->low == 0 && conn.destBits->high == 7;
            crossed |= conn.sourceBits->low != 40 || conn.sourceBits->high != 47;
        }
        if (source == "nested_packed_array_top.u_ascending_source.o_data" &&
            dest == "nested_packed_array_top.u_ascending_high.i_data") {
            ascending |= conn.kind == ConnectionKind::Direct && conn.sourceBits->low == 40 &&
                         conn.sourceBits->high == 47 && conn.destBits->low == 0 && conn.destBits->high == 7;
            crossed |= conn.sourceBits->low != 40 || conn.sourceBits->high != 47;
        }
    }
    CHECK(high);
    CHECK(low);
    CHECK(bit);
    CHECK(chain);
    CHECK(ascending);
    CHECK_FALSE(crossed);
    CHECK_FALSE(dynamicDirect);
    CHECK(dynamicCandidateLows == std::set<int64_t>{24, 32, 40});
}

TEST_CASE("Extractor: elaborated generated-bank part selects preserve distinct lanes", "[extractor][slice][generate]") {
    auto result = compileFile("sv/generated_indexed_part_select.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "generated_indexed_part_select_top");
    const auto graph = extractor.extract();

    const std::string source = "generated_indexed_part_select_top.u_source.data_o";
    for (int bank = 0; bank < 4; ++bank) {
        const std::string prefix = "generated_indexed_part_select_top.gen_banks[" + std::to_string(bank) + "].";
        for (const auto& sink : {"u_sink", "u_down"}) {
            const std::string dest = prefix + sink + ".data_i";
            int matching = 0;
            for (const auto& connection : graph.connections) {
                if (connection.source.fullPath() != source || connection.dest.fullPath() != dest)
                    continue;
                REQUIRE(connection.sourceBits);
                REQUIRE(connection.destBits);
                CHECK(connection.kind == ConnectionKind::Direct);
                CHECK(connection.sourceBits->low == bank * 10);
                CHECK(connection.sourceBits->high == bank * 10 + 7);
                CHECK(connection.destBits->low == 0);
                CHECK(connection.destBits->high == 7);
                ++matching;
            }
            CHECK(matching == 1);
        }
        const std::string ascendingDest = prefix + "u_ascending.data_i";
        const bool ascendingLane =
            std::any_of(graph.connections.begin(), graph.connections.end(), [&](const Connection& connection) {
                return connection.source.fullPath() == "generated_indexed_part_select_top.u_ascending_source.data_o" &&
                       connection.dest.fullPath() == ascendingDest && connection.kind == ConnectionKind::Direct &&
                       connection.sourceBits && connection.destBits && connection.sourceBits->low == 24 - bank * 8 &&
                       connection.sourceBits->high == 31 - bank * 8 && connection.destBits->low == 0 &&
                       connection.destBits->high == 7;
            });
        CHECK(ascendingLane);
    }
    CHECK(graph.bitFlowGapReasons.count("unresolved_destination_range") == 0);
    std::set<int64_t> starts;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != source ||
            conn.dest.fullPath() != "generated_indexed_part_select_top.u_dynamic.data_i")
            continue;
        CHECK(conn.kind == ConnectionKind::Approximate);
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.destBits->low == 0);
        CHECK(conn.destBits->high == std::min<int64_t>(7, 39 - conn.sourceBits->low));
        CHECK(conn.sourceBits->width() == conn.destBits->width());
        starts.insert(conn.sourceBits->low);
    }
    CHECK(starts.size() == 40);
}

TEST_CASE("Extractor: implicit width conversions preserve low bits and signed extension",
          "[extractor][slice][conversion]") {
    auto result = compileFile("sv/width_conversion_flow.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "width_conversion_flow_top");
    const auto graph = extractor.extract();

    auto hasRange = [&](const std::string& source, const std::string& dest, int64_t sourceLow, int64_t sourceHigh,
                        int64_t destLow, int64_t destHigh) {
        return std::any_of(graph.connections.begin(), graph.connections.end(), [&](const Connection& conn) {
            return conn.source.fullPath() == source && conn.dest.fullPath() == dest &&
                   conn.kind == ConnectionKind::Direct && conn.sourceBits && conn.destBits &&
                   conn.sourceBits->low == sourceLow && conn.sourceBits->high == sourceHigh &&
                   conn.destBits->low == destLow && conn.destBits->high == destHigh;
        });
    };
    const std::string top = "width_conversion_flow_top.";
    CHECK(hasRange(top + "u_unsigned.o_data", top + "u_zero.i_data", 0, 3, 0, 3));
    CHECK(hasRange(top + "u_signed.o_data", top + "u_sign.i_data", 0, 3, 0, 3));
    CHECK(hasRange(top + "u_ascending_signed.o_data", top + "u_ascending_sign.i_data", 0, 3, 0, 3));
    CHECK(hasRange(top + "u_signed.o_data", top + "u_signed_slice.i_data", 0, 3, 0, 3));
    CHECK(hasRange(top + "u_wide.o_data", top + "u_truncated.i_data", 0, 3, 0, 3));
    for (int64_t bit = 4; bit < 8; ++bit)
        CHECK(hasRange(top + "u_signed.o_data", top + "u_sign.i_data", 3, 3, bit, bit));
    for (int64_t bit = 4; bit < 8; ++bit)
        CHECK(hasRange(top + "u_ascending_signed.o_data", top + "u_ascending_sign.i_data", 3, 3, bit, bit));
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() == top + "u_signed.o_data" &&
            conn.dest.fullPath() == top + "u_signed_slice.i_data" && conn.destBits)
            CHECK(conn.destBits->high <= 3);
        if (conn.source.fullPath() == top + "u_signed.o_data" && conn.dest.fullPath() == top + "u_sign.i_data" &&
            conn.kind == ConnectionKind::Direct)
            REQUIRE(conn.sourceBits);
        if (conn.source.fullPath() == top + "u_wide.o_data" && conn.dest.fullPath() == top + "u_truncated.i_data" &&
            conn.kind == ConnectionKind::Direct) {
            REQUIRE(conn.sourceBits);
            CHECK(conn.sourceBits->high <= 3);
        }
    }
}

TEST_CASE("Extractor: explicit size casts map simple integral widths", "[extractor][slice][conversion]") {
    auto result = compileFile("sv/width_conversion_flow.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "width_conversion_flow_top");
    const auto graph = extractor.extract();
    const std::string top = "width_conversion_flow_top.";
    auto hasRange = [&](const std::string& source, const std::string& dest, int64_t sourceLow, int64_t sourceHigh,
                        int64_t destLow, int64_t destHigh) {
        return std::any_of(graph.connections.begin(), graph.connections.end(), [&](const Connection& conn) {
            return conn.source.fullPath() == source && conn.dest.fullPath() == dest &&
                   conn.kind == ConnectionKind::Direct && conn.sourceBits && conn.destBits &&
                   conn.sourceBits->low == sourceLow && conn.sourceBits->high == sourceHigh &&
                   conn.destBits->low == destLow && conn.destBits->high == destHigh;
        });
    };
    CHECK(hasRange(top + "u_unsigned.o_data", top + "u_cast.i_data", 0, 3, 0, 3));
    CHECK(hasRange(top + "u_signed.o_data", top + "u_cast_signed.i_data", 0, 3, 0, 3));
    for (int64_t bit = 4; bit < 8; ++bit)
        CHECK(hasRange(top + "u_signed.o_data", top + "u_cast_signed.i_data", 3, 3, bit, bit));
    CHECK(hasRange(top + "u_wide.o_data", top + "u_cast_truncated.i_data", 0, 3, 0, 3));
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() == top + "u_unsigned.o_data" && conn.dest.fullPath() == top + "u_cast.i_data" &&
            conn.kind == ConnectionKind::Direct) {
            REQUIRE(conn.destBits);
            CHECK(conn.destBits->high <= 3);
        }
        if (conn.source.fullPath() == top + "u_signed.o_data" && conn.dest.fullPath() == top + "u_cast_signed.i_data" &&
            conn.kind == ConnectionKind::Direct)
            REQUIRE(conn.sourceBits);
        if (conn.source.fullPath() == top + "u_wide.o_data" &&
            conn.dest.fullPath() == top + "u_cast_truncated.i_data" && conn.kind == ConnectionKind::Direct) {
            REQUIRE(conn.sourceBits);
            CHECK(conn.sourceBits->high <= 3);
        }
    }
    CHECK(graph.bitFlowGapReasons.find("width_changing_conversion") == graph.bitFlowGapReasons.end());
}

TEST_CASE("Extractor: explicit size casts map concatenated source lanes", "[extractor][slice][conversion]") {
    auto result = compileFile("sv/width_conversion_flow.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "width_conversion_flow_top");
    const auto graph = extractor.extract();
    const std::string top = "width_conversion_flow_top.";
    auto hasRange = [&](const std::string& source, const std::string& dest, int64_t sourceLow, int64_t sourceHigh,
                        int64_t destLow, int64_t destHigh) {
        return std::any_of(graph.connections.begin(), graph.connections.end(), [&](const Connection& conn) {
            return conn.source.fullPath() == source && conn.dest.fullPath() == dest &&
                   conn.kind == ConnectionKind::Direct && conn.sourceBits && conn.destBits &&
                   conn.sourceBits->low == sourceLow && conn.sourceBits->high == sourceHigh &&
                   conn.destBits->low == destLow && conn.destBits->high == destHigh;
        });
    };
    CHECK(hasRange(top + "u_wide.o_data", top + "u_cast_concat_truncated.i_data", 0, 3, 0, 3));
    CHECK(hasRange(top + "u_unsigned.o_data", top + "u_cast_concat_truncated.i_data", 0, 1, 4, 5));
    CHECK(hasRange(top + "u_signed.o_data", top + "u_cast_concat_extended.i_data", 0, 3, 0, 3));
    CHECK(hasRange(top + "u_unsigned.o_data", top + "u_cast_concat_extended.i_data", 0, 3, 4, 7));
    for (const auto& conn : graph.connections) {
        if (conn.dest.fullPath() == top + "u_cast_concat_truncated.i_data" &&
            conn.source.fullPath() == top + "u_unsigned.o_data" && conn.sourceBits)
            CHECK(conn.sourceBits->high <= 1);
        if (conn.dest.fullPath() == top + "u_cast_concat_extended.i_data" && conn.destBits)
            CHECK(conn.destBits->high <= 7);
        if ((conn.dest.fullPath() == top + "u_cast_concat_truncated.i_data" ||
             conn.dest.fullPath() == top + "u_cast_concat_extended.i_data") &&
            conn.kind == ConnectionKind::Direct) {
            REQUIRE(conn.sourceBits);
            REQUIRE(conn.destBits);
        }
    }
    CHECK(graph.bitFlowGapReasons.find("width_changing_conversion") == graph.bitFlowGapReasons.end());
}

TEST_CASE("Extractor: a net narrower than both ports is a truncation, not a full alias",
          "[extractor][width][narrowing]") {
    auto result = compileFile("sv/width_narrow_net.sv");
    REQUIRE(result);
    struct Verdict {
        size_t connections = 0;
        std::optional<Connection> conn;
        std::vector<Issue> issues;
        std::vector<RiskItem> risks;
    };
    auto run = [&](const std::string& top) {
        ConnectionExtractor extractor(*result.compilation, top);
        const auto graph = extractor.extract();
        Verdict v;
        v.connections = graph.connections.size();
        for (const auto& conn : graph.connections)
            if (conn.source.fullPath() == top + ".u_s.o_data" && conn.dest.fullPath() == top + ".u_k.i_data")
                v.conn = conn;
        v.issues = WidthChecker().check(graph);
        ReportData data;
        data.graph = graph;
        data.active = v.issues;
        v.risks = AnalysisEngine().analyze(data).risks;
        return v;
    };

    for (const auto& [top, net] : {std::pair{"narrow_net_top", "narrow_net_top.n"},
                                   std::pair{"narrow_net_wide_sink_top", "narrow_net_wide_sink_top.n"},
                                   std::pair{"narrow_net_cast_top", "narrow_net_cast_top.n"},
                                   std::pair{"narrow_net_if_top", "narrow_net_if_top.u_if.d"}}) {
        INFO(top);
        const auto v = run(top);
        CHECK(v.connections == 1);
        REQUIRE(v.conn);
        CHECK(v.conn->kind == ConnectionKind::Direct);
        REQUIRE(v.conn->sourceBits);
        REQUIRE(v.conn->destBits);
        CHECK(v.conn->sourceBits->low == 0);
        CHECK(v.conn->sourceBits->high == 3);
        CHECK(v.conn->destBits->low == 0);
        CHECK(v.conn->destBits->high == 3);
        REQUIRE(v.conn->narrowing);
        CHECK(v.conn->narrowing->net == net);
        CHECK(v.conn->narrowing->width == 4);
        CHECK(v.conn->narrowing->cast == (std::string(top) == "narrow_net_cast_top"));
        REQUIRE(v.issues.size() == 1);
        CHECK(v.issues[0].severity == Issue::Severity::ERROR);
        CHECK(v.issues[0].detail.starts_with("Truncation: 8 bits → 4 bits through "));
        CHECK(v.issues[0].detail.ends_with(
            "net '" + std::string(net) + "'" +
            (v.conn->narrowing->cast ? " into '" + std::string(top) + ".u_k.i_data'" : std::string()) +
            ", bits [7:4] lost"));
        REQUIRE(v.risks.size() == 1);
        CHECK(v.risks[0].level == RiskItem::Level::HIGH);
    }

    // One driver through a narrow net is one finding, however many sinks it reaches.
    for (const auto* top : {"narrow_net_two_sinks_top", "narrow_net_inout_top"}) {
        INFO(top);
        ConnectionExtractor extractor(*result.compilation, top);
        const auto graph = extractor.extract();
        CHECK(std::count_if(graph.connections.begin(), graph.connections.end(),
                            [](const Connection& conn) { return conn.narrowing.has_value(); }) == 2);
        const auto issues = WidthChecker().check(graph);
        REQUIRE(issues.size() == 1);
        CHECK(issues[0].detail == fmt::format("Truncation: 8 bits → 4 bits through net '{}.n', bits [7:4] lost", top));
    }
    {
        ConnectionExtractor extractor(*result.compilation, "narrow_net_two_drivers_top");
        std::vector<std::string> ports;
        for (const auto& issue : WidthChecker().check(extractor.extract())) {
            CHECK(issue.detail ==
                  "Truncation: 8 bits → 4 bits through net 'narrow_net_two_drivers_top.n', bits [7:4] lost");
            ports.push_back(issue.port.fullPath());
        }
        CHECK(ports == std::vector<std::string>{"narrow_net_two_drivers_top.u_d1.o_data",
                                                "narrow_net_two_drivers_top.u_d2.o_data"});
    }
    {
        ConnectionExtractor extractor(*result.compilation, "narrow_net_two_casts_top");
        std::vector<std::string> details;
        for (const auto& issue : WidthChecker().check(extractor.extract()))
            details.push_back(issue.detail);
        const std::string cast = "Truncation: 8 bits → 4 bits through a 4-bit cast of net 'narrow_net_two_casts_top.n'";
        CHECK(details ==
              std::vector<std::string>{cast + " into 'narrow_net_two_casts_top.u_k.i_data', bits [7:4] lost",
                                       cast + " into 'narrow_net_two_casts_top.u_j.i_data', bits [7:4] lost"});
    }
    const auto bit = run("narrow_net_bit_top");
    REQUIRE(bit.issues.size() == 1);
    CHECK(bit.issues[0].detail == "Truncation: 8 bits → 1 bit through net 'narrow_net_bit_top.n', bits [7:1] lost");

    // Neighbours keep their verdicts.
    const auto equal = run("narrow_net_equal_top");
    REQUIRE(equal.conn);
    CHECK(equal.conn->kind == ConnectionKind::Direct);
    CHECK_FALSE(equal.conn->narrowing);
    CHECK_FALSE(equal.conn->sourceBits);
    CHECK(equal.issues.empty());

    for (const auto& [top, from, to] :
         {std::tuple{"narrow_net_zext_top", 8, 16}, std::tuple{"narrow_net_source_width_top", 4, 8}}) {
        INFO(top);
        const auto v = run(top);
        REQUIRE(v.conn);
        CHECK_FALSE(v.conn->narrowing);
        REQUIRE(v.issues.size() == 1);
        CHECK(v.issues[0].severity == Issue::Severity::WARN);
        CHECK(v.issues[0].detail == fmt::format("Zero-extension: {} bits → {} bits", from, to));
        REQUIRE(v.risks.size() == 1);
        CHECK(v.risks[0].level == RiskItem::Level::LOW);
    }
}

TEST_CASE("Extractor: width-changing port bindings retain exact ordinal lanes", "[extractor][bit-port]") {
    auto result = compileFile("sv/bit_port_coverage.sv");
    REQUIRE(result);
    for (const auto& [top, sourceLow, destLow, truncates] :
         {std::tuple{"output_slice", 0, 4, true}, std::tuple{"input_slice", 4, 0, false},
          std::tuple{"ascending_slice", 4, 0, false}, std::tuple{"assign_slice", 0, 0, false},
          std::tuple{"narrow_copy", 0, 0, true}, std::tuple{"matching_slice", 4, 0, false},
          std::tuple{"padded_slice", 4, 0, false}, std::tuple{"sized_slice", 4, 0, false}}) {
        INFO(top);
        const auto graph = ConnectionExtractor(*result.compilation, top).extract();
        REQUIRE(graph.connections.size() == 1);
        const auto& conn = graph.connections.front();
        CHECK(conn.source.fullPath() == std::string(top) + ".u_s.o_data");
        CHECK(conn.dest.fullPath() == std::string(top) + ".u_k.i_data");
        CHECK(conn.kind == ConnectionKind::Direct);
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        CHECK(conn.sourceBits->low == sourceLow);
        CHECK(conn.sourceBits->high == sourceLow + 3);
        CHECK(conn.destBits->low == destLow);
        CHECK(conn.destBits->high == destLow + 3);
        const auto issues = WidthChecker().check(graph);
        if (truncates) {
            REQUIRE(issues.size() == 1);
            CHECK(issues.front().type == Issue::Type::WIDTH_MISMATCH);
            CHECK(issues.front().severity == Issue::Severity::ERROR);
            CHECK(issues.front().detail.find("[7:4]") != std::string::npos);
        } else if (std::string_view(top) == "matching_slice" || std::string_view(top) == "padded_slice" ||
                   std::string_view(top) == "sized_slice") {
            CHECK(issues.empty());
        } else {
            REQUIRE(issues.size() == 1);
            CHECK(issues[0].severity == Issue::Severity::WARN);
            CHECK(issues[0].detail == "Zero-extension: 4 bits → 8 bits");
        }
    }

    // A narrow slice of a wider source still extends at this input.
    ReportData data;
    data.graph = ConnectionExtractor(*result.compilation, "wide_slice").extract();
    data.active = WidthChecker().check(data.graph);
    const auto risks = AnalysisEngine().analyze(data).risks;
    REQUIRE(risks.size() == 1);
    CHECK(risks.front().level == RiskItem::Level::LOW);

    const auto offset = ConnectionExtractor(*result.compilation, "offset_bit").extract();
    REQUIRE(offset.connections.size() == 1);
    REQUIRE(offset.connections[0].sourceBits);
    CHECK(offset.connections[0].sourceBits->low == 3);
    CHECK(offset.connections[0].sourceBits->high == 3);

    const auto graph = ConnectionExtractor(*result.compilation, "signed_copy").extract();
    const auto issues = WidthChecker().check(graph);
    REQUIRE(issues.size() == 1);
    CHECK(issues[0].severity == Issue::Severity::INFO);
    std::set<int64_t> signBits;
    for (const auto& conn : graph.connections) {
        REQUIRE(conn.sourceBits);
        REQUIRE(conn.destBits);
        if (conn.sourceBits->low == 3 && conn.sourceBits->high == 3)
            signBits.insert(conn.destBits->low);
    }
    CHECK(signBits == std::set<int64_t>{4, 5, 6, 7});
}

TEST_CASE("Extractor: undriven inputs account for local writers and overlapping drivers", "[extractor][bit-port]") {
    auto result = compileFile("sv/bit_port_coverage.sv");
    REQUIRE(result);
    for (const auto& [top, missing] :
         {std::pair{"low_only", "[7:4]"}, std::pair{"output_slice", "[3:0]"}, std::pair{"split_gap", "[7:6]"},
          std::pair{"no_driver", "[7:0]"}, std::pair{"sized_gap", "[1:0]"}, std::pair{"padded_gap", "[7:6]"},
          std::pair{"signed_gap", "[7:2]"}}) {
        INFO(top);
        const auto graph = ConnectionExtractor(*result.compilation, top).extract();
        const auto issues = UndrivenChecker().check(graph);
        REQUIRE(issues.size() == 1);
        CHECK(issues.front().type == Issue::Type::UNDRIVEN_INPUT);
        CHECK(issues.front().severity == Issue::Severity::ERROR);
        CHECK(issues.front().port.fullPath() == std::string(top) + ".u_k.i_data");
        CHECK(issues.front().detail.find(missing) != std::string::npos);
    }
    const auto gaps = UndrivenChecker().check(ConnectionExtractor(*result.compilation, "indexed_gap").extract());
    REQUIRE(gaps.size() == 1);
    CHECK(gaps.front().detail.find("[1:0], [5:4]") != std::string::npos);
    for (const auto* top :
         {"high_tied", "high_reg", "split_ok", "input_slice", "ascending_slice", "assign_slice", "narrow_copy",
          "matching_slice", "dynamic_write", "indirect_writes", "signed_copy", "sized_slice", "padded_slice"}) {
        INFO(top);
        const auto graph = ConnectionExtractor(*result.compilation, top).extract();
        REQUIRE_FALSE(graph.allPorts.empty());
        CHECK(UndrivenChecker().check(graph).empty());
    }
}

TEST_CASE("Extractor: split port lanes survive whole wire and packed struct copies", "[extractor][struct-copy]") {
    auto result = compileFile("sv/struct_wire_copy.sv");
    REQUIRE(result);
    for (const auto* top : {"split_struct", "split_wire"}) {
        DYNAMIC_SECTION(top) {
            const auto graph = ConnectionExtractor(*result.compilation, top).extract();
            REQUIRE(graph.connections.size() == 2);
            std::set<std::string> drivers;
            for (const auto& conn : graph.connections) {
                drivers.insert(conn.source.instancePath);
                const int low = conn.source.instancePath == std::string(top) + ".lower" ? 0 : 4;
                REQUIRE(conn.sourceBits);
                REQUIRE(conn.destBits);
                CHECK(conn.kind == ConnectionKind::Direct);
                CHECK(conn.dest.fullPath() == std::string(top) + ".sink.data");
                CHECK(conn.sourceBits->low == 0);
                CHECK(conn.sourceBits->high == 3);
                CHECK(conn.destBits->low == low);
                CHECK(conn.destBits->high == low + 3);
            }
            CHECK(drivers == std::set<std::string>{std::string(top) + ".lower", std::string(top) + ".upper"});
            CHECK(UndrivenChecker().check(graph).empty());
            CHECK(WidthChecker().check(graph).empty());
        }
    }
}

TEST_CASE("Extractor: uncovered bits follow exact copies through packed fields", "[extractor][struct-copy]") {
    auto result = compileFile("sv/struct_wire_copy.sv");
    REQUIRE(result);
    for (const auto& [top, missing, low] :
         {std::tuple{"missing_input", "[7:4]", 0}, std::tuple{"missing_field", "[7:4]", 0},
          std::tuple{"missing_swapped", "[3:0]", 4}, std::tuple{"tied_field", "", 0},
          std::tuple{"other_writer", "", 0}}) {
        DYNAMIC_SECTION(top) {
            const auto graph = ConnectionExtractor(*result.compilation, top).extract();
            const auto issues = UndrivenChecker().check(graph);
            if (*missing) {
                REQUIRE(issues.size() == 1);
                CHECK(issues.front().port.fullPath() == std::string(top) + ".sink.data");
                CHECK(issues.front().detail.ends_with(missing));
            } else {
                CHECK(issues.empty());
            }
            REQUIRE(graph.connections.size() == 1);
            const auto& conn = graph.connections.front();
            CHECK(conn.kind == ConnectionKind::Direct);
            REQUIRE(conn.destBits);
            CHECK(conn.destBits->low == low);
            CHECK(conn.destBits->high == low + 3);
        }
    }
}

TEST_CASE("Extractor: sign-changing type cast stays approximate", "[extractor][slice][conversion]") {
    auto result = compileFile("sv/unsupported_width_cast.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "unsupported_width_cast");
    const auto graph = extractor.extract();

    bool approximate = false;
    bool direct = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "unsupported_width_cast.u_source.data_o" ||
            conn.dest.fullPath() != "unsupported_width_cast.u_sink.data_i")
            continue;
        approximate |= conn.kind == ConnectionKind::Approximate;
        direct |= conn.kind == ConnectionKind::Direct;
    }
    CHECK(approximate);
    CHECK_FALSE(direct);
    CHECK(graph.bitFlowGapReasons.at("state_changing_conversion") >= 1);
}

TEST_CASE("Extractor: state-changing type cast is not a direct bit alias", "[extractor][slice][conversion]") {
    auto result = compileFile("sv/state_changing_cast.sv");
    REQUIRE(result);
    ConnectionExtractor extractor(*result.compilation, "state_changing_cast");
    const auto graph = extractor.extract();

    bool approximate = false;
    bool direct = false;
    for (const auto& conn : graph.connections) {
        if (conn.source.fullPath() != "state_changing_cast.u_source.data_o" ||
            conn.dest.fullPath() != "state_changing_cast.u_sink.data_i")
            continue;
        approximate |= conn.kind == ConnectionKind::Approximate;
        direct |= conn.kind == ConnectionKind::Direct;
    }
    CHECK(approximate);
    CHECK_FALSE(direct);
}

TEST_CASE("Extractor: interface modport produces per-signal edges", "[extractor][interface]") {
    auto result = compileFile("sv/interface_modport.sv");
    REQUIRE(result);

    ConnectionExtractor extractor(*result.compilation, "interface_modport");
    auto graph = extractor.extract();

    // Should have connections through the interface
    REQUIRE(graph.connections.size() >= 1);

    // Check that we have per-signal port entries for modport members
    bool hasData = false;
    bool hasValid = false;
    bool hasReady = false;
    for (auto& port : graph.allPorts) {
        if (port.portName == "bus.data") hasData = true;
        if (port.portName == "bus.valid") hasValid = true;
        if (port.portName == "bus.ready") hasReady = true;
    }
    CHECK(hasData);
    CHECK(hasValid);
    CHECK(hasReady);

    // Check that per-signal connections exist between producer and consumer
    bool hasDataEdge = false;
    bool hasValidEdge = false;
    bool hasReadyEdge = false;
    for (const auto& conn : graph.connections) {
        // data: master output -> slave input (producer drives, consumer receives)
        if (conn.source.portName == "bus.data" &&
            conn.source.instancePath == "interface_modport.u_prod" &&
            conn.dest.portName == "bus.data" &&
            conn.dest.instancePath == "interface_modport.u_cons") {
            hasDataEdge = true;
        }
        // valid: master output -> slave input
        if (conn.source.portName == "bus.valid" &&
            conn.source.instancePath == "interface_modport.u_prod" &&
            conn.dest.portName == "bus.valid" &&
            conn.dest.instancePath == "interface_modport.u_cons") {
            hasValidEdge = true;
        }
        // ready: slave output -> master input (consumer drives, producer receives)
        if (conn.source.portName == "bus.ready" &&
            conn.source.instancePath == "interface_modport.u_cons" &&
            conn.dest.portName == "bus.ready" &&
            conn.dest.instancePath == "interface_modport.u_prod") {
            hasReadyEdge = true;
        }
    }
    CHECK(hasDataEdge);
    CHECK(hasValidEdge);
    CHECK(hasReadyEdge);
}
