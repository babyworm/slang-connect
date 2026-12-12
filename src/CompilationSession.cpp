#include "CompilationSession.h"

#include "CommonCli.h"
#include "sv-cdccheck/filelist_parser.h"

#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/diagnostics/CompilationDiags.h>
#include <slang/diagnostics/DeclarationsDiags.h>
#include <slang/diagnostics/DiagnosticClient.h>
#include <slang/diagnostics/Diagnostics.h>
#include <slang/diagnostics/TextDiagnosticClient.h>
#include <slang/util/OS.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>

namespace svlens {

namespace {

struct FilelistExpansion {
    std::vector<std::string> args;
    std::vector<std::string> hints;
    std::string error;
    /// Option tokens that filelists passed through to slang unchanged.
    std::vector<std::string> forwardedOptions;
};

std::vector<std::string> languageVersions(const std::vector<std::string>& args) {
    std::vector<std::string> versions;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--std" && i + 1 < args.size())
            versions.push_back(args[++i]);
        else if (args[i].starts_with("--std="))
            versions.push_back(args[i].substr(6));
    }
    return versions;
}

void appendFilelist(sv_cdccheck::FilelistResult& fl, std::vector<std::string>& languages,
                    std::vector<std::string>& out) {
    for (auto& arg : fl.extra_args)
        out.push_back(std::move(arg));
    // slang rejects a repeated --std even with the same value, which would make
    // two filelists that both say "--std 1800-2017" unusable together.
    if (!fl.language_version.empty() &&
        std::find(languages.begin(), languages.end(), fl.language_version) == languages.end()) {
        languages.push_back(fl.language_version);
        out.push_back("--std");
        out.push_back(std::move(fl.language_version));
    }
    for (auto& src : fl.source_files)
        out.push_back(std::move(src));
    for (auto& inc : fl.include_dirs) {
        out.push_back("-I");
        out.push_back(std::move(inc));
    }
    for (auto& def : fl.defines) {
        out.push_back("-D");
        out.push_back(std::move(def));
    }
    for (auto& dir : fl.library_dirs) {
        out.push_back("-y");
        out.push_back(std::move(dir));
    }
    for (auto& lib : fl.library_files) {
        out.push_back("-v");
        out.push_back(std::move(lib));
    }
    if (!fl.lib_extensions.empty()) {
        std::string libext = "+libext";
        for (const auto& ext : fl.lib_extensions)
            libext += "+" + ext;
        out.push_back(std::move(libext));
    }
}

// Top-level -f/-F arguments are relative to the current directory; everything
// inside a filelist is relative to that filelist (FilelistParser). This differs
// on purpose from slang's own -f, which is current-directory relative.
FilelistExpansion expandFilelists(const std::vector<std::string>& args) {
    FilelistExpansion expansion;
    if (args.empty())
        return expansion;

    auto languages = languageVersions(args);
    expansion.args.push_back(args.front());
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "-f" || arg == "-F") {
            // A value option like every mode's own: at the end, or followed
            // by an option, it is missing its value ("-f ''" is empty).
            if (i + 1 >= args.size() || commoncli::looksLikeOption(args[i + 1])) {
                expansion.error = commoncli::missingValueError(arg);
                return expansion;
            }
            auto fl = sv_cdccheck::FilelistParser::parse(args[++i], arg);
            for (auto& hint : fl.hints)
                expansion.hints.push_back(std::move(hint));
            if (!fl.ok()) {
                expansion.error = std::move(fl.error);
                return expansion;
            }
            for (const auto& extra : fl.extra_args) {
                if (extra.starts_with("-") || extra.starts_with("+"))
                    expansion.forwardedOptions.push_back(extra);
            }
            appendFilelist(fl, languages, expansion.args);
            continue;
        }

