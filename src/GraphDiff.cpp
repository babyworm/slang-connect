#include "GraphDiff.h"

#include "ConventionChecker.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>

#include <yaml-cpp/yaml.h>

namespace connect {

namespace {

using Key = std::pair<std::string, std::string>;

// Strip width annotations like [31:0] from the port name portion only.
// Preserves generate indices in the path: top.genblk[3].u_bus.o_data[31:0]
// → top.genblk[3].u_bus.o_data
std::string stripWidth(const std::string& s) {
    auto lastDot = s.rfind('.');
    if (lastDot == std::string::npos) {
        // No dot — strip any trailing [...]
        auto pos = s.find('[');
        return (pos != std::string::npos) ? s.substr(0, pos) : s;
    }
    // Only strip [ from the portion after the last dot (port name)
    auto pos = s.find('[', lastDot);
    return (pos != std::string::npos) ? s.substr(0, pos) : s;
}

[[noreturn]] void badBaseline(const std::string& path, const std::string& why) {
    throw std::runtime_error("--diff '" + path + "': " + why);
}

std::string scalarOr(const YAML::Node& node, const char* key, const std::string& path, const std::string& what) {
    const auto value = node[key];
    if (!value)
        return {};
    if (!value.IsScalar())
        badBaseline(path, "a non-scalar '" + std::string(key) + "' in " + what);
    return value.as<std::string>();
}

std::string endpoint(const YAML::Node& node, const char* key, const std::string& path, const std::string& what) {
    const auto value = node[key];
    if (!value)
        return {};
    if (!value.IsMap())
        badBaseline(path, "a malformed '" + std::string(key) + "' endpoint in " + what);
    const auto instance = scalarOr(value, "instance", path, what);
    const auto port = scalarOr(value, "port", path, what);
    return instance.empty() ? port : instance + "." + port;
}

std::string lineSuffix(uint32_t line) {
    return ":" + std::to_string(line);
}

// Path components without ".", ".." or the root, so the same file named
// from two working directories ("a.sv", "../a.sv", "/work/a.sv") has a
// common tail while "rtl/x/a.sv" and "rtl/y/a.sv" do not.
std::vector<std::string> pathTail(const std::string& path) {
    std::vector<std::string> parts;
    for (const auto& part : std::filesystem::path(path).lexically_normal()) {
        auto name = part.generic_string();
        if (name.empty() || name == "." || name == ".." || name == "/")
            continue;
        parts.push_back(std::move(name));
    }
    return parts;
}

bool sameFileTail(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    if (a.empty() || b.empty())
        return false;
    const auto n = std::min(a.size(), b.size());
    return std::equal(a.end() - static_cast<std::ptrdiff_t>(n), a.end(), b.end() - static_cast<std::ptrdiff_t>(n));
}

// Source-text rules repeat the locator at the start of their message
// ("a.sv:13: line length ..." / "a.sv: 3 modules ..."); drop that echo so
// a moved finding keeps the same message.
std::string messageWithoutLocator(const DiffIssue& issue) {
    const auto file = issue.line ? issue.port.substr(0, issue.port.size() - lineSuffix(issue.line).size()) : issue.port;
    for (const auto& echo : {issue.port + ": ", file + ": "})
        if (issue.detail.starts_with(echo))
            return issue.detail.substr(echo.size());
    return issue.detail;
}

// A report-format 1.0 baseline has no rule_id on built-in CONVENTION
// findings. In the legacy pass such a baseline finding pairs with a current
// built-in one (never a --user-rules finding) with the same detail, which
// built-in rules kept across versions; `isCurrent` says which side.
bool legacyRuleIdCandidate(const DiffIssue& issue, bool isCurrent) {
    if (issue.type != "CONVENTION")
        return false;
    if (!isCurrent)
        return issue.ruleId.empty();
    const auto& builtIn = conventionRuleIds();
    return std::find(builtIn.begin(), builtIn.end(), issue.ruleId) != builtIn.end();
}

int64_t ordinal(std::string_view text) {
    uint32_t value = 0;
    const auto end = text.data() + text.size();
    const auto [pos, error] = std::from_chars(text.data(), end, value);
    return error == std::errc{} && pos == end ? static_cast<int64_t>(value) : -1;
}

// Older reports only recorded ordinal ranges in the checker's message.
// Keep the original port-only matching for unrecognized wording.
std::vector<BitRange> legacyUndrivenBits(const DiffIssue& issue) {
    std::string_view text = issue.detail;
    if (!text.starts_with(issue.port))
        return {};
    text.remove_prefix(issue.port.size());
    constexpr std::string_view partial = " — no driver for bits ";
    constexpr std::string_view whole = " — no driver (will propagate X)";
    if (text.starts_with(partial))
        text.remove_prefix(partial.size());
    else if (text.ends_with(whole)) {
        text.remove_suffix(whole.size());
        if (text.empty())
            return {{0, 0}};
    } else
        return {};

    std::vector<BitRange> ranges;
    while (!text.empty()) {
        const auto end = text.find(']');
        if (!text.starts_with('[') || end == std::string_view::npos)
            return {};
        const auto bits = text.substr(1, end - 1);
        const auto colon = bits.find(':');
        const auto high = ordinal(bits.substr(0, colon));
        const auto low = colon == std::string_view::npos ? high : ordinal(bits.substr(colon + 1));
        if (low < 0 || high < low)
            return {};
        ranges.push_back({low, high});
        text.remove_prefix(end + 1);
        if (text.empty())
            break;
        if (!text.starts_with(", ") || text.size() <= 2)
            return {};
        text.remove_prefix(2);
    }
    return ranges;
}

std::vector<BitRange> readUndrivenBits(const YAML::Node& node, const DiffIssue& issue, const std::string& path) {
    const auto ranges = node["undriven_bits"];
    if (!ranges)
        return legacyUndrivenBits(issue);
    if (!ranges.IsSequence() || !ranges.size())
        badBaseline(path, "expected a nonempty 'undriven_bits' array");
    std::vector<BitRange> result;
    for (const auto& item : ranges) {
        if (!item.IsMap())
            badBaseline(path, "malformed 'undriven_bits' entry");
        const auto low = ordinal(scalarOr(item, "low", path, "undriven_bits"));
        const auto high = ordinal(scalarOr(item, "high", path, "undriven_bits"));
        if (low < 0 || high < low)
            badBaseline(path, "invalid 'undriven_bits' bounds");
        result.push_back({low, high});
    }
    return result;
}

// A smaller gap is no regression. Any newly undriven bit, even in a
// same-width gap that moved, leaves the old and new issues unpaired.
bool addsUndrivenBits(std::vector<BitRange> previous, const std::vector<BitRange>& current) {
    if (previous.empty() || current.empty())
        return false;
    mergeBitRanges(previous);
    for (const auto& range : current) {
        const auto it = std::ranges::lower_bound(previous, range.low, {}, &BitRange::high);
        if (it == previous.end() || it->low > range.low || it->high < range.high)
            return true;
    }
    return false;
}

struct Matcher {
    const std::vector<DiffIssue>& baseline;
    const std::vector<DiffIssue>& current;
    std::vector<bool> baseUsed = std::vector<bool>(baseline.size(), false);
    std::vector<bool> currUsed = std::vector<bool>(current.size(), false);

