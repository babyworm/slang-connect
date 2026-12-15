#include "sv-cdccheck/sdc_parser.h"
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <regex>
#include <string_view>
#include <utility>
#include <unordered_set>

namespace sv_cdccheck {

namespace {

bool isSelector(std::string_view token, std::string_view command) {
    return token.starts_with(command) && token.ends_with(']') && token.size() > command.size() &&
           std::isspace(static_cast<unsigned char>(token[command.size()]));
}

std::string selectorKind(const std::string& token) {
    for (const char* kind : {"ports", "pins", "nets"}) {
        if (isSelector(token, std::string("[get_") + kind))
            return kind;
    }
    return {};
}

// Only literal numeric selects are part of a clock name. Never expand
// wildcards or evaluate Tcl to turn a partial group into an exception.
bool literalClockName(std::string_view name) {
    if (name.empty() || name.starts_with('-') || name.starts_with('[') ||
        name.find_first_of("*?$ {};\\\t\r\n\"") != std::string_view::npos)
        return false;
    for (size_t i = 0; i < name.size(); ++i) {
        if (name[i] == ']')
            return false;
        if (name[i] != '[')
            continue;
        const auto end = name.find_first_not_of("0123456789", i + 1);
        if (end == std::string_view::npos || end == i + 1 || name[end] != ']')
            return false;
        i = end;
    }
    return true;
}

std::optional<double> parsePositiveNumber(const std::string& text, bool allowZero = false) {
    try {
        size_t parsed = 0;
        const double value = std::stod(text, &parsed);
        if (parsed != text.size() || !std::isfinite(value) || value < 0 || (!allowZero && value == 0))
            return std::nullopt;
        return value;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::optional<int> parsePositiveInt(const std::string& text) {
    try {
        size_t parsed = 0;
        const int value = std::stoi(text, &parsed);
        if (parsed != text.size() || value <= 0)
            return std::nullopt;
        return value;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

} // namespace

SdcConstraints SdcParser::parse(const std::filesystem::path& sdc_path) {
    SdcConstraints result;
    std::ifstream file(sdc_path, std::ios::binary);
    if (!file.is_open()) {
        result.error = "cannot open file";
        return result;
    }
    std::stringstream content;
    content << file.rdbuf();
    if (file.bad()) {
        result.error = "cannot read file";
        return result;
    }

    // Commands the CDC flow does not use are reported once per name, at the
    // first line where they appear, so a typo or a dropped constraint is visible.
    std::vector<std::pair<std::string, std::pair<size_t, size_t>>> unsupported;
    for (const auto& [line, command] : splitCommands(content.str())) {
        auto tokens = tokenize(command);
        if (tokens.empty()) continue;

        std::vector<std::string> problems;
        if (tokens[0] == "create_clock") {
            auto def = parseCreateClock(tokens, problems);
            def.line = line;
            if (!def.name.empty())
                result.clocks.push_back(std::move(def));
        } else if (tokens[0] == "create_generated_clock") {
            auto def = parseGeneratedClock(tokens, problems);
            def.line = line;
            if (!def.name.empty())
                result.generated_clocks.push_back(std::move(def));
        } else if (tokens[0] == "set_clock_groups") {
            if (auto group = parseClockGroups(tokens))
                result.clock_groups.push_back(*group);
            else
                ++result.skipped_clock_groups;
        } else if (tokens[0] == "set_false_path") {
            result.false_paths.push_back(parseSetFalsePath(tokens));
        } else if (tokens[0] == "set_max_delay") {
            if (auto maxDelay = parseSetMaxDelay(tokens))
                result.max_delays.push_back(*maxDelay);
            else
                ++result.skipped_max_delays;
        } else {
            auto it = std::find_if(unsupported.begin(), unsupported.end(),
                                   [&](const auto& entry) { return entry.first == tokens[0]; });
            if (it == unsupported.end())
                unsupported.push_back({tokens[0], {line, 1}});
            else
                ++it->second.second;
        }
        for (auto& problem : problems)
            result.warnings.push_back({line, std::move(problem)});
    }
    for (const auto& [name, where] : unsupported) {
        std::string message = "unsupported SDC command '" + name + "' ignored";
        if (where.second > 1)
            message += " (" + std::to_string(where.second) + " occurrences)";
        result.warnings.push_back({where.first, std::move(message)});
    }
    std::stable_sort(result.warnings.begin(), result.warnings.end(),
                     [](const SdcDiagnostic& a, const SdcDiagnostic& b) { return a.line < b.line; });
    return result;
}

SdcConstraints SdcParser::parseSgdc(const std::filesystem::path& path, const std::string& top) {
    SdcConstraints result;
    result.sgdc = true;
    std::ifstream file(path, std::ios::binary);
    std::ostringstream text;
    if (!file.is_open()) {
        result.error = "cannot open file";
        return result;
    }
    text << file.rdbuf();
    if (file.bad()) {
        result.error = "cannot read file";
        return result;
    }

    // Only an explicit domain can group distinct physical clocks. Never
    // turn a partially parsed clock declaration into a CDC exemption.
    std::unordered_set<std::string> targets, tags, names;
    std::vector<size_t> groupLines;
    auto unquote = [](const std::string& word) {
        return word.size() >= 2 && word.front() == '"' && word.back() == '"' ? word.substr(1, word.size() - 2) : word;
    };
    static const std::regex literal(R"([a-zA-Z_][a-zA-Z_0-9$]*(\[[0-9]+\])*(\.[a-zA-Z_][a-zA-Z_0-9$]*(\[[0-9]+\])*)*)");
    for (const auto& [line, cmd] : splitCommands(text.str())) {
        const auto words = tokenize(cmd);
        if (words.empty())
            continue;
        auto fail = [&](const std::string& what) { result.error = "line " + std::to_string(line) + ": " + what; };
        if (words[0] == "current_design") {
            if (words.size() != 2 || unquote(words[1]) != top) {
                fail("current_design must match --top " + top);
                break;
            }
            continue;
        }
        if (words[0] == "sg_clock_group") {
            SdcClockGroup group{SdcClockGroup::Type::Asynchronous};
            group.groups.resize(2);
            bool async = false;
            for (size_t i = 1; i < words.size(); ++i) {
                const auto& option = words[i];
                if (option == "-asynchronous" && !async) {
                    async = true;
                    continue;
                }
                if ((option != "-group1" && option != "-group2") || i + 1 == words.size()) {
                    fail("expected sg_clock_group [-asynchronous] -group1 tags -group2 tags");
                    break;
                }
                auto& side = group.groups[option == "-group1" ? 0 : 1];
                bool generated = false;
                const auto value = unquote(words[++i]);
                auto list = parseClockGroupNames(value, generated);
                if (!side.empty() || !list || value.starts_with('[')) {
                    fail("invalid or repeated " + option);
                    break;
                }
                side = std::move(*list);
            }
            if (!result.error.empty())
                break;
            if (group.groups[0].empty() || group.groups[1].empty()) {
                fail("sg_clock_group needs two nonempty groups");
                break;
            }
            groupLines.push_back(line);
            result.clock_groups.push_back(std::move(group));
            continue;
        }
        if (words[0] != "clock") {
            result.warnings.push_back({line, "unsupported SGDC command '" + words[0] + "' ignored"});
            continue;
        }
        SdcClockDef def;
        std::string tag;
        def.line = line;
        for (size_t i = 1; i < words.size(); i += 2) {
            const auto& option = words[i];
            if (i + 1 == words.size()) {
                fail("missing value for " + option);
                break;
            }
            const auto value = unquote(words[i + 1]);
            if (option == "-name" && def.name.empty()) {
                def.name = value;
                std::replace(def.name.begin(), def.name.end(), '/', '.');
                if (def.name.starts_with(top + "."))
                    def.name.erase(0, top.size() + 1);
                if (!std::regex_match(def.name, literal))
                    fail("expected a literal clock signal");
            } else if (option == "-tag" && tag.empty() && std::regex_match(value, literal)) {
                tag = value;
            } else if (option == "-domain" && def.sgdc_domain.empty() && std::regex_match(value, literal)) {
                def.sgdc_domain = value;
            } else if (option == "-edge" && !def.sgdc_edges && value.starts_with('{') && value.ends_with('}')) {
                std::istringstream pair(value.substr(1, value.size() - 2));
                std::string rise, fall, extra;
                pair >> rise >> fall;
                auto first = parsePositiveNumber(unquote(rise), true);
                auto second = parsePositiveNumber(unquote(fall));
                if (!first || !second || *first >= *second || pair >> extra)
                    fail("expected -edge {rise fall} with 0 <= rise < fall");
                else
                    def.sgdc_edges.emplace(*first, *second);
            } else if (option == "-period" && !def.period) {
                def.period = parsePositiveNumber(value);
                if (!def.period)
                    fail("clock period must be finite and positive");
            } else {
                fail("invalid, unsupported or repeated clock option " + option);
            }
            if (!result.error.empty())
                break;
        }
        if (!result.error.empty())
            break;
        if (def.name.empty() || !targets.insert(def.name).second) {
            fail("missing or duplicate clock -name " + def.name);
            break;
        }
        if (def.period && def.sgdc_edges && def.sgdc_edges->second >= *def.period) {
            fail("falling edge must precede the next period");
            break;
        }
        def.target = def.name;
        def.target_kind = def.name.find('.') == std::string::npos ? "ports" : "pins";
        if (!tag.empty()) {
            tags.insert(tag);
            def.name = tag;
        }
        if (!names.insert(def.name).second) {
            fail("duplicate clock name or tag " + def.name);
            break;
        }
        result.clocks.push_back(std::move(def));
    }
    // Declarations may follow their groups. An invalid pair must never
    // silently fall back to a common -domain and hide a crossing.
    for (size_t i = 0; result.error.empty() && i < result.clock_groups.size(); ++i) {
        std::unordered_set<std::string> seen;
        for (const auto& side : result.clock_groups[i].groups) {
            for (const auto& tag : side) {
                if (!tags.contains(tag) || !seen.insert(tag).second) {
                    result.error = "line " + std::to_string(groupLines[i]) + ": unknown or repeated clock tag " + tag;
                    return result;
                }
            }
        }
    }
    if (result.error.empty() && result.clocks.empty())
        result.error = "no SGDC clock declarations";
    return result;
}

std::vector<std::pair<size_t, std::string>> SdcParser::splitCommands(const std::string& text) {
    std::string content = text;
    if (content.starts_with("\xEF\xBB\xBF"))
        content.erase(0, 3); // UTF-8 BOM written by some Windows editors

    std::vector<std::pair<size_t, std::string>> result;

    // Split one logical line on top-level ';' (the Tcl command separator).
    // Brackets, braces, and quotes keep their contents together.
    auto flush = [&](const std::string& logical, size_t line) {
        int brackets = 0;
        int braces = 0;
        bool quoted = false;
        std::string current;
        auto push = [&]() {
            const auto first = current.find_first_not_of(" \t\r");
            if (first != std::string::npos) {
                const auto last = current.find_last_not_of(" \t\r");
                result.emplace_back(line, current.substr(first, last - first + 1));
            }
            current.clear();
        };
        for (char c : logical) {
            if (c == '"' && brackets == 0 && braces == 0)
                quoted = !quoted;
            else if (!quoted && c == '[')
                ++brackets;
            else if (!quoted && c == ']' && brackets > 0)
                --brackets;
            else if (!quoted && c == '{')
                ++braces;
            else if (!quoted && c == '}' && braces > 0)
                --braces;
            if (c == ';' && !quoted && brackets == 0 && braces == 0) {
                push();
                continue;
            }
            current += c;
        }
        push();
    };

    std::istringstream stream(content);
    std::string raw;
    std::string accumulated;
    size_t accumulatedLine = 0;
    size_t lineNumber = 0;
    while (std::getline(stream, raw)) {
        ++lineNumber;
        // Strip comments (# to end of line, but not inside brackets). This
        // also covers the Tcl end-of-line form "cmd ;# comment".
        {
            size_t comment_pos = std::string::npos;
            int brackets = 0;
            for (size_t i = 0; i < raw.size(); ++i) {
                if (raw[i] == '[') brackets++;
                else if (raw[i] == ']' && brackets > 0) brackets--;
                else if (raw[i] == '#' && brackets == 0) {
                    comment_pos = i;
                    break;
                }
            }
            if (comment_pos != std::string::npos)
                raw = raw.substr(0, comment_pos);
        }

        // Trim trailing whitespace (including CR from CRLF files)
        while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back())))
            raw.pop_back();

        if (accumulated.empty())
            accumulatedLine = lineNumber;

        // Handle backslash continuation
        if (!raw.empty() && raw.back() == '\\') {
            raw.pop_back();
            accumulated += raw + " ";
            continue;
        }

        accumulated += raw;
        flush(accumulated, accumulatedLine);
        accumulated.clear();
    }
    if (!accumulated.empty())
        flush(accumulated, accumulatedLine);
    return result;
}

std::vector<std::string> SdcParser::tokenize(const std::string& line) {
    std::vector<std::string> tokens;
    std::string current;
    int bracket_depth = 0;
    int brace_depth = 0;

    for (size_t i = 0; i < line.size(); i++) {
        char c = line[i];
        if (c == '[') bracket_depth++;
        if (c == ']' && bracket_depth > 0) bracket_depth--;
        if (c == '{') brace_depth++;
        if (c == '}' && brace_depth > 0) brace_depth--;

        if (std::isspace(static_cast<unsigned char>(c)) && bracket_depth == 0 && brace_depth == 0) {
            if (!current.empty()) {
                tokens.push_back(current);
                current.clear();
            }
        } else {
            current += c;
        }
    }
    if (!current.empty())
        tokens.push_back(current);

    return tokens;
}

SdcClockDef SdcParser::parseCreateClock(const std::vector<std::string>& tokens, std::vector<std::string>& problems) {
    SdcClockDef def;
    bool periodGiven = false;
    for (size_t i = 1; i < tokens.size(); i++) {
        if (tokens[i] == "-name" && i + 1 < tokens.size()) {
            def.name = tokens[++i];
        } else if (tokens[i] == "-period") {
            periodGiven = true;
            if (i + 1 >= tokens.size()) {
                problems.push_back("create_clock -period has no value");
                break;
            }
            const auto& value = tokens[++i];
            def.period = parsePositiveNumber(value);
            if (!def.period)
                problems.push_back("create_clock -period '" + value + "' is not a positive number");
        } else if (tokens[i] == "-waveform" || tokens[i] == "-comment") {
            ++i; // value not used by CDC analysis
        } else if (!selectorKind(tokens[i]).empty()) {
            def.target_kind = selectorKind(tokens[i]);
            def.target = extractTarget(tokens[i]);
        }
    }
    // SDC names a clock after its first source object when -name is omitted.
    if (def.name.empty())
        def.name = def.target;
    if (def.name.empty())
        problems.push_back("create_clock has neither -name nor a source object; ignored");
    else if (!periodGiven)
        problems.push_back("create_clock '" + def.name + "' has no -period");
    return def;
}

SdcGeneratedClockDef SdcParser::parseGeneratedClock(const std::vector<std::string>& tokens,
                                                    std::vector<std::string>& problems) {
    SdcGeneratedClockDef def;
    bool invalid = false;
    std::unordered_set<std::string> seen;
    for (size_t i = 1; i < tokens.size(); i++) {
        const auto& key = tokens[i];
        if (key == "-source" || key == "-divide_by" || key == "-multiply_by") {
            if (!seen.insert(key).second || i + 1 == tokens.size()) {
                invalid = true;
                problems.push_back("missing value or repeated create_generated_clock " + key);
            }
        }
        if (tokens[i] == "-name" && i + 1 < tokens.size()) {
            def.name = tokens[++i];
        } else if (tokens[i] == "-source" && i + 1 < tokens.size()) {
            const auto& source = tokens[++i];
            def.source_kind = isSelector(source, "[get_clocks") ? "clocks" : selectorKind(source);
            def.source_clock = extractTarget(source);
        } else if ((tokens[i] == "-divide_by" || tokens[i] == "-multiply_by") && i + 1 < tokens.size()) {
            const std::string option = tokens[i];
            const auto& value = tokens[++i];
            if (const auto ratio = parsePositiveInt(value))
                (option == "-divide_by" ? def.divide_by : def.multiply_by) = *ratio;
            else {
                invalid = true;
                problems.push_back("create_generated_clock " + option + " '" + value + "' is not a positive integer");
            }
        } else if (tokens[i] == "-invert") {
            def.invert = true;
        } else if (tokens[i] == "-edges" || tokens[i] == "-edge_shift" || tokens[i] == "-master_clock") {
            invalid = true;
            problems.push_back("unsupported create_generated_clock " + tokens[i] + ", master and period unresolved");
            ++i;
        } else if (tokens[i] == "-duty_cycle" || tokens[i] == "-comment") {
            ++i; // value not used by CDC analysis
        } else if (tokens[i].starts_with("[get_")) {
            def.target_kind = selectorKind(tokens[i]);
            def.target = extractTarget(tokens[i]);
        }
    }
    if (invalid)
        def.divide_by = 0;
    if (def.name.empty())
        def.name = def.target;
    if (def.name.empty())
        problems.push_back("create_generated_clock has neither -name nor a source object; ignored");
    else if (def.source_clock.empty())
        problems.push_back("create_generated_clock '" + def.name + "' has no -source");
    return def;
}

std::optional<SdcClockGroup> SdcParser::parseClockGroups(const std::vector<std::string>& tokens) {
    SdcClockGroup group;
    group.type = SdcClockGroup::Type::Asynchronous; // default
    bool relationshipGiven = false;

    for (size_t i = 1; i < tokens.size(); i++) {
        if (tokens[i] == "-asynchronous" || tokens[i] == "-physically_exclusive" ||
            tokens[i] == "-logically_exclusive") {
            if (relationshipGiven)
                return std::nullopt;
            relationshipGiven = true;
        }
        if (tokens[i] == "-asynchronous") {
            group.type = SdcClockGroup::Type::Asynchronous;
        } else if (tokens[i] == "-physically_exclusive") {
            group.type = SdcClockGroup::Type::Exclusive;
        } else if (tokens[i] == "-logically_exclusive") {
            group.type = SdcClockGroup::Type::LogicallyExclusive;
        } else if (tokens[i] == "-group") {
            if (i + 1 >= tokens.size())
                return std::nullopt;
            bool includeGenerated = false;
            auto names = parseClockGroupNames(tokens[++i], includeGenerated);
            if (!names)
                return std::nullopt;
            group.groups.push_back(std::move(*names));
            group.include_generated.push_back(includeGenerated);
        } else if (tokens[i] == "-name" && i + 1 < tokens.size()) {
            ++i;
        } else {
            return std::nullopt;
        }
    }
    if (group.groups.empty())
        return std::nullopt;
    return group;
}

std::string SdcParser::extractTarget(const std::string& tcl_expr) {
    // [get_ports sys_clk] → "sys_clk"
    // [get_clocks {sys_clk}] → "sys_clk" (one braced name only)
    // [get_pins u_div/clk_out] → "u_div/clk_out"
    static const std::regex re(R"(\[get_(?:ports|pins|nets|clocks)\s+(\S+)\s*\])");
    std::smatch match;
    if (std::regex_match(tcl_expr, match, re)) {
        std::string target = match[1].str();
        if (target.size() > 2 && target.front() == '{' && target.back() == '}' &&
            target.find_first_of(" \t\r\n", 1) == std::string::npos)
            return target.substr(1, target.size() - 2);
        return target;
    }
    return tcl_expr;
}

std::optional<std::vector<std::string>> SdcParser::parseClockGroupNames(const std::string& selector,
                                                                        bool& includeGenerated) {
    std::string inner = selector;
    includeGenerated = false;
    constexpr std::string_view getClocks = "[get_clocks";
    if (isSelector(inner, getClocks)) {
        inner = inner.substr(getClocks.size(), inner.size() - getClocks.size() - 1);
        const auto first = inner.find_first_not_of(" \t");
        if (first == std::string::npos)
            return std::nullopt;
        const auto last = inner.find_last_not_of(" \t");
        inner = inner.substr(first, last - first + 1);
        constexpr std::string_view includeOption = "-include_generated_clocks";
        if (inner.starts_with(includeOption)) {
            if (inner.size() <= includeOption.size() ||
                !std::isspace(static_cast<unsigned char>(inner[includeOption.size()])))
                return std::nullopt;
            inner = inner.substr(includeOption.size() + 1);
            const auto nameStart = inner.find_first_not_of(" \t");
            if (nameStart == std::string::npos)
                return std::nullopt;
            inner.erase(0, nameStart);
            includeGenerated = true;
        }
    }

    const bool braced = inner.size() >= 2 && inner.front() == '{' && inner.back() == '}';
    if (braced) {
        inner = inner.substr(1, inner.size() - 2);
    } else if (inner.empty() || inner.front() == '{' || inner.back() == '}' ||
               inner.find_first_of(" \t") != std::string::npos) {
        return std::nullopt;
    }
    std::vector<std::string> result;
    std::istringstream iss(inner);
    std::string token;
    while (iss >> token) {
        if (!literalClockName(token))
            return std::nullopt;
        result.push_back(token);
    }
    if (result.empty())
        return std::nullopt;
    return result;
}

SdcFalsePath SdcParser::parseSetFalsePath(const std::vector<std::string>& tokens) {
    SdcFalsePath fp;
    bool exact = true;
    for (size_t i = 1; i < tokens.size(); ++i) {
        if ((tokens[i] != "-from" && tokens[i] != "-to") || i + 1 == tokens.size()) {
            exact = false;
            continue;
        }
        auto& name = tokens[i] == "-from" ? fp.from : fp.to;
        const auto& target = tokens[++i];
        if (!name.empty() || !isSelector(target, "[get_clocks"))
            exact = false;
        name = extractTarget(target);
    }
    fp.clock_to_clock = exact && literalClockName(fp.from) && literalClockName(fp.to);
    return fp;
}

std::optional<SdcMaxDelay> SdcParser::parseSetMaxDelay(const std::vector<std::string>& tokens) {
    SdcMaxDelay md;
    bool haveDelay = false;
    bool haveFrom = false;
    bool haveTo = false;
    auto clockName = [&](const std::string& selector) -> std::optional<std::string> {
        if (!isSelector(selector, "[get_clocks"))
            return std::nullopt;
        auto name = extractTarget(selector);
        if (!literalClockName(name))
            return std::nullopt;
        return name;
    };
    for (size_t i = 1; i < tokens.size(); i++) {
        if (tokens[i] == "-from") {
            if (haveFrom || i + 1 >= tokens.size())
                return std::nullopt;
            auto name = clockName(tokens[++i]);
            if (!name)
                return std::nullopt;
            md.from = std::move(*name);
            haveFrom = true;
        } else if (tokens[i] == "-to") {
            if (haveTo || i + 1 >= tokens.size())
                return std::nullopt;
            auto name = clockName(tokens[++i]);
            if (!name)
                return std::nullopt;
            md.to = std::move(*name);
            haveTo = true;
        } else if (tokens[i] == "-datapath_only") {
            if (md.datapath_only)
                return std::nullopt;
            md.datapath_only = true;
        } else if (!tokens[i].empty() && tokens[i].front() != '-') {
            if (haveDelay)
                return std::nullopt;
            try {
                size_t parsed = 0;
                md.delay = std::stod(tokens[i], &parsed);
                if (parsed != tokens[i].size() || !std::isfinite(md.delay) || md.delay <= 0)
                    return std::nullopt;
            } catch (const std::exception&) {
                return std::nullopt;
            }
            haveDelay = true;
        } else {
            return std::nullopt;
        }
    }
    if (!haveDelay || !haveFrom || !haveTo)
        return std::nullopt;
    return md;
}

} // namespace sv_cdccheck
