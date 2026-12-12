#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace commoncli {

// Exit-code contract shared by every mode (see `svlens help <mode>`).
// Finding counts (conn active issues, cdc violations) saturate below the
// error code so CI can always tell "N findings" from "svlens failed".
inline constexpr int kToolErrorExit = 255;   // usage, input, compile, or I/O error
inline constexpr int kMaxFindingsExit = 254; // cap for count-based exit codes

inline int findingsExit(size_t count) {
    return count > static_cast<size_t>(kMaxFindingsExit) ? kMaxFindingsExit : static_cast<int>(count);
}

// -h/--help and --version. Each parser reads -o/--output itself, so that a
// missing value is reported instead of reaching slang.
struct BasicCliState {
    bool showHelp = false;
    bool showVersion = false;
};

bool consumeBasicCliArg(std::string_view arg, BasicCliState& state);

// "-x" and "--x" are options; "-" (stdin) and "-1" (a negative number) are
// values. A value option followed by an option is missing its value; a
// value given as "--name=value" is a value whatever it starts with.
bool looksLikeOption(std::string_view arg);

// One wording per kind of error, shared by every mode (after "svlens <mode>:
// error: "). `option` is spelled as the user typed it. Every parser checks a
// value option in this order: missing value, empty value, given more than
// once, then the value itself; the first error found is the one reported.
std::string duplicateOptionError(std::string_view option); // "<option> given more than once"
std::string missingValueError(std::string_view option);    // "<option> requires a value"
std::string emptyValueError(std::string_view option);      // "<option> requires a non-empty value"
std::string flagValueError(std::string_view option);       // "<option> does not take a value"
// A value outside the option's fixed set: "invalid <option> '<value>'
// (expected <a>, <b>, or <c>)".
std::string invalidChoiceError(std::string_view option, std::string_view value,
                               const std::vector<std::string>& choices);
// Reads `text` as a decimal integer >= `minValue` into `value`. Returns ""
// or, leaving `value` alone, "<option> requires an integer >= <min>, got
// '<text>'", or "<option> '<text>' is out of range (maximum <INT_MAX>)" for
// a whole number above INT_MAX.
std::string parseIntValue(std::string_view option, std::string_view text, int minValue, int& value);
// "unknown option '<option>' (see 'svlens help <mode>')"; `mode` is conn,
// cdc, metrics or all, or empty for the root command ('svlens --help').
std::string unknownOptionError(std::string_view option, std::string_view mode);
// An input file named by `option`: "<option> '<path>': cannot open file" when
// it does not exist, with ": <reason>" when it exists but cannot be read (a
// directory, no permission, a symlink loop); "" when it can be opened for
// reading. Nothing is opened, so a pipe (--baseline <(...)) stays unread.
std::string inputFileError(std::string_view option, const std::string& path);
// The parts of inputFileError: why `path` cannot be opened for reading
// (std::nullopt: it can; "": it does not exist; else the OS reason), and the
// message for it.
std::optional<std::string> cannotOpenReason(const std::string& path);
std::string cannotOpenError(std::string_view option, std::string_view path, std::string_view reason);
// "cannot create output directory (-o) '<dir>': <reason>"
std::string outputDirectoryError(std::string_view dir, std::string_view reason);
// outputDirectoryError when `dir` cannot be a directory (it is a file, a
// parent is a file, or the path cannot be looked up) or, when it does not
// exist yet, cannot be created (its nearest existing parent does not let us
// add entries: /proc, a read-only directory; a dangling symlink is in the
// way), else "". Checked with the options, so the run stops before it
// reads, compiles or writes.
std::string outputDirectoryConflict(const std::string& dir);
// Creates `dir` and its parents: "" on success, else outputDirectoryError.
std::string createOutputDirectory(const std::string& dir);

// A source path as the reports write it: relative to the current directory
// when the file is below it ("rtl/a.sv"), else absolute and normalized
// ("/ip/b.sv"), never with "../". `path` itself when the current directory
// cannot be read.
std::string reportPath(const std::string& path);