        // slang reads "--timescale=" as "the value is the next argument", which
        // would silently turn the next source file into the option's value.
        if (const auto bare = sv_cdccheck::FilelistParser::emptyValueOption(arg); !bare.empty()) {
            expansion.error = commoncli::emptyValueError(bare);
            return expansion;
        }
        // The same empty value given as the next argument (-I "", an unset
        // $INC): slang would take it (an include directory of "") or word
        // the error its own way. A filelist line -I "" reads the same.
        if (sv_cdccheck::FilelistParser::takesValue(arg) && i + 1 < args.size() && args[i + 1].empty()) {
            expansion.error = commoncli::emptyValueError(arg);
            return expansion;
        }
        expansion.args.push_back(arg);
    }

    return expansion;
}

/// Passes errors (with their notes) on to slang's text client and counts the
/// warnings it holds back, so a failed run shows what broke without the noise.
class ErrorsOnlyClient : public slang::DiagnosticClient {
public:
    explicit ErrorsOnlyClient(std::shared_ptr<slang::TextDiagnosticClient> text) : text_(std::move(text)) {}

    void report(const slang::ReportedDiagnostic& diagnostic) override {
        switch (diagnostic.severity) {
        case slang::DiagnosticSeverity::Error:
        case slang::DiagnosticSeverity::Fatal:
            showNotes_ = true;
            text_->report(diagnostic);
            break;
        case slang::DiagnosticSeverity::Note:
            if (showNotes_)
                text_->report(diagnostic);
            break;
        case slang::DiagnosticSeverity::Warning:
            showNotes_ = false;
            ++heldBackWarnings_;
            break;
        default:
            break;
        }
    }

    [[nodiscard]] size_t heldBackWarnings() const { return heldBackWarnings_; }

private:
    std::shared_ptr<slang::TextDiagnosticClient> text_;
    bool showNotes_ = false;
    size_t heldBackWarnings_ = 0;
};

/// The "svlens <mode>" name that starts every error line of the run.
std::string svlensModeName(std::string_view argv0) {
    if (argv0 == "sv-conncheck")
        return "svlens conn";
    if (argv0 == "sv-cdccheck")
        return "svlens cdc";
    if (argv0 == "svlens-metrics")
        return "svlens metrics";
    return argv0.starts_with("svlens") ? std::string(argv0) : std::string("svlens");
}

/// Returns @p line with the "svlens <mode>: " prefix when slang started it
/// with "error:" or "warning:" (its command-line and file-loading messages,
/// and diagnostics without a source location). Leading terminal color codes
/// stay in front of the severity word.
std::string withModePrefix(std::string_view line, std::string_view mode) {
    size_t start = 0;
    while (line.substr(start).starts_with("\x1b[")) {
        const auto end = line.find('m', start);
        if (end == std::string_view::npos)
            break;
        start = end + 1;
    }
    const auto rest = line.substr(start);
    if (!rest.starts_with("error:") && !rest.starts_with("warning:"))
        return std::string(line);
    return std::string(mode) + ": " + std::string(line);
}

std::string withModePrefixes(std::string_view text, std::string_view mode) {
    std::string out;
    while (!text.empty()) {
        const auto end = text.find('\n');
        out += withModePrefix(text.substr(0, end), mode);
        if (end == std::string_view::npos)
            break;
        out += '\n';
        text.remove_prefix(end + 1);
    }
    return out;
}

/// One of slang's command-line errors (the text after "<program>: ") in the
/// wording every svlens mode uses for the same mistake; others are kept.
/// @p helpMode is the mode whose help lists the options ("conn", ... "all").
std::string svlensCommandLineMessage(std::string_view message, std::string_view helpMode) {
    // The option slang quotes after `prefix`, without the ", did you mean
    // '<x>'?" it may add (that names one of slang's options, not svlens').
    // slang quotes the argument as typed; the option is named without the
    // "=value" it was given with ("--timescale=1ps/1ps" is --timescale), as
    // every mode's own parser names it.
    auto argument = [&](std::string_view prefix) -> std::optional<std::string> {
        if (!message.starts_with(prefix))
            return std::nullopt;
        auto quoted = message.substr(prefix.size());
        if (const auto hint = quoted.rfind("', did you mean '"); hint != std::string_view::npos)
            quoted = quoted.substr(0, hint + 1);
        if (quoted.size() < 2 || quoted.front() != '\'' || quoted.back() != '\'')
            return std::nullopt;
        auto option = quoted.substr(1, quoted.size() - 2);
        if (option.starts_with('-'))
            option = option.substr(0, option.find('='));
        return std::string(option);
    };
    if (auto option = argument("unknown command line argument "))
        return commoncli::unknownOptionError(*option, helpMode);
    if (auto option = argument("no value provided for argument "))
        return commoncli::missingValueError(*option);
    if (auto option = argument("more than one value provided for argument "))
        return commoncli::duplicateOptionError(*option);
    return std::string(message);
}

