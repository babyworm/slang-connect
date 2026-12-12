#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <system_error>
#include <unistd.h>
#include "sv-cdccheck/filelist_parser.h"

namespace fs = std::filesystem;
using namespace sv_cdccheck;

// Helper: write a temp file and return its path
static fs::path writeTempFile(const std::string& content, const std::string& suffix = ".f") {
    static int counter = 0;
    auto path = fs::temp_directory_path() /
                ("test_filelist_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + suffix);
    std::ofstream(path) << content;
    return path;
}

TEST_CASE("Filelist parser: basic source files", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "rtl/top.sv\n"
        "rtl/core.sv\n",
        base);

    REQUIRE(result.source_files.size() == 2);
    CHECK(result.source_files[0] == (base / "rtl/top.sv").lexically_normal().string());
    CHECK(result.source_files[1] == (base / "rtl/core.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: +incdir+ single path", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "+incdir+rtl/include\n",
        base);

    REQUIRE(result.include_dirs.size() == 1);
    CHECK(result.include_dirs[0] == (base / "rtl/include").lexically_normal().string());
}

TEST_CASE("Filelist parser: +incdir+ multiple paths", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "+incdir+rtl/include+rtl/common\n",
        base);

    REQUIRE(result.include_dirs.size() == 2);
    CHECK(result.include_dirs[0] == (base / "rtl/include").lexically_normal().string());
    CHECK(result.include_dirs[1] == (base / "rtl/common").lexically_normal().string());
}

TEST_CASE("Filelist parser: +define+ without value", "[filelist]") {
    auto result = FilelistParser::parseString(
        "+define+SYNTHESIS\n");

    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "SYNTHESIS");
}

TEST_CASE("Filelist parser: +define+ with value", "[filelist]") {
    auto result = FilelistParser::parseString(
        "+define+DATA_WIDTH=32\n");

    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "DATA_WIDTH=32");
}

TEST_CASE("Filelist parser: comments and blank lines ignored", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "// This is a comment\n"
        "# This is also a comment\n"
        "\n"
        "   \n"
        "rtl/top.sv\n"
        "// Another comment\n",
        base);

    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == (base / "rtl/top.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: inline comments stripped", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "rtl/top.sv // main top module\n",
        base);

    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == (base / "rtl/top.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: -y library directory", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "-y lib/\n",
        base);

    REQUIRE(result.library_dirs.size() == 1);
    CHECK(result.library_dirs[0] == (base / "lib/").lexically_normal().string());
}

TEST_CASE("Filelist parser: -v library file", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "-v lib/cells.v\n",
        base);

    REQUIRE(result.library_files.size() == 1);
    CHECK(result.library_files[0] == (base / "lib/cells.v").lexically_normal().string());
}

TEST_CASE("Filelist parser: +libext+ parsing", "[filelist]") {
    auto result = FilelistParser::parseString(
        "+libext+.v+.sv\n");

    REQUIRE(result.lib_extensions.size() == 2);
    CHECK(result.lib_extensions[0] == ".v");
    CHECK(result.lib_extensions[1] == ".sv");
}

