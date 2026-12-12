#include <catch2/catch_test_macros.hpp>
#include "GraphDiff.h"
#include <cstdio>
#include <fstream>

using namespace connect;

// RAII guard to ensure temp files are cleaned up even on assertion failure
struct FileCleanup {
    std::string path;
    ~FileCleanup() { std::remove(path.c_str()); }
};

static DiffInput makeBaseline() {
    DiffInput input;
    input.connections.push_back({"soc_top.u_cpu.o_data", "soc_top.u_bus.i_data", "OK"});
    input.connections.push_back({"soc_top.u_bus.o_mem_addr", "soc_top.u_mem.i_addr", "OK"});
    return input;
}

static DiffInput makeCurrent() {
    DiffInput input;
    // Changed: now WIDTH_MISMATCH
    input.connections.push_back({"soc_top.u_cpu.o_data", "soc_top.u_bus.i_data", "WIDTH_MISMATCH"});
    // Removed: bus -> mem gone
    // Added: new dma connection
    input.connections.push_back({"soc_top.u_dma.o_addr", "soc_top.u_bus.i_dma_addr", "OK"});
    return input;
}

TEST_CASE("GraphDiff: detects added connections") {
    auto baseline = makeBaseline();
    auto current = makeCurrent();
    auto result = computeDiff(baseline, current);

    REQUIRE(result.added.size() == 1);
    CHECK(result.added[0].source == "soc_top.u_dma.o_addr");
    CHECK(result.added[0].dest == "soc_top.u_bus.i_dma_addr");
    CHECK(result.added[0].status == "OK");
}

TEST_CASE("GraphDiff: detects removed connections") {
    auto baseline = makeBaseline();
    auto current = makeCurrent();
    auto result = computeDiff(baseline, current);

    REQUIRE(result.removed.size() == 1);
    CHECK(result.removed[0].source == "soc_top.u_bus.o_mem_addr");
    CHECK(result.removed[0].dest == "soc_top.u_mem.i_addr");
    CHECK(result.removed[0].status == "OK");
}

TEST_CASE("GraphDiff: detects changed status") {
    auto baseline = makeBaseline();
    auto current = makeCurrent();
    auto result = computeDiff(baseline, current);

    REQUIRE(result.changed.size() == 1);
    CHECK(result.changed[0].source == "soc_top.u_cpu.o_data");
    CHECK(result.changed[0].dest == "soc_top.u_bus.i_data");
    CHECK(result.changed[0].oldStatus == "OK");
    CHECK(result.changed[0].newStatus == "WIDTH_MISMATCH");
}

TEST_CASE("GraphDiff: identical inputs produce empty diff") {
    auto baseline = makeBaseline();
    auto same = makeBaseline();
    auto result = computeDiff(baseline, same);

    CHECK(result.empty());
    CHECK(result.added.empty());
    CHECK(result.removed.empty());
    CHECK(result.changed.empty());
}

TEST_CASE("GraphDiff: loadDiffInputFromJson parses connections") {
    FileCleanup guard{"test_diff_input.json"};
    {
        std::ofstream f(guard.path);
        f << R"({
  "version": "1.0",
  "top": "soc_top",
  "summary": { "connections_analyzed": 2, "errors": 1, "warnings": 0, "info": 0, "waived": 0 },
  "issues": [],
  "connections": [
    { "source": "soc_top.u_cpu.o_data[31:0]", "dest": "soc_top.u_bus.i_data[15:0]", "status": "WIDTH_MISMATCH" },
    { "source": "soc_top.u_bus.o_mem_addr[31:0]", "dest": "soc_top.u_mem.i_addr[31:0]", "status": "OK" }
  ]
})";
    }

    auto input = loadDiffInputFromJson(guard.path);
    REQUIRE(input.connections.size() == 2);

    // Width annotations are not part of the identity; they are compared.
    CHECK(input.connections[0].source == "soc_top.u_cpu.o_data");
    CHECK(input.connections[0].dest == "soc_top.u_bus.i_data");
    CHECK(input.connections[0].status == "WIDTH_MISMATCH");
    CHECK(input.connections[0].widths == "[31:0] -> [15:0]");

    CHECK(input.connections[1].source == "soc_top.u_bus.o_mem_addr");
    CHECK(input.connections[1].dest == "soc_top.u_mem.i_addr");
    CHECK(input.connections[1].status == "OK");
}

