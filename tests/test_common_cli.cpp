#include <catch2/catch_test_macros.hpp>

#include "CdcCli.h"
#include "CommonCli.h"
#include "ConnCli.h"
#include "MetricsCli.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using Args = std::vector<std::string>;

const std::vector<commoncli::AnalysisMode>& realModes() {
    static const std::vector<commoncli::AnalysisMode> modes = {
        {"conn", commoncli::makeModeParser(&connect::parseConnArgs, "svlens conn")},
        {"cdc", commoncli::makeModeParser(&cdccli::parseCdcArgs, "svlens cdc")},
        {"metrics", commoncli::makeModeParser(&metrics::parseMetricsArgs, "svlens metrics")},
    };
    return modes;
}

const commoncli::AnalysisMode& mode(const std::string& name) {
    for (const auto& m : realModes())
        if (m.name == name)
            return m;
    FAIL("no mode " << name);
    return realModes().front();
}

commoncli::AllModeArgs route(const Args& args) {
    return commoncli::routeAllModeArgs(args, realModes());
}

const Args& connArgs(const commoncli::AllModeArgs& r) {
    return r.modeArgs[0];
}
const Args& cdcArgs(const commoncli::AllModeArgs& r) {
    return r.modeArgs[1];
}
const Args& metricsArgs(const commoncli::AllModeArgs& r) {
    return r.modeArgs[2];
}

bool has(const Args& args, const std::string& arg) {
    return std::find(args.begin(), args.end(), arg) != args.end();
}

// The router forwards a value option to its mode as one "--name=value"
// argument, so the mode's parser never takes a value for an option.
bool hasPair(const Args& args, const std::string& option, const std::string& value) {
    return has(args, option + "=" + value);
}

} // namespace

TEST_CASE("CommonCli: probeOption asks the mode's own parser", "[cli][common][root-07]") {
    const auto cdc = commoncli::probeOption(mode("cdc").parse, "--sync-cell");
    CHECK(cdc.known);
    CHECK(cdc.takesValue);
    CHECK(cdc.repeatable);

    const auto sva = commoncli::probeOption(mode("cdc").parse, "--emit-sva");
    CHECK(sva.known);
    CHECK(sva.takesValue);
    CHECK_FALSE(sva.repeatable);

    const auto strict = commoncli::probeOption(mode("cdc").parse, "--strict");
    CHECK(strict.known);
    CHECK_FALSE(strict.takesValue);

    CHECK(commoncli::probeOption(mode("conn").parse, "--fail-on").takesValue);
    CHECK(commoncli::probeOption(mode("metrics").parse, "--roots").takesValue);
    CHECK(commoncli::probeOption(mode("metrics").parse, "--top").takesValue);
    CHECK(commoncli::probeOption(mode("metrics").parse, "--no-normalize-bit-lanes").known);
    CHECK_FALSE(commoncli::probeOption(mode("metrics").parse, "--no-normalize-bit-lanes").takesValue);

    // slang options are not mode options.
    CHECK_FALSE(commoncli::probeOption(mode("conn").parse, "--std").known);
    CHECK_FALSE(commoncli::probeOption(mode("cdc").parse, "-f").known);
    CHECK_FALSE(commoncli::probeOption(mode("metrics").parse, "-I").known);
}

TEST_CASE("CommonCli all: every cdc value option keeps its value out of the sources",
          "[cli][common][root-07][all-04]") {
    const auto r = route({"--top", "t", "rtl/top.sv", "--cdc-sync-cell", "my_sync", "--cdc-glitch-free-mux-cell",
                          "gfmux", "--cdc-emit-sva", "out.sva", "--cdc-config", "cells.yaml", "--cdc-sync-cell", "s2"});
    REQUIRE(r.error.empty());
    CHECK(r.passThrough == Args{"rtl/top.sv"});
    CHECK(hasPair(cdcArgs(r), "--sync-cell", "my_sync"));
    CHECK(hasPair(cdcArgs(r), "--sync-cell", "s2"));
    CHECK(hasPair(cdcArgs(r), "--glitch-free-mux-cell", "gfmux"));
    CHECK(hasPair(cdcArgs(r), "--emit-sva", "out.sva"));
    CHECK(hasPair(cdcArgs(r), "--cdc-config", "cells.yaml"));
    CHECK_FALSE(has(connArgs(r), "my_sync"));

    // The double-prefixed spelling still reaches --cdc-config.
    const auto alias = route({"--top", "t", "a.sv", "--cdc-cdc-config", "cells.yaml"});
    REQUIRE(alias.error.empty());
    CHECK(hasPair(cdcArgs(alias), "--cdc-config", "cells.yaml"));
    CHECK(alias.passThrough == Args{"a.sv"});
}