TEST_CASE("Filelist parser: nested -f resolves relative to the containing filelist", "[filelist]") {
    // Regression: nested -f used to resolve its target and entries from the
    // current directory, unlike top-level -f and nested -F.
    auto root = fs::temp_directory_path() / ("filelist_nested_f_" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root / "rtl" / "sub");
    std::ofstream(root / "rtl" / "sub" / "sub.f") << "cpu.sv\n";
    std::ofstream(root / "rtl" / "outer.f") << "-f sub/sub.f\nouter_file.sv\n";

    auto result = FilelistParser::parse(root / "rtl" / "outer.f");
    fs::remove_all(root);

    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 2);
    CHECK(result.source_files[0] == (root / "rtl" / "sub" / "cpu.sv").lexically_normal().string());
    CHECK(result.source_files[1] == (root / "rtl" / "outer_file.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: -F relative to filelist location", "[filelist]") {
    // Create a subdirectory for inner filelist
    auto sub_dir = fs::temp_directory_path() / "filelist_test_sub";
    fs::create_directories(sub_dir);

    auto inner = sub_dir / "inner.f";
    std::ofstream(inner) << "sub_module.sv\n";

    // Outer filelist uses -F with path relative to outer's location
    auto outer = fs::temp_directory_path() / "filelist_test_outer.f";
    std::ofstream(outer) << "-F filelist_test_sub/inner.f\n";

    auto result = FilelistParser::parse(outer);
    fs::remove(inner);
    fs::remove(outer);
    fs::remove(sub_dir);

    // sub_module.sv should be resolved relative to inner.f's directory
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == (sub_dir / "sub_module.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: non-existent filelist is an error naming it", "[filelist]") {
    auto result = FilelistParser::parse("/nonexistent/path/to/file.f");

    CHECK_FALSE(result.ok());
    // Worded as for any input file, naming the option that named the filelist.
    CHECK(result.error == "-f '/nonexistent/path/to/file.f': cannot open file");
    CHECK(FilelistParser::parse("/nonexistent/path/to/file.f", "-F").error ==
          "-F '/nonexistent/path/to/file.f': cannot open file");
    CHECK(result.source_files.empty());
    CHECK(result.include_dirs.empty());
    CHECK(result.defines.empty());
}

TEST_CASE("Filelist parser: circular nesting is an error", "[filelist]") {
    // A filelist that references itself must stop with an error instead of
    // silently truncating at the nesting limit.
    auto path = fs::temp_directory_path() / ("filelist_circular_" + std::to_string(::getpid()) + ".f");
    std::ofstream(path) << "-f " + path.filename().string() + "\nsome_file.sv\n";

    auto result = FilelistParser::parse(path);
    fs::remove(path);

    CHECK_FALSE(result.ok());
    CHECK(result.error.find("circular") != std::string::npos);
    CHECK(result.error.find(":1") != std::string::npos);
}

TEST_CASE("Filelist parser: mixed content", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "// Project filelist\n"
        "rtl/top.sv\n"
        "rtl/core.sv\n"
        "\n"
        "+incdir+rtl/include\n"
        "+define+SYNTHESIS\n"
        "+define+DATA_WIDTH=32\n"
        "-y lib/\n"
        "-v lib/cells.v\n"
        "+libext+.v+.sv\n",
        base);

    CHECK(result.source_files.size() == 2);
    CHECK(result.include_dirs.size() == 1);
    CHECK(result.defines.size() == 2);
    CHECK(result.library_dirs.size() == 1);
    CHECK(result.library_files.size() == 1);
    CHECK(result.lib_extensions.size() == 2);
}

TEST_CASE("Filelist parser: parse from file", "[filelist]") {
    auto path = writeTempFile(
        "rtl/top.sv\n"
        "+incdir+rtl/include\n"
        "+define+SYNTHESIS\n");

    auto result = FilelistParser::parse(path);
    auto base = fs::absolute(path).parent_path();
    fs::remove(path);

    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == (base / "rtl/top.sv").lexically_normal().string());
    REQUIRE(result.include_dirs.size() == 1);
    CHECK(result.include_dirs[0] == (base / "rtl/include").lexically_normal().string());
    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "SYNTHESIS");
}

// ---------------------------------------------------------------------------
// Directive grammar (usage review: root-01, inp-01, inp-08, inp-07, gap-07)
// ---------------------------------------------------------------------------