TEST_CASE("GraphDiff: loadDiffInputFromJson throws on missing file") {
    CHECK_THROWS_AS(loadDiffInputFromJson("nonexistent_file.json"), std::runtime_error);
}

TEST_CASE("GraphDiff: loadDiffInputFromJson handles empty connections") {
    FileCleanup guard{"test_empty_conn.json"};
    {
        std::ofstream f(guard.path);
        f << R"({"version":"1.0","connections":[]})";
    }
    auto input = loadDiffInputFromJson(guard.path);
    CHECK(input.connections.empty());
}

TEST_CASE("GraphDiff: computeDiff handles duplicate connections (last-wins)") {
    DiffInput a, b;
    // Baseline has two entries for the same (source, dest) pair.
    // std::map insert overwrites, so last entry wins: status = "WIDTH_MISMATCH"
    a.connections.push_back({"x.o", "y.i", "OK"});
    a.connections.push_back({"x.o", "y.i", "WIDTH_MISMATCH"});

    // Current has the same pair with status OK
    b.connections.push_back({"x.o", "y.i", "OK"});

    auto diff = computeDiff(a, b);

    // Baseline last-wins is WIDTH_MISMATCH, current is OK -> changed
    CHECK(diff.added.empty());
    CHECK(diff.removed.empty());
    REQUIRE(diff.changed.size() == 1);
    CHECK(diff.changed[0].oldStatus == "WIDTH_MISMATCH");
    CHECK(diff.changed[0].newStatus == "OK");
}

TEST_CASE("GraphDiff: handles large number of connections") {
    DiffInput base, curr;
    for (int i = 0; i < 1000; i++) {
        base.connections.push_back(
            {"a.o_" + std::to_string(i), "b.i_" + std::to_string(i), "OK"});
    }
    curr = base; // identical

    auto diff = computeDiff(base, curr);
    CHECK(diff.empty());

    // Now add one extra connection to current
    curr.connections.push_back({"a.o_new", "b.i_new", "OK"});
    diff = computeDiff(base, curr);
    CHECK(diff.removed.empty());
    CHECK(diff.changed.empty());
    REQUIRE(diff.added.size() == 1);
    CHECK(diff.added[0].source == "a.o_new");
    CHECK(diff.added[0].dest == "b.i_new");
}

// --- conn usage review (conn-03, rs-01): issues are part of the diff and a
// bad baseline is an error instead of an empty diff.

static DiffIssue diffIssue(const std::string& type, const std::string& port, const std::string& detail) {
    DiffIssue issue;
    issue.type = type;
    issue.severity = "ERROR";
    issue.port = port;
    issue.detail = detail;
    return issue;
}

TEST_CASE("GraphDiff: new issues are regressions, resolved issues are not", "[diff][conn-03][rs-01]") {
    DiffInput baseline, current;
    baseline.connections.push_back({"t.u_a.o", "t.u_b.i", "OK"});
    current.connections = baseline.connections;
    baseline.issues.push_back(diffIssue("UNDRIVEN_INPUT", "t.u_b.i_cfg", "no driver"));
    current.issues.push_back(diffIssue("DANGLING_OUTPUT", "t.u_a.o_dbg", "not connected"));

    auto diff = computeDiff(baseline, current);
    CHECK(diff.added.empty());
    CHECK(diff.removed.empty());
    CHECK(diff.changed.empty());
    REQUIRE(diff.issuesAdded.size() == 1);
    CHECK(diff.issuesAdded[0].port == "t.u_a.o_dbg");
    REQUIRE(diff.issuesResolved.size() == 1);
    CHECK(diff.issuesResolved[0].port == "t.u_b.i_cfg");
    CHECK_FALSE(diff.empty());
    CHECK(diff.regressionCount() == 1);
}

