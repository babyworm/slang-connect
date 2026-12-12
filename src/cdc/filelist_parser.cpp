#include "sv-cdccheck/filelist_parser.h"

#include "CommonCli.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string_view>
#include <system_error>
#include <unordered_set>

namespace sv_cdccheck {

namespace fs = std::filesystem;

namespace {

struct Token {
    std::string text;
    size_t line = 0;
    /// The blanks (spaces/tabs) between this token and the previous one when
    /// both are on the same line with nothing else between them.
    std::optional<std::string> glue;
};

// slang options (see slang's Driver::addStandardArgs) whose value is the next
// token. Knowing them keeps "--timescale 1ns/1ps" from turning its value into
// a source path. Keep in sync with the slang version svlens builds against.
const std::unordered_set<std::string_view> kValueOptions = {"-U",
                                                            "--undefine-macro",
                                                            "--max-include-depth",
                                                            "--translate-off-format",
                                                            "--map-keyword-version",
                                                            "--cmd-ignore",
                                                            "--cmd-rename",
                                                            "--ignore-directive",
                                                            "--max-parse-depth",
                                                            "--max-lexer-errors",
                                                            "-j",
                                                            "--threads",
                                                            "--max-hierarchy-depth",
                                                            "--max-generate-steps",
                                                            "--max-constexpr-depth",
                                                            "--max-constexpr-steps",
                                                            "--constexpr-backtrace-limit",
                                                            "--max-instance-array",
                                                            "--max-udp-coverage-notes",
                                                            "--compat",
                                                            "-T",
                                                            "--timing",
                                                            "--timescale",
                                                            "--top",
                                                            "-G",
                                                            "-L",
                                                            "--defaultLibName",
                                                            "-W",
                                                            "--diag-column-unit",
                                                            "--diag-hierarchy",
                                                            "--diag-json",
                                                            "--error-limit",
                                                            "--exclude-ext",
                                                            "--Mall",
                                                            "--all-deps",
                                                            "--Minclude",
                                                            "--include-deps",
                                                            "--Mmodule",
                                                            "--module-deps",
                                                            "--max-case-analysis-steps",
                                                            "--max-loop-analysis-steps"};

// Pass-through options whose value is a (comma-separated) list of input paths;
// relative entries resolve from the filelist's directory like every other path.
const std::unordered_set<std::string_view> kPathValueOptions = {"--isystem", "-C", "--libmap", "--suppress-warnings",
                                                                "--suppress-macro-warnings"};

// Value options the filelist reader handles itself (and -f/-F, which svlens
// expands before slang sees the arguments).
const std::unordered_set<std::string_view> kHandledValueOptions = {
    "-I", "--include-directory", "-D", "--define-macro", "--std", "-y", "--libdir",
    "-v", "--libfile",           "-Y", "--libext",       "-f",    "-F"};

bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

bool isIdentStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool isIdentChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::string resolvePath(const fs::path& base_dir, std::string_view token) {
    fs::path p{std::string(token)};
    if (p.is_relative())
        p = base_dir / p;
    return p.lexically_normal().string();
}

std::vector<std::string_view> splitList(std::string_view text, char sep) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (start <= text.size()) {
        auto end = text.find(sep, start);
        if (end == std::string_view::npos)
            end = text.size();
        if (end > start)
            parts.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return parts;
}

bool looksLikeGlob(std::string_view path) {
    return path.find_first_of("*?") != std::string_view::npos || path.find("...") != std::string_view::npos;
}

bool pathExists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

bool isFile(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

/// True when the relative @p path names something (a regular file when
/// @p fileOnly) from the current directory. False when the current directory
/// cannot be determined, for example because it was deleted.
bool existsFromCwd(std::string_view path, bool fileOnly) {
    if (path.empty() || !fs::path(std::string(path)).is_relative())
        return false;
    std::error_code ec;
    const auto cwd = fs::current_path(ec);
    if (ec)
        return false;
    const auto target = cwd / std::string(path);
    return fileOnly ? isFile(target) : pathExists(target);
}

bool isPlainPath(std::string_view token) {
    return !token.empty() && !token.starts_with("-") && !token.starts_with("+");
}

/// The last piece k > @p i such that @p tokens[i..k], joined with their
/// blanks, name an existing file or pass through an existing directory at
/// each blank ("my dir/sub dir/a.sv": "my dir" and "my dir/sub dir"
/// exist), or @p i when none does. A piece without '/' only decides when
/// the joined text exists ("a b c/x.sv" needs "a b c"), so at most
/// kMaxOpenPieces of them in a row are tried: the work per token stays
/// bounded however long the line is.
size_t splitPathEnd(const std::vector<Token>& tokens, size_t i, const fs::path& baseDir) {
    constexpr int kMaxOpenPieces = 4;
    auto exists = [&](const std::string& path) {
        return pathExists(resolvePath(baseDir, path)) || existsFromCwd(path, false);
    };
    size_t end = i;
    int open = 0;
    std::string joined = tokens[i].text;
    for (size_t k = i + 1; k < tokens.size() && tokens[k].glue && isPlainPath(tokens[k].text); ++k) {
        const size_t pieceStart = joined.size() + tokens[k].glue->size();
        joined += *tokens[k].glue + tokens[k].text;
        const size_t slash = tokens[k].text.find('/');
        if (slash == std::string::npos) {
            if (exists(joined)) {
                end = k;
                open = 0;
            } else if (++open > kMaxOpenPieces) {
                break;
            }
            continue;
        }
        // Everything below this blank's directory hangs off it.
        if (!exists(joined.substr(0, pieceStart + slash)))
            break;
        end = k;
        open = 0;
    }
    return end;
}

/// Matches token @p t against option @p name. Sets @p joined when the value is
/// part of the token ("-Idir", "--std=x"); leaves it empty when the value is
/// the next token.
bool matchOption(std::string_view t, std::string_view name, bool allowJoinedShort, std::optional<std::string>& joined) {
    joined.reset();
    if (t == name)
        return true;
    if (!t.starts_with(name))
        return false;
    if (name.starts_with("--")) {
        if (t.size() > name.size() && t[name.size()] == '=') {
            joined = std::string(t.substr(name.size() + 1));
            return true;
        }
        return false;
    }
    if (allowJoinedShort && t.size() > name.size()) {
        joined = std::string(t.substr(name.size()));
        return true;
    }
    return false;
}

/// Splits filelist text into tokens. Returns false and sets @p error and
/// @p errorLine on an unterminated quote or comment, or an undefined
/// environment variable.
bool tokenize(std::string_view text, std::vector<Token>& tokens, std::string& error, size_t& errorLine) {
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);

    size_t line = 1;
    std::string current;
    bool inToken = false;
    bool inQuotes = false;
    size_t tokenLine = 0;
    size_t tokenStart = 0;
    size_t quoteLine = 0;
    size_t prevEnd = std::string_view::npos; // just past the previous token
    size_t prevLine = 0;

    auto begin = [&](size_t pos) {
        if (!inToken) {
            inToken = true;
            tokenLine = line;
            tokenStart = pos;
        }
    };
    auto flush = [&](size_t pos) {
        if (!inToken)
            return;
        Token token{std::move(current), tokenLine, std::nullopt};
        if (prevEnd != std::string_view::npos && prevLine == tokenLine && tokenStart > prevEnd) {
            const auto gap = text.substr(prevEnd, tokenStart - prevEnd);
            if (gap.find_first_not_of(" \t") == std::string_view::npos)
                token.glue = std::string(gap);
        }
        tokens.push_back(std::move(token));
        current.clear();
        inToken = false;
        prevEnd = pos;
        prevLine = line;
    };

    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const char next = i + 1 < text.size() ? text[i + 1] : '\0';

        if (!inQuotes) {
            if (isSpace(c)) {
                flush(i);
                if (c == '\n')
                    ++line;
                continue;
            }
            if (!inToken && (c == '#' || (c == '/' && next == '/'))) {
                while (i + 1 < text.size() && text[i + 1] != '\n')
                    ++i;
                continue;
            }
            if (!inToken && c == '/' && next == '*') {
                const size_t startLine = line;
                const auto close = text.find("*/", i + 2);
                if (close == std::string_view::npos) {
                    error = "unterminated /* comment";
                    errorLine = startLine;
                    return false;
                }
                for (size_t j = i; j < close; ++j)
                    if (text[j] == '\n')
                        ++line;
                i = close + 1;
                continue;
            }
        }

        if (c == '"') {
            begin(i);
            inQuotes = !inQuotes;
            if (inQuotes)
                quoteLine = line;
            continue;
        }

        if (c == '\\' && (next == '"' || next == '\\' || next == '$' || (!inQuotes && (next == ' ' || next == '\t')))) {
            begin(i);
            current += next;
            ++i;
            continue;
        }

        if (c == '$') {
            std::string name;
            size_t last = i;
            if (next == '{' || next == '(') {
                const char closing = next == '{' ? '}' : ')';
                const auto close = text.find(closing, i + 2);
                const auto eol = text.find('\n', i + 2);
                if (close != std::string_view::npos && (eol == std::string_view::npos || close < eol)) {
                    name = std::string(text.substr(i + 2, close - (i + 2)));
                    last = close;
                }
            } else if (isIdentStart(next)) {
                size_t j = i + 1;
                while (j < text.size() && isIdentChar(text[j]))
                    ++j;
                name = std::string(text.substr(i + 1, j - (i + 1)));
                last = j - 1;
            }
            if (!name.empty()) {
                const char* value = std::getenv(name.c_str());
                if (!value) {
                    error = "undefined environment variable '" + name + "'";
                    errorLine = line;
                    return false;
                }
                begin(i);
                current += value;
                i = last;
                continue;
            }
        }

        if (c == '\n')
            ++line;
        begin(i);
        current += c;
    }