namespace {

std::string under(const fs::path& base, const std::string& rel) {
    return (base / rel).lexically_normal().string();
}

/// Creates a fresh scratch directory and removes it at scope exit.
struct ScratchDir {
    fs::path path;
    explicit ScratchDir(const std::string& name)
        : path(fs::temp_directory_path() / (name + "_" + std::to_string(::getpid()))) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~ScratchDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

/// Switches the current directory, restoring it at scope exit.
struct CwdGuard {
    fs::path saved = fs::current_path();
    explicit CwdGuard(const fs::path& dir) { fs::current_path(dir); }
    ~CwdGuard() { fs::current_path(saved); }
};

} // namespace

TEST_CASE("Filelist parser: a filelist that cannot be read gives the OS reason", "[filelist]") {
    ScratchDir dir("filelist_unreadable");
    fs::create_directories(dir.path / "adir");
    fs::create_symlink("loop_b", dir.path / "loop_a");
    fs::create_symlink("loop_a", dir.path / "loop_b");

    CHECK(FilelistParser::parse(dir.path / "adir").error ==
          "-f '" + (dir.path / "adir").string() + "': cannot open file: Is a directory");
    CHECK(FilelistParser::parse(dir.path / "loop_a", "-F").error ==
          "-F '" + (dir.path / "loop_a").string() + "': cannot open file: Too many levels of symbolic links");
    if (::geteuid() != 0) { // root reads a mode-000 file
        const auto locked = dir.path / "locked.f";
        std::ofstream(locked) << "a.sv\n";
        fs::permissions(locked, fs::perms::none);
        CHECK(FilelistParser::parse(locked).error ==
              "-f '" + locked.string() + "': cannot open file: Permission denied");
        fs::permissions(locked, fs::perms::owner_all);
    }
}

TEST_CASE("Filelist parser: -I and -D lines, spaced and joined", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString("-I rtl/include\n"
                                              "-Iinc2\n"
                                              "--include-directory=inc3\n"
                                              "-D SYNTHESIS\n"
                                              "-DWIDTH=8\n",
                                              base);

    REQUIRE(result.ok());
    CHECK(result.source_files.empty());
    REQUIRE(result.include_dirs.size() == 3);
    CHECK(result.include_dirs[0] == under(base, "rtl/include"));
    CHECK(result.include_dirs[1] == under(base, "inc2"));
    CHECK(result.include_dirs[2] == under(base, "inc3"));
    REQUIRE(result.defines.size() == 2);
    CHECK(result.defines[0] == "SYNTHESIS");
    CHECK(result.defines[1] == "WIDTH=8");
}

TEST_CASE("Filelist parser: --std with a space or =", "[filelist]") {
    auto spaced = FilelistParser::parseString("--std 1800-2017\n");
    REQUIRE(spaced.ok());
    CHECK(spaced.language_version == "1800-2017");
    CHECK(spaced.source_files.empty());

    auto joined = FilelistParser::parseString("--std=1800-2023\n");
    REQUIRE(joined.ok());
    CHECK(joined.language_version == "1800-2023");
}

TEST_CASE("Filelist parser: +define+ splits every + separated macro", "[filelist]") {
    auto result = FilelistParser::parseString("+define+FOO+BAR=2\n");
    REQUIRE(result.defines.size() == 2);
    CHECK(result.defines[0] == "FOO");
    CHECK(result.defines[1] == "BAR=2");
}

TEST_CASE("Filelist parser: several tokens per line and inline comments", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString("+incdir+include +define+SYNTHESIS\n"
                                              "pkg/soc_pkg.sv top/soc_top.sv\n"
                                              "sub/cpu.sv   # trailing hash comment\n"
                                              "sub/bus.sv // trailing slash comment\n"
                                              "/* block\n comment */ sub/uart.sv\n"
                                              "+define+TAG=a#b\n",
                                              base);

    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 5);
    CHECK(result.source_files[0] == under(base, "pkg/soc_pkg.sv"));
    CHECK(result.source_files[1] == under(base, "top/soc_top.sv"));
    CHECK(result.source_files[2] == under(base, "sub/cpu.sv"));
    CHECK(result.source_files[3] == under(base, "sub/bus.sv"));
    CHECK(result.source_files[4] == under(base, "sub/uart.sv"));
    REQUIRE(result.include_dirs.size() == 1);
    REQUIRE(result.defines.size() == 2);
    CHECK(result.defines[0] == "SYNTHESIS");
    CHECK(result.defines[1] == "TAG=a#b");
}

TEST_CASE("Filelist parser: double quotes keep spaces in one token", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString("\"dir with space/top.sv\" +define+MSG=\\\"hi\\\"\n", base);

    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == under(base, "dir with space/top.sv"));
    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "MSG=\"hi\"");

    auto open = FilelistParser::parseString("\"unterminated.sv\n");
    CHECK_FALSE(open.ok());
    CHECK(open.error == "-f '<filelist>': line 1: unterminated double quote");
    CHECK(FilelistParser::parseString("a.sv\n/* open\ncomment\n").error ==
          "-f '<filelist>': line 2: unterminated /* comment");
}

TEST_CASE("Filelist parser: other options pass through instead of becoming sources", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString("-sverilog +lint=all\n"
                                              "--timescale 1ns/1ps\n"
                                              "--isystem sys/inc\n"
                                              "--libmap=maps/lib.map\n"
                                              "-Wno-unused\n"
                                              "top.sv\n",
                                              base);

    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == under(base, "top.sv"));
    const std::vector<std::string> expected = {"-sverilog",
                                               "+lint=all",
                                               "--timescale",
                                               "1ns/1ps",
                                               "--isystem",
                                               under(base, "sys/inc"),
                                               "--libmap=" + under(base, "maps/lib.map"),
                                               "-Wno-unused"};
    CHECK(result.extra_args == expected);
}

TEST_CASE("Filelist parser: option without a value is an error", "[filelist]") {
    // "<option> '<filelist>': line <n>: " and then the command-line wording.
    auto result = FilelistParser::parseString("top.sv\n-I\n");
    CHECK_FALSE(result.ok());
    CHECK(result.error == "-f '<filelist>': line 2: -I requires a value");
    CHECK(FilelistParser::parseString("top.sv\n\n-f\n").error == "-f '<filelist>': line 3: -f requires a value");
}