/// @p text with each "<mode>: error: <message>" line reworded by
/// svlensCommandLineMessage.
std::string svlensCommandLineErrors(std::string_view text, const std::string& mode) {
    const std::string errorPrefix = mode + ": error: ";
    const std::string_view helpMode =
        mode.starts_with("svlens ") ? std::string_view(mode).substr(7) : std::string_view();
    std::string out;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        if (line.starts_with(errorPrefix))
            out += errorPrefix + svlensCommandLineMessage(line.substr(errorPrefix.size()), helpMode);
        else
            out += line;
        if (end == std::string_view::npos)
            break;
        out += '\n';
        text.remove_prefix(end + 1);
    }
    return out;
}

/// What slang printed while one driver step ran.
struct SlangOutput {
    bool ok = false;
    std::string out;
    std::string err;
};

/// Runs a driver step with slang's console output captured, so its messages
/// can be given the svlens prefix (and folded into the one-line error).
template <typename Step> SlangOutput captureSlang(Step&& step) {
    SlangOutput result;
    {
        auto guard = slang::OS::captureOutput();
        result.ok = step();
    }
    result.out = std::move(slang::OS::capturedStdout);
    result.err = std::move(slang::OS::capturedStderr);
    slang::OS::capturedStdout.clear();
    slang::OS::capturedStderr.clear();
    return result;
}

/// Returns the first filelist-forwarded option that one of slang's command-line
/// errors names (slang quotes the offending argument: "unknown command line
/// argument '-sverilog'"), or an empty string when the errors are about other
/// arguments, for example a typo on the svlens command line.
std::string rejectedFilelistOption(std::span<const std::string> errors, const std::vector<std::string>& forwarded) {
    for (std::string_view error : errors) {
        // The suggestion in "..., did you mean '--top'?" is not the culprit.
        if (auto suggestion = error.find(", did you mean"); suggestion != std::string_view::npos)
            error = error.substr(0, suggestion);
        for (size_t open = error.find('\''); open != std::string_view::npos;) {
            const size_t close = error.find('\'', open + 1);
            if (close == std::string_view::npos)
                break;
            const auto quoted = error.substr(open + 1, close - open - 1);
            for (const auto& option : forwarded) {
                const std::string_view name = std::string_view(option).substr(0, option.find('='));
                if (quoted == option || quoted == name)
                    return option;
            }
            open = error.find('\'', close + 1);
        }
    }
    return {};
}

std::vector<std::string> requestedTops(const std::vector<std::string>& args) {
    std::vector<std::string> tops;
    auto addList = [&](std::string_view list) {
        size_t start = 0;
        while (start <= list.size()) {
            auto end = list.find(',', start);
            if (end == std::string_view::npos)
                end = list.size();
            if (end > start)
                tops.emplace_back(list.substr(start, end - start));
            start = end + 1;
        }
    };
    for (size_t i = 1; i < args.size(); ++i) {
        std::string_view arg = args[i];
        if (arg == "--top" && i + 1 < args.size())
            addList(args[++i]);
        else if (arg.starts_with("--top="))
            addList(arg.substr(6));
    }
    return tops;
}

} // namespace

bool CompilationSession::fail(std::string_view message, std::string* errorMessage) {
    if (errorMessage)
        *errorMessage = std::string(message);
    return false;
}