TEST_CASE("CommonCli all: every metrics option is forwarded with its value",
          "[cli][common][root-08][all-08][metrics-15]") {
    const auto r =
        route({"--top", "t", "a.sv", "--metrics-roots", "outputs", "--metrics-max-depth", "3",
               "--metrics-lane-min-width", "4", "--metrics-no-normalize-bit-lanes", "--metrics-topk", "abc"});
    REQUIRE(r.error.empty());
    CHECK(r.passThrough == Args{"a.sv"});
    CHECK(hasPair(metricsArgs(r), "--roots", "outputs"));
    CHECK(hasPair(metricsArgs(r), "--max-depth", "3"));
    CHECK(hasPair(metricsArgs(r), "--lane-min-width", "4"));
    CHECK(has(metricsArgs(r), "--no-normalize-bit-lanes"));
    // The value check stays with the metrics parser.
    CHECK(hasPair(metricsArgs(r), "--topk", "abc"));

    const auto conn = route({"--top", "t", "a.sv", "--conn-fail-on", "error"});
    REQUIRE(conn.error.empty());
    CHECK(hasPair(connArgs(conn), "--fail-on", "error"));
    CHECK(conn.passThrough == Args{"a.sv"});
}

TEST_CASE("CommonCli all: unknown and malformed prefixed options are errors", "[cli][common][root-08][all-05]") {
    CHECK(route({"--top", "t", "a.sv", "--cdc-stric"}).error ==
          "unknown option '--cdc-stric' (svlens cdc has no option '--stric'; see 'svlens help cdc')");
    CHECK(route({"--top", "t", "a.sv", "--metrics-bogus"}).error.find("unknown option '--metrics-bogus'") == 0);
    CHECK(route({"--top", "t", "a.sv", "--metrics-emit-cone"}).error.find("unknown option") == 0);
    CHECK(route({"--top", "t", "a.sv", "--conn-bogus"}).error.find("unknown option '--conn-bogus'") == 0);
    CHECK(route({"--top", "t", "a.sv", "--metrics-topk"}).error == "--metrics-topk requires a value");
    CHECK(route({"--top", "t", "--cdc-format", "--conn-format", "json", "a.sv"}).error ==
          "--cdc-format requires a value");
    CHECK(route({"--top", "t", "a.sv", "--cdc-strict=1"}).error == "--cdc-strict does not take a value");
    CHECK(route({"--top", "t", "a.sv", "--conn-format", "json", "--conn-format", "md"}).error ==
          "--conn-format given more than once");
    CHECK(route({"--top", "t", "a.sv", "--conn-output", "x"}).error.find("set the root with -o") != std::string::npos);
    CHECK(route({"--top", "t", "a.sv", "--cdc-top", "x"}).error.find("give --top once") != std::string::npos);
}

TEST_CASE("CommonCli all: unprefixed analysis options name the prefixed form", "[cli][common][all-07]") {
    CHECK(route({"--top", "t", "a.sv", "--sdc", "c.sdc"}).error ==
          "'--sdc' is a cdc option; in 'svlens all' write it as --cdc-sdc");
    CHECK(route({"--top", "t", "a.sv", "--topk", "1"}).error ==
          "'--topk' is a metrics option; in 'svlens all' write it as --metrics-topk");
    CHECK(route({"--top", "t", "a.sv", "--format", "json"}).error ==
          "'--format' is an option of conn, cdc and metrics; in 'svlens all' give it per analysis: "
          "--conn-format, --cdc-format or --metrics-format");
    CHECK(route({"--top", "t", "a.sv", "--waiver", "w.yaml"}).error.find("--conn-waiver or --cdc-waiver") !=
          std::string::npos);
    CHECK(route({"--top", "t", "a.sv", "--strict"}).error.find("--cdc-strict") != std::string::npos);
}

TEST_CASE("CommonCli all: --opt=value works for common and prefixed options", "[cli][common][all-05][gap-09]") {
    const auto r = route({"--top=t", "--output=out", "a.sv", "--cdc-format=json", "--metrics-topk=1", "--std=1800-2017",
                          "--conn-format=md"});
    REQUIRE(r.error.empty());
    CHECK(r.top == "t");
    CHECK(r.outputRoot == "out");
    CHECK(r.explicitOutput);
    CHECK(hasPair(cdcArgs(r), "--format", "json"));
    CHECK(hasPair(metricsArgs(r), "--topk", "1"));
    CHECK(hasPair(connArgs(r), "--format", "md"));
    // slang's own --opt=value form reaches the compile unchanged.
    CHECK(r.passThrough == Args{"a.sv", "--std=1800-2017"});
}

