#include "CommonCli.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace commoncli {

bool consumeBasicCliArg(std::string_view arg, BasicCliState& state) {
    if (arg == "--help" || arg == "-h") {
        state.showHelp = true;
        return true;
    }
    if (arg == "--version") {
        state.showVersion = true;
        return true;
    }
    return false;
}

bool looksLikeOption(std::string_view arg) {
    return arg.size() > 1 && arg[0] == '-' && !std::isdigit(static_cast<unsigned char>(arg[1]));
}

std::string duplicateOptionError(std::string_view option) {
    return std::string(option) + " given more than once";
}

std::string missingValueError(std::string_view option) {
    return std::string(option) + " requires a value";
}

// An empty value (`--waiver "$FILE"` with FILE unset) is an error, not
// "option off": failing open would skip the check the option asks for.
std::string emptyValueError(std::string_view option) {
    return std::string(option) + " requires a non-empty value";
}

std::string flagValueError(std::string_view option) {
    return std::string(option) + " does not take a value";
}

std::string unknownOptionError(std::string_view option, std::string_view mode) {
    const std::string help = mode.empty() ? std::string("svlens --help") : "svlens help " + std::string(mode);
    return "unknown option '" + std::string(option) + "' (see '" + help + "')";
}

std::optional<std::string> cannotOpenReason(const std::string& path) {
    namespace fs = std::filesystem;
    // status() follows symlinks; "not found" covers a missing parent too
    // ("dir/missing.yaml", "file/x"). Any other error is the reason the path
    // cannot be opened (no search permission on a parent, a symlink loop).
    std::error_code ec;
    const auto status = fs::status(path, ec);
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory)
        return std::string();
    if (ec)
        return ec.message();
    if (fs::is_directory(status))
        return std::make_error_code(std::errc::is_a_directory).message();
    if (::access(path.c_str(), R_OK) != 0)
        return std::error_code(errno, std::generic_category()).message();
    return std::nullopt;
}

std::string cannotOpenError(std::string_view option, std::string_view path, std::string_view reason) {
    std::string message = std::string(option) + " '" + std::string(path) + "': cannot open file";
    if (!reason.empty())
        message += ": " + std::string(reason);
    return message;
}

std::string inputFileError(std::string_view option, const std::string& path) {
    const auto reason = cannotOpenReason(path);
    return reason ? cannotOpenError(option, path, *reason) : std::string();
}

std::string outputDirectoryError(std::string_view dir, std::string_view reason) {
    return "cannot create output directory (-o) '" + std::string(dir) + "': " + std::string(reason);
}

std::string outputDirectoryConflict(const std::string& dir) {
    namespace fs = std::filesystem;
    // status() keeps the error it met, where exists() reports ENOTDIR as "not
    // found": a parent that is a file ("file/sub") or a file named with a
    // trailing slash ("file/"). Every error but "no such file" means the
    // directory cannot be created.
    std::error_code ec;
    const auto status = fs::status(dir, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
        return outputDirectoryError(dir, ec.message());
    if (fs::exists(status))
        return fs::is_directory(status)
                   ? std::string()
                   : outputDirectoryError(dir, std::make_error_code(std::errc::not_a_directory).message());

    // A missing directory is created under its nearest existing parent, which
    // must let us add entries; otherwise (/proc, a read-only directory)
    // create_directories() would fail only after the compile. A dangling
    // symlink on the way is "missing" to status() but mkdir() fails on it.
    fs::path missing = dir;
    fs::path parent = missing.parent_path();
    while (true) {
        if (fs::is_symlink(fs::symlink_status(missing, ec)))
            return outputDirectoryError(dir, std::make_error_code(std::errc::file_exists).message());
        if (parent.empty() || parent == missing)
            break;
        const auto parentStatus = fs::status(parent, ec);
        if (ec && ec != std::errc::no_such_file_or_directory)
            return outputDirectoryError(dir, ec.message());
        if (fs::exists(parentStatus))
            break;
        missing = parent;
        parent = parent.parent_path();
    }
    if (parent.empty())
        parent = ".";
    if (::access(parent.c_str(), W_OK | X_OK) != 0)
        return outputDirectoryError(dir, std::error_code(errno, std::generic_category()).message());
    return {};
}

std::string createOutputDirectory(const std::string& dir) {
    // The option check's reason first: create_directories("file/") would say
    // "File exists".
    if (auto conflict = outputDirectoryConflict(dir); !conflict.empty())
        return conflict;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec)
        return outputDirectoryError(dir, ec.message());
    if (!std::filesystem::is_directory(dir, ec))
        return outputDirectoryError(dir, (ec ? ec : std::make_error_code(std::errc::not_a_directory)).message());
    return {};
}

