#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include "ConnCli.h"
#include "CdcCli.h"
#include "CommonCli.h"

TEST_CASE("ConnCli parser: parses basic flags and compilation args", "[cli][conn]") {
    const char* argv[] = {
        "sv-conncheck",
        "--version",
        "--help",
        "--top", "soc_top",
        "-o", "outdir",
        "rtl/top.sv"
    };

    std::vector<std::string> compilationArgs;
    auto opts = connect::parseConnArgs(8, argv, compilationArgs);

    CHECK(opts.showVersion);
    CHECK(opts.showHelp);
    CHECK(opts.topModule == "soc_top");
    CHECK(opts.outputDir == "outdir");
    REQUIRE(compilationArgs.size() == 4);
    CHECK(compilationArgs[1] == "--top");
    CHECK(compilationArgs[2] == "soc_top");
    CHECK(compilationArgs[3] == "rtl/top.sv");
}

TEST_CASE("CdcCli parser: parses basic flags and mode-specific options", "[cli][cdc]") {
    const char* argv[] = {
        "sv-cdccheck",
        "--version",
        "--help",
        "--clock-yaml", "clocks.yaml",
        "--sync-stages", "3",
        "-o", "cdc_out",
        "rtl/top.sv"
    };

    std::vector<std::string> compilationArgs;
    auto opts = cdccli::parseCdcArgs(10, argv, compilationArgs);

    CHECK(opts.showVersion);
    CHECK(opts.showHelp);
    CHECK(opts.clockYamlFile == "clocks.yaml");
    CHECK(opts.syncStages == 3);
    CHECK(opts.outputDir == "cdc_out");
    REQUIRE(compilationArgs.size() == 2);
    CHECK(compilationArgs[1] == "rtl/top.sv");
}

TEST_CASE("CdcCli parser: invalid sync-stages is captured as parse error", "[cli][cdc]") {
    const char* argv[] = {
        "sv-cdccheck",
        "--sync-stages", "abc",
        "rtl/top.sv"
    };

    std::vector<std::string> compilationArgs;
    auto opts = cdccli::parseCdcArgs(4, argv, compilationArgs);

    CHECK(opts.syncStages == 2);
    CHECK(opts.parseError == "--sync-stages requires an integer >= 2, got 'abc'");
}

namespace {
cdccli::CdcCliOptions parseCdc(std::vector<const char*> args) {
    args.insert(args.begin(), "svlens cdc");
    std::vector<std::string> compilationArgs;
    return cdccli::parseCdcArgs(static_cast<int>(args.size()), args.data(), compilationArgs);
}
} // namespace

TEST_CASE("CdcCli parser: a repeated option uses the shared wording, named as typed", "[cli][cdc][AM-R4]") {
    CHECK(parseCdc({"--top", "a", "--top", "b"}).parseError == "--top given more than once");
    CHECK(parseCdc({"--sdc", "a.sdc", "--sdc=b.sdc"}).parseError == "--sdc given more than once");
    CHECK(parseCdc({"-o", "a", "--output", "b"}).parseError == "--output given more than once");
    CHECK(parseCdc({"-o", "a", "-o", "b"}).parseError == "-o given more than once");
    CHECK(parseCdc({"--sync-cell", "a", "--sync-cell", "b"}).parseError.empty()); // repeatable
}

TEST_CASE("CdcCli parser: --help after a value option is still a help request", "[cli][cdc]") {
    // --sync-stages used to take any next argument, so '--sync-stages --help'
    // reported a bad integer instead of showing the help.
    auto help = parseCdc({"--sync-stages", "--help"});
    CHECK(help.showHelp);
    CHECK(help.parseError == "--sync-stages requires a value");
    // A negative number is still a value, rejected as below 2, not a missing one.
    CHECK(parseCdc({"--sync-stages", "-1"}).parseError == "--sync-stages requires an integer >= 2, got '-1'");
    CHECK(parseCdc({"--top", "--help"}).showHelp);
}

// --- conn usage review (conn-01, conn-03, conn-07, gap-08): strict conn option parsing.
namespace {
connect::ConnCliOptions parseConn(std::vector<const char*> args, std::vector<std::string>* compilationArgs = nullptr) {
    args.insert(args.begin(), "svlens");
    std::vector<std::string> scratch;
    return connect::parseConnArgs(static_cast<int>(args.size()), args.data(),
                                  compilationArgs ? *compilationArgs : scratch);
}
} // namespace