TEST_CASE("GraphDiff: a reworded issue on the same port is not resolved-plus-new", "[diff][conn-03][rs-01]") {
    DiffInput baseline, current;
    baseline.issues.push_back(diffIssue("WIDTH_MISMATCH", "t.u_a.o", "32 bits -> 16 bits"));
    baseline.issues.push_back(diffIssue("WIDTH_MISMATCH", "t.u_a.o", "32 bits -> 8 bits"));
    current.issues.push_back(diffIssue("WIDTH_MISMATCH", "t.u_a.o", "32 bits -> 8 bits"));
    current.issues.push_back(diffIssue("WIDTH_MISMATCH", "t.u_a.o", "64 bits -> 16 bits"));

    auto diff = computeDiff(baseline, current);
    CHECK(diff.issuesAdded.empty());
    CHECK(diff.issuesResolved.empty());
    CHECK(diff.empty());

    // A second copy of the same finding is still one new issue.
    current.issues.push_back(diffIssue("WIDTH_MISMATCH", "t.u_a.o", "32 bits -> 8 bits"));
    CHECK(computeDiff(baseline, current).issuesAdded.size() == 1);
}

// --- B N1: a width or severity change on the same connection or issue is a
// change for --fail-on-diff; an unchanged design still compares equal.

static DiffIssue textIssue(const std::string& file, uint32_t line, const std::string& message);

TEST_CASE("GraphDiff: a port width change is a changed connection", "[diff][rr-conn]") {
    DiffInput baseline, current;
    baseline.connections.push_back(diffConnection("wtop.u_p.o_x[7:0]", "wtop.u_c.i_x[15:0]", "WIDTH_MISMATCH", "", ""));
    current.connections.push_back(diffConnection("wtop.u_p.o_x[31:0]", "wtop.u_c.i_x[15:0]", "WIDTH_MISMATCH", "", ""));

    auto diff = computeDiff(baseline, current);
    CHECK(diff.added.empty());
    CHECK(diff.removed.empty());
    REQUIRE(diff.changed.size() == 1);
    CHECK(diff.changed[0].source == "wtop.u_p.o_x");
    CHECK(diff.changed[0].dest == "wtop.u_c.i_x");
    CHECK(diff.changed[0].oldStatus == diff.changed[0].newStatus);
    CHECK(diff.changed[0].oldWidths == "[7:0] -> [15:0]");
    CHECK(diff.changed[0].newWidths == "[31:0] -> [15:0]");
    CHECK(diff.regressionCount() == 1);

    CHECK(computeDiff(baseline, baseline).empty());
}

TEST_CASE("GraphDiff: partial rows compare as a set of connected bits", "[diff][rr-conn]") {
    auto row = [](const std::string& sourceBits, const std::string& destBits) {
        return diffConnection("t.u_s.o_d[3:0]", "t.u_k.i_d[7:0]", "OK", sourceBits, destBits);
    };
    DiffInput baseline, current;
    for (const auto& bits : {std::pair{"3:0", "3:0"}, {"3:3", "4:4"}, {"3:3", "5:5"}})
        baseline.connections.push_back(row(bits.first, bits.second));
    // Same rows, other order: unchanged.
    current.connections = {baseline.connections[2], baseline.connections[0], baseline.connections[1]};
    CHECK(computeDiff(baseline, current).empty());

    // A narrower net between the same ports: one changed connection.
    current.connections = {row("1:0", "1:0")};
    auto diff = computeDiff(baseline, current);
    REQUIRE(diff.changed.size() == 1);
    CHECK(diff.changed[0].oldWidths ==
          "[3:0] bits 3:0 -> [7:0] bits 3:0, [3:0] bits 3:3 -> [7:0] bits 4:4, [3:0] bits 3:3 -> [7:0] bits 5:5");
    CHECK(diff.changed[0].newWidths == "[3:0] bits 1:0 -> [7:0] bits 1:0");

    // A one-bit port has no range in the report.
    CHECK(diffConnection("t.u_s.o_v", "t.u_k.i_v", "OK", "", "").widths == "1 bit -> 1 bit");
}

