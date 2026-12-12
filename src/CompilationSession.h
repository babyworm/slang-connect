#pragma once

#include <slang/ast/Compilation.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/driver/Driver.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace svlens {

/// Shared slang frontend for every mode.
///
/// compile() expands -f/-F filelists itself (see sv_cdccheck::FilelistParser
/// for the grammar and the path rule), hands the result to slang's Driver and
/// elaborates. On failure it returns false with a one-line, self-explanatory
/// message for the caller to print as "svlens <mode>: error: <message>"; the
/// details (other slang errors, located diagnostics, svlens hints) have then
/// already been written to stderr and are also available from diagnostics().
/// Every line slang starts with "error:" or "warning:" is printed with the
/// "svlens <mode>: " prefix, the mode coming from args[0] ("svlens conn",
/// "svlens metrics", ...; legacy names map to their mode, others to "svlens").
/// Command-line mistakes read as in every mode's own parser: slang's "unknown
/// command line argument '--x'" is "unknown option '--x' (see 'svlens help
/// <mode>')", an option without its value "<option> requires a value", a
/// value option written "<option>=" with nothing after '=', or given "" as
/// its value, "<option> requires a non-empty value", a repeated one
/// "<option> given more than once", and a filelist that cannot be read
/// "-f '<path>': cannot open file[: <reason>]". An option is named without
/// the "=value" it was given with ("--timescale=1ps/1ps" is --timescale).
class CompilationSession {
public:
    CompilationSession() = default;

    bool compile(const std::vector<std::string>& args,
                 std::string* errorMessage = nullptr);

    [[nodiscard]] bool hasCompilation() const { return compilation_ != nullptr; }

    slang::ast::Compilation& compilation();
    const slang::ast::Compilation& compilation() const;
    const std::vector<std::string>& expandedArgs() const { return expandedArgs_; }

    /// Files slang loaded as sources, including -v library files (globs
    /// expanded, option values such as include directories or "--std 1800-2017"
    /// excluded; modules found later through -y are not listed). Empty until the
    /// options were processed successfully.
    const std::vector<std::string>& sourceFiles() const { return sourceFiles_; }

    /// Text that the last compile() printed to stderr, except the failure
    /// message it returned: slang's command-line and file-loading messages,
    /// rendered compile diagnostics, the count of warnings not shown, and hints.
    const std::string& diagnostics() const { return diagnostics_; }

    const slang::ast::InstanceSymbol* findTopInstance(std::string_view topName) const;

private:
    static bool fail(std::string_view message, std::string* errorMessage);
    void emit(std::string text);
    std::string reportCompilationErrors(size_t errorCount);

    std::unique_ptr<slang::driver::Driver> driver_;
    std::unique_ptr<slang::ast::Compilation> compilation_;
    std::vector<std::string> expandedArgs_;
    std::vector<std::string> sourceFiles_;
    std::vector<std::string> hints_;
    std::string diagnostics_;
    std::string mode_ = "svlens"; // "svlens <mode>", the prefix of every error line
};

} // namespace svlens

namespace connect { using CompilationSession = svlens::CompilationSession; }
