#include <catch2/catch_test_macros.hpp>
#include "WaiverFilter.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

using namespace connect;
using slang::ast::ArgumentDirection;

static Issue makeIssue(Issue::Type type, const std::string& inst, const std::string& port) {
    Issue issue;
    issue.type = type;
    issue.severity = Issue::Severity::WARN;
    issue.port.instancePath = inst;
    issue.port.portName = port;
    issue.port.direction = ArgumentDirection::Out;
    issue.port.width = 8;
    issue.detail = "test";
    return issue;
}

TEST_CASE("WaiverFilter: no waivers passes all issues through") {
    WaiverFilter filter;
    std::vector<Issue> issues = { makeIssue(Issue::Type::DANGLING_OUTPUT, "top.u_a", "o_debug") };
    auto result = filter.apply(issues);
    CHECK(result.active.size() == 1);
    CHECK(result.waived.empty());
}

TEST_CASE("WaiverFilter: pattern match waives matching issues") {
    WaiverFilter filter("test_waivers.yaml");
    std::vector<Issue> issues = {
        makeIssue(Issue::Type::DANGLING_OUTPUT, "top.u_a", "o_debug"),
        makeIssue(Issue::Type::DANGLING_OUTPUT, "top.u_a", "o_valid")
    };
    auto result = filter.apply(issues);
    CHECK(result.active.size() == 1);
    CHECK(result.active[0].port.portName == "o_valid");
    CHECK(result.waived.size() == 1);
    CHECK(result.waived[0].port.portName == "o_debug");
}

TEST_CASE("WaiverFilter: wildcard type waives all issue types") {
    WaiverFilter filter("test_waivers.yaml");
    std::vector<Issue> issues = {
        makeIssue(Issue::Type::WIDTH_MISMATCH, "top.u_test_block", "o_data"),
        makeIssue(Issue::Type::DANGLING_OUTPUT, "top.u_test_block", "o_debug")
    };
    auto result = filter.apply(issues);
    CHECK(result.active.empty());
    CHECK(result.waived.size() == 2);
}

TEST_CASE("WaiverFilter: type mismatch does not waive") {
    WaiverFilter filter("test_waivers.yaml");
    std::vector<Issue> issues = { makeIssue(Issue::Type::WIDTH_MISMATCH, "top.u_a", "o_debug") };
    auto result = filter.apply(issues);
    CHECK(result.active.size() == 1);
    CHECK(result.waived.empty());
}

// --- conn usage review (conn-09, rs-21): strict waiver files and waiver
// provenance on every waived issue.

