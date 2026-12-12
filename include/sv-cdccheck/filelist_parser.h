#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace sv_cdccheck {

/// Result of parsing a Verilog/EDA filelist (.f file)
struct FilelistResult {
    std::vector<std::string> source_files;
    std::vector<std::string> include_dirs;   // from +incdir+, -I, --include-directory
    std::vector<std::string> defines;        // from +define+, -D, --define-macro
    std::vector<std::string> library_dirs;   // from -y, --libdir
    std::vector<std::string> library_files;  // from -v, --libfile
    std::vector<std::string> lib_extensions; // from +libext+, -Y, --libext
    std::string language_version;            // from --std (the last one wins)
    /// Any other option token (and its value, when slang expects one), in
    /// filelist order. These are forwarded to slang unchanged, so slang reports
    /// options it does not know.
    std::vector<std::string> extra_args;
    /// Advice for the user (for example a path that only exists relative to
    /// the current directory). Worth printing when compilation then fails.
    std::vector<std::string> hints;
    /// First hard error, worded as for any input file and naming the option
    /// that named the filelist: "-f 'x.f': cannot open file[: <reason>]" (a
    /// nested one adds where it was referenced), or for its content
    /// "-f 'x.f': line 3: <reason>" (undefined environment variable,
    /// unterminated quote, option without a value, nesting too deep). The
    /// lists above are partial when this is set.
    std::string error;

    [[nodiscard]] bool ok() const { return error.empty(); }
};

/// Parser for Verilog/EDA filelist files (.f format).
///
/// Grammar: whitespace-separated tokens (several per line, double quotes group,
/// backslash escapes '"', '\', '$' and spaces). '//', '#' and '/* */' start a
/// comment only at the beginning of a token. $VAR, ${VAR} and $(VAR) expand
/// from the environment; an undefined variable is an error. A leading UTF-8 BOM
/// and CRLF line endings are accepted. For one-path-per-line filelists that do
/// not quote spaces, a line of blank-separated paths whose pieces do not all
/// exist, but which names an existing file as a whole, is read as that one path.
///
/// Understood directives: +incdir+, -I, +define+ (each '+'-separated macro is
/// its own define), -D, --std, -y, -v, +libext+, -Y and nested -f/-F. Any other
/// token starting with '-' or '+' is kept as a pass-through option. An option
/// whose value is missing ("-I" at the end) or empty ("--std=", -D "",
/// "--timescale=", "-U=") is an error.
///
/// Path rule: every relative path inside a filelist (sources, include and
/// library paths, nested -f/-F targets) resolves from the directory of the
/// filelist that contains it, for -f and -F alike and at every nesting level.
/// A path that is missing there but exists from the current directory adds a
/// hint explaining the rule. The current directory may have been deleted.
class FilelistParser {
public:
    /// Maximum nesting depth of -f/-F inside filelists.
    static constexpr int MAX_RECURSION = 10;

    /// Parse a filelist file. A relative @p filelist_path is taken from the
    /// current directory; paths inside it resolve from its own directory.
    /// @p option ("-f" or "-F", as typed) names the filelist in errors.
    static FilelistResult parse(const std::filesystem::path& filelist_path, std::string_view option = "-f");

    /// Parse from string content (for testing); relative paths resolve from
    /// @p base_dir. Errors name it "-f '<filelist>'".
    static FilelistResult parseString(const std::string& content,
                                      const std::filesystem::path& base_dir = ".");

    /// True when @p name ("--timescale", "-U", "-I", "-f", ...) is an option
    /// that takes a value. slang reads "<name>=" with nothing after the '=' as
    /// "the value is the next argument", so callers treat that form as an
    /// option without a value instead of passing it on.
    static bool takesValue(std::string_view name);

    /// The option name when @p token is "<option>=" with nothing after the
    /// '=' and the option takes a value ("-U=" gives "-U"); empty otherwise.
    /// Every mode reports it as "-U requires a non-empty value".
    static std::string_view emptyValueOption(std::string_view token);
};

} // namespace sv_cdccheck
