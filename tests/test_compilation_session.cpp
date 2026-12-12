#include <catch2/catch_test_macros.hpp>
#include "CompilationSession.h"
#include "TestUtils.h"
#include "test_helpers.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <unistd.h>

using namespace connect;

TEST_CASE("test compile helper retains the slang driver for AST lifetime", "[compilation]") {
    auto compiled = sv_cdccheck::test::compileSV("module held_top; endmodule\n", "held_driver");
    REQUIRE(compiled);
    REQUIRE(compiled.driver);
    const auto& root = compiled->getRoot();
    REQUIRE(root.topInstances.size() == 1);
    CHECK(std::string(root.topInstances[0]->name) == "held_top");
}

TEST_CASE("CompilationSession: elaborates a valid fixture and finds top") {
    CompilationSession session;
    std::vector<std::string> args = {
        "test",
        testutils::resolveSvFixturePath("sv/clean_design.sv").string()
    };

    std::string error;
    REQUIRE(session.compile(args, &error));
    CHECK(error.empty());

    auto* top = session.findTopInstance("clean_top");
    REQUIRE(top != nullptr);
    CHECK(std::string(top->name) == "clean_top");
}

TEST_CASE("CompilationSession: top lookup returns null for missing top") {
    CompilationSession session;
    std::vector<std::string> args = {
        "test",
        testutils::resolveSvFixturePath("sv/clean_design.sv").string()
    };

    REQUIRE(session.compile(args));
    CHECK(session.findTopInstance("does_not_exist") == nullptr);
}

TEST_CASE("CompilationSession: forwards slang args such as defines") {
    CompilationSession session;
    std::vector<std::string> args = {
        "test",
        "-DSELECT_REAL_TOP",
        testutils::resolveSvFixturePath("sv/conditional_top.sv").string()
    };

    std::string error;
    REQUIRE(session.compile(args, &error));
    CHECK(session.findTopInstance("real_top") != nullptr);
    CHECK(session.findTopInstance("fallback_top") == nullptr);
}