TEST_CASE("GraphDiff: an issue whose severity changes is resolved-plus-new", "[diff][rr-conn]") {
    DiffInput baseline, current;
    auto warn = diffIssue("WIDTH_MISMATCH", "wtop.u_p.o_x", "Zero-extension: 8 bits -> 16 bits");
    warn.severity = "WARN";
    baseline.issues.push_back(warn);
    current.issues.push_back(diffIssue("WIDTH_MISMATCH", "wtop.u_p.o_x", "Truncation: 32 bits -> 16 bits"));

    auto diff = computeDiff(baseline, current);
    REQUIRE(diff.issuesAdded.size() == 1);
    CHECK(diff.issuesAdded[0].severity == "ERROR");
    REQUIRE(diff.issuesResolved.size() == 1);
    CHECK(diff.issuesResolved[0].severity == "WARN");
    CHECK(diff.regressionCount() == 1);

    // Source-text findings also keep their severity.
    auto info = textIssue("a.sv", 3, "line too long");
    auto error = info;
    error.severity = "ERROR";
    baseline = {};
    current = {};
    baseline.issues.push_back(info);
    current.issues.push_back(error);
    CHECK(computeDiff(baseline, current).issuesAdded.size() == 1);
}

TEST_CASE("GraphDiff: a 1.0 baseline's built-in CONVENTION findings without rule_id still pair", "[diff][rr-conn]") {
    auto convention = [](const std::string& port, const std::string& ruleId, const std::string& detail) {
        auto issue = diffIssue("CONVENTION", port, detail);
        issue.severity = "INFO";
        issue.ruleId = ruleId;
        return issue;
    };
    DiffInput baseline, current;
    baseline.issues.push_back(convention("itop.core0", "", "instance 'core0' does not follow naming convention"));
    baseline.issues.push_back(textIssue("lit.sv", 5, "bare integer literal '5' has no explicit width"));
    current.issues.push_back(
        convention("itop.core0", "instance_prefix", "instance 'core0' does not follow naming convention"));
    current.issues.push_back(textIssue("lit.sv", 5, "bare integer literal '5' has no explicit width"));
    current.issues.back().ruleId = "require_sized_literals";
    CHECK(computeDiff(baseline, current).empty());

    // A finding the old baseline does not have is still new.
    current.issues.push_back(convention("itop.u_x", "instance_prefix", "instance 'u_x' ..."));
    auto diff = computeDiff(baseline, current);
    REQUIRE(diff.issuesAdded.size() == 1);
    CHECK(diff.issuesAdded[0].port == "itop.u_x");
    CHECK(diff.issuesResolved.empty());

    // An exact rule id still wins: a 1.1 baseline pairs by rule id first.
    baseline.issues.push_back(convention("itop.u_x", "instance_prefix", "instance 'u_x' ..."));
    CHECK(computeDiff(baseline, current).empty());

    // Only a built-in rule id with the same detail: a --user-rules finding
    // on the same port, or another built-in finding there, is a change.
    DiffInput legacy, now;
    legacy.issues.push_back(convention("fptop.Data_i", "", "input port 'Data_i' does not follow naming convention"));
    now.issues.push_back(convention("fptop.Data_i", "PORT-UP", "no uppercase port names: Data_i"));
    auto userRule = computeDiff(legacy, now);
    CHECK(userRule.issuesAdded.size() == 1);
    CHECK(userRule.issuesResolved.size() == 1);
    legacy.issues = {convention("fptop.Data_i", "", "port 'Data_i' is not lowercase")};
    now.issues = {convention("fptop.Data_i", "input_naming", "input port 'Data_i' does not follow naming convention")};
    auto otherBuiltIn = computeDiff(legacy, now);
    CHECK(otherBuiltIn.issuesAdded.size() == 1);
    CHECK(otherBuiltIn.issuesResolved.size() == 1);

    // Only CONVENTION findings get the wildcard.
    DiffInput other, otherNow;
    auto user = diffIssue("USR_RULE", "itop.u_y", "user rule");
    other.issues.push_back(user);
    user.ruleId = "USR-001";
    otherNow.issues.push_back(user);
    CHECK(computeDiff(other, otherNow).issuesAdded.size() == 1);
}

