#include <catch2/catch_test_macros.hpp>
#include "ConventionChecker.h"
#include "TestUtils.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <unistd.h>

using namespace connect;
using slang::ast::ArgumentDirection;
using testutils::makePort;

namespace {
namespace fs = std::filesystem;
fs::path uniqueTempDir(const std::string& tag) {
    static std::atomic<unsigned> counter{0};
    const auto pid = static_cast<unsigned>(::getpid());
    const auto seq = ++counter;
    auto dir = fs::temp_directory_path() / ("svlens_" + tag + "_" + std::to_string(pid) + "_" + std::to_string(seq));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("ConventionChecker: correctly named ports produce no issues") {
    ConnectionGraph graph;
    graph.allPorts.push_back(makePort("top.u_core", "i_data", ArgumentDirection::In));
    graph.allPorts.push_back(makePort("top.u_core", "o_result", ArgumentDirection::Out));

    ConventionChecker checker;
    auto issues = checker.check(graph);

    // No port naming issues (instance u_core follows convention too)
    REQUIRE(issues.empty());
}

TEST_CASE("ConventionChecker: output without o_ prefix reports CONVENTION") {
    ConnectionGraph graph;
    graph.allPorts.push_back(makePort("top.u_core", "data_o", ArgumentDirection::Out));

    ConventionChecker checker;
    auto issues = checker.check(graph);

    bool foundOutputIssue = false;
    for (auto& iss : issues) {
        if (iss.type == Issue::Type::CONVENTION &&
            iss.detail.find("output port") != std::string::npos &&
            iss.detail.find("data_o") != std::string::npos) {
            foundOutputIssue = true;
            CHECK(iss.severity == Issue::Severity::INFO);
        }
    }
    CHECK(foundOutputIssue);
}

TEST_CASE("ConventionChecker: instance without u_ prefix reports CONVENTION") {
    ConnectionGraph graph;
    graph.allPorts.push_back(makePort("top.block_inst", "i_data", ArgumentDirection::In));

    ConventionChecker checker;
    auto issues = checker.check(graph);

    bool foundInstanceIssue = false;
    for (auto& iss : issues) {
        if (iss.type == Issue::Type::CONVENTION &&
            iss.detail.find("instance") != std::string::npos &&
            iss.detail.find("block_inst") != std::string::npos) {
            foundInstanceIssue = true;
            CHECK(iss.severity == Issue::Severity::INFO);
        }
    }
    CHECK(foundInstanceIssue);
}

TEST_CASE("ConventionChecker: input without i_ prefix reports CONVENTION") {
    ConnectionGraph graph;
    graph.allPorts.push_back(makePort("top.u_core", "data_in", ArgumentDirection::In));

    ConventionChecker checker;
    auto issues = checker.check(graph);

    bool foundInputIssue = false;
    for (auto& iss : issues) {
        if (iss.type == Issue::Type::CONVENTION &&
            iss.detail.find("input port") != std::string::npos &&
            iss.detail.find("data_in") != std::string::npos) {
            foundInputIssue = true;
            CHECK(iss.severity == Issue::Severity::INFO);
        }
    }
    CHECK(foundInputIssue);
}

TEST_CASE("ConventionChecker: custom rules work") {
    ConventionRules rules;
    rules.inputPrefix = "in_";
    rules.outputPrefix = "out_";
    rules.instancePrefix = "inst_";

    ConnectionGraph graph;
    graph.allPorts.push_back(makePort("top.inst_core", "in_data", ArgumentDirection::In));
    graph.allPorts.push_back(makePort("top.inst_core", "out_result", ArgumentDirection::Out));

    ConventionChecker checker(rules);
    REQUIRE(checker.check(graph).empty());
}

TEST_CASE("ConventionChecker: loads convention rules from YAML") {
    auto yamlPath = uniqueTempDir("conv_rules") / "test_convention_rules.yaml";
    {
        std::ofstream ofs(yamlPath);
        REQUIRE(ofs.good());
        ofs << "input_prefix: in_\n";
        ofs << "output_prefix: out_\n";
        ofs << "instance:\n";
        ofs << "  prefix: inst_\n";
    }

    auto rules = loadConventionRules(yamlPath.string());
    CHECK(rules.inputPrefix == "in_");
    CHECK(rules.outputPrefix == "out_");
    CHECK(rules.instancePrefix == "inst_");

}

// A convention YAML mistake must fail loudly: an ignored key or a value
// that silently falls back to a default changes which rules run, and
// every convention INFO counts toward the conn exit code (conn-09).
namespace {
std::string loadError(const std::string& tag, const std::string& body) {
    auto yamlPath = uniqueTempDir(tag) / "convention.yaml";
    {
        std::ofstream ofs(yamlPath);
        ofs << body;
    }
    try {
        loadConventionRules(yamlPath.string());
    } catch (const std::runtime_error& e) {
        const std::string message = e.what();
        CHECK(message.find(yamlPath.string()) != std::string::npos); // names the file
        return message;
    }
    return {};
}
} // namespace

TEST_CASE("ConventionChecker: malformed int and bool scalars are errors naming the key", "[convention][conn-09]") {
    auto intError = loadError("conv_bad_int", "input_prefix: in_\nmax_line_length: not_an_integer\n");
    CHECK(intError.find("'max_line_length'") != std::string::npos);
    CHECK(intError.find("integer") != std::string::npos);

    auto boolError = loadError("conv_bad_bool", "prohibit_hard_tabs: maybe\n");
    CHECK(boolError.find("'prohibit_hard_tabs'") != std::string::npos);
    CHECK(boolError.find("true or false") != std::string::npos);
}

TEST_CASE("ConventionChecker: non-scalar string field is an error naming the key", "[convention][conn-09]") {
    auto error = loadError("conv_bad_string", "input_prefix: in_\nclock_pattern:\n  nested_key: nested_val\n");
    CHECK(error.find("'clock_pattern'") != std::string::npos);
    CHECK(error.find("must be a string") != std::string::npos);
}

TEST_CASE("ConventionChecker: malformed nested prefix forms are errors", "[convention][conn-09]") {
    auto nonScalar = loadError("conv_bad_nested", "instance:\n  prefix:\n    nested_key: nested_val\n");
    CHECK(nonScalar.find("'instance.prefix'") != std::string::npos);

    auto notAMap = loadError("conv_parent_shape", "input: scalar_not_a_map\n");
    CHECK(notAMap.find("'input'") != std::string::npos);
    CHECK(notAMap.find("mapping") != std::string::npos);

    auto unknownChild = loadError("conv_nested_child", "output:\n  prefx: o_\n");
    CHECK(unknownChild.find("'output.prefx'") != std::string::npos);
}

TEST_CASE("ConventionChecker: valid keys in any order still load", "[convention]") {
    auto yamlPath = uniqueTempDir("conv_per_field") / "test_convention_per_field.yaml";
    {
        std::ofstream ofs(yamlPath);
        REQUIRE(ofs.good());
        ofs << "max_line_length: 120\n";
        ofs << "prohibit_hard_tabs: true\n";
        ofs << "prohibit_trailing_whitespace: true\n";
        ofs << "enforce_file_module_match: true\n";
        ofs << "input_prefix:\n"; // null value means "" (rule disabled)
        ofs << "reg_output_suffix: \"_q\"\n";
        ofs << "comb_input_suffix: \"_d\"\n";
        ofs << "require_sized_literals: true\n";
    }

    ConventionRules rules;
    REQUIRE_NOTHROW(rules = loadConventionRules(yamlPath.string()));
    CHECK(rules.maxLineLength == 120);
    CHECK(rules.prohibitHardTabs);
    CHECK(rules.prohibitTrailingWhitespace);
    CHECK(rules.enforceFileModuleMatch);
    CHECK(rules.inputPrefix.empty());
    CHECK(rules.regOutputSuffix == "_q");
    CHECK(rules.combInputSuffix == "_d");
    CHECK(rules.requireSizedLiterals);
}

TEST_CASE("ConventionChecker: unsupported register suffix values are errors", "[convention][conn-06]") {
    auto error = loadError("conv_reg_suffix", "reg_output_suffix: \"_reg\"\n");
    CHECK(error.find("'reg_output_suffix'") != std::string::npos);
    CHECK(error.find("\"_q\"") != std::string::npos);
}

TEST_CASE("ConventionChecker: cyclic anchor does not crash loader") {
    // Fresh review R1B WEAK #1 (HIGH risk): a malformed YAML with a
    // self-referencing alias used to bypass the LoadFile try/catch in
    // pre-CVE-2024-35325 yaml-cpp builds.  The loader now wraps
    // YAML::LoadFile in try/catch and surfaces a runtime_error if
    // yaml-cpp throws.  Either outcome (default rules OR a runtime
    // exception) is acceptable; what is NOT acceptable is a SIGSEGV
    // / stack overflow.
    auto yamlPath = uniqueTempDir("conv_cyclic") / "test_convention_cyclic_anchor.yaml";
    {
        std::ofstream ofs(yamlPath);
        REQUIRE(ofs.good());
        // Self-referencing alias.  yaml-cpp typically throws here;
        // the loader catches and rethrows as runtime_error.
        ofs << "key: &a\n";
        ofs << "  - *a\n";
    }

    // Either the loader returns a (possibly default) ConventionRules
    // OR it throws std::runtime_error.  Both outcomes are safe; the
    // failure mode this test guards against is a process crash.
    bool threw = false;
    ConventionRules rules;
    try {
        rules = loadConventionRules(yamlPath.string());
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK((threw || rules.maxLineLength == 0));

}

TEST_CASE("ConventionChecker: deeply nested aliases do not stack-overflow") {
    // Fresh review R1B WEAK #1 (HIGH risk): adversarial YAML with
    // ~50 levels of nested anchors / sequences could provoke
    // unbounded recursion in older yaml-cpp builds.  Verify the
    // loader returns cleanly (either with defaults or a
    // runtime_error) without crashing.
    auto yamlPath = uniqueTempDir("conv_deep_nesting") / "test_convention_deep_nesting.yaml";
    {
        std::ofstream ofs(yamlPath);
        REQUIRE(ofs.good());
        // 50 levels of nested sequences as a flow-style scalar.
        ofs << "max_line_length: ";
        for (int i = 0; i < 50; ++i)
            ofs << "[";
        ofs << "100";
        for (int i = 0; i < 50; ++i)
            ofs << "]";
        ofs << "\n";
        // A valid key alongside, so we can verify per-field recovery.
        ofs << "prohibit_hard_tabs: true\n";
    }

    ConventionRules rules;
    bool threw = false;
    try {
        rules = loadConventionRules(yamlPath.string());
    } catch (const std::runtime_error&) {
        threw = true;
    }
    // Either path: must not crash.  When the file parses, the deeply
    // nested sequence cannot be coerced to int so max_line_length
    // keeps its default (0); the unrelated valid bool either stays
    // default (load aborted) or applies cleanly (per-field recovery).
    CHECK((threw || rules.maxLineLength == 0));

}

TEST_CASE("ConventionChecker: empty YAML body produces default-initialized rules") {
    // Fresh review R1B WEAK #1: degenerate input.  An empty `{}`
    // body must NOT throw; the loader returns ConventionRules with
    // all defaults.
    auto yamlPath = uniqueTempDir("conv_empty") / "test_convention_empty.yaml";
    {
        std::ofstream ofs(yamlPath);
        REQUIRE(ofs.good());
        ofs << "{}\n";
    }

    ConventionRules rules;
    REQUIRE_NOTHROW(rules = loadConventionRules(yamlPath.string()));

    // Cross-check against a default-constructed instance.
    ConventionRules defaults;
    CHECK(rules.inputPrefix == defaults.inputPrefix);
    CHECK(rules.outputPrefix == defaults.outputPrefix);
    CHECK(rules.instancePrefix == defaults.instancePrefix);
    CHECK(rules.maxLineLength == defaults.maxLineLength);
    CHECK(rules.prohibitHardTabs == defaults.prohibitHardTabs);
    CHECK(rules.enforceFileModuleMatch == defaults.enforceFileModuleMatch);

}

TEST_CASE("ConventionChecker: invalid or ReDoS-prone regex keys are load errors", "[convention][conn-09]") {
    // These used to load and become one INFO finding that --fail-on warn
    // hides, which silently disabled the rule.
    for (const std::string key :
         {"clock_pattern", "reset_pattern", "parameter_case_pattern", "typedef_suffix_pattern"}) {
        auto error = loadError("conv_bad_regex", key + ": \"((\"\n");
        INFO(error);
        CHECK(error.find("key '" + key + "' has an invalid regex '(('") != std::string::npos);
    }
    auto redos = loadError("conv_redos", "reset_pattern: \"(a|b+)+$\"\n");
    CHECK(redos.find("key 'reset_pattern' regex is rejected") != std::string::npos);
    auto tooLong = loadError("conv_long_regex", "clock_pattern: \"" + std::string(300, 'a') + "\"\n");
    CHECK(tooLong.find("key 'clock_pattern' regex is rejected") != std::string::npos);
}

TEST_CASE("ConventionChecker: nested repetition is rejected while ordinary patterns load", "[convention][conn-09]") {
    // A repeated group whose body can match texts of different lengths, or
    // one text in two ways, lets std::regex backtrack exponentially, unless
    // every repetition starts or ends with a character that its optional and
    // repeating parts cannot match, like the '_' in (_[a-z0-9]+)*. These
    // used to load.
    for (const std::string pattern :
         {"(a+)+$", "(a*)*$", "^(a+)*b$", "(\\w+)*$", "([a-z]+)*_n$", "(.*)+x", "((a+))+", "(?:a+)+",
          "([a-z][a-z0-9]*)*$", "(a+a)+", "(_[a-z0-9_]+)*$", "((_a)+)*", "(a{1,9})+", "(x+x+)+y",
          // a quantifier on a quantified atom: libstdc++ reads a++ as (a+)+
          "a++$", "a**$", "a+*$", "a*+$", "a{1,}+$", "^clk_[a-z0-9]++_i$", "a?+", "a+?+", "a{2}+", "a+++",
          // an optional part, an empty alternative or a back-reference in a repeated group
          "(a?)+$", "(aa?)+$", "(a?a)+$", "(a|a?)+$", "(a|)+$", "((_[a-z]+)?)+", "^(_?[a-z0-9]+)+$", "(\\1)+",
          // a group repeated an exact number of times
          "(.*a){12}$", "(a+){2}",
          // alternatives that match one text in two ways, in any order or grouping
          "(a|a)+$", "([a-z]|\\w)+$", "(_|[a-z_])+$", "(x(a|a))+", "(a|aa)+$", "(aa|a)+$", "(a|b|aa)+$", "(a|ab|b)+$",
          "(b|ab|a)+$", "((a|ab)|b)+$", "(a{2}|aa)+$", "(a{2}|a)+$", "((i|o|io)_[a-z]+)+$",
          // a separator with repeating parts on both sides of it
          "([a-z]+_[a-z]+)+$",
          // the same shapes with POSIX classes
          "([[:alpha:]]+)+$", "(_[[:alnum:]_]+)*$"}) {
        CAPTURE(pattern);
        const auto error = loadError("conv_nested_repeat", "reset_pattern: '" + pattern + "'\n");
        CHECK(error.find("key 'reset_pattern' regex is rejected: longer than 256 characters or a nested-quantifier "
                         "(ReDoS) pattern such as (a+)+, (a*)* or (a|b+)+") != std::string::npos);
    }
    // The docs' and fixtures' patterns, and repetitions with a separator.
    for (const std::string pattern :
         {"^clk(_[a-z0-9]+)*_i?$", "^rst(_[a-z0-9]+)*_n[i]?$", "^[A-Z][a-zA-Z0-9]*$", "_(t|e)$", "(a+b)+",
          "([0-9][a-z]+)*", "(\\.[a-z]+)*$", "^(i|o|io)_[a-z][a-z0-9_]*$", "(ab)+", "(a|b)+", "^[a-z]+(_[a-z0-9]+)*$",
          "(-[0-9]+)*", "(_[a-z]{2,4})*", "^clk_[a-z]+$",
          // lazy quantifiers, and separators that start or end each repetition
          "a+?", "a??", "a*?b", "(_a?)+", "^([A-Z][a-z0-9]*)+$", "^[a-z]+([A-Z][a-z0-9]*)*$",
          "^([a-z0-9]+_)*[a-z0-9]+$", "^[a-z](_?[a-z0-9])*$", "((i|o)_[a-z]+)+$", "^([a-z]+_){2}[a-z]+$",
          "(_[[:alnum:]]+)*$", "[[:alpha:]]+",
          // alternatives that match each text one way only
          "^[a-z]([a-z0-9]|_[a-z0-9])*$", "(a|bc)+", "(a|ab)+", "(ab|cd)+", "(x(a|aa))+", "(x(a|ab))+",
          "^(clk|clock)(_[a-z0-9]+)*$", "([a-z0-9]|_[a-z0-9]|-)*$", "(_([a-z]+|[0-9]+))*$",
          // a fixed text repeated an exact number of times is that text
          "(aab?)+$", "(a{2}b?)+$", "(_[a-z]{2})*$", "^[A-Z]{2}[a-z]+$"}) {
        CAPTURE(pattern);
        CHECK(loadError("conv_ordinary_regex", "reset_pattern: '" + pattern + "'\n").empty());
    }
}

TEST_CASE("ConventionChecker: unknown keys are errors naming the key", "[convention][conn-09]") {
    // A typo such as `inptu_prefix` used to fall back to the default
    // prefix silently, so the file did not do what its author meant.
    auto error = loadError("conv_unknown_key", "max_line_length: 100\ninptu_prefix: in_\n");
    CHECK(error.find("unknown key 'inptu_prefix'") != std::string::npos);
}

namespace {
StyleObservation styleObs(StyleObservation::Kind kind, const std::string& scope, const std::string& name,
                          uint32_t line) {
    StyleObservation obs;
    obs.kind = kind;
    obs.scopePath = scope;
    obs.name = name;
    obs.detail = "obs " + name;
    obs.lineNumber = line;
    return obs;
}

size_t countDetail(const std::vector<Issue>& issues, const std::string& detail) {
    size_t n = 0;
    for (const auto& issue : issues)
        n += issue.detail == detail;
    return n;
}
} // namespace

TEST_CASE("ConventionChecker: lowRISC _q/_d/sized-literal rules follow the YAML keys", "[convention][conn-06]") {
    using K = StyleObservation::Kind;
    ConnectionGraph graph;
    // Reset branch and update branch of one always_ff register.
    graph.styleObservations.push_back(styleObs(K::MissingQSuffix, "top.u_cpu", "o_addr", 11));
    graph.styleObservations.push_back(styleObs(K::MissingQSuffix, "top.u_cpu", "o_addr", 11));
    graph.styleObservations.push_back(styleObs(K::MissingDSuffix, "top.u_cpu", "state_q", 9));
    graph.styleObservations.push_back(styleObs(K::BareIntegerLiteral, "rtl/cpu.sv", "4", 14));

    ConventionRules prefixOnly; // built-in i_/o_/u_ rules: no lowRISC-only rules
    auto defaultIssues = ConventionChecker(prefixOnly).check(graph);
    CHECK(countDetail(defaultIssues, "obs o_addr") == 0);
    CHECK(countDetail(defaultIssues, "obs state_q") == 0);
    CHECK(countDetail(defaultIssues, "obs 4") == 0);

    ConventionRules lowrisc;
    lowrisc.regOutputSuffix = "_q";
    lowrisc.combInputSuffix = "_d";
    lowrisc.requireSizedLiterals = true;
    auto lowriscIssues = ConventionChecker(lowrisc).check(graph);
    CHECK(countDetail(lowriscIssues, "obs o_addr") == 1); // once per register, not per assignment
    CHECK(countDetail(lowriscIssues, "obs state_q") == 1);
    CHECK(countDetail(lowriscIssues, "obs 4") == 1);
}

// Review follow-up (conn-06): legacy always, anonymous enum, unnamed
// generate, wildcard `.*` and the other lowRISC RTL rules used to run
// under every convention file, even one with every rule turned off.
TEST_CASE("ConventionChecker: every lowRISC style rule runs only when its YAML key enables it",
          "[convention][conn-06]") {
    using K = StyleObservation::Kind;
    struct Rule {
        K kind;
        const char* name;
        bool ConventionRules::* enable;
    };
    const Rule rules[] = {
        {K::LegacyAlwaysBlock, "legacy", &ConventionRules::prohibitLegacyAlways},
        {K::AnonymousEnum, "enum", &ConventionRules::prohibitAnonymousEnums},
        {K::BannedStateType, "bit", &ConventionRules::prohibitTwoStateTypes},
        {K::UnnamedGenerateBlock, "genblk1", &ConventionRules::requireNamedGenerateBlocks},
        {K::ResetPolarityBad, "rst", &ConventionRules::enforceResetStyle},
        {K::MissingUniqueCase, "unique", &ConventionRules::requireUniqueCase},
        {K::MissingCaseDefault, "default", &ConventionRules::requireCaseDefault},
        {K::WildcardPortConnection, ".*", &ConventionRules::prohibitWildcardPortConnections},
    };
    ConnectionGraph graph;
    for (const auto& rule : rules)
        graph.styleObservations.push_back(styleObs(rule.kind, "top.u_cpu", rule.name, 20));

    ConventionRules allOff;
    allOff.inputPrefix = allOff.outputPrefix = allOff.instancePrefix = "";
    CHECK(ConventionChecker(allOff).check(graph).empty());
    CHECK(ConventionChecker(ConventionRules{}).check(graph).empty()); // plain --check-convention

    for (const auto& rule : rules) {
        ConventionRules one = allOff;
        one.*rule.enable = true;
        const auto issues = ConventionChecker(one).check(graph);
        INFO("rule " << rule.name);
        REQUIRE(issues.size() == 1);
        CHECK(issues[0].detail == std::string("obs ") + rule.name);
    }
}

TEST_CASE("ConventionChecker: lowRISC style keys load, and lowrisc.yaml enables them all", "[convention][conn-06]") {
    auto yamlPath = uniqueTempDir("conv_style_keys") / "style.yaml";
    {
        std::ofstream ofs(yamlPath);
        ofs << "prohibit_legacy_always: true\nprohibit_anonymous_enums: false\nprohibit_two_state_types: true\n"
               "require_named_generate_blocks: true\nenforce_reset_style: true\nrequire_unique_case: true\n"
               "require_case_default: false\nprohibit_wildcard_port_connections: true\n";
    }
    const auto rules = loadConventionRules(yamlPath.string());
    CHECK(rules.prohibitLegacyAlways);
    CHECK_FALSE(rules.prohibitAnonymousEnums);
    CHECK(rules.prohibitTwoStateTypes);
    CHECK(rules.requireNamedGenerateBlocks);
    CHECK(rules.enforceResetStyle);
    CHECK(rules.requireUniqueCase);
    CHECK_FALSE(rules.requireCaseDefault);
    CHECK(rules.prohibitWildcardPortConnections);
    CHECK(loadError("conv_style_bad", "require_unique_case: sometimes\n").find("'require_unique_case'") !=
          std::string::npos);

    const auto lowrisc = loadConventionRules(
        (fs::path(TEST_SV_DIR).parent_path().parent_path() / "examples" / "styles" / "lowrisc.yaml").string());
    CHECK(lowrisc.prohibitLegacyAlways);
    CHECK(lowrisc.prohibitAnonymousEnums);
    CHECK(lowrisc.prohibitTwoStateTypes);
    CHECK(lowrisc.requireNamedGenerateBlocks);
    CHECK(lowrisc.enforceResetStyle);
    CHECK(lowrisc.requireUniqueCase);
    CHECK(lowrisc.requireCaseDefault);
    CHECK(lowrisc.prohibitWildcardPortConnections);
}

TEST_CASE("ConventionChecker: source-text findings carry file and file:line, not a fake port",
          "[convention][conn-12]") {
    ConnectionGraph graph;
    graph.styleObservations.push_back(
        styleObs(StyleObservation::Kind::LineTooLong, "rtl/top/soc_top.sv", "rtl/top/soc_top.sv:11", 11));
    ConventionRules rules;
    rules.maxLineLength = 100;
    rules.requireSizedLiterals = true;
    graph.styleObservations.push_back(styleObs(StyleObservation::Kind::BareIntegerLiteral, "rtl/sub/cpu.sv", "4", 7));

    auto issues = ConventionChecker(rules).check(graph);
    REQUIRE(issues.size() == 2);
    CHECK(issues[0].port.instancePath.empty());
    CHECK(issues[0].file == "rtl/top/soc_top.sv");
    CHECK(issues[0].subject() == "rtl/top/soc_top.sv:11");
    CHECK(issues[1].subject() == "rtl/sub/cpu.sv:7");
}

TEST_CASE("ConventionChecker: instance naming issue is anchored on the instance path", "[convention][conn-12]") {
    ConnectionGraph graph;
    graph.topModule = "soc_top";
    graph.allPorts.push_back(makePort("soc_top.cpu0", "clk_i", ArgumentDirection::In));
    ConventionRules rules;
    rules.inputPrefix = "";
    auto issues = ConventionChecker(rules).check(graph);
    REQUIRE(issues.size() == 1);
    CHECK(issues[0].subject() == "soc_top.cpu0");
    CHECK(issues[0].detail.find("instance 'cpu0'") != std::string::npos);
}

TEST_CASE("ConventionChecker: every built-in finding carries its own rule_id", "[convention][rs-07]") {
    using K = StyleObservation::Kind;
    ConnectionGraph graph;
    graph.topModule = "top";
    graph.allPorts.push_back(makePort("top.cpu0", "Data", ArgumentDirection::In));    // instance, case, input
    graph.allPorts.push_back(makePort("top.cpu0", "valid_n", ArgumentDirection::In)); // active-low
    graph.allPorts.push_back(makePort("top.cpu0", "res_1", ArgumentDirection::Out));  // digit suffix, output
    graph.allPorts.push_back(makePort("top.cpu0", "pad", ArgumentDirection::InOut));  // inout suffix
    graph.parameters.push_back({"top.cpu0", "width", {}});
    graph.typedefs.push_back({"top.cpu0", "state", {}});
    const K kinds[] = {K::LegacyAlwaysBlock,
                       K::AnonymousEnum,
                       K::UnnamedGenerateBlock,
                       K::ParameterNameViolation,
                       K::TypedefSuffixViolation,
                       K::ResetPolarityBad,
                       K::MissingDSuffix,
                       K::WildcardPortConnection,
                       K::BareIntegerLiteral,
                       K::MissingQSuffix,
                       K::BannedStateType,
                       K::MissingCaseDefault,
                       K::MissingUniqueCase,
                       K::LineTooLong,
                       K::HardTab,
                       K::TrailingWhitespace,
                       K::MultipleModulesPerFile,
                       K::FileNameMismatch};
    for (const auto kind : kinds)
        graph.styleObservations.push_back(styleObs(kind, "top.cpu0", "x", 3));

    ConventionRules rules;
    rules.clockPattern = "("; // invalid: reported once under its key
    rules.activeLowSuffix = "_n";
    rules.lowercasePortNames = true;
    rules.rejectDigitOnlySuffix = true;
    rules.inoutSuffixes = {"_io"};
    rules.parameterCasePattern = "[A-Z_]+";
    rules.typedefSuffixPattern = "_t$";
    rules.regOutputSuffix = "_q";
    rules.combInputSuffix = "_d";
    rules.requireSizedLiterals = rules.prohibitLegacyAlways = rules.prohibitAnonymousEnums = true;
    rules.prohibitTwoStateTypes = rules.requireNamedGenerateBlocks = rules.enforceResetStyle = true;
    rules.requireUniqueCase = rules.requireCaseDefault = rules.prohibitWildcardPortConnections = true;
    rules.maxLineLength = 80;
    rules.prohibitHardTabs = rules.prohibitTrailingWhitespace = true;
    rules.prohibitMultipleModulesPerFile = rules.enforceFileModuleMatch = true;

    const auto& known = conventionRuleIds();
    std::set<std::string> seen;
    for (const auto& issue : ConventionChecker(rules).check(graph)) {
        INFO(issue.detail);
        CHECK(issue.type == Issue::Type::CONVENTION);
        CHECK(std::find(known.begin(), known.end(), issue.ruleId) != known.end());
        seen.insert(issue.ruleId);
    }
    // Every id is reachable; reset_pattern only reports a bad regex, as clock_pattern does here.
    std::set<std::string> expected(known.begin(), known.end());
    expected.erase("reset_pattern");
    CHECK(seen == expected);
}