std::string reportPath(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto cwd = fs::current_path(ec);
    if (ec || path.empty())
        return path;
    const auto absolute = (cwd / path).lexically_normal();
    auto below = [](const fs::path& relative) { return !relative.empty() && *relative.begin() != ".."; };
    // As spelled first, so a symlink below the run directory keeps its
    // in-tree path; then with symlinks resolved, for a cwd reached by one.
    if (const auto lexical = absolute.lexically_relative(cwd); below(lexical))
        return lexical.generic_string();
    if (const auto resolved = fs::relative(absolute, cwd, ec); !ec && below(resolved))
        return resolved.generic_string();
    return absolute.generic_string();
}

std::string passThroughFilelist(int argc, const char* const* argv, int& i, std::vector<std::string>& compilationArgs) {
    // The option is kept even without a value, so probeOption() still sees
    // -f/-F as slang's, not the mode's.
    const std::string option = argv[i];
    compilationArgs.push_back(option);
    if (i + 1 >= argc || looksLikeOption(argv[i + 1]))
        return missingValueError(option);
    const std::string value = argv[++i];
    compilationArgs.push_back(value);
    return value.empty() ? emptyValueError(option) : std::string();
}

std::string usageLine(std::string_view mode) {
    const std::string sources = "--top <module> {-f <filelist> | <SV_FILES...>}";
    if (mode == "all")
        return "svlens all [OPTIONS] [--conn-* ...] [--cdc-* ...] [--metrics-* ...] " + sources;
    return "svlens " + std::string(mode) + " [OPTIONS] " + sources;
}

std::string docsHint() {
    // Callers indent the first line; the others carry their own indent.
    return "Installed: <prefix>/share/doc/svlens/ (install.md, cli-help.md, schema/*.md)\n"
           "  Release archive: docs/ next to the svlens binary\n"
           "  Online: https://github.com/babyworm/svlens/tree/main/docs";
}

std::string productBoundaryNote() {
    return "svlens is a pre-signoff structural analysis tool for CI gates, design review, and pre-check flows.";
}

std::string passThroughNote() {
    return "Pass-through flags such as -I, -D and --std are forwarded to slang; -f/-F filelists are\n"
           "  read by svlens (paths inside a filelist resolve from the filelist's directory).";
}

// ---------------------------------------------------------------------------
// Option introspection

namespace {

// A value every current value option accepts at parse time ("--topk 1",
// "--format 1"), so a second copy fails only for a single-value option.
constexpr const char* kProbeValue = "1";

bool contains(const std::vector<std::string>& args, const std::string& arg) {
    return std::find(args.begin(), args.end(), arg) != args.end();
}

// Options 'svlens all' handles itself and every analysis shares.
bool isCommonValueOption(std::string_view name) {
    return name == "--top" || name == "-o" || name == "--output";
}

bool isCommonOption(std::string_view name) {
    return isCommonValueOption(name) || name == "-q" || name == "--quiet" || name == "-h" || name == "--help" ||
           name == "--version";
}

std::string joinNames(const std::vector<std::string>& names, std::string_view lastSeparator) {
    std::string text;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i > 0)
            text += i + 1 == names.size() ? std::string(lastSeparator) : std::string(", ");
        text += names[i];
    }
    return text;
}

} // namespace

std::string invalidChoiceError(std::string_view option, std::string_view value,
                               const std::vector<std::string>& choices) {
    return "invalid " + std::string(option) + " '" + std::string(value) + "' (expected " +
           joinNames(choices, choices.size() > 2 ? ", or " : " or ") + ")";
}

std::string parseIntValue(std::string_view option, std::string_view text, int minValue, int& value) {
    int parsed = 0;
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, parsed);
    if (ec == std::errc::result_out_of_range && ptr == end && !text.starts_with('-'))
        return std::string(option) + " '" + std::string(text) + "' is out of range (maximum " +
               std::to_string(std::numeric_limits<int>::max()) + ")";
    if (ec != std::errc() || ptr != end || parsed < minValue)
        return std::string(option) + " requires an integer >= " + std::to_string(minValue) + ", got '" +
               std::string(text) + "'";
    value = parsed;
    return {};
}

OptionInfo probeOption(const ModeParser& parse, const std::string& option) {
    OptionInfo info;
    const auto alone = parse({option});
    if (contains(alone.passThrough, option))
        return info;
    info.known = true;
    info.takesValue = !alone.error.empty();
    if (info.takesValue) {
        const auto once = parse({option, kProbeValue});
        const auto twice = parse({option, kProbeValue, option, kProbeValue});
        info.repeatable = twice.error == once.error;
    } else {
        info.repeatable = parse({option, option}).error.empty();
    }
    return info;
}

// ---------------------------------------------------------------------------
// svlens all