TEST_CASE("GraphDiff: regressionCount counts connection changes and new issues", "[diff][conn-03][rs-01]") {
    auto diff = computeDiff(makeBaseline(), makeCurrent()); // 1 added, 1 removed, 1 changed
    CHECK(diff.regressionCount() == 3);
}

TEST_CASE("GraphDiff: loadDiffInputFromJson reads issues and their endpoints", "[diff][conn-03][rs-01]") {
    FileCleanup guard{"test_diff_issues.json"};
    {
        std::ofstream f(guard.path);
        f << R"({"connections": [],
  "issues": [
    {"type": "WIDTH_MISMATCH", "severity": "ERROR", "port": "t.u_a.o",
     "source": {"instance": "t.u_a", "port": "o", "width": 32},
     "dest": {"instance": "t.u_b", "port": "i", "width": 16},
     "detail": "32 bits -> 16 bits", "file": "rtl/a.sv", "line": 7},
    {"type": "CONVENTION", "severity": "INFO", "rule_id": "USR-001", "port": "rtl/a.sv:3", "detail": "x"}
  ]})";
    }
    auto input = loadDiffInputFromJson(guard.path);
    REQUIRE(input.issues.size() == 2);
    CHECK(input.issues[0].source == "t.u_a.o");
    CHECK(input.issues[0].dest == "t.u_b.i");
    CHECK(input.issues[0].line == 7);
    CHECK(input.issues[0].file == "rtl/a.sv");
    CHECK(input.issues[1].ruleId == "USR-001");
    CHECK(input.issues[1].key() == "CONVENTION|INFO|USR-001|rtl/a.sv:3||");
}

TEST_CASE("GraphDiff: loadDiffInputFromJson rejects files that are not a connect_report", "[diff][conn-03]") {
    auto loadError = [](const std::string& name, const std::string& body) {
        FileCleanup guard{name};
        {
            std::ofstream f(guard.path);
            f << body;
        }
        try {
            loadDiffInputFromJson(guard.path);
        } catch (const std::runtime_error& e) {
            return std::string(e.what());
        }
        return std::string();
    };

    auto notJson = loadError("test_diff_not_json.json", "{\"connections\": [\n");
    CHECK(notJson.find("test_diff_not_json.json") != std::string::npos);
    CHECK(notJson.find("not valid JSON") != std::string::npos);

    // A CDC report or any other JSON object without `connections`.
    auto otherReport = loadError("test_diff_other.json", R"({"version": "1.0", "crossings": []})");
    CHECK(otherReport.find("not a connect_report.json") != std::string::npos);

    auto badIssue = loadError("test_diff_bad_issue.json", R"({"connections": [], "issues": [{"port": "x"}]})");
    CHECK(badIssue.find("without a 'type'") != std::string::npos);

    auto badBits = loadError("test_diff_bad_bits.json",
                             R"({"connections": [{"source": "t.a.o[7:0]", "dest": "t.b.i[7:0]", "source_bits": 3}]})");
    CHECK(badBits.find("a malformed 'source_bits' in connections") != std::string::npos);
    for (const auto* bits : {R"({"high": 3})", R"({"low": "x", "high": "y"})", R"({"low": -1, "high": 3})"}) {
        INFO(bits);
        auto error = loadError("test_diff_bad_bits.json",
                               std::string(R"({"connections": [{"source": "t.a.o[7:0]", "dest": "t.b.i[7:0]",)") +
                                   R"( "dest_bits": )" + bits + "}]}");
        CHECK(error.find("a malformed 'dest_bits' in connections") != std::string::npos);
    }

    auto missing = std::string();
    try {
        loadDiffInputFromJson("nonexistent_file.json");
    } catch (const std::runtime_error& e) {
        missing = e.what();
    }
    // Named by the option, in the form every mode uses for an input file.
    CHECK(missing == "--diff 'nonexistent_file.json': cannot open file");
    CHECK(otherReport.find("--diff 'test_diff_other.json': not a connect_report.json") != std::string::npos);
}