TEST_CASE("CommonCli all: common options, defaults and pass-through", "[cli][common][all-01][inp-12]") {
    const auto r = route({"-q", "-f", "rtl/files.f", "--top", "soc", "-I", "inc", "+define+X=1", "--timescale",
                          "1ns/1ps", "top.sv", "--cmd-ignore", "-sverilog,0"});
    REQUIRE(r.error.empty());
    CHECK(r.outputRoot == "./svlens_reports");
    CHECK_FALSE(r.explicitOutput);
    CHECK(r.passThrough == Args{"-f", "rtl/files.f", "-I", "inc", "+define+X=1", "--timescale", "1ns/1ps", "top.sv",
                                "--cmd-ignore", "-sverilog,0"});
    for (const auto& args : r.modeArgs) {
        CHECK(hasPair(args, "--top", "soc"));
        CHECK(has(args, "-q"));
    }

    CHECK(route({"--top", "a", "--top", "b", "x.sv"}).error == "--top given more than once");
    // AM-R4: the repeat is named as typed, in the wording every mode uses.
    CHECK(route({"--top", "a", "-o", "r1", "--output", "r2", "x.sv"}).error == "--output given more than once");
    CHECK(route({"--top", "a", "-o", "r1", "-o", "r2", "x.sv"}).error == "-o given more than once");
    CHECK(route({"--top", "-o", "r", "x.sv"}).error == "--top requires a value");
    CHECK(route({"--top=", "x.sv"}).error == "--top requires a non-empty value");
    CHECK(route({"--top", "a", "-o", "", "x.sv"}).error == "-o requires a non-empty value");
    CHECK(route({"--top", "a", "--output=", "x.sv"}).error == "--output requires a non-empty value");

    // --help wins over an earlier error, as in every mode.
    const auto help = route({"--cdc-bogus", "--help"});
    CHECK(help.showHelp);
}

TEST_CASE("CommonCli all: --<mode>-help is a help request that wins over other problems", "[cli][common][all-help]") {
    // It used to reach the mode parser only, so a missing --top or an
    // earlier bad option was reported instead of the help.
    for (const char* option : {"--conn-help", "--cdc-help", "--metrics-help"}) {
        CAPTURE(option);
        CHECK(route({"a.sv", option}).showHelp);
        CHECK(route({"--cdc-bogus", "a.sv", option}).showHelp);
        CHECK(route({"--top", option}).showHelp);
    }
    const auto version = route({"--top", "t", "a.sv", "--metrics-version"});
    CHECK(version.showVersion);
    CHECK(version.error.empty());
    CHECK(route({"--top", "t", "a.sv", "--conn-help=1"}).showHelp);
}