void CompilationSession::emit(std::string text) {
    if (text.empty())
        return;
    if (text.back() != '\n')
        text += '\n';
    std::fputs(text.c_str(), stderr);
    std::fflush(stderr);
    diagnostics_ += text;
}

std::string CompilationSession::reportCompilationErrors(size_t errorCount) {
    auto& engine = driver_->diagEngine;
    auto text = driver_->textDiagClient;
    auto filter = std::make_shared<ErrorsOnlyClient>(text);
    text->clear();
    engine.clearClients();
    engine.addClient(filter);

    bool unknownModule = false;
    bool invalidTop = false;
    for (const auto& diagnostic : compilation_->getAllDiagnostics()) {
        engine.issue(diagnostic);
        if (!diagnostic.isError())
            continue;
        if (diagnostic.code == slang::diag::UnknownModule || diagnostic.code == slang::diag::UnknownInterface)
            unknownModule = true;
        if (diagnostic.code == slang::diag::InvalidTopModule)
            invalidTop = true;
    }

    // Located diagnostics start with "file:line:col:"; the few without a
    // location ("'x' is not a valid top-level module") get the mode prefix.
    std::string report = withModePrefixes(text->getString(), mode_);
    if (filter->heldBackWarnings() > 0) {
        report += "note: " + std::to_string(filter->heldBackWarnings()) +
                  " warning(s) not shown; svlens prints only errors when compilation fails\n";
    }
    emit(std::move(report));

    if (unknownModule) {
        hints_.push_back("an unknown module or interface usually means its source file is missing from the "
                         "input; to treat such instances as black boxes (e.g. vendor IP without RTL), add the "
                         "slang pass-through flag --ignore-unknown-modules");
    }

    std::vector<std::string> missingTops;
    if (invalidTop) {
        for (const auto& name : requestedTops(expandedArgs_)) {
            if (!findTopInstance(name))
                missingTops.push_back(name);
        }
    }

    const std::string summary = std::to_string(errorCount) + " error(s); see the diagnostics above";
    if (missingTops.size() == 1)
        return "top module '" + missingTops.front() + "' not found in the compiled sources (compilation reported " +
               summary + ")";
    if (!missingTops.empty()) {
        std::string names;
        for (const auto& name : missingTops)
            names += (names.empty() ? "'" : ", '") + name + "'";
        return "top modules " + names + " not found in the compiled sources (compilation reported " + summary + ")";
    }
    return "compilation failed with " + summary;
}