// --- conn usage review (conn-03 follow-up): source-text findings are
// located by "file:line", which moves when lines are inserted above them
// or when svlens runs from another directory. Neither is a regression.

static DiffIssue textIssue(const std::string& file, uint32_t line, const std::string& message) {
    DiffIssue issue;
    issue.type = "CONVENTION";
    issue.severity = "INFO";
    issue.file = file;
    issue.line = line;
    issue.port = file + ":" + std::to_string(line);
    issue.detail = issue.port + ": " + message; // the scanner echoes the locator
    return issue;
}

TEST_CASE("GraphDiff: source-text findings moved by inserted lines are unchanged", "[diff][conn-03]") {
    DiffInput baseline, current;
    for (uint32_t line : {13u, 39u, 76u}) {
        const auto message = "line length " + std::to_string(line + 100) + " exceeds max 100 chars";
        baseline.issues.push_back(textIssue("a.sv", line, message));
        current.issues.push_back(textIssue("a.sv", line + 1, message));
    }
    // A file-level rule echoes only the file, not the line.
    auto modules = textIssue("a.sv", 24, "");
    modules.detail = "a.sv: 3 modules declared in one file (a, b, c)";
    baseline.issues.push_back(modules);
    modules.line = 25;
    modules.port = "a.sv:25";
    current.issues.push_back(modules);

    auto diff = computeDiff(baseline, current);
    CHECK(diff.issuesAdded.empty());
    CHECK(diff.issuesResolved.empty());
    CHECK(diff.regressionCount() == 0);
}

TEST_CASE("GraphDiff: source-text findings match across working directories", "[diff][conn-03]") {
    DiffInput baseline, current;
    baseline.issues.push_back(textIssue("rtl/a.sv", 7, "trailing whitespace"));
    baseline.issues.push_back(textIssue("rtl/a.sv", 9, "hard tab character found (use spaces)"));
    current.issues.push_back(textIssue("../rtl/a.sv", 7, "trailing whitespace"));
    current.issues.push_back(textIssue("/work/proj/rtl/a.sv", 9, "hard tab character found (use spaces)"));

    auto diff = computeDiff(baseline, current);
    CHECK(diff.issuesAdded.empty());
    CHECK(diff.issuesResolved.empty());
}

TEST_CASE("GraphDiff: a new source-text finding is the one reported, not a shifted old one", "[diff][conn-03]") {
    DiffInput baseline, current;
    baseline.issues.push_back(textIssue("a.sv", 10, "trailing whitespace"));
    baseline.issues.push_back(textIssue("a.sv", 20, "trailing whitespace"));
    current.issues.push_back(textIssue("a.sv", 5, "trailing whitespace")); // new
    current.issues.push_back(textIssue("a.sv", 11, "trailing whitespace"));
    current.issues.push_back(textIssue("a.sv", 21, "trailing whitespace"));

    auto diff = computeDiff(baseline, current);
    REQUIRE(diff.issuesAdded.size() == 1);
    CHECK(diff.issuesAdded[0].port == "a.sv:5");
    CHECK(diff.issuesResolved.empty());
    CHECK(diff.regressionCount() == 1);
}