TEST_CASE("Filelist parser: environment variables expand in every form", "[filelist]") {
    ::setenv("SVLENS_FL_ROOT", "/proj/rtl", 1);
    auto result = FilelistParser::parseString("+incdir+$SVLENS_FL_ROOT/include\n"
                                              "$SVLENS_FL_ROOT/pkg.sv\n"
                                              "${SVLENS_FL_ROOT}/top.sv\n"
                                              "$(SVLENS_FL_ROOT)/cpu.sv\n"
                                              "-D PRICE=\\$5\n",
                                              fs::temp_directory_path());
    ::unsetenv("SVLENS_FL_ROOT");

    REQUIRE(result.ok());
    REQUIRE(result.include_dirs.size() == 1);
    CHECK(result.include_dirs[0] == "/proj/rtl/include");
    REQUIRE(result.source_files.size() == 3);
    CHECK(result.source_files[0] == "/proj/rtl/pkg.sv");
    CHECK(result.source_files[1] == "/proj/rtl/top.sv");
    CHECK(result.source_files[2] == "/proj/rtl/cpu.sv");
    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "PRICE=$5");
}

TEST_CASE("Filelist parser: undefined environment variable names variable and line", "[filelist]") {
    ::unsetenv("SVLENS_FL_UNDEFINED");
    auto result = FilelistParser::parseString("top.sv\n"
                                              "// $SVLENS_FL_UNDEFINED in a comment is ignored\n"
                                              "${SVLENS_FL_UNDEFINED}/cpu.sv\n");

    CHECK_FALSE(result.ok());
    CHECK(result.error == "-f '<filelist>': line 3: undefined environment variable 'SVLENS_FL_UNDEFINED'");
}

TEST_CASE("Filelist parser: UTF-8 BOM and CRLF line endings", "[filelist]") {
    ScratchDir dir("filelist_bom");
    auto path = dir.path / "bom.f";
    std::ofstream(path, std::ios::binary) << "\xEF\xBB\xBF+incdir+.\r\nintegration.sv\r\n+define+A\r\n";

    auto result = FilelistParser::parse(path);
    REQUIRE(result.ok());
    REQUIRE(result.include_dirs.size() == 1);
    CHECK(result.include_dirs[0] == under(dir.path, "."));
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == under(dir.path, "integration.sv"));
    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "A");
}

// ---------------------------------------------------------------------------
// Path rule and errors (usage review: inp-04, inp-05, root-14)
// ---------------------------------------------------------------------------

TEST_CASE("Filelist parser: nested -f and -F resolve the same way from any directory", "[filelist]") {
    ScratchDir dir("filelist_nested_cwd");
    fs::create_directories(dir.path / "rtl" / "sub" / "deeper");
    std::ofstream(dir.path / "rtl" / "sub" / "deeper" / "leaf.f") << "leaf.sv\n-I inc\n";
    std::ofstream(dir.path / "rtl" / "sub" / "sub.f") << "cpu.sv\n-F deeper/leaf.f\n";
    std::ofstream(dir.path / "rtl" / "top_f.f") << "-f sub/sub.f\ntop.sv\n";
    std::ofstream(dir.path / "rtl" / "top_F.f") << "-F sub/sub.f\ntop.sv\n";

    const std::vector<std::string> expectedSources = {
        under(dir.path, "rtl/sub/cpu.sv"), under(dir.path, "rtl/sub/deeper/leaf.sv"), under(dir.path, "rtl/top.sv")};
    const std::vector<std::string> expectedIncludes = {under(dir.path, "rtl/sub/deeper/inc")};

    for (const auto& cwd : {dir.path, dir.path / "rtl", fs::path("/")}) {
        CwdGuard guard(cwd);
        for (const char* name : {"top_f.f", "top_F.f"}) {
            auto result = FilelistParser::parse(dir.path / "rtl" / name);
            INFO("cwd=" << cwd << " filelist=" << name);
            REQUIRE(result.ok());
            CHECK(result.source_files == expectedSources);
            CHECK(result.include_dirs == expectedIncludes);
        }
    }
}

TEST_CASE("Filelist parser: missing nested filelist names it and its parent line", "[filelist]") {
    ScratchDir dir("filelist_missing_nested");
    std::ofstream(dir.path / "top.f") << "top.sv\n\n-F does_not_exist.f\n";

    CwdGuard guard(dir.path);
    auto result = FilelistParser::parse(dir.path / "top.f");
    CHECK_FALSE(result.ok());
    // Named by the option written in the parent filelist.
    CHECK(result.error == "-F 'does_not_exist.f': cannot open file (referenced from " + (dir.path / "top.f").string() +
                              ":3, resolved to '" + (dir.path / "does_not_exist.f").string() + "')");
}

