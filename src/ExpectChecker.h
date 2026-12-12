#pragma once
#include "Checker.h"
#include <string>
#include <vector>

namespace connect {

struct ExpectRule {
    std::string from;
    std::string to;
};

struct ExpectSpec {
    std::vector<ExpectRule> expected;
    std::vector<ExpectRule> forbidden;
};

// Strict loader for an --expect spec. Throws std::runtime_error naming the
// file (and the key or entry) when the file is missing or malformed, has a
// top-level key other than `expected`/`forbidden`, has neither of them or
// no rule in either, or has an entry that is not a mapping of exactly
// `from` and `to` strings.
// A misspelled root key therefore fails instead of disabling the spec.
ExpectSpec loadExpectSpec(const std::string& yamlPath);

class ExpectChecker : public IChecker {
public:
    explicit ExpectChecker(const std::string& yamlPath);
    explicit ExpectChecker(ExpectSpec spec);
    std::vector<Issue> check(const ConnectionGraph& graph) const override;

private:
    std::vector<ExpectRule> expected_;
    std::vector<ExpectRule> forbidden_;
};

} // namespace connect