AllModeArgs routeAllModeArgs(const std::vector<std::string>& args, const std::vector<AnalysisMode>& modes) {
    AllModeArgs out;
    out.modeArgs.resize(modes.size());

    std::map<std::pair<size_t, std::string>, OptionInfo> probes;
    auto probe = [&](size_t mode, const std::string& option) -> const OptionInfo& {
        auto key = std::make_pair(mode, option);
        auto it = probes.find(key);
        if (it == probes.end())
            it = probes.emplace(key, probeOption(modes[mode].parse, option)).first;
        return it->second;
    };
    auto fail = [&](std::string message) {
        if (out.error.empty())
            out.error = std::move(message);
    };

    std::vector<std::string> quiet;
    std::set<std::string> given; // single-value options seen so far, by canonical name
    auto once = [&](const std::string& key, const std::string& spelling) {
        if (!given.insert(key).second)
            fail(duplicateOptionError(spelling));
    };

    // Keeps scanning after an error so that --help anywhere still shows help.
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        std::string name = arg;
        std::optional<std::string> inlineValue;
        if (arg.starts_with("--")) {
            if (const auto eq = arg.find('='); eq != std::string::npos) {
                name = arg.substr(0, eq);
                inlineValue = arg.substr(eq + 1);
            }
        }
        // The value of `spelling`: after '=' or the next argument.
        auto takeValue = [&](const std::string& spelling) -> std::optional<std::string> {
            if (inlineValue)
                return inlineValue;
            if (i + 1 >= args.size() || looksLikeOption(args[i + 1])) {
                fail(missingValueError(spelling));
                return std::nullopt;
            }
            return args[++i];
        };
        auto noValue = [&](const std::string& spelling) {
            if (inlineValue)
                fail(flagValueError(spelling));
        };

        if (name == "-h" || name == "--help") {
            noValue(name);
            out.showHelp = true;
            continue;
        }
        if (name == "--version") {
            noValue(name);
            out.showVersion = true;
            continue;
        }
        if (name == "-q" || name == "--quiet") {
            noValue(name);
            quiet = {"-q"};
            continue;
        }
        // As every mode's parser checks a single-value option: a missing
        // value, an empty value, then a repeat ("-o r -o" is missing its
        // value, not given twice). `key` names the option however it is spelled.
        auto singleValue = [&](const std::string& key) -> std::optional<std::string> {
            auto value = takeValue(name);
            if (!value)
                return std::nullopt;
            if (value->empty())
                fail(emptyValueError(name));
            else
                once(key, name);
            return value;
        };

        if (name == "--top") {
            if (auto value = singleValue("--top"))
                out.top = *value;
            continue;
        }
        if (name == "-o" || name == "--output") {
            if (auto value = singleValue("--output")) {
                out.outputRoot = *value;
                out.explicitOutput = true;
            }
            continue;
        }

        // --<mode>-<option>
        std::optional<size_t> owner;
        for (size_t m = 0; m < modes.size() && !owner; ++m) {
            if (name.starts_with("--" + modes[m].name + "-"))
                owner = m;
        }
        if (owner) {
            const auto& mode = modes[*owner];
            const std::string stripped = "--" + name.substr(mode.name.size() + 3);
            // --conn-help (--cdc-version, ...) is the same request as --help
            // (--version): the help then wins over a missing --top or a bad option.
            if (stripped == "--help" || stripped == "--version") {
                noValue(name);
                (stripped == "--help" ? out.showHelp : out.showVersion) = true;
                continue;
            }
            if (stripped == "--top") {
                fail("'" + name +
                     "' is not an 'svlens all' option: give --top once, unprefixed; every analysis uses it");
                continue;
            }
            if (stripped == "--output" || stripped == "-o") {
                fail("'" + name + "' is not an 'svlens all' option: " + mode.name +
                     " reports always go to <output root>/" + mode.name + "; set the root with -o");
                continue;
            }
            // cdc's own --cdc-config keeps its name: try the stripped name
            // first (--cdc-cdc-config), then the option as written.
            std::string option = stripped;
            if (!probe(*owner, option).known && probe(*owner, name).known)
                option = name;
            const auto& info = probe(*owner, option);
            if (!info.known) {
                std::vector<std::string> elsewhere;
                for (size_t m = 0; m < modes.size(); ++m) {
                    if (m != *owner && probe(m, stripped).known)
                        elsewhere.push_back("--" + modes[m].name + "-" + stripped.substr(2));
                }
                fail("unknown option '" + name + "' (svlens " + mode.name + " has no option '" + stripped + "'; " +
                     (elsewhere.empty() ? "see 'svlens help " + mode.name + "'"
                                        : "did you mean " + joinNames(elsewhere, " or ") + "?") +
                     ")");
                continue;
            }
            const std::string key = mode.name + ":" + option;
            auto& target = out.modeArgs[*owner];
            if (info.takesValue) {
                auto value = takeValue(name);
                if (value && value->empty())
                    fail(emptyValueError(name));
                else if (value && !info.repeatable)
                    once(key, name);
                // One "--name=value" argument: the mode's parser takes it as
                // the value even when it starts with '-' ("--conn-waiver=-w").
                if (value)
                    target.push_back(option + "=" + *value);
            } else {
                if (!info.repeatable)
                    once(key, name);
                noValue(name);
                target.push_back(option);
            }
            continue;
        }

        // A filelist, checked as every mode's parser checks it
        // (passThroughFilelist): "-f --top t a.sv" is missing its value, and
        // must not take a.sv as the list once --top goes first in the compile.
        if (arg == "-f" || arg == "-F") {
            if (auto value = takeValue(arg)) {
                if (value->empty())
                    fail(emptyValueError(arg));
                out.passThrough.push_back(arg);
                out.passThrough.push_back(*value);
            }
            continue;
        }
        if (looksLikeOption(name)) {
            std::vector<std::string> owners;
            std::vector<std::string> prefixed;
            for (size_t m = 0; m < modes.size(); ++m) {
                if (probe(m, name).known) {
                    owners.push_back(modes[m].name);
                    prefixed.push_back("--" + modes[m].name + "-" + name.substr(name.starts_with("--") ? 2 : 1));
                }
            }
            if (owners.size() == 1) {
                fail("'" + name + "' is a " + owners.front() + " option; in 'svlens all' write it as " +
                     prefixed.front());
                continue;
            }
            if (!owners.empty()) {
                fail("'" + name + "' is an option of " + joinNames(owners, " and ") +
                     "; in 'svlens all' give it per analysis: " + joinNames(prefixed, " or "));
                continue;
            }
        }
        // Sources, filelists and slang options (with their values) go to
        // the shared compile unchanged.
        out.passThrough.push_back(arg);
    }

    for (auto& modeArgs : out.modeArgs) {
        std::vector<std::string> common;
        if (!out.top.empty())
            common = {"--top=" + out.top};
        common.insert(common.end(), quiet.begin(), quiet.end());
        modeArgs.insert(modeArgs.begin(), common.begin(), common.end());
    }
    return out;
}

