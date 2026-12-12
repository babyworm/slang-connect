#include <catch2/catch_test_macros.hpp>
#include "ExpectChecker.h"
#include "TestUtils.h"
#include <cstdio>
#include <fstream>

using namespace connect;
using slang::ast::ArgumentDirection;
using testutils::makePort;

// RAII guard to ensure temp files are cleaned up even on assertion failure
struct YamlCleanup {
    std::string path;
    ~YamlCleanup() { std::remove(path.c_str()); }
};

static Connection makeConn(const std::string& srcInst, const std::string& srcPort,
                           const std::string& dstInst, const std::string& dstPort) {
    Connection c;
    c.source = makePort(srcInst, srcPort, ArgumentDirection::Out);
    c.dest = makePort(dstInst, dstPort, ArgumentDirection::In);
    return c;
}

static ConnectionGraph makeExpectTestGraph() {
    ConnectionGraph graph;
    graph.topModule = "soc_top";

    // cpu.o_ibus_addr -> bus.i_cpu_ibus_addr
    auto c1 = makeConn("soc_top.u_cpu", "o_ibus_addr",
                        "soc_top.u_bus", "i_cpu_ibus_addr");
    graph.connections.push_back(c1);
    graph.allPorts.push_back(c1.source);
    graph.allPorts.push_back(c1.dest);
    graph.connectedPorts.insert(c1.source.fullPath());
    graph.connectedPorts.insert(c1.dest.fullPath());

    // bus.o_mem_addr -> mem.i_addr
    auto c2 = makeConn("soc_top.u_bus", "o_mem_addr",
                        "soc_top.u_mem", "i_addr");
    graph.connections.push_back(c2);
    graph.allPorts.push_back(c2.source);
    graph.allPorts.push_back(c2.dest);
    graph.connectedPorts.insert(c2.source.fullPath());
    graph.connectedPorts.insert(c2.dest.fullPath());

    return graph;
}

TEST_CASE("ExpectChecker: all expected connections satisfied, no forbidden", "[expect]") {
    ExpectChecker checker("expected_conn.yaml");
    auto graph = makeExpectTestGraph();
    auto issues = checker.check(graph);

    size_t expectIssues = 0;
    for (const auto& iss : issues) {
        if (iss.type == Issue::Type::EXPECT_MISSING ||
            iss.type == Issue::Type::EXPECT_FORBIDDEN) {
            expectIssues++;
        }
    }
    CHECK(expectIssues == 0);
}

TEST_CASE("ExpectChecker: missing expected connection detected", "[expect]") {
    ExpectChecker checker("expected_conn.yaml");

    // Empty graph -- both expected rules should fail
    ConnectionGraph graph;
    graph.topModule = "soc_top";

    auto issues = checker.check(graph);

    size_t missingCount = 0;
    for (const auto& iss : issues) {
        if (iss.type == Issue::Type::EXPECT_MISSING) {
            CHECK(iss.severity == Issue::Severity::ERROR);
            missingCount++;
        }
    }
    CHECK(missingCount == 2);
}

TEST_CASE("ExpectChecker: forbidden connection detected", "[expect]") {
    ExpectChecker checker("expected_conn.yaml");

    ConnectionGraph graph;
    graph.topModule = "soc_top";

    // Satisfy expected rules
    auto c1 = makeConn("soc_top.u_cpu", "o_ibus_addr",
                        "soc_top.u_bus", "i_cpu_ibus_addr");
    graph.connections.push_back(c1);
    auto c2 = makeConn("soc_top.u_bus", "o_mem_addr",
                        "soc_top.u_mem", "i_addr");
    graph.connections.push_back(c2);

    // Add a forbidden connection: mem -> cpu
    auto bad = makeConn("soc_top.u_mem", "o_debug",
                        "soc_top.u_cpu", "i_debug");
    graph.connections.push_back(bad);

    auto issues = checker.check(graph);

    size_t forbiddenCount = 0;
    for (const auto& iss : issues) {
        if (iss.type == Issue::Type::EXPECT_FORBIDDEN) {
            CHECK(iss.severity == Issue::Severity::ERROR);
            forbiddenCount++;
        }
    }
    CHECK(forbiddenCount == 1);
}

TEST_CASE("ExpectChecker: glob matching works with wildcards", "[expect]") {
    ExpectChecker checker("expected_conn.yaml");

    // Use a different top-level name -- globs should still match via *
    ConnectionGraph graph;
    graph.topModule = "chip_top";

    auto c1 = makeConn("chip_top.u_cpu", "o_ibus_addr",
                        "chip_top.u_bus", "i_cpu_ibus_addr");
    graph.connections.push_back(c1);
    auto c2 = makeConn("chip_top.u_bus", "o_mem_addr",
                        "chip_top.u_mem", "i_addr");
    graph.connections.push_back(c2);

    auto issues = checker.check(graph);

    size_t expectIssues = 0;
    for (const auto& iss : issues) {
        if (iss.type == Issue::Type::EXPECT_MISSING ||
            iss.type == Issue::Type::EXPECT_FORBIDDEN) {
            expectIssues++;
        }
    }
    CHECK(expectIssues == 0);
}