    // Port-anchored findings: same `key()`, exact detail first so
    // duplicates on one port are paired precisely. With `legacyRuleId`,
    // only a 1.0 baseline's rule-less CONVENTION findings, by key without
    // rule id and with the same detail only.
    void pairByKey(bool legacyRuleId) {
        auto keyOf = [&](const DiffIssue& issue) {
            if (!legacyRuleId)
                return issue.key();
            auto ruleless = issue;
            ruleless.ruleId.clear();
            return ruleless.key();
        };
        std::multimap<std::string, size_t> baseByKey;
        for (size_t b = 0; b < baseline.size(); ++b)
            if (!baseline[b].fileAnchored() && (!legacyRuleId || legacyRuleIdCandidate(baseline[b], false)))
                baseByKey.emplace(baseline[b].key(), b);
        for (bool requireSameDetail : {true, false}) {
            if (legacyRuleId && !requireSameDetail)
                break;
            for (size_t c = 0; c < current.size(); ++c) {
                if (currUsed[c] || current[c].fileAnchored() ||
                    (legacyRuleId && !legacyRuleIdCandidate(current[c], true)))
                    continue;
                auto [first, last] = baseByKey.equal_range(keyOf(current[c]));
                for (auto it = first; it != last; ++it) {
                    const size_t b = it->second;
                    if (baseUsed[b] || (requireSameDetail && baseline[b].detail != current[c].detail))
                        continue;
                    if (addsUndrivenBits(baseline[b].undrivenBits, current[c].undrivenBits))
                        continue;
                    baseUsed[b] = true;
                    currUsed[c] = true;
                    break;
                }
            }
        }
    }