std::string toAllModeMessage(std::string_view text, const AnalysisMode& mode) {
    const std::string linePrefix = "svlens " + mode.name + ": ";
    const std::string optionPrefix = "--" + mode.name + "-";
    std::map<std::string, bool> modeOption;
    auto isModeOption = [&](const std::string& option) {
        auto it = modeOption.find(option);
        if (it == modeOption.end())
            it = modeOption.emplace(option, probeOption(mode.parse, option).known).first;
        return it->second;
    };
    auto isWordChar = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'; };
    auto isAlnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    // The quote that closes the quoted text opening at `open` on the same
    // line, or npos. A quote after a letter is an apostrophe ("cdc's"), and
    // a closing quote is not followed by a letter, so 'it's --roots' stays
    // one quoted text.
    auto closingQuote = [&](size_t open) -> size_t {
        if (text[open] != '\'' || (open > 0 && isAlnum(text[open - 1])))
            return std::string_view::npos;
        const size_t lineEnd = std::min(text.find('\n', open), text.size());
        for (size_t close = text.find('\'', open + 1); close < lineEnd; close = text.find('\'', close + 1)) {
            if (close + 1 == text.size() || !isAlnum(text[close + 1]))
                return close;
        }
        return std::string_view::npos;
    };

    std::string out;
    out.reserve(text.size() + 32);
    size_t pos = 0;
    while (pos < text.size()) {
        const bool lineStart = pos == 0 || text[pos - 1] == '\n';
        if (lineStart && text.substr(pos).starts_with(linePrefix)) {
            out += "svlens all: ";
            pos += linePrefix.size();
            continue;
        }
        // A path or value the user typed is shown as typed.
        if (const size_t close = closingQuote(pos); close != std::string_view::npos) {
            out += text.substr(pos, close + 1 - pos);
            pos = close + 1;
            continue;
        }
        const bool boundary = pos == 0 || !(isWordChar(text[pos - 1]) || text[pos - 1] == '/');
        if (boundary && text.substr(pos).starts_with("--") && pos + 2 < text.size() &&
            std::isalnum(static_cast<unsigned char>(text[pos + 2]))) {
            size_t end = pos + 2;
            while (end < text.size() && isWordChar(text[end]))
                ++end;
            const std::string option(text.substr(pos, end - pos));
            if (!isCommonOption(option) && !option.starts_with(optionPrefix) && isModeOption(option))
                out += optionPrefix + option.substr(2);
            else
                out += option;
            pos = end;
            continue;
        }
        out += text[pos++];
    }
    return out;
}

} // namespace commoncli