TEST_CASE("Filelist parser: nesting deeper than the limit is an error", "[filelist]") {
    ScratchDir dir("filelist_deep");
    const int levels = FilelistParser::MAX_RECURSION + 2;
    for (int i = 0; i < levels; ++i)
        std::ofstream(dir.path / ("l" + std::to_string(i) + ".f")) << "-f l" << (i + 1) << ".f\n";
    std::ofstream(dir.path / ("l" + std::to_string(levels) + ".f")) << "leaf.sv\n";

    CwdGuard guard(dir.path);
    auto result = FilelistParser::parse("l0.f");
    CHECK_FALSE(result.ok());
    const std::string deepest = "l" + std::to_string(FilelistParser::MAX_RECURSION) + ".f";
    CHECK(result.error == "-f '" + deepest + "': line 1: filelist nesting is deeper than " +
                              std::to_string(FilelistParser::MAX_RECURSION) + " levels");
}

TEST_CASE("Filelist parser: hint when a path only exists relative to the current directory", "[filelist]") {
    // README-style layout: rtl/filelist.f lists rtl/... paths, which svlens
    // resolves to rtl/rtl/...; the hint explains the rule.
    ScratchDir dir("filelist_cwd_hint");
    fs::create_directories(dir.path / "rtl" / "top");
    std::ofstream(dir.path / "rtl" / "top" / "soc_top.sv") << "module soc_top; endmodule\n";
    std::ofstream(dir.path / "rtl" / "filelist.f") << "rtl/top/soc_top.sv\n";

    CwdGuard guard(dir.path);
    auto result = FilelistParser::parse("rtl/filelist.f");
    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == under(dir.path, "rtl/rtl/top/soc_top.sv"));
    REQUIRE(result.hints.size() == 1);
    CHECK(result.hints[0].find("'rtl/top/soc_top.sv' (rtl/filelist.f:1)") != std::string::npos);
    CHECK(result.hints[0].find("relative to the current directory") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Review follow-ups for the frontend lane: unquoted spaces, a deleted current
// directory, hints for nested filelists and option paths, empty option values
// ---------------------------------------------------------------------------

TEST_CASE("Filelist parser: an unquoted line with spaces is one path when that file exists", "[filelist]") {
    // v0.3.7 read one path per line, so filelists with unquoted spaces exist.
    const std::string koreanDir = "\xEC\x84\xA4\xEA\xB3\x84 dir"; // "설계 dir"
    const std::string koreanFile = "\xEB\x8F\x99\xEA\xB8\xB0.sv"; // "동기.sv"
    ScratchDir dir("filelist_space_paths");
    fs::create_directories(dir.path / "sp ace");
    fs::create_directories(dir.path / koreanDir);
    std::ofstream(dir.path / "sp ace" / "uart.sv") << "module uart; endmodule\n";
    std::ofstream(dir.path / koreanDir / koreanFile) << "module sync; endmodule\n";
    std::ofstream(dir.path / "a.sv") << "module a; endmodule\n";
    std::ofstream(dir.path / "b.sv") << "module b; endmodule\n";
    std::ofstream(dir.path / "list.f") << "sp ace/uart.sv\n"
                                       << koreanDir << "/" << koreanFile << "\n"
                                       << "  sp ace/uart.sv   # indented, with a comment\n"
                                          "a.sv b.sv\n";

    auto result = FilelistParser::parse(dir.path / "list.f");
    REQUIRE(result.ok());
    const std::vector<std::string> expected = {
        under(dir.path, "sp ace/uart.sv"), under(dir.path, koreanDir + "/" + koreanFile),
        under(dir.path, "sp ace/uart.sv"), under(dir.path, "a.sv"), under(dir.path, "b.sv")};
    CHECK(result.source_files == expected);
    CHECK(result.hints.empty());
}

TEST_CASE("Filelist parser: a missing line with spaces stays split and hints at quoting", "[filelist]") {
    ScratchDir dir("filelist_space_missing");
    // "no such" exists, so the line names a path with spaces whose file is
    // missing; the hint explains why it was read as two paths.
    fs::create_directories(dir.path / "no such");
    std::ofstream(dir.path / "list.f") << "no such/uart.sv\nother dir/x.sv\n";

    auto result = FilelistParser::parse(dir.path / "list.f");
    REQUIRE(result.ok());
    const std::vector<std::string> expected = {under(dir.path, "no"), under(dir.path, "such/uart.sv"),
                                               under(dir.path, "other"), under(dir.path, "dir/x.sv")};
    CHECK(result.source_files == expected);
    REQUIRE(result.hints.size() == 1); // once per filelist
    CHECK(result.hints[0].find("'no such/uart.sv' (" + (dir.path / "list.f").string() + ":1) was read as 2 paths") !=
          std::string::npos);
    CHECK(result.hints[0].find("quote it (\"no such/uart.sv\")") != std::string::npos);

    // A line that also holds an option is never joined.
    fs::create_directories(dir.path / "lib.sv sp");
    std::ofstream(dir.path / "lib.sv sp" / "ace.sv") << "module x; endmodule\n";
    auto mixed = FilelistParser::parseString("-v lib.sv sp/ace.sv\n", dir.path);
    REQUIRE(mixed.ok());
    CHECK(mixed.library_files.size() == 1);
    CHECK(mixed.source_files.size() == 1);
}

TEST_CASE("Filelist parser: two ordinary paths with one missing get no quoting hint", "[filelist]") {
    // The hint used to fire for any split line with a missing piece, so a
    // plain typo ("a.sv missing.sv") came with "quote it" advice as noise.
    ScratchDir dir("filelist_space_nohint");
    fs::create_directories(dir.path / "rtl");
    std::ofstream(dir.path / "a.sv") << "module a; endmodule\n";
    std::ofstream(dir.path / "rtl" / "b.sv") << "module b; endmodule\n";
    std::ofstream(dir.path / "list.f") << "a.sv missing.sv\nrtl/b.sv rtl/gone.sv\nno such/uart.sv\n";

    auto result = FilelistParser::parse(dir.path / "list.f");
    REQUIRE(result.ok());
    const std::vector<std::string> expected = {under(dir.path, "a.sv"),     under(dir.path, "missing.sv"),
                                               under(dir.path, "rtl/b.sv"), under(dir.path, "rtl/gone.sv"),
                                               under(dir.path, "no"),       under(dir.path, "such/uart.sv")};
    CHECK(result.source_files == expected);
    CHECK(result.hints.empty());

    // A joined line that names a directory is still worth the hint.
    fs::create_directories(dir.path / "a.sv missing.sv");
    result = FilelistParser::parse(dir.path / "list.f");
    REQUIRE(result.hints.size() == 1);
    CHECK(result.hints[0].find("quote it (\"a.sv missing.sv\")") != std::string::npos);
}

TEST_CASE("Filelist parser: the quoting hint names only the path that holds the blank", "[filelist][NEW-4]") {
    // The hint used to quote the whole line ("my dir/spc.sv ytop.sv"), which
    // fails too, and was missing on a line that also holds an option.
    ScratchDir dir("filelist_space_hint_span");
    fs::create_directories(dir.path / "my dir");
    fs::create_directories(dir.path / "lib");
    std::ofstream(dir.path / "my dir" / "spc.sv") << "module spc; endmodule\n";
    std::ofstream(dir.path / "ytop.sv") << "module ytop; endmodule\n";
    for (const std::string line : {"my dir/spc.sv ytop.sv", "ytop.sv my dir/spc.sv", "+incdir+lib my dir/spc.sv"}) {
        CAPTURE(line);
        auto result = FilelistParser::parseString(line + "\n", dir.path);
        REQUIRE(result.ok());
        REQUIRE(result.hints.size() == 1);
        CHECK(result.hints[0].find("'my dir/spc.sv' (<filelist>:1) was read as 2 paths") != std::string::npos);
        CHECK(result.hints[0].find("quote it (\"my dir/spc.sv\")") != std::string::npos);

        // Quoting just that path, as the hint says, reads the line right.
        std::string quoted = line;
        quoted.replace(quoted.find("my dir/spc.sv"), 13, "\"my dir/spc.sv\"");
        auto fixed = FilelistParser::parseString(quoted + "\n", dir.path);
        REQUIRE(fixed.ok());
        CHECK(fixed.hints.empty());
        CHECK(std::count(fixed.source_files.begin(), fixed.source_files.end(), under(dir.path, "my dir/spc.sv")) == 1);
    }

    // L1: a path with two blanks is hinted whole, not up to its first
    // existing directory ("my dir/sub").
    fs::create_directories(dir.path / "my dir" / "sub dir");
    std::ofstream(dir.path / "my dir" / "sub dir" / "deep.sv") << "module deep; endmodule\n";
    auto deep = FilelistParser::parseString("+incdir+lib my dir/sub dir/deep.sv\n", dir.path);
    REQUIRE(deep.ok());
    REQUIRE(deep.hints.size() == 1);
    CHECK(deep.hints[0].find("'my dir/sub dir/deep.sv' (<filelist>:1) was read as 3 paths") != std::string::npos);
    // A directory name with two blanks ("a b c") is still found.
    fs::create_directories(dir.path / "a b c");
    auto wide = FilelistParser::parseString("a b c/x.sv\n", dir.path);
    REQUIRE(wide.hints.size() == 1);
    CHECK(wide.hints[0].find("quote it (\"a b c/x.sv\")") != std::string::npos);
}

TEST_CASE("Filelist parser: a space path that only exists from the current directory is kept whole", "[filelist]") {
    ScratchDir dir("filelist_space_cwd");
    fs::create_directories(dir.path / "rtl" / "sp ace");
    std::ofstream(dir.path / "rtl" / "sp ace" / "uart.sv") << "module uart; endmodule\n";
    std::ofstream(dir.path / "rtl" / "filelist.f") << "rtl/sp ace/uart.sv\n";

    CwdGuard guard(dir.path);
    auto result = FilelistParser::parse("rtl/filelist.f");
    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == under(dir.path, "rtl/rtl/sp ace/uart.sv"));
    REQUIRE(result.hints.size() == 1);
    CHECK(result.hints[0].find("'rtl/sp ace/uart.sv' (rtl/filelist.f:1)") != std::string::npos);
}