TEST_CASE("CompilationSession: reports failure on missing source") {
    CompilationSession session;
    std::vector<std::string> args = {"test", "sv/definitely_missing_file.sv"};

    std::string error;
    CHECK_FALSE(session.compile(args, &error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("CompilationSession: rejects elaboration errors after parsing", "[compilation]") {
    CompilationSession session;
    std::vector<std::string> args = {"test", testutils::resolveSvFixturePath("sv/invalid_semantic.sv").string()};
    std::string error;
    CHECK_FALSE(session.compile(args, &error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("CompilationSession: filelist expansion preserves library metadata", "[compilation]") {
    namespace fs = std::filesystem;

    const auto root = fs::temp_directory_path() / "svlens_compilation_filelist";
    fs::remove_all(root);
    fs::create_directories(root / "rtl");
    fs::create_directories(root / "lib");

    {
        std::ofstream sv(root / "rtl" / "top.sv");
        REQUIRE(sv.good());
        sv << "module top; endmodule\n";
    }

    const auto filelist = root / "design.f";
    {
        std::ofstream fl(filelist);
        REQUIRE(fl.good());
        fl << "rtl/top.sv\n";
        fl << "-y lib\n";
        fl << "+libext+.v+.sv\n";
    }

    CompilationSession session;
    std::vector<std::string> args = {"test", "-F", filelist.string()};
    REQUIRE(session.compile(args));

    const auto& expanded = session.expandedArgs();
    bool foundLibDir = false;
    bool foundLibExt = false;
    for (size_t i = 0; i < expanded.size(); ++i) {
        if (expanded[i] == "-y" && i + 1 < expanded.size() &&
            expanded[i + 1] == (root / "lib").lexically_normal().string()) {
            foundLibDir = true;
        }
        if (expanded[i] == "+libext+.v+.sv")
            foundLibExt = true;
    }

    CHECK(foundLibDir);
    CHECK(foundLibExt);

    fs::remove_all(root);
}

TEST_CASE("CompilationSession: expands filelist library dirs and libexts into args") {
    namespace fs = std::filesystem;

    const auto root = fs::temp_directory_path() / "svlens_compilation_session_filelist";
    fs::remove_all(root);
    fs::create_directories(root / "lib");

    const auto filelist = root / "test.f";
    {
        std::ofstream ofs(filelist);
        REQUIRE(ofs.good());
        ofs << "-y lib\n";
        ofs << "+libext+.sv+.v\n";
        ofs << "top.sv\n";
    }
    {
        std::ofstream ofs(root / "top.sv");
        REQUIRE(ofs.good());
        ofs << "module top; endmodule\n";
    }

    CompilationSession session;
    std::vector<std::string> args = {"test", "-F", filelist.string()};
    REQUIRE(session.compile(args));

    const auto& expanded = session.expandedArgs();
    bool hasLibraryDir = false;
    bool hasLibext = false;
    for (size_t i = 0; i < expanded.size(); ++i) {
        if (expanded[i] == "-y" && i + 1 < expanded.size() &&
            expanded[i + 1] == (root / "lib").lexically_normal().string()) {
            hasLibraryDir = true;
        }
        if (expanded[i] == "+libext+.sv+.v")
            hasLibext = true;
    }

    CHECK(hasLibraryDir);
    CHECK(hasLibext);

    fs::remove_all(root);
}

// ---------------------------------------------------------------------------
// Usage review regressions: filelist directives, unreadable inputs and the
// rendering of compile diagnostics (root-01, root-02, inp-01, inp-03, inp-04,
// conn-04, conn-10, cdc-02, cdc-03, metrics-14, int-01, int-02)
// ---------------------------------------------------------------------------

namespace {

namespace fs = std::filesystem;

struct SessionScratch {
    fs::path path;
    explicit SessionScratch(const std::string& name)
        : path(fs::temp_directory_path() / (name + "_" + std::to_string(::getpid()))) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~SessionScratch() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    fs::path write(const std::string& rel, const std::string& text) const {
        auto file = path / rel;
        fs::create_directories(file.parent_path());
        std::ofstream(file) << text;
        return file;
    }
};

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

} // namespace

TEST_CASE("CompilationSession: filelist with -I, -D and --std lines compiles", "[compilation]") {
    SessionScratch dir("svlens_session_readme_filelist");
    dir.write("rtl/include/soc_defs.svh", "`define SOC_W 8\n");
    auto top = dir.write("rtl/top/soc_top.sv", "`include \"soc_defs.svh\"\n"
                                               "`ifndef SYNTHESIS\n"
                                               "  `error_synthesis_not_defined\n"
                                               "`endif\n"
                                               "module soc_top(output logic [`SOC_W-1:0] q);\n"
                                               "  assign q = '0;\n"
                                               "endmodule\n");
    auto filelist = dir.write("rtl/filelist.f", "-I include\n"
                                                "-D SYNTHESIS\n"
                                                "--std 1800-2017\n"
                                                "top/soc_top.sv\n");

    CompilationSession session;
    std::string error;
    REQUIRE(session.compile({"test", "-f", filelist.string(), "--top", "soc_top"}, &error));
    CHECK(error.empty());
    CHECK(session.findTopInstance("soc_top") != nullptr);

    // Real sources only: option values such as "1800-2017" or the include
    // directory must not be reported as loaded files.
    REQUIRE(session.sourceFiles().size() == 1);
    CHECK(fs::equivalent(session.sourceFiles().front(), top));
}

TEST_CASE("CompilationSession: two filelists with the same --std work together", "[compilation]") {
    SessionScratch dir("svlens_session_two_std");
    dir.write("a.sv", "module a_top; endmodule\n");
    auto first = dir.write("a.f", "--std 1800-2017\na.sv\n");
    auto second = dir.write("b.f", "--std=1800-2017\n");

    CompilationSession session;
    std::string error;
    CHECK(session.compile({"test", "--std", "1800-2017", "-f", first.string(), "-F", second.string()}, &error));
    CHECK(error.empty());
}

TEST_CASE("CompilationSession: filelist -v entries stay library files", "[compilation]") {
    SessionScratch dir("svlens_session_libfile");
    dir.write("top.sv", "module lib_top(input logic a, output logic b);\n"
                        "  lib_buf u_buf(.a(a), .b(b));\nendmodule\n");
    auto cells = dir.write("lib/cells.v", "module lib_buf(input a, output b); assign b = a; endmodule\n"
                                          "module unused_cell; endmodule\n");
    auto filelist = dir.write("design.f", "top.sv\n-v lib/cells.v\n");

    CompilationSession session;
    std::string error;
    REQUIRE(session.compile({"test", "-f", filelist.string()}, &error));

    // A library file is not a primary source, so its unused modules do not
    // become extra top-level instances.
    CHECK(session.findTopInstance("lib_top") != nullptr);
    CHECK(session.findTopInstance("unused_cell") == nullptr);
    const auto& expanded = session.expandedArgs();
    bool hasLibFile = false;
    for (size_t i = 0; i + 1 < expanded.size(); ++i)
        hasLibFile |= expanded[i] == "-v" && fs::equivalent(expanded[i + 1], cells);
    CHECK(hasLibFile);

    // Both files were loaded, so both are reported as sources.
    REQUIRE(session.sourceFiles().size() == 2);
    CHECK(fs::equivalent(session.sourceFiles()[0], dir.path / "top.sv"));
    CHECK(fs::equivalent(session.sourceFiles()[1], cells));
}

TEST_CASE("CompilationSession: missing filelist fails and names the path", "[compilation]") {
    // A misspelled extra filelist used to be ignored silently.
    CompilationSession session;
    std::string error;
    CHECK_FALSE(session.compile(
        {"test", "-f", "/nonexistent/defines.f", testutils::resolveSvFixturePath("sv/clean_design.sv").string()},
        &error));
    CHECK(error == "-f '/nonexistent/defines.f': cannot open file");
    CHECK_FALSE(session.hasCompilation());
}

TEST_CASE("CompilationSession: hint when filelist paths only exist relative to the current directory",
          "[compilation]") {
    SessionScratch dir("svlens_session_cwd_hint");
    dir.write("rtl/top.sv", "module hint_top; endmodule\n");
    dir.write("rtl/filelist.f", "rtl/top.sv\n");
    const auto saved = fs::current_path();
    fs::current_path(dir.path);

    CompilationSession session;
    std::string error;
    const bool ok = session.compile({"test", "-f", "rtl/filelist.f"}, &error);
    fs::current_path(saved);

    CHECK_FALSE(ok);
    CHECK(contains(error, "could not load the input files"));
    CHECK(contains(session.diagnostics(), "hint: 'rtl/top.sv' (rtl/filelist.f:1)"));
    CHECK(contains(session.diagnostics(), "relative to the current directory"));
}

TEST_CASE("CompilationSession: syntax errors are shown with file, line and source", "[compilation]") {
    SessionScratch dir("svlens_session_syntax");
    auto bad = dir.write("syntax_err.sv", "module syn_err(input logic a, output logic b);\n"
                                          "  assign b = a +;\n"
                                          "endmodule\n");

    CompilationSession session;
    std::string error;
    CHECK_FALSE(session.compile({"test", bad.string(), "--top", "syn_err"}, &error));
    CHECK(error == "compilation failed with 1 error(s); see the diagnostics above");
    CHECK(contains(session.diagnostics(), "syntax_err.sv:2:17: error: expected expression"));
    CHECK(contains(session.diagnostics(), "  assign b = a +;"));
}

TEST_CASE("CompilationSession: an unknown --top names the module", "[compilation]") {
    CompilationSession session;
    std::string error;
    CHECK_FALSE(session.compile(
        {"test", testutils::resolveSvFixturePath("sv/clean_design.sv").string(), "--top", "no_such_top"}, &error));
    CHECK(contains(error, "top module 'no_such_top' not found"));
    CHECK(contains(session.diagnostics(), "'no_such_top'"));
}

TEST_CASE("CompilationSession: unknown modules point to --ignore-unknown-modules", "[compilation]") {
    SessionScratch dir("svlens_session_unknown_module");
    auto design = dir.write("undef_mod.sv", "module top_u(input logic a, output logic b);\n"
                                            "  vendor_ip u0(.a(a), .b(b));\n"
                                            "endmodule\n");

    CompilationSession session;
    std::string error;
    CHECK_FALSE(session.compile({"test", design.string(), "--top", "top_u"}, &error));
    CHECK(contains(session.diagnostics(), "error: unknown module 'vendor_ip'"));
    CHECK(contains(session.diagnostics(), "hint: "));
    CHECK(contains(session.diagnostics(), "--ignore-unknown-modules"));

    CompilationSession blackBox;
    CHECK(blackBox.compile({"test", design.string(), "--top", "top_u", "--ignore-unknown-modules"}, &error));
}

TEST_CASE("CompilationSession: warnings are counted, not printed, when compilation fails", "[compilation]") {
    // An unknown --top leaves the real top uninstantiated, which slang also
    // reports as a warning; only the error is rendered.
    CompilationSession session;
    std::string error;
    CHECK_FALSE(session.compile(
        {"test", testutils::resolveSvFixturePath("sv/clean_design.sv").string(), "--top", "no_such_top"}, &error));
    CHECK(contains(session.diagnostics(), "error: "));
    CHECK_FALSE(contains(session.diagnostics(), "warning:"));
    CHECK(contains(session.diagnostics(), "note: 1 warning(s) not shown"));
}

TEST_CASE("CompilationSession: --cmd-ignore hint only for options that came from a filelist", "[compilation]") {
    SessionScratch dir("svlens_session_cmd_ignore_hint");
    dir.write("w.sv", "module w(input logic a, output logic b);\n  assign b = a;\nendmodule\n");
    auto timescale = dir.write("ts.f", "--timescale 1ns/1ps\nw.sv\n");
    auto vendor = dir.write("vendor.f", "-sverilog --timescale 1ns/1ps\nw.sv\n");
    std::string error;

    // The rejected option is on the command line, not in the filelist.
    CompilationSession cli;
    CHECK_FALSE(cli.compile({"svlens conn", "-f", timescale.string(), "--top", "w", "--bogus"}, &error));
    CHECK(error == "unknown option '--bogus' (see 'svlens help conn')");
    CHECK_FALSE(contains(cli.diagnostics(), "--cmd-ignore"));

    // slang's "did you mean '--timescale'?" does not blame the filelist either.
    CompilationSession typo;
    CHECK_FALSE(typo.compile({"svlens conn", "-f", timescale.string(), "--timescal"}, &error));
    CHECK_FALSE(contains(typo.diagnostics(), "--cmd-ignore"));

    CompilationSession fromFilelist;
    CHECK_FALSE(fromFilelist.compile({"svlens conn", "-f", vendor.string(), "--top", "w"}, &error));
    CHECK(contains(fromFilelist.diagnostics(), "hint: '-sverilog' comes from a filelist"));
    CHECK(contains(fromFilelist.diagnostics(), "--cmd-ignore"));
}

TEST_CASE("CompilationSession: unquoted filelist paths with spaces compile", "[compilation]") {
    SessionScratch dir("svlens_session_space_path");
    dir.write("sp ace/uart.sv", "module uart(input logic a, output logic b);\n"
                                "  assign b = a;\nendmodule\n");
    dir.write("top.sv", "module space_top(input logic a, output logic b);\n"
                        "  uart u(.a(a), .b(b));\nendmodule\n");
    auto filelist = dir.write("list.f", "top.sv\nsp ace/uart.sv\n");

    CompilationSession session;
    std::string error;
    REQUIRE(session.compile({"svlens conn", "-f", filelist.string(), "--top", "space_top"}, &error));
    REQUIRE(session.sourceFiles().size() == 2);
    CHECK(fs::equivalent(session.sourceFiles()[1], dir.path / "sp ace" / "uart.sv"));
}

TEST_CASE("CompilationSession: '<option>=' with no value is an error, not a swallowed source", "[compilation][fe-6]") {
    // slang takes the next argument as the value of "-U=", so "-U= bad.sv w.sv"
    // used to drop bad.sv from the build and exit 0.
    SessionScratch dir("svlens_session_empty_joined");
    dir.write("bad.sv", "module bad(;\n");
    auto good = dir.write("w.sv", "module w(input logic a, output logic b);\n  assign b = a;\nendmodule\n");
    auto filelist = dir.write("e.f", "-U= bad.sv w.sv\n");
    std::string error;

    CompilationSession fromFilelist;
    CHECK_FALSE(fromFilelist.compile({"svlens conn", "-f", filelist.string(), "--top", "w"}, &error));
    CHECK(error == "-f '" + filelist.string() + "': line 1: -U requires a non-empty value");

    CompilationSession fromCommandLine;
    CHECK_FALSE(fromCommandLine.compile({"svlens conn", "--timescale=", good.string(), "--top", "w"}, &error));
    CHECK(error == "--timescale requires a non-empty value");

    CompilationSession defineWithEmptyValue;
    CHECK(defineWithEmptyValue.compile({"svlens conn", "-DFOO=", good.string(), "--top", "w"}, &error));
}

TEST_CASE("CompilationSession: slang's errors and warnings carry the svlens mode prefix", "[compilation][fe-8]") {
    SessionScratch dir("svlens_session_slang_prefix");
    auto good = dir.write("w.sv", "module w(input logic a, output logic b);\n  assign b = a;\nendmodule\n");
    auto missing = (dir.path / "missing.sv").string();
    std::string error;

    // One problem is one line: slang's error is the message the caller prints
    // as "svlens cdc: error: ...", with no generic second line.
    CompilationSession oneMissing;
    CHECK_FALSE(oneMissing.compile({"svlens cdc", missing}, &error));
    CHECK(error == "'" + missing + "': No such file or directory");
    CHECK(oneMissing.diagnostics().empty());

    CompilationSession unknownOption;
    CHECK_FALSE(unknownOption.compile({"svlens metrics", good.string(), "--no-check-widht"}, &error));
    CHECK(error == "unknown option '--no-check-widht' (see 'svlens help metrics')");

    // Earlier errors are printed with the prefix; the last one is the message.
    CompilationSession twoMissing;
    CHECK_FALSE(twoMissing.compile({"svlens metrics", missing + "1", missing + "2"}, &error));
    CHECK(error == "'" + missing + "2': No such file or directory");
    CHECK(twoMissing.diagnostics() == "svlens metrics: error: '" + missing + "1': No such file or directory\n");

    // Diagnostics without a source location; a legacy argv0 maps to its mode.
    CompilationSession badTop;
    CHECK_FALSE(badTop.compile({"svlens-metrics", good.string(), "--top", "nosuch"}, &error));
    CHECK(contains(badTop.diagnostics(), "svlens metrics: error: 'nosuch' is not a valid top-level module"));
    CHECK(contains(error, "top module 'nosuch' not found"));

    CompilationSession warning;
    CHECK(warning.compile({"svlens conn", good.string(), "--top", "w", "-I", (dir.path / "nodir").string()}, &error));
    CHECK(contains(warning.diagnostics(), "svlens conn: warning: include directory '"));
    CHECK_FALSE(contains(warning.diagnostics(), "\nwarning:"));
    CHECK_FALSE(warning.diagnostics().starts_with("warning:"));

    // With a hint to show after slang's error, the error stays above it and
    // the message is the summary.
    auto vendor = dir.write("vendor.f", "-sverilog\nw.sv\n");
    CompilationSession fromFilelist;
    CHECK_FALSE(fromFilelist.compile({"svlens conn", "-f", vendor.string(), "--top", "w"}, &error));
    CHECK(error == "invalid compiler option (slang's error is shown above)");
    CHECK(fromFilelist.diagnostics().starts_with(
        "svlens conn: error: unknown option '-sverilog' (see 'svlens help conn')\n"
        "hint: '-sverilog' comes from a filelist"));
}

TEST_CASE("CompilationSession: a deleted current directory is a plain error, not a slang exception", "[compilation]") {
    // slang resolves paths against the current directory and threw
    // "filesystem error: cannot get current path" (in v0.3.7 an abort),
    // even with every input given as an absolute path.
    SessionScratch dir("svlens_session_deleted_cwd");
    const auto source = dir.write("w.sv", "module w; endmodule\n");
    const auto gone = dir.path / "gone";
    fs::create_directories(gone);
    const auto saved = fs::current_path();
    fs::current_path(gone);
    fs::remove(gone);

    CompilationSession session;
    std::string error;
    bool ok = true;
    CHECK_NOTHROW(ok = session.compile({"svlens conn", source.string(), "--top", "w"}, &error));
    fs::current_path(saved);

    CHECK_FALSE(ok);
    CHECK(error == "current directory is not accessible: No such file or directory");
    CHECK_FALSE(session.hasCompilation());
}