TEST_CASE("GraphDiff: source-text findings in other files or with other messages stay distinct", "[diff][conn-03]") {
    DiffInput baseline, current;
    baseline.issues.push_back(textIssue("rtl/x/a.sv", 3, "trailing whitespace"));
    current.issues.push_back(textIssue("rtl/y/a.sv", 3, "trailing whitespace"));
    baseline.issues.push_back(textIssue("b.sv", 8, "line length 120 exceeds max 100 chars"));
    current.issues.push_back(textIssue("b.sv", 8, "line length 121 exceeds max 100 chars"));

    auto diff = computeDiff(baseline, current);
    CHECK(diff.issuesAdded.size() == 2);
    CHECK(diff.issuesResolved.size() == 2);
}

TEST_CASE("GraphDiff: only file:line locators are treated as source-text findings", "[diff][conn-03]") {
    CHECK(textIssue("a.sv", 13, "x").fileAnchored());
    DiffIssue portIssue = diffIssue("WIDTH_MISMATCH", "t.u_a.o", "32 bits -> 16 bits");
    portIssue.file = "a.sv";
    portIssue.line = 13;
    CHECK_FALSE(portIssue.fileAnchored());
    DiffIssue fileOnly = diffIssue("CONVENTION", "a.sv", "x");
    fileOnly.file = "a.sv";
    CHECK(fileOnly.fileAnchored());
    CHECK_FALSE(diffIssue("CONVENTION", "rtl/a.sv:3", "x").fileAnchored()); // no file field

    // A port-anchored finding whose line moves is still the same finding.
    DiffInput baseline, current;
    baseline.issues.push_back(portIssue);
    portIssue.line = 14;
    current.issues.push_back(portIssue);
    CHECK(computeDiff(baseline, current).empty());
}

TEST_CASE("GraphDiff: UNDRIVEN_INPUT compares the missing bits on the same port", "[undriven-diff]") {
    FileCleanup guard{"test_diff_undriven.json"};
    auto read = [&](const std::string& fields) {
        std::ofstream(guard.path) << R"({"connections":[],"issues":[{"type":"UNDRIVEN_INPUT","port":"t.u.d",)" << fields
                                  << "}]}";
        return loadDiffInputFromJson(guard.path);
    };
    const auto base = read(R"("undriven_bits":[{"low":4,"high":5},{"low":7,"high":7}])");
    const auto larger = read(R"("undriven_bits":[{"low":4,"high":7}])");
    const auto moved = read(R"("undriven_bits":[{"low":5,"high":7}])");
    CHECK(computeDiff(base, larger).regressionCount() == 1);
    CHECK(computeDiff(base, moved).regressionCount() == 1);
    CHECK(computeDiff(larger, base).regressionCount() == 0);
    const auto legacy = read(R"("detail":"t.u.d — no driver for bits [5:4], [7]")");
    CHECK(computeDiff(legacy, base).empty());
    CHECK(computeDiff(legacy, larger).regressionCount() == 1);
    const auto oldWhole = read(R"json("detail":"t.u.d[7:0] — no driver (will propagate X)")json");
    CHECK(computeDiff(oldWhole, base).regressionCount() == 0);
    CHECK(computeDiff(base, oldWhole).regressionCount() == 1);
    const auto fragmented = read(R"("undriven_bits":[{"low":6,"high":7},{"low":4,"high":5}])");
    CHECK(computeDiff(fragmented, larger).empty());
    CHECK_THROWS_AS(read(R"("undriven_bits":[{"low":4,"high":2}])"), std::runtime_error);
    CHECK_THROWS_AS(read(R"("undriven_bits":[{"low":"bad","high":2}])"), std::runtime_error);
    CHECK_THROWS_AS(read(R"("undriven_bits":[])"), std::runtime_error);
}