    // Source-text findings: same type, rule id, message and file (path
    // tail), nearest line first, so inserting lines or running from
    // another directory changes nothing and a finding added next to old
    // ones is the one reported as new. `legacyRuleId` as in pairByKey.
    void pairBySourceText(bool legacyRuleId) {
        struct Anchor {
            size_t index;
            uint32_t line;
            std::vector<std::string> tail;
        };
        // group key -> (current anchors, baseline anchors)
        std::map<std::string, std::pair<std::vector<Anchor>, std::vector<Anchor>>> groups;
        auto add = [&](const DiffIssue& issue, size_t index, bool isCurrent) {
            auto tail = pathTail(issue.file);
            if (tail.empty() || (legacyRuleId && !legacyRuleIdCandidate(issue, isCurrent)))
                return;
            const auto key = issue.type + '|' + issue.severity + '|' + (legacyRuleId ? "" : issue.ruleId) + '|' +
                             tail.back() + '|' + messageWithoutLocator(issue);
            auto& side = isCurrent ? groups[key].first : groups[key].second;
            side.push_back({index, issue.line, std::move(tail)});
        };
        for (size_t c = 0; c < current.size(); ++c)
            if (!currUsed[c] && current[c].fileAnchored())
                add(current[c], c, true);
        for (size_t b = 0; b < baseline.size(); ++b)
            if (!baseUsed[b] && baseline[b].fileAnchored())
                add(baseline[b], b, false);

        // Above this many candidate pairs a group is paired in line order
        // only: the same number of matches, without the quadratic list.
        constexpr size_t kMaxNearestPairs = size_t{1} << 18;
        for (auto& [key, sides] : groups) {
            auto& [cur, base] = sides;
            if (cur.empty() || base.empty())
                continue;
            auto byLine = [](const Anchor& x, const Anchor& y) { return x.line < y.line; };
            std::stable_sort(cur.begin(), cur.end(), byLine);
            std::stable_sort(base.begin(), base.end(), byLine);
            auto take = [&](const Anchor& c, const Anchor& b) {
                if (currUsed[c.index] || baseUsed[b.index] || !sameFileTail(c.tail, b.tail))
                    return false;
                currUsed[c.index] = true;
                baseUsed[b.index] = true;
                return true;
            };
            if (cur.size() * base.size() <= kMaxNearestPairs) {
                std::vector<std::tuple<uint32_t, size_t, size_t>> pairs;
                for (size_t c = 0; c < cur.size(); ++c)
                    for (size_t b = 0; b < base.size(); ++b)
                        pairs.emplace_back(
                            cur[c].line > base[b].line ? cur[c].line - base[b].line : base[b].line - cur[c].line, c, b);
                std::sort(pairs.begin(), pairs.end());
                for (const auto& [distance, c, b] : pairs)
                    take(cur[c], base[b]);
            }
            for (const auto& c : cur)
                for (const auto& b : base)
                    if (take(c, b))
                        break;
        }
    }
};

void diffIssues(const std::vector<DiffIssue>& baseline, const std::vector<DiffIssue>& current, DiffResult& result) {
    Matcher matcher{baseline, current};
    for (bool legacyRuleId : {false, true}) {
        matcher.pairByKey(legacyRuleId);
        matcher.pairBySourceText(legacyRuleId);
    }
    for (size_t c = 0; c < current.size(); ++c)
        if (!matcher.currUsed[c])
            result.issuesAdded.push_back(current[c]);
    for (size_t b = 0; b < baseline.size(); ++b)
        if (!matcher.baseUsed[b])
            result.issuesResolved.push_back(baseline[b]);
}

} // anonymous namespace

std::string DiffIssue::key() const {
    return type + '|' + severity + '|' + ruleId + '|' + port + '|' + source + '|' + dest;
}

DiffConnection diffConnection(const std::string& source, const std::string& dest, std::string status,
                              const std::string& sourceBits, const std::string& destBits) {
    DiffConnection c{stripWidth(source), stripWidth(dest), std::move(status), {}};
    auto side = [](const std::string& text, size_t pathSize, const std::string& bits) {
        auto range = pathSize < text.size() ? text.substr(pathSize) : std::string("1 bit");
        return bits.empty() ? range : range + " bits " + bits;
    };
    c.widths = side(source, c.source.size(), sourceBits) + " -> " + side(dest, c.dest.size(), destBits);
    return c;
}

bool DiffIssue::fileAnchored() const {
    if (file.empty())
        return false;
    if (line == 0)
        return port == file || sameFileTail(pathTail(port), pathTail(file));
    const auto suffix = lineSuffix(line);
    return port.size() > suffix.size() && port.ends_with(suffix);
}

DiffResult computeDiff(const DiffInput& baseline, const DiffInput& current) {
    DiffResult result;

    // (source, dest) -> status (last row wins) and the widths of all its
    // rows, so partial rows compare as a set, whatever their order.
    struct Pair {
        std::string status;
        std::set<std::string> widths;
    };
    auto index = [](const std::vector<DiffConnection>& connections) {
        std::map<Key, Pair> pairs;
        for (const auto& c : connections) {
            auto& pair = pairs[{c.source, c.dest}];
            pair.status = c.status;
            pair.widths.insert(c.widths);
        }
        return pairs;
    };
    auto joined = [](const std::set<std::string>& widths) {
        std::string text;
        for (const auto& w : widths)
            text += (text.empty() ? "" : ", ") + w;
        return text;
    };
    const auto baseMap = index(baseline.connections);
    const auto currMap = index(current.connections);

    // Find added and changed (once per source/dest pair)
    std::set<Key> reported;
    for (const auto& c : current.connections) {
        Key key{c.source, c.dest};
        auto it = baseMap.find(key);
        if (it == baseMap.end()) {
            result.added.push_back(c);
            continue;
        }
        const auto& was = it->second;
        const auto& now = currMap.at(key);
        if ((was.status != now.status || was.widths != now.widths) && reported.insert(key).second)
            result.changed.push_back(
                {c.source, c.dest, was.status, now.status, joined(was.widths), joined(now.widths)});
    }

    // Find removed
    for (const auto& c : baseline.connections) {
        Key key{c.source, c.dest};
        if (currMap.find(key) == currMap.end()) {
            result.removed.push_back(c);
        }
    }

    diffIssues(baseline.issues, current.issues, result);
    return result;
}

DiffInput loadDiffInputFromJson(const std::string& jsonPath) {
    // yaml-cpp can parse JSON natively (JSON is a subset of YAML).
    YAML::Node root;
    try {
        root = YAML::LoadFile(jsonPath);
    } catch (const YAML::BadFile&) {
        badBaseline(jsonPath, "cannot open file");
    } catch (const YAML::Exception& e) {
        badBaseline(jsonPath, std::string("not valid JSON: ") + e.what());
    }

    if (!root.IsMap() || !root["connections"] || !root["connections"].IsSequence())
        badBaseline(jsonPath, "not a connect_report.json (no 'connections' array)");

    DiffInput input;
    try {
        for (const auto& conn : root["connections"]) {
            if (!conn.IsMap())
                badBaseline(jsonPath, "a 'connections' entry that is not an object");
            std::string source = scalarOr(conn, "source", jsonPath, "connections");
            std::string dest = scalarOr(conn, "dest", jsonPath, "connections");
            std::string status = scalarOr(conn, "status", jsonPath, "connections");
            if (status.empty())
                status = "OK";

            if (source.empty() || dest.empty())
                continue;

            // `{low, high}`, both non-negative integers, as "high:low".
            auto bits = [&](const char* key) -> std::string {
                const auto value = conn[key];
                if (!value)
                    return {};
                auto bound = [&](const char* end) {
                    const auto text = value.IsMap() ? scalarOr(value, end, jsonPath, "connections") : std::string();
                    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos)
                        badBaseline(jsonPath, "a malformed '" + std::string(key) + "' in connections");
                    return text;
                };
                return bound("high") + ":" + bound("low");
            };
            input.connections.push_back(
                diffConnection(source, dest, std::move(status), bits("source_bits"), bits("dest_bits")));
        }

        if (const auto issues = root["issues"]) {
            if (!issues.IsSequence())
                badBaseline(jsonPath, "an 'issues' value that is not an array");
            for (const auto& node : issues) {
                if (!node.IsMap())
                    badBaseline(jsonPath, "an 'issues' entry that is not an object");
                DiffIssue issue;
                issue.type = scalarOr(node, "type", jsonPath, "issues");
                issue.severity = scalarOr(node, "severity", jsonPath, "issues");
                issue.ruleId = scalarOr(node, "rule_id", jsonPath, "issues");
                issue.port = scalarOr(node, "port", jsonPath, "issues");
                issue.detail = scalarOr(node, "detail", jsonPath, "issues");
                if (issue.type == "UNDRIVEN_INPUT")
                    issue.undrivenBits = readUndrivenBits(node, issue, jsonPath);
                issue.file = scalarOr(node, "file", jsonPath, "issues");
                const auto line = scalarOr(node, "line", jsonPath, "issues");
                issue.line = line.empty() ? 0 : static_cast<uint32_t>(std::stoul(line));
                issue.source = endpoint(node, "source", jsonPath, "issues");
                issue.dest = endpoint(node, "dest", jsonPath, "issues");
                if (issue.type.empty())
                    badBaseline(jsonPath, "an 'issues' entry without a 'type'");
                input.issues.push_back(std::move(issue));
            }
        }
    } catch (const YAML::Exception& e) {
        badBaseline(jsonPath, std::string("cannot be read: ") + e.what());
    } catch (const std::logic_error&) {
        badBaseline(jsonPath, "a non-integer issue 'line'");
    }

    return input;
}

} // namespace connect