TEST_CASE("Filelist parser: a deleted current directory does not throw", "[filelist]") {
    ScratchDir dir("filelist_deleted_cwd");
    std::ofstream(dir.path / "w.sv") << "module w; endmodule\n";
    std::ofstream(dir.path / "list.f") << "w.sv\nmissing.sv\n-I missing_inc\n";
    std::ofstream(dir.path / "nested.f") << "w.sv\n-f missing_nested.f\n";
    const auto doomed = dir.path / "doomed";
    fs::create_directories(doomed);

    CwdGuard guard(doomed);
    fs::remove(doomed);

    FilelistResult result;
    REQUIRE_NOTHROW(result = FilelistParser::parse(dir.path / "list.f"));
    REQUIRE(result.ok());
    const std::vector<std::string> expected = {under(dir.path, "w.sv"), under(dir.path, "missing.sv")};
    CHECK(result.source_files == expected);
    CHECK(result.hints.empty());

    REQUIRE_NOTHROW(result = FilelistParser::parse(dir.path / "nested.f"));
    const std::string missing = (dir.path / "missing_nested.f").string();
    CHECK(result.error == "-f '" + missing + "': cannot open file (referenced from " +
                              (dir.path / "nested.f").string() + ":2, resolved to '" + missing + "')");

    REQUIRE_NOTHROW(result = FilelistParser::parse("relative.f"));
    CHECK(result.error == "-f 'relative.f': cannot open file: the current directory is not accessible "
                          "(No such file or directory)");
}