TEST_CASE("ExpectChecker: throws on nonexistent YAML file", "[expect]") {
    CHECK_THROWS(ExpectChecker("no_such_file_xyz.yaml"));
}

TEST_CASE("ExpectChecker: an expect file with no rules is rejected; an empty in-code spec flags nothing",
          "[expect][conn-09]") {
    // A rule-less spec used to load and check nothing, so an --expect gate
    // whose rules were all deleted passed silently.
    YamlCleanup guard{"test_empty_expect.yaml"};
    {
        std::ofstream f(guard.path);
        f << "expected: []\nforbidden: []\n";
    }
    std::string error;
    try {
        ExpectChecker checker(guard.path);
    } catch (const std::runtime_error& e) {
        error = e.what();
    }
    CHECK(error == "--expect 'test_empty_expect.yaml': defines no rules: both 'expected:' and 'forbidden:' "
                   "are empty");

    // Use a graph with some connections -- nothing should be flagged
    ExpectChecker checker(ExpectSpec{});
    CHECK(checker.check(makeExpectTestGraph()).empty());
}

TEST_CASE("ExpectChecker: YAML with only forbidden rules (no expected key)", "[expect]") {
    YamlCleanup guard{"test_forbidden_only.yaml"};
    {
        std::ofstream f(guard.path);
        f << "forbidden:\n"
          << "  - from: \"*.u_mem.*\"\n"
          << "    to: \"*.u_cpu.*\"\n";
    }
    ExpectChecker checker(guard.path);

    // Graph with no forbidden violations
    ConnectionGraph graph;
    graph.topModule = "soc_top";
    auto c1 = makeConn("soc_top.u_cpu", "o_data",
                        "soc_top.u_bus", "i_data");
    graph.connections.push_back(c1);

    auto issues = checker.check(graph);
    size_t expectIssues = 0;
    for (const auto& iss : issues) {
        if (iss.type == Issue::Type::EXPECT_MISSING ||
            iss.type == Issue::Type::EXPECT_FORBIDDEN) {
            expectIssues++;
        }
    }
    CHECK(expectIssues == 0);
}

TEST_CASE("ExpectChecker: multiple expected rules partially satisfied", "[expect]") {
    YamlCleanup guard{"test_partial_expect.yaml"};
    {
        std::ofstream f(guard.path);
        f << "expected:\n"
          << "  - from: \"*.u_cpu.o_data\"\n"
          << "    to: \"*.u_bus.i_data\"\n"
          << "  - from: \"*.u_bus.o_mem_addr\"\n"
          << "    to: \"*.u_mem.i_addr\"\n"
          << "  - from: \"*.u_dma.o_addr\"\n"
          << "    to: \"*.u_bus.i_dma_addr\"\n"
          << "forbidden: []\n";
    }
    ExpectChecker checker(guard.path);

    // Graph satisfies 2 of 3 expected rules (missing dma -> bus)
    ConnectionGraph graph;
    graph.topModule = "soc_top";
    graph.connections.push_back(
        makeConn("soc_top.u_cpu", "o_data", "soc_top.u_bus", "i_data"));
    graph.connections.push_back(
        makeConn("soc_top.u_bus", "o_mem_addr", "soc_top.u_mem", "i_addr"));

    auto issues = checker.check(graph);

    size_t missingCount = 0;
    for (const auto& iss : issues) {
        if (iss.type == Issue::Type::EXPECT_MISSING) {
            missingCount++;
        }
    }
    CHECK(missingCount == 1);
}

TEST_CASE("ExpectChecker: multiple forbidden rules, multiple violations", "[expect]") {
    YamlCleanup guard{"test_multi_forbidden.yaml"};
    {
        std::ofstream f(guard.path);
        f << "expected: []\n"
          << "forbidden:\n"
          << "  - from: \"*.u_mem.*\"\n"
          << "    to: \"*.u_cpu.*\"\n"
          << "  - from: \"*.u_debug.*\"\n"
          << "    to: \"*.u_secure.*\"\n";
    }
    ExpectChecker checker(guard.path);

    ConnectionGraph graph;
    graph.topModule = "soc_top";

    // Connection violating first forbidden rule
    graph.connections.push_back(
        makeConn("soc_top.u_mem", "o_debug", "soc_top.u_cpu", "i_debug"));
    // Connection violating second forbidden rule
    graph.connections.push_back(
        makeConn("soc_top.u_debug", "o_trace", "soc_top.u_secure", "i_trace"));
    // Innocent connection -- should not be flagged
    graph.connections.push_back(
        makeConn("soc_top.u_cpu", "o_data", "soc_top.u_bus", "i_data"));

    auto issues = checker.check(graph);

    size_t forbiddenCount = 0;
    for (const auto& iss : issues) {
        if (iss.type == Issue::Type::EXPECT_FORBIDDEN) {
            CHECK(iss.severity == Issue::Severity::ERROR);
            forbiddenCount++;
        }
    }
    CHECK(forbiddenCount == 2);
}

