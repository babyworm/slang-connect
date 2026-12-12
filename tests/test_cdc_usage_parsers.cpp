// Usage-review regressions for CDC input parsing: SDC Tcl forms and
// diagnostics (cdc-11, cdc-18, gap-06), waiver YAML rules and globs
// (cdc-05, cdc-06, rs-03, rs-13), and strict clock YAML (cdc-13).
#include <catch2/catch_test_macros.hpp>

#include "sv-cdccheck/clock_yaml_parser.h"
#include "sv-cdccheck/sdc_parser.h"
#include "sv-cdccheck/waiver.h"

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace sv_cdccheck;

namespace {

fs::path writeTemp(const std::string& content, const std::string& suffix) {
    static int counter = 0;
    auto path = fs::temp_directory_path() /
                ("svlens_cdc_usage_parsers_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + suffix);
    std::ofstream(path, std::ios::binary) << content;
    return path;
}

bool hasWarning(const SdcConstraints& sdc, size_t line, const std::string& text) {
    for (const auto& warning : sdc.warnings)
        if (warning.line == line && warning.message.find(text) != std::string::npos)
            return true;
    return false;
}

} // namespace

TEST_CASE("CDC usage: SDC create_clock without -name is named after its source", "[cdc][sdc][usage]") {
    auto path = writeTemp("create_clock -period 10 [get_ports clk_a]\n"
                          "create_clock -period 5 [get_pins u_pll/clk_o]\n",
                          ".sdc");
    auto sdc = SdcParser::parse(path);
    fs::remove(path);
    REQUIRE(sdc.clocks.size() == 2);
    CHECK(sdc.clocks[0].name == "clk_a");
    CHECK(sdc.clocks[0].target_kind == "ports");
    CHECK(sdc.clocks[0].line == 1);
    CHECK(sdc.clocks[1].name == "u_pll/clk_o");
    CHECK(sdc.clocks[1].target_kind == "pins");
    CHECK(sdc.warnings.empty());
}

TEST_CASE("CDC usage: SDC splits ';' commands, honours ';#', BOM and continuations", "[cdc][sdc][usage]") {
    auto path = writeTemp("\xEF\xBB\xBF"
                          "create_clock -name a -period 10 [get_ports clk_a]; create_clock -name b \\\n"
                          "    -period 7 [get_ports clk_b]\n"
                          "set_clock_groups -asynchronous -group {a} -group {b} ;# async pair\n",
                          ".sdc");
    auto sdc = SdcParser::parse(path);
    fs::remove(path);
    REQUIRE(sdc.clocks.size() == 2);
    CHECK(sdc.clocks[0].name == "a");
    CHECK(sdc.clocks[1].name == "b");
    CHECK(sdc.clocks[1].period == 7.0);
    CHECK(sdc.clocks[1].line == 1);
    REQUIRE(sdc.clock_groups.size() == 1);
    CHECK(sdc.skipped_clock_groups == 0);
    CHECK(sdc.warnings.empty());
}

TEST_CASE("CDC usage: SDC reports unsupported commands once and malformed values", "[cdc][sdc][usage]") {
    auto path = writeTemp("create_clock -name a -period 10 [get_ports clk_a]\n"
                          "set_input_delay 1 -clock a [get_ports d]\n"
                          "set_input_delay 2 -clock a [get_ports e]\n"
                          "create_clock -name b -period fast [get_ports clk_b]\n"
                          "set_multicycle_path 2 -from [get_clocks a]\n",
                          ".sdc");
    auto sdc = SdcParser::parse(path);
    fs::remove(path);
    CHECK(sdc.error.empty());
    CHECK(sdc.warnings.size() == 3);
    CHECK(hasWarning(sdc, 2, "unsupported SDC command 'set_input_delay' ignored (2 occurrences)"));
    CHECK(hasWarning(sdc, 4, "create_clock -period 'fast' is not a positive number"));
    CHECK(hasWarning(sdc, 5, "unsupported SDC command 'set_multicycle_path' ignored"));
}

TEST_CASE("CDC usage: unreadable SDC is an error, not an empty constraint set", "[cdc][sdc][usage]") {
    auto sdc = SdcParser::parse("/nonexistent/svlens_usage.sdc");
    CHECK(sdc.error == "cannot open file");
}

TEST_CASE("CDC usage: waiver patterns are globs; no glob means exact", "[cdc][waiver][usage]") {
    CHECK(WaiverManager::matchPattern("top.u_dbg.*", "top.u_dbg.q"));
    CHECK(WaiverManager::matchPattern("top.u_dbg?.q", "top.u_dbg1.q"));
    CHECK_FALSE(WaiverManager::matchPattern("top.u_dbg.", "top.u_dbg.q"));
    CHECK(WaiverManager::matchPattern("top.u_dbg.q", "top.u_dbg.q"));
    CHECK(WaiverManager::matchCrossing("top.*.q -> top.u_b.*", "top.u_a.q", "top.u_b.s1"));
    CHECK_FALSE(WaiverManager::matchCrossing("top.*.q -> top.u_b.*", "top.u_a.q", "top.u_c.s1"));
}

TEST_CASE("CDC usage: waiver entries need an id and a non-empty reason", "[cdc][waiver][usage]") {
    WaiverManager noId;
    CHECK_FALSE(noId.loadString("waivers:\n"
                                "  - id: W1\n    crossing: \"a -> b\"\n    reason: ok\n"
                                "  - crossing: \"c -> d\"\n    reason: missing id\n"));
    CHECK(noId.error().find("waiver entry #2 has no 'id'") != std::string::npos);

    WaiverManager emptyReason;
    CHECK_FALSE(emptyReason.loadString("waivers:\n  - id: W1\n    crossing: \"a -> b\"\n    reason: \"\"\n"));
    CHECK(emptyReason.error().find("empty 'reason'") != std::string::npos);

    WaiverManager unknownKey;
    CHECK_FALSE(unknownKey.loadString("waivers:\n  - id: W1\n    pattren: \"a*\"\n    reason: ok\n"));
    CHECK(unknownKey.error().find("unknown key 'pattren'") != std::string::npos);
}

TEST_CASE("CDC usage: a waiver file with an empty YAML document is rejected", "[cdc][waiver][usage]") {
    // loadFile used to accept a null root ('---', '~', comments only) as zero
    // waivers, while conn's --waiver and cdc's --clock-yaml reject it.
    for (const std::string content :
         {std::string(), std::string("\xEF\xBB\xBF# to do\n\n"), std::string("---\n"), std::string("...\n"),
          std::string("~\n"), std::string("null\n"), std::string("--- # nothing yet\n")}) {
        INFO(content);
        auto path = writeTemp(content, ".yaml");
        WaiverManager mgr;
        CHECK_FALSE(mgr.loadFile(path.string()));
        fs::remove(path);
        CHECK(mgr.error().find("empty YAML document") != std::string::npos);
        CHECK(mgr.error().find("write 'waivers: []' to waive nothing") != std::string::npos);
    }
    // An explicit empty list is the way to say "no waivers".
    for (const std::string content : {std::string("waivers: []\n"), std::string("waivers:\n")}) {
        INFO(content);
        auto path = writeTemp(content, ".yaml");
        WaiverManager mgr;
        CHECK(mgr.loadFile(path.string()));
        fs::remove(path);
        CHECK(mgr.error().empty());
        CHECK(mgr.getWaivers().empty());
    }
}

TEST_CASE("CDC usage: waiver YAML accepts trailing comments", "[cdc][waiver][usage]") {
    WaiverManager mgr;
    REQUIRE(mgr.loadString("waivers:   # reviewed list\n"
                           "  - id: W1   # first\n"
                           "    crossing: \"a -> b\"  # exact pair\n"
                           "    reason: \"quasi-static\" # why\n"));
    REQUIRE(mgr.getWaivers().size() == 1);
    CHECK(mgr.getWaivers()[0].id == "W1");
    CHECK(mgr.getWaivers()[0].reason == "quasi-static");
    CHECK(mgr.isWaived("a", "b"));
}

TEST_CASE("CDC usage: clock YAML rejects unknown keys and wrong types by name", "[cdc][clock_yaml][usage]") {
    ClockYamlParser typo;
    CHECK_FALSE(typo.loadString("clock_sources:\n"
                                "  - name: osc\n"
                                "    outputs:\n"
                                "      - signal: clk\n"
                                "        frequncy: 100MHz\n"));
    CHECK(typo.error().find("frequncy") != std::string::npos);

    ClockYamlParser wrongType;
    CHECK_FALSE(wrongType.loadString("clock_sources: osc\n"));
    CHECK(wrongType.error().find("clock_sources") != std::string::npos);

    ClockYamlParser badFrequency;
    CHECK_FALSE(badFrequency.loadString("clock_sources:\n"
                                        "  - name: osc\n"
                                        "    outputs:\n"
                                        "      - signal: clk\n"
                                        "        frequency: fast\n"));
    CHECK(badFrequency.error().find("frequency") != std::string::npos);
}

TEST_CASE("CDC usage: every waiver that matches a crossing is reported, in file order", "[cdc][waiver][usage]") {
    // A broad pattern listed first shadows an exact entry; the exact entry
    // still matches and must not be reported as unused.
    WaiverManager mgr;
    REQUIRE(mgr.loadString("waivers:\n"
                           "  - id: W-BROAD\n    pattern: \"top.*\"\n    reason: broad\n"
                           "  - id: W-OTHER\n    pattern: \"other.*\"\n    reason: other\n"
                           "  - id: W-EXACT\n    crossing: \"top.a -> top.b\"\n    reason: exact\n"));
    CHECK(mgr.findWaiverIndices("top.a", "top.b") == std::vector<size_t>{0, 2});
    CHECK(mgr.findWaiverIndex("top.a", "top.b") == std::optional<size_t>{0});
    CHECK(mgr.findWaiverIndices("top.c", "top.d") == std::vector<size_t>{0});
    CHECK(mgr.findWaiverIndices("x.a", "x.b").empty());
}

TEST_CASE("CDC usage: a conn waiver file is named as such", "[cdc][waiver][usage]") {
    WaiverManager mgr;
    CHECK_FALSE(mgr.loadString("waivers:\n  - pattern: \"*.o_debug*\"\n    type: DANGLING_OUTPUT\n"
                               "    reason: debug\n"));
    CHECK(mgr.error().find("unknown key") != std::string::npos);
    CHECK(mgr.error().find("--conn-waiver") != std::string::npos);
}

TEST_CASE("CDC usage: clock YAML with no definitions is rejected from a file too", "[cdc][clock_yaml][usage]") {
    // loadFile used to accept an empty or comment-only file that loadString
    // rejects, so --clock-yaml silently did nothing.
    for (const std::string content :
         {std::string(), std::string("# clocks go here\n"), std::string("clock_sources:\ndomain_groups:\n")}) {
        auto path = writeTemp(content, ".yaml");
        ClockYamlParser fromFile;
        CHECK_FALSE(fromFile.loadFile(path.string()));
        fs::remove(path);
        CHECK(fromFile.error() == "defines no clock_sources or domain_groups");
        ClockYamlParser fromString;
        CHECK_FALSE(fromString.loadString(content));
        CHECK(fromString.error() == fromFile.error());
    }
    auto path = writeTemp("domain_groups:\n  async:\n    - [clk_a, clk_b]\n", ".yaml");
    ClockYamlParser groups;
    CHECK(groups.loadFile(path.string()));
    fs::remove(path);
}