TEST_CASE("CommonCli: one wording for repeated options and output directories", "[cli][common][AM-R4]") {
    CHECK(commoncli::duplicateOptionError("--cdc-format") == "--cdc-format given more than once");
    CHECK(commoncli::outputDirectoryError("out", "Not a directory") ==
          "cannot create output directory (-o) 'out': Not a directory");

    // pid-suffixed: concurrent ctest runs on one host must not share it.
    const auto dir =
        std::filesystem::temp_directory_path() / ("svlens_common_cli_outdir_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "file") << "x";
    const auto notADirectory = [](const std::string& path) {
        return "cannot create output directory (-o) '" + path + "': Not a directory";
    };
    CHECK(commoncli::outputDirectoryConflict((dir / "missing").string()).empty());
    CHECK(commoncli::outputDirectoryConflict((dir / "missing" / "sub").string()).empty());
    CHECK(commoncli::outputDirectoryConflict(dir.string()).empty());
    CHECK(commoncli::outputDirectoryConflict(dir.string() + "/").empty());
    CHECK(commoncli::outputDirectoryConflict((dir / "file").string()) == notADirectory((dir / "file").string()));
    CHECK(commoncli::createOutputDirectory((dir / "a" / "b").string()).empty());
    CHECK(std::filesystem::is_directory(dir / "a" / "b"));
    CHECK(commoncli::createOutputDirectory((dir / "file" / "sub").string()) ==
          notADirectory((dir / "file" / "sub").string()));

    // CC-R3: a parent that is a file, or a file named with a trailing slash,
    // is a conflict found with the options, with one reason in both helpers
    // (create_directories alone says "File exists" for "file/").
    for (const auto& path :
         {(dir / "file" / "sub").string(), (dir / "file" / "sub" / "deeper").string(), (dir / "file").string() + "/"}) {
        CAPTURE(path);
        CHECK(commoncli::outputDirectoryConflict(path) == notADirectory(path));
        CHECK(commoncli::createOutputDirectory(path) == notADirectory(path));
    }
    CHECK(std::filesystem::is_regular_file(dir / "file"));
    std::filesystem::remove_all(dir);
}

TEST_CASE("CommonCli: every mode's parser and the all router word an option error the same way",
          "[cli][common][wording]") {
    CHECK(commoncli::missingValueError("--cdc-sdc") == "--cdc-sdc requires a value");
    CHECK(commoncli::emptyValueError("-o") == "-o requires a non-empty value");
    CHECK(commoncli::looksLikeOption("-o"));
    CHECK(commoncli::looksLikeOption("--top"));
    CHECK_FALSE(commoncli::looksLikeOption("-"));
    CHECK_FALSE(commoncli::looksLikeOption("-1"));
    CHECK_FALSE(commoncli::looksLikeOption("out"));

    struct Case {
        Args args;
        std::string error; // the same in every mode
    };
    const std::vector<Case> cases = {
        {{"--top", "t", "-o", "a", "-o", "b"}, "-o given more than once"},
        {{"--top", "t", "--output", "a", "--output", "b"}, "--output given more than once"},
        {{"--top", "t", "-o", "a", "--output", "b"}, "--output given more than once"},
        {{"--top", "t", "--top", "u"}, "--top given more than once"},
        {{"--top", "t", "-o"}, "-o requires a value"},
        {{"--top", "-o", "a"}, "--top requires a value"},
        {{"--top", ""}, "--top requires a non-empty value"},
        {{"--top", "t", "-o", ""}, "-o requires a non-empty value"},
        {{"--top", "t", "--output", ""}, "--output requires a non-empty value"},
        // Given again without a value, or with an empty one: the value is
        // checked before the repeat, in every mode.
        {{"--top", "t", "-o", "a", "-o"}, "-o requires a value"},
        {{"--top", "t", "-o", "a", "-o", "--top", "t"}, "-o requires a value"},
        {{"--top", "t", "-o", "a", "-o", ""}, "-o requires a non-empty value"},
        {{"--top", "t", "-o", "a", "--output="}, "--output requires a non-empty value"},
        {{"--top", "t", "--top"}, "--top requires a value"},
        {{"--top", "t", "--top", ""}, "--top requires a non-empty value"},
        {{"--top", "t", "--top="}, "--top requires a non-empty value"},
        // A filelist's value is the next argument as typed, though the mode
        // takes the option after it and a.sv would follow -f in the compile.
        {{"--top", "t", "-f", "-o", "out", "a.sv"}, "-f requires a value"},
        {{"--top", "t", "-F", "-q", "a.sv"}, "-F requires a value"},
        {{"-f", "--top", "t", "a.sv"}, "-f requires a value"},
        {{"--top", "t", "a.sv", "-F"}, "-F requires a value"},
        {{"--top", "t", "-f", ""}, "-f requires a non-empty value"},
    };
    for (const auto& c : cases) {
        for (const auto& m : realModes()) {
            CAPTURE(m.name, c.args);
            CHECK(m.parse(c.args).error == c.error);
        }
        CAPTURE(c.args);
        CHECK(route(c.args).error == c.error);
    }
    // The same for each mode's own options, prefixed in 'svlens all'.
    const std::vector<std::array<std::string, 3>> own = {
        {"conn", "--format", "json"}, {"cdc", "--sdc", "s.sdc"}, {"metrics", "--topk", "1"}};
    for (const auto& [name, option, value] : own) {
        const std::string prefixed = "--" + name + "-" + option.substr(2);
        CAPTURE(name, option);
        CHECK(mode(name).parse({"--top", "t", option, value, option}).error == option + " requires a value");
        CHECK(route({"--top", "t", prefixed, value, prefixed}).error == prefixed + " requires a value");
        CHECK(mode(name).parse({"--top", "t", option, value, option, "-q"}).error == option + " requires a value");
        CHECK(route({"--top", "t", prefixed, value, prefixed, "-q"}).error == prefixed + " requires a value");
        CHECK(mode(name).parse({"--top", "t", option, value, option, ""}).error ==
              option + " requires a non-empty value");
        CHECK(route({"--top", "t", prefixed, value, prefixed, ""}).error == prefixed + " requires a non-empty value");
        CHECK(mode(name).parse({"--top", "t", option, value, option + "="}).error ==
              option + " requires a non-empty value");
        CHECK(route({"--top", "t", prefixed, value, prefixed + "="}).error == prefixed + " requires a non-empty value");
        CHECK(mode(name).parse({"--top", "t", option, value, option, value}).error == option + " given more than once");
        CHECK(route({"--top", "t", prefixed, value, prefixed, value}).error == prefixed + " given more than once");
    }
    // A value its parser rejects ("--depth x") is reported only when the
    // command line has no syntax error anywhere, as the router (which does
    // not read values) reports it: the option given again, or another one
    // without its value, wins in every mode and in 'svlens all'.
    struct BadValue {
        std::string mode, option, bad, good, other, error;
    };
    const std::vector<BadValue> badValues = {
        {"conn", "--depth", "x", "1", "--format", "--depth requires an integer >= -1, got 'x'"},
        {"cdc", "--sync-stages", "x", "2", "--format", "--sync-stages requires an integer >= 2, got 'x'"},
        {"metrics", "--topk", "0", "1", "--roots", "--topk requires an integer >= 1, got '0'"},
    };
    for (const auto& v : badValues) {
        const std::string prefixed = "--" + v.mode + "-" + v.option.substr(2);
        const std::string prefixedOther = "--" + v.mode + "-" + v.other.substr(2);
        CAPTURE(v.mode, v.option);
        CHECK(mode(v.mode).parse({"--top", "t", v.option, v.bad, v.option, v.good}).error ==
              v.option + " given more than once");
        CHECK(route({"--top", "t", prefixed, v.bad, prefixed, v.good}).error == prefixed + " given more than once");
        CHECK(mode(v.mode).parse({"--top", "t", v.option, v.bad, v.other}).error == v.other + " requires a value");
        CHECK(route({"--top", "t", prefixed, v.bad, prefixedOther}).error == prefixedOther + " requires a value");
        CHECK(mode(v.mode).parse({"--top", "t", v.option, v.bad, v.other, ""}).error ==
              v.other + " requires a non-empty value");
        CHECK(route({"--top", "t", prefixed, v.bad, prefixedOther, ""}).error ==
              prefixedOther + " requires a non-empty value");
        // Alone, the value is the error, in the mode and in what the router
        // forwards to it; with --top missing too, the value is still first.
        CHECK(mode(v.mode).parse({"--top", "t", v.option, v.bad}).error == v.error);
        CHECK(mode(v.mode).parse({v.option, v.bad}).error == v.error);
        const auto routed = route({"--top", "t", prefixed, v.bad});
        REQUIRE(routed.error.empty());
        for (size_t i = 0; i < realModes().size(); ++i) {
            if (realModes()[i].name == v.mode)
                CHECK(mode(v.mode).parse(routed.modeArgs[i]).error == v.error);
        }
    }
    // A value that starts with '-' and a digit is a value in every mode.
    for (const auto& m : realModes()) {
        CAPTURE(m.name);
        CHECK(m.parse({"--top", "t", "-o", "-1"}).error.empty());
    }
    // A filelist reaches the compile with its value, in the order given; -f
    // stays slang's option, not the mode's.
    for (const auto& m : realModes()) {
        CAPTURE(m.name);
        const auto r = m.parse({"-f", "a.f", "--top", "t", "-F", "b.f", "-q", "c.sv"});
        CHECK(r.error.empty());
        CHECK(r.passThrough == Args{"-f", "a.f", "--top", "t", "-F", "b.f", "c.sv"});
        CHECK_FALSE(commoncli::probeOption(m.parse, "-f").known);
        CHECK_FALSE(commoncli::probeOption(m.parse, "-F").known);
    }
    CHECK(route({"-f", "a.f", "--top", "t", "-F", "b.f", "-q", "c.sv"}).passThrough ==
          Args{"-f", "a.f", "-F", "b.f", "c.sv"});
}

TEST_CASE("CommonCli: every mode's parser reads --name=value for its own value options", "[cli][common][gap-09]") {
    // The value after '=' is the value, whatever it starts with: '-o -x' is
    // missing its value, '--output=-x' is not.
    for (const auto& m : realModes()) {
        CAPTURE(m.name);
        CHECK(m.parse({"--top=-t", "--output=-x"}).error.empty());
        CHECK(m.parse({"--top=-t", "--output=-x"}).passThrough == Args{"--top", "-t"});
        CHECK(m.parse({"--top", "t", "--output", "-x"}).error == "--output requires a value");
        CHECK(m.parse({"--top=t", "--output=", "a.sv"}).error == "--output requires a non-empty value");
        // Other "--x=y" (slang's own) reach slang as typed.
        CHECK(m.parse({"--top=t", "--std=1800-2017", "a.sv"}).passThrough ==
              Args{"--top", "t", "--std=1800-2017", "a.sv"});
    }
    // Every value option the mode's own parser knows, given with '=' and a
    // value that starts with '-': the parser takes it (a numeric option then
    // rejects it as a number, not as a missing value).
    const std::vector<std::pair<std::string, Args>> valueOptions = {
        {"conn",
         {"--output", "--top", "--format", "--waiver", "--depth", "--convention", "--user-rules", "--expect", "--diff",
          "--fail-on", "--trace"}},
        {"cdc",
         {"--output", "--top", "--format", "--sdc", "--clock-yaml", "--waiver", "--dump-graph", "--sync-stages",
          "--sync-cell", "--glitch-free-mux-cell", "--cdc-config", "--emit-sva"}},
        {"metrics",
         {"--output", "--top", "--format", "--roots", "--baseline", "--max-depth", "--lane-min-width", "--topk",
          "--max-for-unroll"}},
    };
    for (const auto& [name, options] : valueOptions) {
        for (const auto& option : options) {
            CAPTURE(name, option);
            REQUIRE(commoncli::probeOption(mode(name).parse, option).takesValue);
            const auto result = mode(name).parse({option + "=-x"});
            CHECK(result.error.find("requires a value") == std::string::npos);
            CHECK_FALSE(has(result.passThrough, option + "=-x"));
        }
    }
}

TEST_CASE("CommonCli: a flag given a value is an error in every mode and in all", "[cli][common][wording]") {
    CHECK(commoncli::flagValueError("--quiet") == "--quiet does not take a value");
    // Every flag each mode's parser knows ("--quiet=1" used to reach slang
    // in conn and metrics, which then reported it in its own words).
    const std::vector<std::pair<std::string, Args>> flags = {
        {"conn",
         {"--help", "--version", "--quiet", "--no-check-width", "--no-check-type", "--no-check-dangling",
          "--no-check-undriven", "--check-protocol", "--check-synth", "--check-convention", "--check-clock-reset",
          "--fail-on-diff", "--ignore-tie-off", "--ignore-nc"}},
        {"cdc",
         {"--help", "--version", "--quiet", "--strict", "--ignore-gated", "--auto-clocks", "--no-check-clock-mux",
          "--check-clock-mux", "--verbose"}},
        {"metrics",
         {"--help", "--version", "--quiet", "--normalize-bit-lanes", "--no-normalize-bit-lanes", "--fail-on-regression",
          "--emit-cones", "--emit-raw-graph"}},
    };
    for (const auto& [name, options] : flags) {
        for (const auto& flag : options) {
            CAPTURE(name, flag);
            const auto info = commoncli::probeOption(mode(name).parse, flag);
            REQUIRE(info.known);
            REQUIRE_FALSE(info.takesValue);
            const auto result = mode(name).parse({"--top", "t", flag + "=1", "a.sv"});
            CHECK(result.error == flag + " does not take a value");
            CHECK(result.passThrough == Args{"--top", "t", "a.sv"});
            if (flag == "--help" || flag == "--version" || flag == "--quiet")
                continue; // shared by every mode: unprefixed in 'svlens all'
            const std::string prefixed = "--" + name + "-" + flag.substr(2);
            CHECK(route({"--top", "t", prefixed + "=1", "a.sv"}).error == prefixed + " does not take a value");
        }
    }
    CHECK(route({"--top", "t", "--quiet=1", "a.sv"}).error == "--quiet does not take a value");
    // --help still wins, as it does over every other problem.
    const char* help[] = {"svlens", "--help=1"};
    std::vector<std::string> ignored;
    CHECK(connect::parseConnArgs(2, help, ignored).showHelp);
    ignored.clear();
    CHECK(cdccli::parseCdcArgs(2, help, ignored).showHelp);
    ignored.clear();
    CHECK(metrics::parseMetricsArgs(2, help, ignored).showHelp);
    CHECK(route({"--help=1"}).showHelp);
}

TEST_CASE("CommonCli: one wording for unknown options and input files that cannot be read", "[cli][common][wording]") {
    CHECK(commoncli::unknownOptionError("--bogus", "cdc") == "unknown option '--bogus' (see 'svlens help cdc')");
    CHECK(commoncli::unknownOptionError("--bogus", "all") == "unknown option '--bogus' (see 'svlens help all')");
    CHECK(commoncli::unknownOptionError("--bogus", "") == "unknown option '--bogus' (see 'svlens --help')");
    CHECK(commoncli::cannotOpenError("-f", "x.f", "") == "-f 'x.f': cannot open file");
    CHECK(commoncli::cannotOpenError("-f", "x.f", "Is a directory") == "-f 'x.f': cannot open file: Is a directory");

    namespace fs = std::filesystem;
    // pid-suffixed: concurrent ctest runs on one host must not share it.
    const auto dir = fs::temp_directory_path() / ("svlens_common_cli_inputs_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir / "adir");
    std::ofstream(dir / "file") << "x";
    fs::create_symlink("loop_b", dir / "loop_a");
    fs::create_symlink("loop_a", dir / "loop_b");
    auto path = [&](const char* name) { return (dir / name).string(); };

    CHECK(commoncli::inputFileError("--waiver", path("file")).empty());
    CHECK_FALSE(commoncli::cannotOpenReason(path("file")));
    // Missing, also under a missing directory or a file: no reason to add.
    for (const auto& missing : {path("missing.yaml"), path("nodir") + "/w.yaml", path("file") + "/w.yaml"}) {
        CAPTURE(missing);
        CHECK(commoncli::inputFileError("--waiver", missing) == "--waiver '" + missing + "': cannot open file");
    }
    // It exists but cannot be read: the OS reason.
    CHECK(commoncli::inputFileError("--sdc", path("adir")) ==
          "--sdc '" + path("adir") + "': cannot open file: Is a directory");
    CHECK(commoncli::inputFileError("--sdc", path("loop_a")) ==
          "--sdc '" + path("loop_a") + "': cannot open file: Too many levels of symbolic links");
    if (::geteuid() != 0) { // root reads a mode-000 file
        std::ofstream(dir / "locked") << "x";
        fs::permissions(dir / "locked", fs::perms::none);
        CHECK(commoncli::inputFileError("--baseline", path("locked")) ==
              "--baseline '" + path("locked") + "': cannot open file: Permission denied");
        fs::permissions(dir / "locked", fs::perms::owner_all);
    }
    // A pipe ("--baseline <(git show ...)") is checked without being read.
    int fds[2];
    REQUIRE(::pipe(fds) == 0);
    REQUIRE(::write(fds[1], "x", 1) == 1);
    CHECK(commoncli::inputFileError("--baseline", "/dev/fd/" + std::to_string(fds[0])).empty());
    char c = 0;
    CHECK(::read(fds[0], &c, 1) == 1);
    CHECK(c == 'x');
    ::close(fds[0]);
    ::close(fds[1]);
    fs::remove_all(dir);
}

TEST_CASE("CommonCli: an output directory that cannot be created is found with the options", "[cli][common][wording]") {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("svlens_common_cli_outdir_create_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    // A dangling symlink is "missing" to status(), but mkdir fails on it.
    fs::create_symlink("nowhere", dir / "dangling");
    for (const auto& out : {(dir / "dangling").string(), (dir / "dangling" / "sub").string()}) {
        CAPTURE(out);
        const std::string error = "cannot create output directory (-o) '" + out + "': File exists";
        CHECK(commoncli::outputDirectoryConflict(out) == error);
        CHECK(commoncli::createOutputDirectory(out) == error);
    }
    // A parent we cannot add entries to (root can).
    if (::geteuid() != 0) {
        fs::create_directories(dir / "ro");
        fs::permissions(dir / "ro", fs::perms::owner_read | fs::perms::owner_exec);
        for (const auto& out : {(dir / "ro" / "sub").string(), (dir / "ro" / "sub" / "deeper").string()}) {
            CAPTURE(out);
            const std::string error = "cannot create output directory (-o) '" + out + "': Permission denied";
            CHECK(commoncli::outputDirectoryConflict(out) == error);
            CHECK(commoncli::createOutputDirectory(out) == error);
        }
        CHECK(commoncli::outputDirectoryConflict((dir / "ro").string()).empty()); // it exists
        fs::permissions(dir / "ro", fs::perms::owner_all);
        CHECK(fs::is_empty(dir / "ro"));
    }
    fs::remove_all(dir);
}

TEST_CASE("CommonCli: report paths are relative below the run directory, else absolute", "[cli][common][N7]") {
    namespace fs = std::filesystem;
    const auto root = fs::weakly_canonical(fs::temp_directory_path()) /
                      ("svlens_common_cli_report_path_" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root / "run" / "rtl");
    fs::create_directories(root / "ip");
    fs::create_directory_symlink(root / "ip", root / "run" / "ip_link");
    const auto saved = fs::current_path();
    fs::current_path(root / "run");
    const std::string outside = (root / "ip" / "b.sv").generic_string();
    CHECK(commoncli::reportPath("rtl/a.sv") == "rtl/a.sv");
    CHECK(commoncli::reportPath((root / "run" / "rtl" / "a.sv").string()) == "rtl/a.sv");
    CHECK(commoncli::reportPath("./rtl/../rtl/a.sv") == "rtl/a.sv");
    // Outside: absolute, never "../" (N7), however it was given.
    CHECK(commoncli::reportPath(outside) == outside);
    CHECK(commoncli::reportPath("../ip/b.sv") == outside);
    // A symlink below the run directory keeps its in-tree spelling.
    CHECK(commoncli::reportPath("ip_link/b.sv") == "ip_link/b.sv");
    CHECK(commoncli::reportPath("").empty());
    fs::current_path(saved);
    fs::remove_all(root);
}

TEST_CASE("CommonCli: a bad option value is worded once for every mode", "[cli][common][NEW-3]") {
    CHECK(commoncli::invalidChoiceError("--format", "x", {"json", "md", "all"}) ==
          "invalid --format 'x' (expected json, md, or all)");
    CHECK(commoncli::invalidChoiceError("--x", "y", {"a", "b"}) == "invalid --x 'y' (expected a or b)");
    int value = 7;
    for (const char* text : {"0", "x", "1.5", "2x", "", " 3", "+3"}) {
        CAPTURE(text);
        CHECK(commoncli::parseIntValue("--topk", text, 1, value) ==
              "--topk requires an integer >= 1, got '" + std::string(text) + "'");
        CHECK(value == 7);
    }
    CHECK(commoncli::parseIntValue("--depth", "-1", -1, value).empty());
    CHECK(value == -1);
    // NEW-2: a whole number too large for the option is out of range, not
    // "not a number"; one too small is below the minimum.
    CHECK(commoncli::parseIntValue("--topk", "99999999999", 1, value) ==
          "--topk '99999999999' is out of range (maximum 2147483647)");
    CHECK(commoncli::parseIntValue("--depth", "-99999999999", -1, value) ==
          "--depth requires an integer >= -1, got '-99999999999'");
    CHECK(value == -1);
    CHECK(commoncli::parseIntValue("--topk", "2147483647", 1, value).empty());
    CHECK(value == 2147483647);
}

TEST_CASE("CommonCli: mode messages are reworded for svlens all", "[cli][common][root-06][all-02]") {
    CHECK(commoncli::toAllModeMessage(
              "svlens cdc: error: invalid --format 'bogus' (expected md, json, html, sdc, waiver, or all)\n",
              mode("cdc")) ==
          "svlens all: error: invalid --cdc-format 'bogus' (expected md, json, html, sdc, waiver, or all)\n");
    CHECK(commoncli::toAllModeMessage("svlens metrics: error: --fail-on-regression requires --baseline "
                                      "<metrics_report.json>\n",
                                      mode("metrics")) ==
          "svlens all: error: --metrics-fail-on-regression requires --metrics-baseline <metrics_report.json>\n");
    // Shared options, other modes' options, cdc's own --cdc-config and
    // option-like text inside paths keep their spelling.
    CHECK(commoncli::toAllModeMessage("svlens conn: error: -o/--output 'r/conn' exists; --top x\n", mode("conn")) ==
          "svlens all: error: -o/--output 'r/conn' exists; --top x\n");
    CHECK(commoncli::toAllModeMessage("svlens conn: error: --expect '/x': cannot open file\n", mode("conn")) ==
          "svlens all: error: --conn-expect '/x': cannot open file\n");
    CHECK(commoncli::toAllModeMessage("svlens cdc: error: pass it as --conn-waiver, not --waiver\n", mode("cdc")) ==
          "svlens all: error: pass it as --conn-waiver, not --cdc-waiver\n");
    CHECK(commoncli::toAllModeMessage("svlens cdc: error: --cdc-config 'a--sdc': bad\n", mode("cdc")) ==
          "svlens all: error: --cdc-config 'a--sdc': bad\n");
    // Quoted text is what the user typed (a path, a value) and is kept, even
    // with an option of the mode after a space; an apostrophe opens no quote.
    CHECK(
        commoncli::toAllModeMessage("svlens conn: error: --waiver 'r --expect x': cannot open file\n", mode("conn")) ==
        "svlens all: error: --conn-waiver 'r --expect x': cannot open file\n");
    CHECK(commoncli::toAllModeMessage("svlens metrics: error: --baseline 'it's --topk 2': bad\n", mode("metrics")) ==
          "svlens all: error: --metrics-baseline 'it's --topk 2': bad\n");
    CHECK(commoncli::toAllModeMessage("svlens cdc: error: cdc's --sdc 'x --sdc' and --waiver\n", mode("cdc")) ==
          "svlens all: error: cdc's --cdc-sdc 'x --sdc' and --cdc-waiver\n");
    CHECK(commoncli::toAllModeMessage("svlens cdc: warning: x.sdc:3: ignored\nsvlens cdc: error: --sdc 'x'\n",
                                      mode("cdc")) ==
          "svlens all: warning: x.sdc:3: ignored\nsvlens all: error: --cdc-sdc 'x'\n");
}

TEST_CASE("CommonCli: one usage line per mode, and docs an installed binary can reach",
          "[cli][common][root-15][root-18]") {
    CHECK(commoncli::usageLine("conn") == "svlens conn [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}");
    CHECK(commoncli::usageLine("all") ==
          "svlens all [OPTIONS] [--conn-* ...] [--cdc-* ...] [--metrics-* ...] --top <module> {-f <filelist> | "
          "<SV_FILES...>}");
    const auto docs = commoncli::docsHint();
    CHECK(docs.find("share/doc/svlens") != std::string::npos);
    CHECK(docs.find("https://github.com/babyworm/svlens/tree/main/docs") != std::string::npos);
}
