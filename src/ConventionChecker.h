#pragma once
#include "Checker.h"
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace connect {

struct ConventionRules {
    // Per-direction port name prefixes (OpenTitan / SiFive style, e.g.
    // `i_data`, `o_status`). Empty string disables the check.
    std::string inputPrefix = "i_";
    std::string outputPrefix = "o_";
    std::string instancePrefix = "u_";

    // Round 36+ lowRISC-style extension. Each pattern below is applied
    // as a std::regex (ECMAScript syntax) against the relevant name.
    // Empty string disables the check. All violations are emitted at
    // Severity::INFO to keep --check-convention non-blocking.
    std::string clockPattern;
    std::string resetPattern;
    std::string activeLowSuffix;
    bool lowercasePortNames = false;
    std::string parameterCasePattern;
    std::string typedefSuffixPattern;

    // Round 37: lowRISC's actual port-direction marker is a SUFFIX
    // (`data_i`, `data_o`, `data_io`), not the prefix style. These
    // fields enable the suffix mode without breaking existing prefix
    // configs. Each may carry multiple alternates (comma-separated in
    // YAML, e.g. "_o,_po,_no" for differential-pair-aware outputs);
    // a port is accepted if it matches the prefix OR any of the
    // suffixes for its direction.
    std::vector<std::string> inputSuffixes;
    std::vector<std::string> outputSuffixes;
    std::vector<std::string> inoutSuffixes;

    // Registered-output `_q` and combinational-input `_d` suffixes
    // (lowRISC convention). `reg_output_suffix: "_q"` enables the
    // always_ff rule "non-blocking LHS must end in `_q` / `_q<n>`"
    // (reported once per register); `comb_input_suffix: "_d"` enables
    // the "`<base>_q` register needs a `<base>_d` driver" rule. Empty
    // (the default) disables each rule. Only "_q" / "_d" are supported.
    std::string regOutputSuffix; // "" or "_q"
    std::string combInputSuffix; // "" or "_d"

    // lowRISC: integer literals need an explicit width (`8'd2`, not `2`;
    // bare 0 and 1 are allowed). Off by default.
    bool requireSizedLiterals = false;

    // Further lowRISC RTL style rules. The extractor records these
    // observations for every design; each is reported only when its key
    // is true, so plain --check-convention and custom / prefix-only YAML
    // files never get lowRISC findings they did not ask for.
    bool prohibitLegacyAlways = false;            // `always @(...)` instead of always_ff / always_comb
    bool prohibitAnonymousEnums = false;          // `enum {...} sig;` without a typedef
    bool prohibitTwoStateTypes = false;           // bit/int/byte/... variables instead of logic
    bool requireNamedGenerateBlocks = false;      // generate if/for without `: name`
    bool enforceResetStyle = false;               // always_ff: active-low negedge reset, `or` not `,`
    bool requireUniqueCase = false;               // case without unique/priority
    bool requireCaseDefault = false;              // case without default:
    bool prohibitWildcardPortConnections = false; // `.*` instance connections

    // Round 37: lowRISC prohibits signals ending with `_<digit>`
    // (e.g., `foo_1`, `bar_2`) -- such names hint at copy-paste
    // duplication. Set true to flag any port whose name matches
    // `_[0-9]+$`.
    bool rejectDigitOnlySuffix = false;

    // US-39E source-text style checks. Defaults disabled (0 / false)
    // so the YAML must opt-in. lowrisc.yaml enables them when the
    // user wants strict source-text style enforcement.
    int  maxLineLength = 0;                  // 0 disables
    bool prohibitHardTabs = false;
    bool prohibitTrailingWhitespace = false;

    // US-39F file/module naming checks (opt-in).
    bool prohibitMultipleModulesPerFile = false;
    bool enforceFileModuleMatch = false;
};

// Strict loader. Throws std::runtime_error naming the file and key for a
// missing or malformed file, an unknown key, or a value of the wrong type.
ConventionRules loadConventionRules(const std::string& yamlPath);

// Every rule_id a built-in convention finding carries: the convention YAML
// key that enables the rule, or input_naming / output_naming for the
// prefix-or-suffix contract of input and output ports.
const std::vector<std::string>& conventionRuleIds();

class ConventionChecker : public IChecker {
public:
    ConventionChecker() = default;
    explicit ConventionChecker(const ConventionRules& rules);
    std::vector<Issue> check(const ConnectionGraph& graph) const override;
private:
    ConventionRules rules_;

    // Round 39 review: cache compiled std::regex per pattern instead
    // of re-compiling on every check() call.  std::regex construction
    // is expensive; for an SoC-scale design check() is called once
    // per top, but for batched conn runs the cost adds up.  The
    // optional<bool> presence flag distinguishes "not yet attempted"
    // from "attempted and failed" so the duplicate-INFO entry is
    // emitted exactly once per pattern.
    struct CachedRegex {
        bool attempted = false;
        std::optional<std::regex> re;
    };
    mutable CachedRegex cachedClock_;
    mutable CachedRegex cachedReset_;
    mutable CachedRegex cachedParam_;
    mutable CachedRegex cachedTypedef_;
};

} // namespace connect
