#include <catch2/catch_test_macros.hpp>
#include "ProtocolChecker.h"
#include "TestUtils.h"

using namespace connect;
using slang::ast::ArgumentDirection;
using testutils::makePort;

TEST_CASE("ProtocolChecker: complete AXI4 write address channel produces no issues") {
    ConnectionGraph graph;
    // All required AW signals present
    graph.allPorts.push_back(makePort("top.u_axi", "axi_awvalid", ArgumentDirection::Out));
    graph.allPorts.push_back(makePort("top.u_axi", "axi_awready", ArgumentDirection::In));
    graph.allPorts.push_back(makePort("top.u_axi", "axi_awaddr", ArgumentDirection::Out, 32));
    graph.allPorts.push_back(makePort("top.u_axi", "axi_awlen", ArgumentDirection::Out, 8));
    graph.allPorts.push_back(makePort("top.u_axi", "axi_awsize", ArgumentDirection::Out, 3));
    graph.allPorts.push_back(makePort("top.u_axi", "axi_awburst", ArgumentDirection::Out, 2));

    ProtocolChecker checker;
    auto issues = checker.check(graph);

    // Filter for AXI4 AW channel issues only
    size_t axi4AwIssues = 0;
    for (auto& iss : issues) {
        if (iss.detail.find("AXI4 ") != std::string::npos &&
            iss.detail.find("channel 'AW'") != std::string::npos) {
            axi4AwIssues++;
        }
    }
    CHECK(axi4AwIssues == 0);
}

TEST_CASE("ProtocolChecker: partial AXI4 write address channel reports PROTOCOL_INCOMPLETE") {
    ConnectionGraph graph;
    // Only AWVALID present, missing AWREADY, AWADDR, etc.
    graph.allPorts.push_back(makePort("top.u_axi", "m_awvalid", ArgumentDirection::Out));

    ProtocolChecker checker;
    auto issues = checker.check(graph);

    bool foundProtocolIssue = false;
    for (auto& iss : issues) {
        if (iss.type == Issue::Type::PROTOCOL_INCOMPLETE &&
            iss.detail.find("AWREADY") != std::string::npos) {
            foundProtocolIssue = true;
            CHECK(iss.severity == Issue::Severity::WARN);
        }
    }
    CHECK(foundProtocolIssue);
}

TEST_CASE("ProtocolChecker: no protocol signals produces no issues") {
    ConnectionGraph graph;
    graph.allPorts.push_back(makePort("top.u_core", "clk", ArgumentDirection::In));
    graph.allPorts.push_back(makePort("top.u_core", "reset_n", ArgumentDirection::In));
    graph.allPorts.push_back(makePort("top.u_core", "data_out", ArgumentDirection::Out, 32));

    ProtocolChecker checker;
    REQUIRE(checker.check(graph).empty());
}

TEST_CASE("ProtocolChecker: complete APB produces no issues") {
    ConnectionGraph graph;
    graph.allPorts.push_back(makePort("top.u_apb", "apb_psel", ArgumentDirection::Out));
    graph.allPorts.push_back(makePort("top.u_apb", "apb_penable", ArgumentDirection::Out));
    graph.allPorts.push_back(makePort("top.u_apb", "apb_pwrite", ArgumentDirection::Out));
    graph.allPorts.push_back(makePort("top.u_apb", "apb_paddr", ArgumentDirection::Out, 32));
    graph.allPorts.push_back(makePort("top.u_apb", "apb_pwdata", ArgumentDirection::Out, 32));
    graph.allPorts.push_back(makePort("top.u_apb", "apb_prdata", ArgumentDirection::In, 32));
    graph.allPorts.push_back(makePort("top.u_apb", "apb_pready", ArgumentDirection::In));

    ProtocolChecker checker;
    auto issues = checker.check(graph);

    // No APB issues
    size_t apbIssues = 0;
    for (auto& iss : issues) {
        if (iss.detail.find("APB") != std::string::npos) {
            apbIssues++;
        }
    }
    CHECK(apbIssues == 0);
}

// --- conn usage review (conn-05): AXI4-Lite is its own protocol, a lone
// data port is not a bus, and each partial channel is reported once.

namespace {
void addAxiLite(ConnectionGraph& graph, const std::string& inst, const std::string& prefix) {
    for (const char* sig :
         {"awvalid", "awready", "awaddr", "awprot", "wvalid", "wready", "wdata", "wstrb", "bvalid", "bready", "bresp",
          "arvalid", "arready", "araddr", "arprot", "rvalid", "rready", "rdata", "rresp"})
        graph.allPorts.push_back(makePort(inst, prefix + sig, ArgumentDirection::Out));
}
} // namespace

TEST_CASE("ProtocolChecker: complete AXI4-Lite bus produces no issues", "[protocol][conn-05]") {
    ConnectionGraph graph;
    addAxiLite(graph, "top.u_csr", "s_axil_");
    auto issues = ProtocolChecker().check(graph);
    for (const auto& issue : issues)
        UNSCOPED_INFO(issue.detail);
    CHECK(issues.empty());
}

TEST_CASE("ProtocolChecker: lone read-data port is not reported as a broken AXI bus", "[protocol][conn-05]") {
    ConnectionGraph graph;
    graph.allPorts.push_back(makePort("top.u_ram", "o_rdata", ArgumentDirection::Out, 32));
    graph.allPorts.push_back(makePort("top.u_ram", "i_wdata", ArgumentDirection::In, 32));
    CHECK(ProtocolChecker().check(graph).empty());
}

TEST_CASE("ProtocolChecker: a partial AXI channel is reported once, not per AXI flavor", "[protocol][conn-05]") {
    ConnectionGraph graph;
    // AXI4 bus (has AWLEN) with an incomplete AW channel.
    graph.allPorts.push_back(makePort("top.u_dma", "m_axi_awvalid", ArgumentDirection::Out));
    graph.allPorts.push_back(makePort("top.u_dma", "m_axi_awready", ArgumentDirection::In));
    graph.allPorts.push_back(makePort("top.u_dma", "m_axi_awlen", ArgumentDirection::Out, 8));

    auto issues = ProtocolChecker().check(graph);
    REQUIRE(issues.size() == 1);
    CHECK(issues[0].detail.starts_with("AXI4 top.u_dma channel 'AW' (prefix 'm_axi_'): found 3/6"));
    CHECK(issues[0].detail.find("AWADDR, AWSIZE, AWBURST") != std::string::npos);
}

TEST_CASE("ProtocolChecker: two buses on one instance are judged separately", "[protocol][conn-05]") {
    ConnectionGraph graph;
    addAxiLite(graph, "top.u_bridge", "s_axil_");
    graph.allPorts.push_back(makePort("top.u_bridge", "m_axil_arvalid", ArgumentDirection::Out));
    graph.allPorts.push_back(makePort("top.u_bridge", "m_axil_arready", ArgumentDirection::In));

    auto issues = ProtocolChecker().check(graph);
    REQUIRE(issues.size() == 1);
    CHECK(issues[0].detail ==
          "AXI4-Lite top.u_bridge channel 'AR' (prefix 'm_axil_'): found 2/3 required signals, missing: ARADDR");
    CHECK(issues[0].port.portName == "m_axil_arvalid");
}