namespace {
namespace fs = std::filesystem;

// ctest runs every TEST_CASE as its own process, in parallel and in the same
// working directory, so a fixed file name lets one case overwrite or delete
// another case's waiver file. Each file gets a directory of its own.
struct WaiverFile {
    fs::path dir;
    std::string path;
    WaiverFile(const std::string& name, const std::string& body) {
        static std::atomic<unsigned> counter{0};
        dir = fs::temp_directory_path() /
              ("svlens_waiver_" + std::to_string(::getpid()) + "_" + std::to_string(++counter));
        fs::remove_all(dir);
        fs::create_directories(dir);
        path = (dir / name).string();
        std::ofstream(path) << body;
    }
    WaiverFile(const WaiverFile&) = delete;
    WaiverFile& operator=(const WaiverFile&) = delete;
    ~WaiverFile() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

std::string waiverError(const std::string& body, const std::set<std::string>& userRuleIds = {}) {
    WaiverFile file("test_waiver_strict.yaml", body);
    try {
        WaiverFilter filter(file.path, userRuleIds);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return {};
}
} // namespace

TEST_CASE("WaiverFilter: missing or malformed waiver files are errors naming the file", "[waiver][conn-09]") {
    std::string missing;
    try {
        WaiverFilter filter("no_such_waivers.yaml");
    } catch (const std::runtime_error& e) {
        missing = e.what();
    }
    CHECK(missing == "--waiver 'no_such_waivers.yaml': cannot open file");

    CHECK(waiverError("waivers: [\n").find("YAML parse error") != std::string::npos);
    CHECK(waiverError("waiver:\n  - pattern: \"*\"\n").find("'waivers:'") != std::string::npos);
    CHECK(waiverError("waivers:\n  pattern: \"*\"\n").find("must be a list") != std::string::npos);
}

TEST_CASE("WaiverFilter: unknown keys, bad values and unknown types are errors", "[waiver][conn-09]") {
    auto typo = waiverError("waivers:\n  - patern: \"top.*\"\n    type: DANGLING_OUTPUT\n");
    CHECK(typo.find("test_waiver_strict.yaml") != std::string::npos);
    CHECK(typo.find("waiver #1 has unknown key 'patern'") != std::string::npos);

    auto nonScalar = waiverError("waivers:\n  - pattern: [a, b]\n");
    CHECK(nonScalar.find("key 'pattern' must be a string") != std::string::npos);

    auto noTarget = waiverError("waivers:\n  - type: DANGLING_OUTPUT\n    reason: r\n");
    CHECK(noTarget.find("needs a 'pattern' or 'source'") != std::string::npos);

    auto badType = waiverError("waivers:\n  - pattern: \"*\"\n    type: DANGLING\n");
    CHECK(badType.find("unknown type 'DANGLING'") != std::string::npos);

    // A --user-rules checker id is a valid waiver type.
    CHECK(waiverError("waivers:\n  - pattern: \"*\"\n    type: USR-001\n", {"USR-001"}).empty());
    // An empty list is a valid (no-op) waiver file.
    CHECK(waiverError("waivers:\n").empty());
}

TEST_CASE("WaiverFilter: a null optional value is empty, a null pattern or type is still an error",
          "[waiver][conn-09]") {
    // `reason:` with no value loaded on v0.3.7 and is "" in the convention
    // loader; the strict loader must not turn it into a fatal error.
    WaiverFile file("test_waiver_null_reason.yaml",
                    "waivers:\n  - pattern: \"*.o_debug\"\n    type: DANGLING_OUTPUT\n    reason:\n    owner:\n");
    WaiverFilter filter(file.path);
    auto result = filter.apply({makeIssue(Issue::Type::DANGLING_OUTPUT, "top.u_a", "o_debug")});
    REQUIRE(result.waived.size() == 1);
    CHECK(result.waived[0].waiver->reason.empty());

    CHECK(waiverError("waivers:\n  - pattern:\n    type: DANGLING_OUTPUT\n").find("needs a 'pattern' or 'source'") !=
          std::string::npos);
    CHECK(waiverError("waivers:\n  - pattern: \"*\"\n    type:\n").find("unknown type ''") != std::string::npos);
}

TEST_CASE("WaiverFilter: a CDC waiver file given to conn says where it belongs", "[waiver][conn-09]") {
    // `svlens all --waiver f` hands the same file to conn and cdc.
    auto error = waiverError("waivers:\n  - id: W1\n    crossing: \"clk_a -> clk_b\"\n    reason: sync\n");
    CHECK(error.find("waiver #1 has unknown key 'crossing'") != std::string::npos);
    CHECK(error.find("--cdc-waiver") != std::string::npos);
}

TEST_CASE("WaiverFilter: waived issues carry the waiver that matched", "[waiver][rs-21]") {
    WaiverFile file("test_waiver_provenance.yaml", "waivers:\n"
                                                   "  - pattern: \"top.u_x.*\"\n"
                                                   "    type: WIDTH_MISMATCH\n"
                                                   "    reason: other type\n"
                                                   "  - id: W-17\n"
                                                   "    pattern: \"top.u_a.o_*\"\n"
                                                   "    type: DANGLING_OUTPUT\n"
                                                   "    reason: debug bus\n"
                                                   "    owner: alice\n"
                                                   "    date: 2026-12-01\n");
    WaiverFilter filter(file.path);
    auto result = filter.apply({makeIssue(Issue::Type::DANGLING_OUTPUT, "top.u_a", "o_debug"),
                                makeIssue(Issue::Type::DANGLING_OUTPUT, "top.u_b", "o_debug")});
    REQUIRE(result.waived.size() == 1);
    REQUIRE(result.active.size() == 1);
    CHECK_FALSE(result.active[0].waiver.has_value());

    const auto& waiver = result.waived[0].waiver;
    REQUIRE(waiver.has_value());
    CHECK(waiver->kind == "yaml");
    CHECK(waiver->file == file.path);
    CHECK(waiver->index == 2);
    CHECK(waiver->id == "W-17");
    CHECK(waiver->match == "top.u_a.o_*");
    CHECK(waiver->type == "DANGLING_OUTPUT");
    CHECK(waiver->reason == "debug bus");
    CHECK(waiver->owner == "alice");
    CHECK(waiver->date == "2026-12-01");
}

TEST_CASE("WaiverFilter: source-text findings are waived by their file:line locator", "[waiver][conn-12]") {
    WaiverFile file("test_waiver_file_scope.yaml", "waivers:\n"
                                                   "  - source: \"rtl/legacy.sv:12\"\n"
                                                   "    type: CONVENTION\n"
                                                   "    reason: vendor file\n");
    Issue lineTooLong;
    lineTooLong.type = Issue::Type::CONVENTION;
    lineTooLong.severity = Issue::Severity::INFO;
    lineTooLong.file = "rtl/legacy.sv";
    lineTooLong.lineNumber = 12;
    Issue otherLine = lineTooLong;
    otherLine.lineNumber = 13;

    WaiverFilter filter(file.path);
    auto result = filter.apply({lineTooLong, otherLine});
    REQUIRE(result.waived.size() == 1);
    CHECK(result.waived[0].lineNumber == 12);
    CHECK(result.active.size() == 1);
}

TEST_CASE("WaiverFilter: a built-in convention rule id is a waiver type", "[waiver][rs-07]") {
    WaiverFile file("test_waiver_rule_id.yaml", "waivers:\n"
                                                "  - pattern: \"top.*\"\n"
                                                "    type: input_naming\n"
                                                "    reason: legacy block\n");
    Issue input = makeIssue(Issue::Type::CONVENTION, "top.u_a", "data");
    input.ruleId = "input_naming";
    Issue output = makeIssue(Issue::Type::CONVENTION, "top.u_a", "res");
    output.ruleId = "output_naming";

    WaiverFilter filter(file.path);
    auto result = filter.apply({input, output});
    REQUIRE(result.waived.size() == 1);
    CHECK(result.waived[0].ruleId == "input_naming");
    REQUIRE(result.active.size() == 1);
    CHECK(result.active[0].ruleId == "output_naming");
    CHECK(waiverError("waivers:\n  - pattern: \"*\"\n    type: input_namin\n").find("unknown type 'input_namin'") !=
          std::string::npos);
}