TEST_CASE("ConnCli parser: missing and invalid values are parse errors", "[cli][conn][conn-01]") {
    CHECK(parseConn({"--top", "t", "--format"}).parseError == "--format requires a value");
    // The option is named as typed, as in cdc and 'svlens all'.
    CHECK(parseConn({"--top", "t", "-o"}).parseError == "-o requires a value");
    CHECK(parseConn({"--top", "t", "--output"}).parseError == "--output requires a value");
    // The next option is not taken as the value.
    auto swallowed = parseConn({"--top", "t", "--waiver", "--format", "json"});
    CHECK(swallowed.parseError == "--waiver requires a value");
    CHECK(swallowed.waiverFile.empty());
    CHECK(swallowed.format == "json");
    auto shortOption = parseConn({"--top", "t", "--format", "-o", "out"});
    CHECK(shortOption.parseError == "--format requires a value");
    CHECK(shortOption.outputDir == "out");

    CHECK(parseConn({"--top", "t", "--depth", "abc"}).parseError == "--depth requires an integer >= -1, got 'abc'");
    CHECK(parseConn({"--top", "t", "--depth", "2x"}).parseError == "--depth requires an integer >= -1, got '2x'");
    CHECK(parseConn({"--top", "t", "--depth", "-2"}).parseError == "--depth requires an integer >= -1, got '-2'");
    auto unlimited = parseConn({"--top", "t", "--depth", "-1"});
    CHECK(unlimited.parseError.empty());
    CHECK(unlimited.depth == -1);
    CHECK(parseConn({"--top", "t", "--depth", "0"}).depth == 0);
}

TEST_CASE("ConnCli parser: repeated single-value options are parse errors", "[cli][conn][conn-01]") {
    for (const char* flag : {"--top", "--format", "--diff", "--expect", "--waiver", "--convention", "--user-rules",
                             "--fail-on", "--trace", "--depth"}) {
        const std::string value = std::string(flag) == "--depth" ? "1" : "x";
        auto opts = parseConn({"--top", "t", flag, value.c_str(), flag, value.c_str()});
        // AM-R4: one wording in every mode, and no hint about 'svlens all',
        // whose router rejects --conn-top and an unprefixed --format itself.
        CHECK(opts.parseError == std::string(flag) + " given more than once");
    }
    // -o and --output are one option; the repeat is named as typed.
    CHECK(parseConn({"--top", "t", "-o", "a", "--output", "b"}).parseError == "--output given more than once");
    CHECK(parseConn({"--top", "t", "-o", "a", "-o", "b"}).parseError == "-o given more than once");
}

// Review follow-up (conn-01): `--expect "$SPEC"` with SPEC unset used to run
// as if --expect were absent, so the connectivity gate failed open.
TEST_CASE("ConnCli parser: an empty option value is an error", "[cli][conn][conn-01]") {
    for (const char* flag : {"--format", "--diff", "--expect", "--waiver", "--convention", "--user-rules", "--fail-on",
                             "--trace", "--depth", "-o", "--output"}) {
        std::vector<std::string> compilationArgs;
        auto opts = parseConn({"--top", "t", flag, "", "a.sv"}, &compilationArgs);
        // The wording every mode uses (CommonCli).
        CHECK(opts.parseError == std::string(flag) + " requires a non-empty value");
        CHECK_FALSE(connect::validateConnOptions(opts));
        // The empty string is consumed, not handed to slang as a file name.
        CHECK(std::find(compilationArgs.begin(), compilationArgs.end(), "") == compilationArgs.end());
    }
    CHECK(parseConn({"--top", ""}).parseError == "--top requires a non-empty value");
}

TEST_CASE("ConnCli parser: new gating options and slang pass-through", "[cli][conn][conn-03][conn-07][gap-08]") {
    std::vector<std::string> compilationArgs;
    auto opts = parseConn({"--top", "t", "-q", "--fail-on", "error", "--fail-on-diff", "--diff", "base.json", "-I",
                           "inc", "+define+X=1", "--std", "1800-2017", "-f", "list.f", "a.sv"},
                          &compilationArgs);
    CHECK(opts.parseError.empty());
    CHECK(opts.quiet);
    CHECK(opts.failOn == "error");
    CHECK(opts.failOnDiff);
    CHECK(opts.diffFile == "base.json");
    // slang reports its own command-line errors under this name.
    REQUIRE(compilationArgs.size() == 11);
    CHECK(compilationArgs[0] == "svlens conn");
    CHECK(compilationArgs[3] == "-I");
    CHECK(compilationArgs[10] == "a.sv");

    CHECK(parseConn({"--top", "t"}).failOn == "info");
    // --help still works on a command line that has errors.
    auto help = parseConn({"--depth", "abc", "--help"});
    CHECK(help.showHelp);
    CHECK_FALSE(help.parseError.empty());
}

TEST_CASE("ConnCli validation: usage errors are rejected before compiling", "[cli][conn][conn-01]") {
    CHECK_FALSE(connect::validateConnOptions(parseConn({"--top", "t", "--depth", "abc"})));
    CHECK_FALSE(connect::validateConnOptions(parseConn({"a.sv"})));
    CHECK_FALSE(connect::validateConnOptions(parseConn({"--top", "t", "--format", "xml"})));
    CHECK_FALSE(connect::validateConnOptions(parseConn({"--top", "t", "--fail-on", "warning"})));
    CHECK_FALSE(connect::validateConnOptions(parseConn({"--top", "t", "--fail-on-diff"})));
    CHECK(connect::validateConnOptions(parseConn({"--top", "t", "--format", "table", "--fail-on", "none"})));
}