    if (inQuotes) {
        error = "unterminated double quote";
        errorLine = quoteLine;
        return false;
    }
    flush(text.size());
    return true;
}

/// Shows @p p relative to the current directory when it lies below it.
std::string displayPath(const fs::path& p) {
    std::error_code ec;
    auto cwd = fs::current_path(ec);
    if (!ec) {
        auto rel = p.lexically_relative(cwd);
        if (!rel.empty() && *rel.begin() != "..")
            return rel.string();
    }
    return p.string();
}

class Parser {
public:
    explicit Parser(FilelistResult& result) : result_(result) {}

    /// Reads one filelist, named by @p option ("-f" or "-F") as @p shown, the
    /// name used in messages. For nested filelists @p referencedFrom is
    /// "parent.f:line", @p token is the path as written there and
    /// @p containingDir is the parent filelist's directory.
    bool parseFile(const fs::path& path, const std::string& option, const std::string& shown,
                   const std::string& referencedFrom, const std::string& token, const fs::path& containingDir,
                   int depth) {
        std::error_code ec;
        fs::path absPath;
        if (!path.empty()) {
            absPath = fs::absolute(path, ec);
            if (!ec)
                absPath = absPath.lexically_normal();
        }

        // "<option> '<path>': cannot open file[: <reason>]", as for every
        // other input file, then where a nested filelist was named.
        auto openError = [&](std::string_view reason) {
            std::string message = commoncli::cannotOpenError(option, shown, reason);
            if (!referencedFrom.empty())
                message += " (referenced from " + referencedFrom + ", resolved to '" + absPath.string() + "')";
            result_.error = std::move(message);
            if (!referencedFrom.empty() && existsFromCwd(token, true)) {
                result_.hints.push_back("'" + token +
                                        "' exists relative to the current directory, but svlens resolves "
                                        "-f/-F paths inside a filelist from the directory of the filelist that "
                                        "contains them (" +
                                        displayPath(containingDir) + ")");
            }
            return false;
        };

        if (path.empty()) {
            result_.error = commoncli::emptyValueError(option);
            return false;
        }
        if (ec)
            return openError("the current directory is not accessible (" + ec.message() + ")");
        if (const auto reason = commoncli::cannotOpenReason(absPath.string()))
            return openError(*reason);

        errno = 0;
        std::ifstream file(absPath, std::ios::binary);
        if (!file.is_open())
            return openError(errno != 0 ? std::error_code(errno, std::generic_category()).message()
                                        : std::string("cannot be read"));

        auto canonical = fs::weakly_canonical(absPath, ec);
        if (ec)
            canonical = absPath;
        for (const auto& active : stack_) {
            if (active == canonical) {
                result_.error = option + " '" + shown + "': included again from " + referencedFrom +
                                " while it is still being read (circular -f/-F reference)";
                return false;
            }
        }

        std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        stack_.push_back(canonical);
        const bool ok = parseContent(content, absPath.parent_path(), option, shown, depth);
        stack_.pop_back();
        return ok;
    }