TEST_CASE("ExpectChecker: glob edge cases", "[expect]") {
    // Test 1: exact match (no wildcards)
    {
        YamlCleanup guard{"test_glob_exact.yaml"};
        {
            std::ofstream f(guard.path);
            f << "expected:\n"
              << "  - from: \"soc_top.u_cpu.o_data\"\n"
              << "    to: \"soc_top.u_bus.i_data\"\n"
              << "forbidden: []\n";
        }
        ExpectChecker checker(guard.path);

        ConnectionGraph graph;
        graph.topModule = "soc_top";
        graph.connections.push_back(
            makeConn("soc_top.u_cpu", "o_data", "soc_top.u_bus", "i_data"));

        auto issues = checker.check(graph);
        size_t missingCount = 0;
        for (const auto& iss : issues) {
            if (iss.type == Issue::Type::EXPECT_MISSING) missingCount++;
        }
        CHECK(missingCount == 0);
    }

    // Test 2: "**" double star (treated same as single star in this globMatch)
    {
        YamlCleanup guard{"test_glob_doublestar.yaml"};
        {
            std::ofstream f(guard.path);
            f << "expected:\n"
              << "  - from: \"**.o_data\"\n"
              << "    to: \"**.i_data\"\n"
              << "forbidden: []\n";
        }
        ExpectChecker checker(guard.path);

        ConnectionGraph graph;
        graph.topModule = "soc_top";
        graph.connections.push_back(
            makeConn("soc_top.u_cpu", "o_data", "soc_top.u_bus", "i_data"));

        auto issues = checker.check(graph);
        size_t missingCount = 0;
        for (const auto& iss : issues) {
            if (iss.type == Issue::Type::EXPECT_MISSING) missingCount++;
        }
        CHECK(missingCount == 0);
    }

    // Test 3: "*" matches everything
    {
        YamlCleanup guard{"test_glob_star.yaml"};
        {
            std::ofstream f(guard.path);
            f << "forbidden:\n"
              << "  - from: \"*\"\n"
              << "    to: \"*\"\n";
        }
        ExpectChecker checker(guard.path);

        ConnectionGraph graph;
        graph.topModule = "soc_top";
        graph.connections.push_back(
            makeConn("soc_top.u_cpu", "o_data", "soc_top.u_bus", "i_data"));

        auto issues = checker.check(graph);
        size_t forbiddenCount = 0;
        for (const auto& iss : issues) {
            if (iss.type == Issue::Type::EXPECT_FORBIDDEN) forbiddenCount++;
        }
        CHECK(forbiddenCount == 1);
    }
}

// --- conn usage review (conn-09): a mistyped expect spec is an error, not
// a spec that silently checks nothing.

namespace {
std::string expectError(const std::string& body) {
    YamlCleanup guard{"test_expect_strict.yaml"};
    {
        std::ofstream f(guard.path);
        f << body;
    }
    try {
        loadExpectSpec(guard.path);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return {};
}
} // namespace

TEST_CASE("ExpectChecker: misspelled or malformed expect files are errors", "[expect][conn-09]") {
    auto typoRoot = expectError("expectd:\n  - from: \"*.a\"\n    to: \"*.b\"\n");
    CHECK(typoRoot.find("--expect 'test_expect_strict.yaml': ") != std::string::npos);
    CHECK(typoRoot.find("unknown top-level key 'expectd'") != std::string::npos);

    CHECK(expectError("expected:\n  from: a\n").find("'expected' must be a list") != std::string::npos);
    CHECK(expectError("forbidden:\n  - from: \"*.a\"\n    too: \"*.b\"\n").find("unknown key 'too'") !=
          std::string::npos);
    CHECK(expectError("expected:\n  - from: \"*.a\"\n").find("is missing 'to'") != std::string::npos);
    CHECK(expectError("expected:\n  - from: \"\"\n    to: x\n").find("non-empty string") != std::string::npos);
    CHECK(expectError("# nothing here\n").find("expected a mapping") != std::string::npos);
    CHECK(expectError("expected: [\n").find("YAML parse error") != std::string::npos);
    // Both sections present but null: the spec would check nothing.
    CHECK(expectError("expected:\nforbidden:\n").find("defines no rules") != std::string::npos);

    std::string missing;
    try {
        loadExpectSpec("no_such_expect.yaml");
    } catch (const std::runtime_error& e) {
        missing = e.what();
    }
    CHECK(missing == "--expect 'no_such_expect.yaml': cannot open file");
}

TEST_CASE("ExpectChecker: an empty section is allowed next to a populated one", "[expect][conn-09]") {
    YamlCleanup guard{"test_expect_empty_section.yaml"};
    {
        std::ofstream f(guard.path);
        f << "expected:\nforbidden:\n  - from: \"*.u_mem.*\"\n    to: \"*.u_cpu.*\"\n";
    }
    auto spec = loadExpectSpec(guard.path);
    CHECK(spec.expected.empty());
    REQUIRE(spec.forbidden.size() == 1);
    CHECK(spec.forbidden[0].from == "*.u_mem.*");
}