// A filelist option ("-f" or "-F") at argv[i], kept for the compile with its
// value. The value is the next argument as typed, checked like any value
// option's: "-f -o out a.sv" is missing it, though the mode takes -o and a.sv
// would follow -f in the compile. Returns the error ("" if none); `i` moves
// past the value it takes.
std::string passThroughFilelist(int argc, const char* const* argv, int& i, std::vector<std::string>& compilationArgs);

// One usage synopsis per mode ("conn", "cdc", "metrics", "all"), shared by
// the root help, each mode's help and the "no input given" error.
std::string usageLine(std::string_view mode);
std::string docsHint();
std::string productBoundaryNote();
std::string passThroughNote();

// ---------------------------------------------------------------------------
// Option introspection. Each mode's own parser is the only list of the
// options it accepts (and reads "--name=value" itself); 'svlens all' asks
// the parser instead of keeping a copy that drifts.

// What a parser did with an argument list (without the program name).
struct ParseResult {
    std::vector<std::string> passThrough; // arguments it left for slang
    std::string error;                    // its first command-line error
};
using ModeParser = std::function<ParseResult(const std::vector<std::string>& args)>;

// Wraps a parser with the signature every mode uses:
//   Options parse(int argc, const char* const* argv, std::vector<std::string>& compilationArgs)
// where compilationArgs[0] is a program name and Options has `parseError`.
template <class Options>
ModeParser makeModeParser(Options (*parse)(int, const char* const*, std::vector<std::string>&), std::string program) {
    return [parse, program = std::move(program)](const std::vector<std::string>& args) {
        std::vector<const char*> argv{program.c_str()};
        for (const auto& arg : args)
            argv.push_back(arg.c_str());
        ParseResult result;
        const auto opts = parse(static_cast<int>(argv.size()), argv.data(), result.passThrough);
        if (!result.passThrough.empty())
            result.passThrough.erase(result.passThrough.begin());
        result.error = opts.parseError;
        return result;
    };
}

struct OptionInfo {
    bool known = false;      // the parser handles it (anything else goes to slang)
    bool takesValue = false; // it consumes the next argument
    bool repeatable = true;  // giving it twice is not an error
};

// Asks `parse` how it treats `option`: an option the parser does not handle
// is passed through to slang; a value option without its value is a parse
// error while a flag is not; a single-value option given twice is an error.
OptionInfo probeOption(const ModeParser& parse, const std::string& option);

// ---------------------------------------------------------------------------
// `svlens all`: one compile, three analyses.
//
// Unprefixed: --top, -o/--output, -q/--quiet, -h/--help, --version, sources,
// -f/-F filelists and slang options. Everything an analysis owns is given as
// --<mode>-<option> (cdc's own --cdc-config may be written as is). An
// unprefixed analysis option is an error that names the prefixed form.

struct AnalysisMode {
    std::string name; // "conn", "cdc", "metrics": the --<name>- prefix and help topic
    ModeParser parse;
};

struct AllModeArgs {
    // Per AnalysisMode, in the order given: --top, -q and that mode's own
    // options with the prefix removed, each value option as one
    // "--name=value" argument (so a value that starts with '-' stays a
    // value). Sources and slang options are not repeated here; they are in
    // `passThrough`.
    std::vector<std::vector<std::string>> modeArgs;
    std::vector<std::string> passThrough; // sources, -f/-F, slang options, in order
    std::string top;
    std::string outputRoot = "./svlens_reports";
    bool explicitOutput = false;
    bool showHelp = false;
    bool showVersion = false;
    std::string error; // first usage error, worded for 'svlens all'
};

AllModeArgs routeAllModeArgs(const std::vector<std::string>& args, const std::vector<AnalysisMode>& modes);

// Rewords what a mode printed for its own command line ("svlens cdc: error:
// invalid --format 'x'") for 'svlens all' ("svlens all: error: invalid
// --cdc-format 'x'"): the line prefix and each of the mode's options. Text
// in single quotes is what the user typed (a path, a value) and is kept as
// it is, even when it looks like an option ('r --roots').
std::string toAllModeMessage(std::string_view text, const AnalysisMode& mode);

} // namespace commoncli
