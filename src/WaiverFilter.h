#pragma once
#include "Issue.h"
#include <set>
#include <string>
#include <vector>

namespace slang {
class SourceManager;
}

namespace connect {
class WaiverFilter {
public:
    WaiverFilter() = default;

    // Strict loader. Throws std::runtime_error naming the file (and key or
    // entry) when the file is missing, unreadable, or malformed, has no
    // `waivers:` list, uses an unknown key or a non-scalar value, has an
    // entry with neither `pattern` nor `source`, or names a `type` that is
    // neither "*", a built-in issue type, nor one of `userRuleIds`.
    explicit WaiverFilter(const std::string& yamlPath, const std::set<std::string>& userRuleIds = {});

    struct WaiverResult {
        std::vector<Issue> active;
        std::vector<Issue> waived; // each carries Issue::waiver provenance
        // Waiver-file entries that matched no issue. Every entry that matches
        // counts as used, even when an earlier entry already waived the issue.
        std::vector<WaiverRef> unused;
    };

    WaiverResult apply(const std::vector<Issue>& issues, const slang::SourceManager* sourceManager = nullptr) const;

private:
    struct WaiverRule {
        size_t index = 0; // 1-based position in the `waivers:` list
        std::string pattern;
        std::string type = "*";
        std::string reason;
        std::string source;
        std::string id;
        std::string owner;
        std::string date;
    };
    std::string file_;
    std::vector<WaiverRule> rules_;
};
} // namespace connect