bool CompilationSession::compile(const std::vector<std::string>& args,
                                 std::string* errorMessage) {
    driver_ = std::make_unique<slang::driver::Driver>();
    compilation_.reset();
    expandedArgs_.clear();
    sourceFiles_.clear();
    hints_.clear();
    diagnostics_.clear();
    driver_->addStandardArgs();

    // slang resolves every input against the current directory and throws
    // when that is gone (a run from a deleted directory); report it instead.
    std::error_code cwdError;
    (void)std::filesystem::current_path(cwdError);
    if (cwdError)
        return fail("current directory is not accessible: " + cwdError.message(), errorMessage);

    // Hints only matter when the run fails; print them after the detailed
    // errors and before the caller's one-line summary.
    auto failWithHints = [&](std::string message) {
        std::string hints;
        for (const auto& hint : hints_)
            hints += "hint: " + hint + "\n";
        emit(std::move(hints));
        return fail(message, errorMessage);
    };

    auto expansion = expandFilelists(args);
    hints_ = std::move(expansion.hints);
    if (!expansion.error.empty())
        return failWithHints(expansion.error);
    expandedArgs_ = std::move(expansion.args);

    mode_ = svlensModeName(expandedArgs_.empty() ? std::string_view("svlens") : expandedArgs_.front());
    // slang prefixes command-line errors with the program name ("<name>: <msg>");
    // "<mode>: error" makes them read like every other svlens error.
    const std::string programName = mode_ + ": error";
    std::vector<const char*> argv;
    argv.reserve(expandedArgs_.size() + 1);
    argv.push_back(programName.c_str());
    for (size_t i = 1; i < expandedArgs_.size(); ++i)
        argv.push_back(expandedArgs_[i].c_str());

    // Passes on what slang printed during a driver step, with the svlens
    // prefix on its error and warning lines. When the step failed, slang's
    // last error becomes the message the caller prints, so one problem is one
    // line; with hints to show after the errors, @p summary is the message.
    auto relay = [&](SlangOutput output, std::string_view summary) {
        if (!output.out.empty()) {
            std::fputs(output.out.c_str(), stdout);
            std::fflush(stdout);
        }
        std::string text = withModePrefixes(output.err, mode_);
        std::string message(summary);
        if (!output.ok && hints_.empty()) {
            while (!text.empty() && text.back() == '\n')
                text.pop_back();
            const auto newline = text.rfind('\n');
            const size_t lastLine = newline == std::string::npos ? 0 : newline + 1;
            const std::string errorPrefix = mode_ + ": error: ";
            if (std::string_view(text).substr(lastLine).starts_with(errorPrefix)) {
                message = text.substr(lastLine + errorPrefix.size());
                text.erase(lastLine);
            }
        }
        emit(std::move(text));
        return message;
    };

    auto parsed = captureSlang([&] { return driver_->parseCommandLine(static_cast<int>(argv.size()), argv.data()); });
    if (!parsed.ok) {
        // "unknown command line argument '--x'" reads as every mode's own
        // "unknown option '--x' (see 'svlens help <mode>')", and so on.
        parsed.err = svlensCommandLineErrors(parsed.err, mode_);
        const auto rejected = rejectedFilelistOption(driver_->cmdLine.getErrors(), expansion.forwardedOptions);
        if (!rejected.empty()) {
            hints_.push_back("'" + rejected +
                             "' comes from a filelist: filelist options that svlens does not "
                             "handle itself are passed to slang unchanged; to skip a simulator-only option, "
                             "put --cmd-ignore <option>,<number of values> before -f (for example "
                             "--cmd-ignore -sverilog,0)");
        }
        return failWithHints(relay(std::move(parsed), "invalid compiler option (slang's error is shown above)"));
    }
    relay(std::move(parsed), {});

    auto processed = captureSlang([&] { return driver_->processOptions(); });
    if (!processed.ok)
        return failWithHints(relay(std::move(processed), "could not load the input files or apply the "
                                                         "compiler options (see the errors above)"));
    relay(std::move(processed), {});

    for (const auto& path : driver_->sourceLoader.getFilePaths())
        sourceFiles_.push_back(path.string());

    auto loaded = captureSlang([&] { return driver_->parseAllSources(); });
    if (!loaded.ok)
        return failWithHints(
            relay(std::move(loaded), "could not load or parse the source files (see the errors above)"));
    relay(std::move(loaded), {});

    compilation_ = driver_->createCompilation();
    if (!compilation_)
        return failWithHints("slang could not create a compilation from the inputs");

    compilation_->getRoot();
    size_t errors = 0;
    for (const auto& diagnostic : compilation_->getAllDiagnostics()) {
        if (diagnostic.isError())
            ++errors;
    }
    if (errors) {
        auto message = reportCompilationErrors(errors);
        compilation_.reset();
        return failWithHints(std::move(message));
    }

    if (errorMessage)
        errorMessage->clear();
    return true;
}

slang::ast::Compilation& CompilationSession::compilation() {
    if (!compilation_)
        throw std::logic_error("CompilationSession::compilation called before compile()");
    return *compilation_;
}

const slang::ast::Compilation& CompilationSession::compilation() const {
    if (!compilation_)
        throw std::logic_error("CompilationSession::compilation called before compile()");
    return *compilation_;
}

const slang::ast::InstanceSymbol* CompilationSession::findTopInstance(
    std::string_view topName) const {
    if (!compilation_)
        return nullptr;

    const auto& root = compilation_->getRoot();
    for (auto* inst : root.topInstances) {
        if (inst && inst->name == topName)
            return inst;
    }
    return nullptr;
}

} // namespace svlens