TEST_CASE("Filelist parser: an empty filelist path is an error, not a crash", "[filelist]") {
    FilelistResult result;
    REQUIRE_NOTHROW(result = FilelistParser::parse(""));
    CHECK(result.error == "-f requires a non-empty value");
    CHECK(FilelistParser::parse("", "-F").error == "-F requires a non-empty value");
}

TEST_CASE("Filelist parser: nested filelist hint names the containing filelist's directory", "[filelist]") {
    ScratchDir dir("filelist_nested_hint");
    fs::create_directories(dir.path / "rtl" / "sub");
    fs::create_directories(dir.path / "other");
    std::ofstream(dir.path / "rtl" / "sub" / "sub_cwd.f") << "x.sv\n";
    std::ofstream(dir.path / "rtl" / "nested_cwd.f") << "-f rtl/sub/sub_cwd.f\n";
    std::ofstream(dir.path / "rtl" / "dot.f") << "-f .\n";
    std::ofstream(dir.path / "rtl" / "other.f") << "-f other\n";
    std::ofstream(dir.path / "rtl" / "empty.f") << "-f \"\"\n";

    CwdGuard guard(dir.path);
    auto nested = FilelistParser::parse("rtl/nested_cwd.f");
    CHECK_FALSE(nested.ok());
    REQUIRE(nested.hints.size() == 1);
    CHECK(nested.hints[0].find("'rtl/sub/sub_cwd.f' exists relative to the current directory") != std::string::npos);
    CHECK(nested.hints[0].find("contains them (rtl)") != std::string::npos);

    // "-f ." names a directory; the path rule is not the problem.
    auto dot = FilelistParser::parse("rtl/dot.f");
    CHECK(dot.error.find("-f 'rtl/': cannot open file: Is a directory (referenced from rtl/dot.f:1") == 0);
    CHECK(dot.hints.empty());

    // "other" exists from the current directory, but only as a directory.
    auto other = FilelistParser::parse("rtl/other.f");
    CHECK(other.error.find("-f 'rtl/other': cannot open file (referenced from rtl/other.f:1") == 0);
    CHECK(other.hints.empty());

    auto empty = FilelistParser::parse("rtl/empty.f");
    CHECK(empty.error == "-f 'rtl/empty.f': line 1: -f requires a non-empty value");
    CHECK(empty.hints.empty());
}