    /// Reads filelist text named by @p option as @p where. A problem in it is
    /// "<option> '<where>': line <n>: <reason>".
    bool parseContent(std::string_view content, const fs::path& baseDir, const std::string& option,
                      const std::string& where, int depth) {
        auto contentError = [&](size_t line, std::string_view reason) {
            result_.error = option + " '" + where + "': line " + std::to_string(line) + ": " + std::string(reason);
            return false;
        };

        std::vector<Token> tokens;
        std::string tokenError;
        size_t tokenErrorLine = 0;
        if (!tokenize(content, tokens, tokenError, tokenErrorLine))
            return contentError(tokenErrorLine, tokenError);

        size_t cwdOnlyPaths = 0;
        bool splitHintGiven = false;

        // Resolves a path from this filelist's directory. A relative path
        // that is missing there but exists from the current directory gets a
        // hint about the path rule (the first one in full, the rest counted).
        auto resolveHere = [&](std::string_view path, const std::string& location) {
            auto resolved = resolvePath(baseDir, path);
            if (!looksLikeGlob(path) && !pathExists(resolved) && existsFromCwd(path, false) && cwdOnlyPaths++ == 0) {
                result_.hints.push_back("'" + std::string(path) + "' (" + location + ") was resolved to '" + resolved +
                                        "', which does not exist, but it does exist relative to the current "
                                        "directory. svlens resolves relative paths inside a filelist from the "
                                        "directory of that filelist (" +
                                        displayPath(baseDir) +
                                        "); write the path relative to it, or use an absolute or $VARIABLE path");
            }
            return resolved;
        };
        auto resolveListHere = [&](std::string_view list, const std::string& location) {
            std::vector<std::string> resolved;
            for (auto part : splitList(list, ','))
                resolved.push_back(resolveHere(part, location));
            return resolved;
        };
        auto joinList = [](const std::vector<std::string>& parts) {
            std::string joined;
            for (const auto& part : parts)
                joined += (joined.empty() ? "" : ",") + part;
            return joined;
        };

        for (size_t i = 0; i < tokens.size(); ++i) {
            const std::string& t = tokens[i].text;
            if (t.empty()) // "" or a variable that expands to nothing
                continue;
            const size_t line = tokens[i].line;
            const std::string location = where + ":" + std::to_string(line);

            // Returns the joined value or consumes the next token as the
            // value. A missing value (the end of the filelist) and an empty
            // one ("--std=", -D "") are errors, worded as on the command line.
            auto valueOf = [&](std::optional<std::string>& joined) -> std::optional<std::string> {
                std::string_view name = t;
                std::optional<std::string> value;
                if (joined) {
                    name.remove_suffix(joined->size());
                    if (name.ends_with('='))
                        name.remove_suffix(1);
                    // "-I=" / "-D=": a short option followed by a bare '='
                    // is the "--std=" mistake, not a value named "=".
                    if (t == std::string(name) + "=")
                        joined->clear();
                    value = std::move(joined);
                } else if (i + 1 < tokens.size()) {
                    value = tokens[++i].text;
                }
                if (!value || value->empty()) {
                    contentError(line, value ? commoncli::emptyValueError(name) : commoncli::missingValueError(name));
                    return std::nullopt;
                }
                return value;
            };

            std::optional<std::string> joined;

            if (t.starts_with("+incdir+")) {
                for (auto dir : splitList(std::string_view(t).substr(8), '+'))
                    result_.include_dirs.push_back(resolveHere(dir, location));
                continue;
            }
            if (t.starts_with("+define+")) {
                for (auto def : splitList(std::string_view(t).substr(8), '+'))
                    result_.defines.emplace_back(def);
                continue;
            }
            if (t.starts_with("+libext+")) {
                for (auto ext : splitList(std::string_view(t).substr(8), '+'))
                    result_.lib_extensions.emplace_back(ext);
                continue;
            }
            if (matchOption(t, "-I", true, joined) || matchOption(t, "--include-directory", false, joined)) {
                auto value = valueOf(joined);
                if (!value)
                    return false;
                for (auto& dir : resolveListHere(*value, location))
                    result_.include_dirs.push_back(std::move(dir));
                continue;
            }
            if (matchOption(t, "-D", true, joined) || matchOption(t, "--define-macro", false, joined)) {
                auto value = valueOf(joined);
                if (!value)
                    return false;
                result_.defines.push_back(std::move(*value));
                continue;
            }
            if (matchOption(t, "--std", false, joined)) {
                auto value = valueOf(joined);
                if (!value)
                    return false;
                result_.language_version = std::move(*value);
                continue;
            }
            if (matchOption(t, "-y", false, joined) || matchOption(t, "--libdir", false, joined)) {
                auto value = valueOf(joined);
                if (!value)
                    return false;
                for (auto& dir : resolveListHere(*value, location))
                    result_.library_dirs.push_back(std::move(dir));
                continue;
            }
            if (matchOption(t, "-v", false, joined) || matchOption(t, "--libfile", false, joined)) {
                auto value = valueOf(joined);
                if (!value)
                    return false;
                for (auto& file : resolveListHere(*value, location))
                    result_.library_files.push_back(std::move(file));
                continue;
            }
            if (matchOption(t, "-Y", true, joined) || matchOption(t, "--libext", false, joined)) {
                auto value = valueOf(joined);
                if (!value)
                    return false;
                result_.lib_extensions.push_back(std::move(*value));
                continue;
            }
            if (t == "-f" || t == "-F") {
                joined.reset();
                auto value = valueOf(joined);
                if (!value)
                    return false;
                if (depth + 1 > FilelistParser::MAX_RECURSION)
                    return contentError(line, "filelist nesting is deeper than " +
                                                  std::to_string(FilelistParser::MAX_RECURSION) + " levels");
                const fs::path nested = resolvePath(baseDir, *value);
                if (!parseFile(nested, t, displayPath(nested), location, *value, baseDir, depth + 1))
                    return false;
                continue;
            }
            if (t.starts_with("-") || t.starts_with("+")) {
                const auto eq = t.find('=');
                const std::string_view name =
                    eq == std::string::npos ? std::string_view(t) : std::string_view(t).substr(0, eq);
                // slang would take the next token as the value of "<option>=",
                // silently dropping a source file from the build.
                if (const auto bare = FilelistParser::emptyValueOption(t); !bare.empty())
                    return contentError(line, commoncli::emptyValueError(bare));
                if (eq != std::string::npos && kPathValueOptions.contains(name)) {
                    result_.extra_args.push_back(
                        std::string(name) + "=" +
                        joinList(resolveListHere(std::string_view(t).substr(eq + 1), location)));
                    continue;
                }
                result_.extra_args.push_back(t);
                if (eq == std::string::npos && (kValueOptions.contains(name) || kPathValueOptions.contains(name))) {
                    joined.reset();
                    auto value = valueOf(joined);
                    if (!value)
                        return false;
                    result_.extra_args.push_back(kPathValueOptions.contains(name)
                                                     ? joinList(resolveListHere(*value, location))
                                                     : std::move(*value));
                }
                continue;
            }

            // Older filelists hold one path per line and do not quote spaces.
            // When the blank-separated pieces of such a line do not all exist
            // but the whole line names a file, the line is that one path.
            size_t lineEnd = i + 1;
            while (!tokens[i].glue && lineEnd < tokens.size() && tokens[lineEnd].glue) // line starts only
                ++lineEnd;
            const auto first = tokens.begin() + static_cast<std::ptrdiff_t>(i);
            const auto last = tokens.begin() + static_cast<std::ptrdiff_t>(lineEnd);
            const bool plainLine = !tokens[i].glue && lineEnd - i > 1 &&
                                   std::all_of(first, last, [](const Token& token) { return isPlainPath(token.text); });
            if (plainLine && !std::all_of(first, last, [&](const Token& token) {
                    return looksLikeGlob(token.text) || pathExists(resolvePath(baseDir, token.text));
                })) {
                std::string whole = t;
                for (size_t k = i + 1; k < lineEnd; ++k)
                    whole += *tokens[k].glue + tokens[k].text;
                if (isFile(resolvePath(baseDir, whole)) || existsFromCwd(whole, true)) {
                    result_.source_files.push_back(resolveHere(whole, location));
                    i = lineEnd - 1;
                    continue;
                }
            }

            // A path with blanks that was split, among the plain paths of any
            // line: when this piece or the next is missing, hint at the
            // longest run of pieces from here that names something joined
            // ("my dir/a.sv" in "my dir/a.sv b.sv" or "+incdir+lib my
            // dir/a.sv"). Two ordinary paths with one missing name nothing
            // joined and get no hint.
            auto missing = [&](const Token& token) {
                return !looksLikeGlob(token.text) && !pathExists(resolvePath(baseDir, token.text));
            };
            const bool hasNext = i + 1 < tokens.size() && tokens[i + 1].glue && isPlainPath(tokens[i + 1].text);
            if (!splitHintGiven && hasNext && (missing(tokens[i]) || missing(tokens[i + 1]))) {
                if (const size_t end = splitPathEnd(tokens, i, baseDir); end > i) {
                    std::string joined = t;
                    for (size_t k = i + 1; k <= end; ++k)
                        joined += *tokens[k].glue + tokens[k].text;
                    splitHintGiven = true;
                    result_.hints.push_back("'" + joined + "' (" + location + ") was read as " +
                                            std::to_string(end - i + 1) +
                                            " paths because blanks separate filelist entries; if it is one path "
                                            "that contains spaces, quote it (\"" +
                                            joined + "\") or write each space as '\\ '");
                }
            }

            result_.source_files.push_back(resolveHere(t, location));
        }
        if (cwdOnlyPaths > 1) {
            result_.hints.push_back(std::to_string(cwdOnlyPaths - 1) + " more path(s) in " + where +
                                    " exist only relative to the current directory");
        }
        return true;
    }

private:
    FilelistResult& result_;
    std::vector<fs::path> stack_;
};

} // namespace

FilelistResult FilelistParser::parse(const fs::path& filelist_path, std::string_view option) {
    FilelistResult result;
    Parser parser(result);
    parser.parseFile(filelist_path, std::string(option), filelist_path.string(), "", filelist_path.string(), {}, 0);
    return result;
}

bool FilelistParser::takesValue(std::string_view name) {
    return kValueOptions.contains(name) || kPathValueOptions.contains(name) || kHandledValueOptions.contains(name);
}

std::string_view FilelistParser::emptyValueOption(std::string_view token) {
    if (!token.starts_with('-') || !token.ends_with('='))
        return {};
    const auto name = token.substr(0, token.find('='));
    return name.size() + 1 == token.size() && takesValue(name) ? name : std::string_view{};
}

FilelistResult FilelistParser::parseString(const std::string& content, const fs::path& base_dir) {
    FilelistResult result;
    Parser parser(result);
    std::error_code ec;
    const auto dir = fs::absolute(base_dir, ec);
    parser.parseContent(content, ec ? base_dir : dir, "-f", "<filelist>", 0);
    return result;
}

} // namespace sv_cdccheck