TEST_CASE("Filelist parser: hint for include and library paths that only exist from the current "
          "directory",
          "[filelist]") {
    ScratchDir dir("filelist_cwd_hint_options");
    fs::create_directories(dir.path / "rtl" / "include");
    fs::create_directories(dir.path / "rtl" / "libdir");
    fs::create_directories(dir.path / "rtl" / "lib");
    std::ofstream(dir.path / "rtl" / "lib" / "cells.v") << "module cell; endmodule\n";
    std::ofstream(dir.path / "rtl" / "filelist.f") << "-I rtl/include\n"
                                                      "+incdir+rtl/include\n"
                                                      "-v rtl/lib/cells.v\n"
                                                      "-y rtl/libdir\n";

    CwdGuard guard(dir.path);
    auto result = FilelistParser::parse("rtl/filelist.f");
    REQUIRE(result.ok());
    CHECK(result.include_dirs.front() == under(dir.path, "rtl/rtl/include"));
    REQUIRE(result.hints.size() == 2);
    CHECK(result.hints[0].find("'rtl/include' (rtl/filelist.f:1) was resolved to '" +
                               under(dir.path, "rtl/rtl/include") + "'") != std::string::npos);
    CHECK(result.hints[0].find("directory of that filelist (rtl)") != std::string::npos);
    CHECK(result.hints[1] == "3 more path(s) in rtl/filelist.f exist only relative to the current directory");
}

TEST_CASE("Filelist parser: an empty option value is reported as missing", "[filelist]") {
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"--std= w.sv\n", "--std"},
        {"--define-macro= w.sv\n", "--define-macro"},
        {"--include-directory=\n", "--include-directory"},
        {"--libdir=\n", "--libdir"},
        {"-D \"\"\n", "-D"},
        {"--timescale \"\"\n", "--timescale"},
    };
    for (const auto& [content, option] : cases) {
        INFO(content);
        auto result = FilelistParser::parseString(content);
        CHECK(result.error == "-f '<filelist>': line 1: " + option + " requires a non-empty value");
    }
}

TEST_CASE("Filelist parser: '<option>=' with nothing after '=' is a missing value, not the next token",
          "[filelist][fe-6]") {
    // slang reads "-U=" as "the value is the next argument": "-U= bad.sv w.sv"
    // used to undefine a macro named bad.sv and drop that source silently.
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"-U= bad.sv w.sv\n", "-U"},
        {"--suppress-warnings= bad.sv w.sv\n", "--suppress-warnings"},
        {"--timescale= w.sv\n", "--timescale"},
        {"--top= w.sv\n", "--top"},
        {"-y= w.sv\n", "-y"},
        {"-v= w.sv\n", "-v"},
        {"-I= w.sv\n", "-I"},
        {"-D= w.sv\n", "-D"},
        {"-Y= w.sv\n", "-Y"},
    };
    for (const auto& [content, option] : cases) {
        INFO(content);
        auto result = FilelistParser::parseString(content);
        CHECK(result.error == "-f '<filelist>': line 1: " + option + " requires a non-empty value");
        CHECK(result.source_files.empty());
    }

    // A value that ends in '=' is still a value.
    auto define = FilelistParser::parseString("-DFOO= --timescale=1ns/1ps w.sv\n");
    CHECK(define.ok());
    CHECK(define.defines == std::vector<std::string>{"FOO="});
    CHECK(define.extra_args == std::vector<std::string>{"--timescale=1ns/1ps"});
    CHECK(define.source_files.size() == 1);

    CHECK(FilelistParser::takesValue("--timescale"));
    CHECK(FilelistParser::takesValue("-f"));
    CHECK_FALSE(FilelistParser::takesValue("--ignore-unknown-modules"));
    CHECK_FALSE(FilelistParser::takesValue("-DFOO"));
}
