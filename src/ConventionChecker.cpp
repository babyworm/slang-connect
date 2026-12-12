#include "ConventionChecker.h"
#include <cctype>
#include <fmt/core.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <bitset>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace connect {

namespace {

[[noreturn]] void badConvention(const std::string& path, const std::string& why) {
    throw std::runtime_error(fmt::format("--convention '{}': {}", path, why));
}

// String-valued key: a scalar, or null (`key:` with no value) meaning "".
std::string stringValue(const YAML::Node& node, const std::string& key, const std::string& path) {
    if (node.IsNull())
        return {};
    if (!node.IsScalar())
        badConvention(path, fmt::format("key '{}' must be a string", key));
    return node.as<std::string>();
}

template <typename T>
T typedValue(const YAML::Node& node, const std::string& key, const char* typeName, const std::string& path) {
    if (!node.IsScalar())
        badConvention(path, fmt::format("key '{}' must be {}", key, typeName));
    try {
        return node.as<T>();
    } catch (const YAML::Exception&) {
        badConvention(path, fmt::format("key '{}' must be {}, got '{}'", key, typeName, node.as<std::string>()));
    }
}

// Nested legacy form `input: { prefix: i_ }`.
std::string nestedPrefix(const YAML::Node& node, const std::string& key, const std::string& path) {
    if (!node.IsMap())
        badConvention(path, fmt::format("key '{}' must be a mapping with a 'prefix' entry", key));
    std::string prefix;
    for (const auto& child : node) {
        const auto childKey = child.first.as<std::string>();
        if (childKey != "prefix")
            badConvention(path, fmt::format("unknown key '{}.{}' (allowed: {}.prefix)", key, childKey, key));
        prefix = stringValue(child.second, key + ".prefix", path);
    }
    return prefix;
}

std::vector<std::string> splitCsv(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < s.size()) {
        size_t end = s.find(',', start);
        if (end == std::string::npos)
            end = s.size();
        size_t b = start, e = end;
        while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
            ++b;
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
            --e;
        if (b < e)
            out.emplace_back(s, b, e - b);
        start = end + 1;
    }
    return out;
}

// Finds the regex shapes on which a backtracking matcher such as std::regex
// can try exponentially (or high-polynomially) many ways to split a name:
//  - a quantifier on a quantified atom: a++, a*+, [a-z0-9]++, a{1,}+.
//    ECMAScript has no possessive quantifiers; libstdc++ reads a++ as (a+)+.
//  - a group that may match more than once in a row ("(...)+", "(...)*",
//    "(...){2}", "(...){1,9}") whose body can match texts of different
//    lengths through a quantifier ("a+", "a?", "b{1,3}"), an empty
//    alternative ("(a|)"), alternatives that build one text two ways
//    ("(a|aa)", "(a|ab|b)") or a back-reference: (a+)+, (a*)*, (a?)+,
//    (aa?)+, (a|)+, (a|aa)+, (.*a){12}, (a|b+)+. Such a group is accepted
//    when every match of its body starts or ends with a character that its
//    optional, repeating and alternative parts cannot match -- the '_' in
//    the routine (_[a-z0-9]+)*, the 'b' in (a+b)+ -- since that character
//    then marks where each match begins.
//  - a group that may match more than once in a row whose body matches one
//    text in two ways: (a|a)+, ([a-z]|\w)+, (a{2}|aa)+.
// It is a heuristic. Still accepted: chains such as .*a.*a.*a (polynomial
// rather than exponential), and two repeating parts side by side that trade
// characters inside each match of a separated group, as in (_a*a*)+ or
// (_[a-z]+[a-z0-9]*)*. Rejected though safe: alternatives that start with
// the same separator, as in (_[a-z]+|_[0-9]+)* (write (_([a-z]+|[0-9]+))*
// instead). A pattern it cannot read is left to std::regex to report.
class NestedRepeatScanner {
public:
    explicit NestedRepeatScanner(std::string_view pattern) : p_(pattern) {}

    bool found() {
        const Body body = sequence(0);
        return stacked_ || (ok_ && pos_ == p_.size() && body.nestedRepeat);
    }

private:
    using Chars = std::bitset<256>;
    static constexpr unsigned kMany = 1000000; // no upper bound
    static constexpr size_t kSpelledOut = 64;  // the longest text a{n} is written out to

    // How many times an atom or group may match in a row: "*" is {0, kMany}.
    struct Repeat {
        unsigned low = 1;
        unsigned high = 1;
    };

    // What a sequence of atoms (the pattern, an alternative, a group body)
    // can match.
    struct Body {
        Chars all;                   // every character it can match
        Chars variable;              // the characters its optional, repeating or alternative parts can match
        std::vector<Chars> leading;  // one-character parts that every match starts with, in order
        std::vector<Chars> trailing; // one-character parts that every match ends with, in order
        bool hasVariable = false;    // it has an optional, repeating or alternative part
        bool canBeEmpty = true;      // it can match the empty text
        bool elastic = false;        // it can match texts of different lengths (see above)
        bool ambiguous = false;      // it can match one text in two ways
        bool nestedRepeat = false;   // one of the shapes above, anywhere inside
        bool oneLength = true;       // every match has the same length ...
        size_t length = 0;           // ... this one
    };
    struct Atom {
        Chars chars;         // the characters it can match
        bool single = false; // it matches exactly one character
        bool varies = false; // it matches text of varying length (a back-reference)
    };

    static Chars range(unsigned char low, unsigned char high) {
        Chars chars;
        for (unsigned c = low; c <= high; ++c)
            chars.set(c);
        return chars;
    }
    static Chars digits() { return range('0', '9'); }
    static Chars word() { return digits() | range('a', 'z') | range('A', 'Z') | range('_', '_'); }
    static Chars space() { return range('\t', '\r') | range(' ', ' '); }

    // A class name inside brackets ("[[:alpha:]]"). A name std::regex does
    // not know (it rejects the pattern) may match anything.
    static Chars namedClass(std::string_view name) {
        const Chars lower = range('a', 'z');
        const Chars upper = range('A', 'Z');
        if (name == "alpha")
            return lower | upper;
        if (name == "alnum")
            return lower | upper | digits();
        if (name == "digit" || name == "d")
            return digits();
        if (name == "w")
            return word();
        if (name == "lower")
            return lower;
        if (name == "upper")
            return upper;
        if (name == "xdigit")
            return digits() | range('a', 'f') | range('A', 'F');
        if (name == "space" || name == "s")
            return space();
        if (name == "blank")
            return range(' ', ' ') | range('\t', '\t');
        if (name == "punct")
            return range('!', '/') | range(':', '@') | range('[', '`') | range('{', '~');
        if (name == "cntrl")
            return range(0, 31) | range(127, 127);
        if (name == "graph")
            return range('!', '~');
        if (name == "print")
            return range(' ', '~');
        return ~Chars();
    }

    bool more() const { return ok_ && pos_ < p_.size(); }

    // The escape at pos_ ('\' and what follows). In a class "\b" is a backspace.
    Atom escape(bool inClass) {
        Atom atom;
        if (pos_ + 1 >= p_.size()) {
            ok_ = false;
            return atom;
        }
        const char c = p_[pos_ + 1];
        pos_ += 2;
        auto one = [&](Chars chars) {
            atom.chars = chars;
            atom.single = true;
        };
        auto skip = [&](size_t count) {
            for (; count > 0 && pos_ < p_.size() && std::isalnum(static_cast<unsigned char>(p_[pos_])); --count)
                ++pos_;
        };
        switch (c) {
        case 'd':
            one(digits());
            break;
        case 'D':
            one(~digits());
            break;
        case 'w':
            one(word());
            break;
        case 'W':
            one(~word());
            break;
        case 's':
            one(space());
            break;
        case 'S':
            one(~space());
            break;
        case 'n':
            one(range('\n', '\n'));
            break;
        case 'r':
            one(range('\r', '\r'));
            break;
        case 't':
            one(range('\t', '\t'));
            break;
        case 'f':
            one(range('\f', '\f'));
            break;
        case 'v':
            one(range('\v', '\v'));
            break;
        case '0':
            one(range('\0', '\0'));
            break;
        // \xHH, \uHHHH, \cX: one character, not decoded, so it may be any.
        case 'x':
            skip(2);
            one(~Chars());
            break;
        case 'u':
            skip(4);
            one(~Chars());
            break;
        case 'c':
            skip(1);
            one(~Chars());
            break;
        case 'b':
            if (inClass)
                one(range('\b', '\b'));
            break; // a word boundary matches no character
        case 'B':
            if (inClass)
                one(range('B', 'B'));
            break;
        default:
            if (!inClass && c >= '1' && c <= '9') { // a back-reference
                atom.chars = ~Chars();
                atom.varies = true;
            } else {
                one(range(static_cast<unsigned char>(c), static_cast<unsigned char>(c)));
            }
        }
        return atom;
    }

    // The class "[...]" at pos_: the characters it matches.
    Chars charClass() {
        ++pos_;
        const bool negate = more() && p_[pos_] == '^';
        if (negate)
            ++pos_;
        auto member = [&]() -> Atom {
            if (p_[pos_] == '\\')
                return escape(true);
            Atom atom;
            atom.single = true;
            // "[:alpha:]", "[.a.]" or "[=a=]" inside the brackets.
            if (p_[pos_] == '[' && pos_ + 1 < p_.size() &&
                std::string_view(":.=").find(p_[pos_ + 1]) != std::string_view::npos) {
                const char close[] = {p_[pos_ + 1], ']'};
                if (const size_t end = p_.find(std::string_view(close, 2), pos_ + 2); end != std::string_view::npos) {
                    atom.chars = close[0] == ':' ? namedClass(p_.substr(pos_ + 2, end - pos_ - 2)) : ~Chars();
                    pos_ = end + 2;
                    return atom;
                }
            }
            atom.chars.set(static_cast<unsigned char>(p_[pos_++]));
            return atom;
        };
        auto only = [](const Atom& atom) -> std::optional<unsigned char> {
            if (atom.chars.count() != 1)
                return std::nullopt;
            for (unsigned c = 0; c < 256; ++c) {
                if (atom.chars.test(c))
                    return static_cast<unsigned char>(c);
            }
            return std::nullopt;
        };
        Chars chars;
        while (more() && p_[pos_] != ']') {
            const Atom low = member();
            // "a-z": a range between two characters; "-" first or last is itself.
            if (more() && p_[pos_] == '-' && pos_ + 1 < p_.size() && p_[pos_ + 1] != ']') {
                ++pos_;
                const Atom high = member();
                const auto from = only(low);
                const auto to = only(high);
                if (from && to && *from <= *to)
                    chars |= range(*from, *to);
                else
                    chars |= low.chars | high.chars | range('-', '-');
                continue;
            }
            chars |= low.chars;
        }
        if (!more()) {
            ok_ = false;
            return chars;
        }
        ++pos_; // ']'
        return negate ? ~chars : chars;
    }

    // The atom at pos_: a character, '.', a class, an escape, '^' or '$'.
    Atom atom() {
        const char c = p_[pos_];
        if (c == '[')
            return {charClass(), true};
        if (c == '\\')
            return escape(false);
        ++pos_;
        Atom atom;
        if (c == '^' || c == '$')
            return atom; // matches no character
        atom.chars = c == '.' ? ~(range('\n', '\n') | range('\r', '\r'))
                              : range(static_cast<unsigned char>(c), static_cast<unsigned char>(c));
        atom.single = true;
        return atom;
    }

    static Body bodyOf(const Atom& atom) {
        Body body;
        if (atom.varies) { // a back-reference: any text, perhaps empty
            body.all = body.variable = atom.chars;
            body.hasVariable = body.elastic = true;
            body.oneLength = false;
        } else if (atom.single) {
            body.all = atom.chars;
            body.leading = body.trailing = {atom.chars};
            body.canBeEmpty = false;
            body.length = 1;
        }
        return body; // else '^', '$' or '\b': no character
    }

    // The quantifier at pos_, if any: "*", "+", "?", "{n}", "{n,}" or
    // "{n,m}", each perhaps lazy. A '{' that starts none is a literal.
    std::optional<Repeat> quantifier() {
        if (!more())
            return std::nullopt;
        Repeat repeat;
        const char c = p_[pos_];
        if (c == '*' || c == '+' || c == '?') {
            repeat.low = c == '+' ? 1 : 0;
            repeat.high = c == '?' ? 1 : kMany;
            ++pos_;
        } else if (c == '{') {
            size_t i = pos_ + 1;
            auto number = [&](unsigned& value) {
                const size_t start = i;
                for (value = 0; i < p_.size() && std::isdigit(static_cast<unsigned char>(p_[i])); ++i)
                    value = std::min(value * 10 + static_cast<unsigned>(p_[i] - '0'), kMany);
                return i > start;
            };
            if (!number(repeat.low))
                return std::nullopt;
            repeat.high = repeat.low;
            if (i < p_.size() && p_[i] == ',') {
                ++i;
                if (!number(repeat.high))
                    repeat.high = kMany;
            }
            if (i >= p_.size() || p_[i] != '}')
                return std::nullopt;
            pos_ = i + 1;
        } else {
            return std::nullopt;
        }
        if (more() && p_[pos_] == '?')
            ++pos_; // lazy
        return repeat;
    }

    // Whether the matches of a part that may match more than once in a row
    // split a name in one way only: each starts or ends with a character
    // that its optional, repeating and alternative parts cannot match.
    static bool hasSeparator(const Body& body) {
        auto apart = [&](const Chars& chars) { return chars.any() && (chars & body.variable).none(); };
        return std::any_of(body.leading.begin(), body.leading.end(), apart) ||
               std::any_of(body.trailing.begin(), body.trailing.end(), apart);
    }

    // Appends `part`, matched `repeat` times in a row, to the sequence `body`.
    static void append(Body& body, const Body& part, Repeat repeat) {
        const bool again = repeat.high >= 2; // it may match more than once in a row
        body.nestedRepeat = body.nestedRepeat || part.nestedRepeat ||
                            (again && (part.ambiguous || (part.elastic && !hasSeparator(part))));
        // A fixed text matched an exact number of times is that text written
        // out: a{2} is aa, so (a{2}|aa) has two equal alternatives.
        if (repeat.low == repeat.high && repeat.low >= 2 && !part.hasVariable && !part.leading.empty() &&
            part.leading.size() * repeat.low <= kSpelledOut) {
            for (unsigned k = 0; k < repeat.low; ++k)
                append(body, part, Repeat{});
            return;
        }
        body.all |= part.all;
        body.ambiguous = body.ambiguous || part.ambiguous;
        body.elastic = body.elastic || part.elastic || (repeat.low != repeat.high && part.all.any());
        body.canBeEmpty = body.canBeEmpty && (part.canBeEmpty || repeat.low == 0);
        if (part.oneLength && repeat.low == repeat.high)
            body.length = std::min(body.length + part.length * repeat.low, size_t{kMany});
        else
            body.oneLength = false;
        if (repeat.low == 1 && repeat.high == 1) {
            // Matched once: its one-character ends extend this body's.
            body.variable |= part.variable;
            if (!body.hasVariable)
                body.leading.insert(body.leading.end(), part.leading.begin(), part.leading.end());
            if (part.hasVariable)
                body.trailing = part.trailing;
            else
                body.trailing.insert(body.trailing.end(), part.trailing.begin(), part.trailing.end());
            body.hasVariable = body.hasVariable || part.hasVariable;
            return;
        }
        // Optional or repeated: every character it matches is variable.
        body.variable |= part.all;
        body.trailing.clear();
        body.hasVariable = true;
    }

    // One of several alternatives, each compared with every other one.
    static Body alternatives(const std::vector<Body>& branches) {
        Body body;
        body.canBeEmpty = false;
        bool fixed = true;         // every alternative is one fixed text
        bool someEmpty = false;    // an alternative can match the empty text ...
        bool someNonEmpty = false; // ... and another cannot: (a|) is elastic
        Chars starts;              // the characters an alternative can start with
        for (const auto& branch : branches) {
            body.all |= branch.all;
            body.canBeEmpty = body.canBeEmpty || branch.canBeEmpty;
            body.elastic = body.elastic || branch.elastic;
            body.ambiguous = body.ambiguous || branch.ambiguous;
            body.nestedRepeat = body.nestedRepeat || branch.nestedRepeat;
            (branch.canBeEmpty ? someEmpty : someNonEmpty) = true;
            fixed = fixed && !branch.hasVariable;
            if (!branch.leading.empty())
                starts |= branch.leading.front();
        }
        body.elastic = body.elastic || (someEmpty && someNonEmpty);
        body.length = branches.front().length;
        body.oneLength = std::all_of(branches.begin(), branches.end(), [&](const Body& branch) {
            return branch.oneLength && branch.length == body.length;
        });
        if (!fixed) {
            // Texts that are not fixed are not compared one by one: of
            // different lengths, as in ((a|ab)|b), they are elastic.
            body.elastic = body.elastic || !body.oneLength;
        } else {
            // Fixed texts (their `leading` spells them out), pair by pair.
            for (size_t i = 0; i < branches.size(); ++i) {
                for (size_t j = i + 1; j < branches.size(); ++j) {
                    const auto* shorter = &branches[i].leading;
                    const auto* longer = &branches[j].leading;
                    if (shorter->size() > longer->size())
                        std::swap(shorter, longer);
                    bool prefix = !shorter->empty(); // the shorter text can start the longer one
                    for (size_t k = 0; k < shorter->size(); ++k)
                        prefix = prefix && ((*shorter)[k] & (*longer)[k]).any();
                    if (shorter->size() == longer->size()) {
                        // (a|a) and ([a-z]|\w) match one text in two ways.
                        body.ambiguous = body.ambiguous || prefix;
                    } else {
                        // (a|aa), (a|ab|b): what the longer text adds can
                        // start another match, so "ab" is a.b or ab.
                        body.elastic = body.elastic || (prefix && ((*longer)[shorter->size()] & starts).any());
                    }
                }
            }
            if (body.oneLength) {
                // (i|o) reads as [io] and (ab|cd) as [ac][bd].
                body.leading.assign(body.length, Chars());
                for (const auto& branch : branches) {
                    for (size_t k = 0; k < body.leading.size() && k < branch.leading.size(); ++k)
                        body.leading[k] |= branch.leading[k];
                }
                body.trailing = body.leading;
                return body;
            }
        }
        // Which alternative matches decides the characters at each place:
        // they all count as variable.
        body.variable = body.all;
        body.hasVariable = true;
        return body;
    }

    // Alternatives separated by '|', up to the ')' that closes the group
    // (depth > 0) or the end of the pattern.
    Body sequence(int depth) {
        std::vector<Body> branches{branch(depth)};
        while (more() && p_[pos_] == '|') {
            ++pos_;
            branches.push_back(branch(depth));
        }
        if (depth == 0 && more())
            ok_ = false; // an unbalanced ')'
        return branches.size() == 1 ? std::move(branches.front()) : alternatives(branches);
    }

    // One alternative: atoms and groups, each perhaps quantified.
    Body branch(int depth) {
        Body body;
        while (more() && p_[pos_] != '|' && p_[pos_] != ')') {
            Body part;
            if (p_[pos_] == '(') {
                ++pos_;
                const auto rest = p_.substr(pos_);
                const bool lookahead = rest.starts_with("?=") || rest.starts_with("?!");
                if (lookahead || rest.starts_with("?:"))
                    pos_ += 2;
                Body inner = sequence(depth + 1);
                if (!more() || p_[pos_] != ')') {
                    ok_ = false;
                    break;
                }
                ++pos_;
                if (lookahead)
                    part.nestedRepeat = inner.nestedRepeat; // it matches no character
                else
                    part = std::move(inner);
            } else {
                part = bodyOf(atom());
                if (!ok_)
                    break;
            }
            Repeat repeat;
            if (const auto quantified = quantifier()) {
                repeat = *quantified;
                while (quantifier()) // a quantifier on a quantified atom: libstdc++ reads a++ as (a+)+
                    stacked_ = true;
            }
            append(body, part, repeat);
        }
        return body;
    }

    std::string_view p_;
    size_t pos_ = 0;
    bool ok_ = true;
    bool stacked_ = false;
};

// A defensive cap: an adversarial convention.yaml could otherwise stall the
// run. Patterns longer than 256 characters, and the shapes
// NestedRepeatScanner finds, are rejected; the routine clock/reset patterns
// such as ^clk(_[a-z0-9]+)*_i?$ are accepted.
bool looksLikeRedos(const std::string& pattern) {
    return pattern.size() > 256 || NestedRepeatScanner(pattern).found();
}

// A pattern the checker cannot use would otherwise become an INFO finding
// that --fail-on warn hides, silently disabling the rule: reject it here.
void validatePattern(const std::string& path, const char* key, const std::string& pattern) {
    if (pattern.empty())
        return;
    if (looksLikeRedos(pattern))
        badConvention(path, fmt::format("key '{}' regex is rejected: longer than 256 characters or a "
                                        "nested-quantifier (ReDoS) pattern such as (a+)+, (a*)* or (a|b+)+",
                                        key));
    try {
        std::regex compiled(pattern);
    } catch (const std::regex_error& e) {
        badConvention(path, fmt::format("key '{}' has an invalid regex '{}': {}", key, pattern, e.what()));
    }
}

// Observations whose scopePath is a source file, not an instance path:
// they come from the source-text and syntax scanners and have no port.
bool isFileScoped(StyleObservation::Kind kind) {
    using K = StyleObservation::Kind;
    switch (kind) {
    case K::LineTooLong:
    case K::HardTab:
    case K::TrailingWhitespace:
    case K::MultipleModulesPerFile:
    case K::FileNameMismatch:
    case K::BareIntegerLiteral:
    case K::WildcardPortConnection:
        return true;
    default:
        return false;
    }
}

// Whether the convention rules ask for this style observation to be
// reported. The extractor and scanners record observations regardless of
// the rules file; every kind maps to the key that enables it, so a custom
// or prefix-only file controls exactly which style rules run.
bool styleRuleEnabled(StyleObservation::Kind kind, const ConventionRules& rules) {
    using K = StyleObservation::Kind;
    switch (kind) {
    case K::LegacyAlwaysBlock:
        return rules.prohibitLegacyAlways;
    case K::AnonymousEnum:
        return rules.prohibitAnonymousEnums;
    case K::UnnamedGenerateBlock:
        return rules.requireNamedGenerateBlocks;
    case K::ParameterNameViolation:
        return !rules.parameterCasePattern.empty();
    case K::TypedefSuffixViolation:
        return !rules.typedefSuffixPattern.empty();
    case K::ResetPolarityBad:
        return rules.enforceResetStyle;
    case K::MissingDSuffix:
        return !rules.combInputSuffix.empty();
    case K::WildcardPortConnection:
        return rules.prohibitWildcardPortConnections;
    case K::BareIntegerLiteral:
        return rules.requireSizedLiterals;
    case K::MissingQSuffix:
        return !rules.regOutputSuffix.empty();
    case K::BannedStateType:
        return rules.prohibitTwoStateTypes;
    case K::MissingCaseDefault:
        return rules.requireCaseDefault;
    case K::MissingUniqueCase:
        return rules.requireUniqueCase;
    case K::LineTooLong:
        return rules.maxLineLength > 0;
    case K::HardTab:
        return rules.prohibitHardTabs;
    case K::TrailingWhitespace:
        return rules.prohibitTrailingWhitespace;
    case K::MultipleModulesPerFile:
        return rules.prohibitMultipleModulesPerFile;
    case K::FileNameMismatch:
        return rules.enforceFileModuleMatch;
    }
    return false;
}

// The rule_id of a style observation: the key styleRuleEnabled reads.
const char* styleRuleId(StyleObservation::Kind kind) {
    using K = StyleObservation::Kind;
    switch (kind) {
    case K::LegacyAlwaysBlock:
        return "prohibit_legacy_always";
    case K::AnonymousEnum:
        return "prohibit_anonymous_enums";
    case K::UnnamedGenerateBlock:
        return "require_named_generate_blocks";
    case K::ParameterNameViolation:
        return "parameter_case_pattern";
    case K::TypedefSuffixViolation:
        return "typedef_suffix_pattern";
    case K::ResetPolarityBad:
        return "enforce_reset_style";
    case K::MissingDSuffix:
        return "comb_input_suffix";
    case K::WildcardPortConnection:
        return "prohibit_wildcard_port_connections";
    case K::BareIntegerLiteral:
        return "require_sized_literals";
    case K::MissingQSuffix:
        return "reg_output_suffix";
    case K::BannedStateType:
        return "prohibit_two_state_types";
    case K::MissingCaseDefault:
        return "require_case_default";
    case K::MissingUniqueCase:
        return "require_unique_case";
    case K::LineTooLong:
        return "max_line_length";
    case K::HardTab:
        return "prohibit_hard_tabs";
    case K::TrailingWhitespace:
        return "prohibit_trailing_whitespace";
    case K::MultipleModulesPerFile:
        return "prohibit_multiple_modules_per_file";
    case K::FileNameMismatch:
        return "enforce_file_module_match";
    }
    return "";
}

} // namespace

const std::vector<std::string>& conventionRuleIds() {
    static const std::vector<std::string> ids = {"input_naming",
                                                 "output_naming",
                                                 "inout_suffix",
                                                 "instance_prefix",
                                                 "lowercase_port_names",
                                                 "active_low_suffix",
                                                 "reject_digit_only_suffix",
                                                 "clock_pattern",
                                                 "reset_pattern",
                                                 "parameter_case_pattern",
                                                 "typedef_suffix_pattern",
                                                 "prohibit_legacy_always",
                                                 "prohibit_anonymous_enums",
                                                 "require_named_generate_blocks",
                                                 "enforce_reset_style",
                                                 "comb_input_suffix",
                                                 "prohibit_wildcard_port_connections",
                                                 "require_sized_literals",
                                                 "reg_output_suffix",
                                                 "prohibit_two_state_types",
                                                 "require_case_default",
                                                 "require_unique_case",
                                                 "max_line_length",
                                                 "prohibit_hard_tabs",
                                                 "prohibit_trailing_whitespace",
                                                 "prohibit_multiple_modules_per_file",
                                                 "enforce_file_module_match"};
    return ids;
}

ConventionRules loadConventionRules(const std::string& yamlPath) {
    // yaml-cpp throws on malformed/adversarial YAML (deep nesting, anchor
    // cycles, EOF mid-document); surface it as a runtime_error naming the
    // file so the caller reports it instead of aborting.
    YAML::Node root;
    try {
        root = YAML::LoadFile(yamlPath);
    } catch (const YAML::BadFile&) {
        badConvention(yamlPath, "cannot open file");
    } catch (const YAML::Exception& e) {
        badConvention(yamlPath, std::string("YAML parse error: ") + e.what());
    }
    if (!root || !root.IsMap())
        badConvention(yamlPath, "expected a YAML mapping at the root");

    ConventionRules rules;
    // A typo must fail loudly: an ignored key silently changes which
    // rules run, and every convention INFO counts toward the exit code.
    try {
        for (const auto& entry : root) {
            const auto key = entry.first.as<std::string>();
            const auto& value = entry.second;
            auto str = [&] { return stringValue(value, key, yamlPath); };
            auto flag = [&] { return typedValue<bool>(value, key, "true or false", yamlPath); };

            if (key == "input_prefix" || key == "inputPrefix")
                rules.inputPrefix = str();
            else if (key == "output_prefix" || key == "outputPrefix")
                rules.outputPrefix = str();
            else if (key == "instance_prefix" || key == "instancePrefix")
                rules.instancePrefix = str();
            else if (key == "input")
                rules.inputPrefix = nestedPrefix(value, key, yamlPath);
            else if (key == "output")
                rules.outputPrefix = nestedPrefix(value, key, yamlPath);
            else if (key == "instance")
                rules.instancePrefix = nestedPrefix(value, key, yamlPath);
            else if (key == "clock_pattern")
                rules.clockPattern = str();
            else if (key == "reset_pattern")
                rules.resetPattern = str();
            else if (key == "active_low_suffix")
                rules.activeLowSuffix = str();
            else if (key == "lowercase_port_names")
                rules.lowercasePortNames = flag();
            else if (key == "parameter_case_pattern")
                rules.parameterCasePattern = str();
            else if (key == "typedef_suffix_pattern")
                rules.typedefSuffixPattern = str();
            // Suffix fields accept a comma-separated list of alternates
            // ("_o,_po,_no") for differential-pair and compound markers.
            else if (key == "input_suffix")
                rules.inputSuffixes = splitCsv(str());
            else if (key == "output_suffix")
                rules.outputSuffixes = splitCsv(str());
            else if (key == "inout_suffix")
                rules.inoutSuffixes = splitCsv(str());
            else if (key == "reg_output_suffix" || key == "comb_input_suffix") {
                const std::string supported = key == "reg_output_suffix" ? "_q" : "_d";
                const auto suffix = str();
                if (!suffix.empty() && suffix != supported)
                    badConvention(yamlPath, fmt::format("key '{}' supports only \"{}\" or \"\" (got \"{}\")", key,
                                                        supported, suffix));
                (key == "reg_output_suffix" ? rules.regOutputSuffix : rules.combInputSuffix) = suffix;
            } else if (key == "require_sized_literals")
                rules.requireSizedLiterals = flag();
            else if (key == "prohibit_legacy_always")
                rules.prohibitLegacyAlways = flag();
            else if (key == "prohibit_anonymous_enums")
                rules.prohibitAnonymousEnums = flag();
            else if (key == "prohibit_two_state_types")
                rules.prohibitTwoStateTypes = flag();
            else if (key == "require_named_generate_blocks")
                rules.requireNamedGenerateBlocks = flag();
            else if (key == "enforce_reset_style")
                rules.enforceResetStyle = flag();
            else if (key == "require_unique_case")
                rules.requireUniqueCase = flag();
            else if (key == "require_case_default")
                rules.requireCaseDefault = flag();
            else if (key == "prohibit_wildcard_port_connections")
                rules.prohibitWildcardPortConnections = flag();
            else if (key == "reject_digit_only_suffix")
                rules.rejectDigitOnlySuffix = flag();
            else if (key == "max_line_length")
                rules.maxLineLength = typedValue<int>(value, key, "an integer", yamlPath);
            else if (key == "prohibit_hard_tabs")
                rules.prohibitHardTabs = flag();
            else if (key == "prohibit_trailing_whitespace")
                rules.prohibitTrailingWhitespace = flag();
            else if (key == "prohibit_multiple_modules_per_file")
                rules.prohibitMultipleModulesPerFile = flag();
            else if (key == "enforce_file_module_match")
                rules.enforceFileModuleMatch = flag();
            else
                badConvention(yamlPath,
                              fmt::format("unknown key '{}' (see 'svlens help conn' for the convention keys)", key));
        }
    } catch (const YAML::Exception& e) {
        badConvention(yamlPath, std::string("malformed value: ") + e.what());
    }
    validatePattern(yamlPath, "clock_pattern", rules.clockPattern);
    validatePattern(yamlPath, "reset_pattern", rules.resetPattern);
    validatePattern(yamlPath, "parameter_case_pattern", rules.parameterCasePattern);
    validatePattern(yamlPath, "typedef_suffix_pattern", rules.typedefSuffixPattern);
    return rules;
}

ConventionChecker::ConventionChecker(const ConventionRules& rules) : rules_(rules) {}

std::vector<Issue> ConventionChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;

    // Round 36 lowRISC-style: pre-compile regexes once and cache. An
    // invalid pattern skips its check and is reported as exactly one
    // CONVENTION INFO entry thanks to the `attempted` flag on the cache.
    // Rules loaded from YAML were already validated by
    // loadConventionRules; this guard covers rules built in code.
    auto tryCompileCached = [&issues](const std::string& pattern, const char* label,
                                      CachedRegex& cache) -> const std::regex* {
        if (pattern.empty())
            return nullptr;
        if (cache.attempted)
            return cache.re ? &*cache.re : nullptr;
        cache.attempted = true;
        if (looksLikeRedos(pattern)) {
            Issue issue;
            issue.type = Issue::Type::CONVENTION;
            issue.severity = Issue::Severity::INFO;
            issue.ruleId = label;
            issue.detail = fmt::format("convention rule '{}' rejected (length {} or "
                                       "nested-quantifier ReDoS signature) -- skipping",
                                       label, pattern.size());
            issues.push_back(std::move(issue));
            return nullptr;
        }
        try {
            cache.re.emplace(pattern);
            return &*cache.re;
        } catch (const std::regex_error& e) {
            Issue issue;
            issue.type = Issue::Type::CONVENTION;
            issue.severity = Issue::Severity::INFO;
            issue.ruleId = label;
            issue.detail = fmt::format(
                "convention rule '{}' has invalid regex '{}': {}",
                label, pattern, e.what());
            issues.push_back(std::move(issue));
            return nullptr;
        }
    };

    const std::regex* clockRe = tryCompileCached(rules_.clockPattern, "clock_pattern", cachedClock_);
    const std::regex* resetRe = tryCompileCached(rules_.resetPattern, "reset_pattern", cachedReset_);

    // Check port naming conventions
    for (auto& port : graph.allPorts) {
        // Round 36: lowRISC-style auxiliary checks fire BEFORE the
        // direction-prefix check so a name that matches a clock or
        // reset pattern is excused from the i_/o_ requirement.
        bool isClockLike = clockRe && std::regex_match(port.portName, *clockRe);
        bool isResetLike = resetRe && std::regex_match(port.portName, *resetRe);

        if (rules_.lowercasePortNames) {
            for (char c : port.portName) {
                if (c >= 'A' && c <= 'Z') {
                    Issue issue;
                    issue.type = Issue::Type::CONVENTION;
                    issue.severity = Issue::Severity::INFO;
                    issue.port = port;
                    issue.ruleId = "lowercase_port_names";
                    issue.detail = fmt::format(
                        "port '{}' is not lowercase (lowRISC-style requires "
                        "snake_case)", port.portName);
                    issues.push_back(std::move(issue));
                    break;
                }
            }
        }

        // Active-low suffix: a port whose name ends with the suffix
        // should be a reset OR an explicit active-low signal.
        // Heuristic: just verify the suffix appears on at least the
        // declared reset; we cannot detect intent without semantic
        // info, so emit only when activeLowSuffix is configured AND
        // the port is in `In` direction yet does NOT match either
        // the clock or reset patterns -- a defensive informational
        // hint.
        if (!rules_.activeLowSuffix.empty() &&
            port.direction == slang::ast::ArgumentDirection::In &&
            port.portName.ends_with(rules_.activeLowSuffix) &&
            !isResetLike && !isClockLike) {
            Issue issue;
            issue.type = Issue::Type::CONVENTION;
            issue.severity = Issue::Severity::INFO;
            issue.port = port;
            issue.ruleId = "active_low_suffix";
            issue.detail = fmt::format(
                "input port '{}' has active-low suffix '{}' but does not "
                "match the configured reset/clock pattern -- verify intent",
                port.portName, rules_.activeLowSuffix);
            issues.push_back(std::move(issue));
        }

        // Round 37 reject_digit_only_suffix: lowRISC prohibits names
        // ending with `_<digit>+` (e.g., `foo_1`, `bar_2`). Pipeline
        // stages should use `q2`, `q3` (joined to `_q`) instead.
        if (rules_.rejectDigitOnlySuffix) {
            // Match `_[0-9]+$` -- underscore followed by digits to EOL.
            const auto& nm = port.portName;
            auto pos = nm.rfind('_');
            if (pos != std::string::npos && pos + 1 < nm.size()) {
                bool all_digits = true;
                for (size_t i = pos + 1; i < nm.size(); ++i) {
                    if (!std::isdigit(static_cast<unsigned char>(nm[i]))) {
                        all_digits = false;
                        break;
                    }
                }
                if (all_digits) {
                    Issue issue;
                    issue.type = Issue::Type::CONVENTION;
                    issue.severity = Issue::Severity::INFO;
                    issue.port = port;
                    issue.ruleId = "reject_digit_only_suffix";
                    issue.detail = fmt::format(
                        "port '{}' has `_<digit>` suffix (lowRISC prohibits "
                        "this; use `_q2`/`_q3` for pipeline stages)",
                        port.portName);
                    issues.push_back(std::move(issue));
                }
            }
        }

        // Round 37 lowRISC suffix mode: a port matches the direction
        // contract when the prefix OR ANY suffix is satisfied. All
        // empty disables the per-direction check entirely.
        auto matches_direction =
            [&](const std::string& prefix,
                const std::vector<std::string>& suffixes) {
                if (prefix.empty() && suffixes.empty())
                    return true;  // no rule -> accept anything
                if (!prefix.empty() && port.portName.starts_with(prefix))
                    return true;
                for (const auto& sfx : suffixes) {
                    if (!sfx.empty() && port.portName.ends_with(sfx))
                        return true;
                }
                return false;
            };
        auto direction_msg =
            [](const std::string& prefix,
               const std::vector<std::string>& suffixes,
               std::string& out) {
                std::string sfx_label;
                for (size_t i = 0; i < suffixes.size(); ++i) {
                    if (suffixes[i].empty()) continue;
                    if (!sfx_label.empty()) sfx_label += " | ";
                    sfx_label += "'" + suffixes[i] + "'";
                }
                if (!prefix.empty() && !sfx_label.empty()) {
                    out = "expected prefix '" + prefix + "' or suffix " +
                          sfx_label;
                } else if (!prefix.empty()) {
                    out = "expected prefix '" + prefix + "'";
                } else {
                    out = "expected suffix " + sfx_label;
                }
            };

        // Direction-prefix/suffix: skip when the port is a recognized
        // clock or reset (those have their own naming pattern).
        if (port.direction == slang::ast::ArgumentDirection::In) {
            if (isClockLike || isResetLike)
                continue;
            if (!matches_direction(rules_.inputPrefix, rules_.inputSuffixes)) {
                std::string contract;
                direction_msg(rules_.inputPrefix, rules_.inputSuffixes, contract);
                Issue issue;
                issue.type = Issue::Type::CONVENTION;
                issue.severity = Issue::Severity::INFO;
                issue.port = port;
                issue.ruleId = "input_naming";
                issue.detail = fmt::format(
                    "input port '{}' does not follow naming convention ({})",
                    port.portName, contract);
                issues.push_back(std::move(issue));
            }
        } else if (port.direction == slang::ast::ArgumentDirection::Out) {
            if (!matches_direction(rules_.outputPrefix, rules_.outputSuffixes)) {
                std::string contract;
                direction_msg(rules_.outputPrefix, rules_.outputSuffixes, contract);
                Issue issue;
                issue.type = Issue::Type::CONVENTION;
                issue.severity = Issue::Severity::INFO;
                issue.port = port;
                issue.ruleId = "output_naming";
                issue.detail = fmt::format(
                    "output port '{}' does not follow naming convention ({})",
                    port.portName, contract);
                issues.push_back(std::move(issue));
            }
        } else if (port.direction == slang::ast::ArgumentDirection::InOut) {
            // Round 37: explicit `_io` suffix list for bidirectional
            // ports. No prefix counterpart; only check when configured.
            if (!rules_.inoutSuffixes.empty()) {
                bool ok = false;
                for (const auto& sfx : rules_.inoutSuffixes) {
                    if (!sfx.empty() && port.portName.ends_with(sfx)) {
                        ok = true; break;
                    }
                }
                if (!ok) {
                    std::string sfx_label;
                    for (size_t i = 0; i < rules_.inoutSuffixes.size(); ++i) {
                        if (rules_.inoutSuffixes[i].empty()) continue;
                        if (!sfx_label.empty()) sfx_label += " | ";
                        sfx_label += "'" + rules_.inoutSuffixes[i] + "'";
                    }
                    Issue issue;
                    issue.type = Issue::Type::CONVENTION;
                    issue.severity = Issue::Severity::INFO;
                    issue.port = port;
                    issue.ruleId = "inout_suffix";
                    issue.detail = fmt::format(
                        "inout port '{}' does not follow naming convention "
                        "(expected suffix {})",
                        port.portName, sfx_label);
                    issues.push_back(std::move(issue));
                }
            }
        }
    }

    // Check instance naming conventions. Round 37: skip the top
    // module path because the top is the user-named DUT, not an
    // instantiation site subject to the `u_` prefix rule.
    std::set<std::string> checkedInstances;
    std::unordered_map<std::string, slang::SourceLocation> instanceLocations; // "<parent>.<inst>" -> location
    if (!rules_.instancePrefix.empty())
        for (const auto& inst : graph.instances)
            instanceLocations.emplace(inst.scopePath + "." + inst.name, inst.location);
    for (auto& port : graph.allPorts) {
        const auto& path = port.instancePath;
        if (checkedInstances.contains(path))
            continue;
        checkedInstances.insert(path);
        if (path == graph.topModule)
            continue;

        // Extract the last component of the instance path (after last '.')
        std::string instName = path;
        auto dotPos = path.rfind('.');
        if (dotPos != std::string::npos) {
            instName = path.substr(dotPos + 1);
        }

        if (!rules_.instancePrefix.empty() &&
            !instName.starts_with(rules_.instancePrefix)) {
            Issue issue;
            issue.type = Issue::Type::CONVENTION;
            issue.severity = Issue::Severity::INFO;
            // Anchor on the instance itself ("<parent>.<inst>"), not on an
            // arbitrary port of it; the parent scope is where it is named.
            issue.port.instancePath = dotPos != std::string::npos ? path.substr(0, dotPos) : std::string{};
            issue.port.portName = instName;
            issue.port.direction = port.direction;
            if (const auto it = instanceLocations.find(path); it != instanceLocations.end())
                issue.port.location = it->second;
            issue.ruleId = "instance_prefix";
            issue.detail = fmt::format(
                "instance '{}' does not follow naming convention (expected prefix '{}')",
                instName, rules_.instancePrefix);
            issues.push_back(std::move(issue));
        }
    }

    // Round 38 US-38D: parameter case pattern check. Uses the same
    // tryCompileCached guard added at the top of this function for
    // malformed patterns.
    const std::regex* paramRe = tryCompileCached(rules_.parameterCasePattern, "parameter_case_pattern", cachedParam_);
    if (paramRe) {
        for (const auto& cap : graph.parameters) {
            if (cap.name.empty()) continue;
            if (!std::regex_match(cap.name, *paramRe)) {
                Issue issue;
                issue.type = Issue::Type::CONVENTION;
                issue.severity = Issue::Severity::INFO;
                PortInfo p;
                p.instancePath = cap.scopePath;
                p.portName = cap.name;
                p.location = cap.location;
                issue.port = std::move(p);
                issue.ruleId = "parameter_case_pattern";
                issue.detail = fmt::format(
                    "parameter '{}' does not follow naming convention "
                    "(expected pattern '{}')",
                    cap.name, rules_.parameterCasePattern);
                issues.push_back(std::move(issue));
            }
        }
    }

    // Round 38 US-38E: typedef suffix pattern check.
    const std::regex* typedefRe =
        tryCompileCached(rules_.typedefSuffixPattern, "typedef_suffix_pattern", cachedTypedef_);
    if (typedefRe) {
        for (const auto& cap : graph.typedefs) {
            if (cap.name.empty()) continue;
            if (!std::regex_search(cap.name, *typedefRe)) {
                Issue issue;
                issue.type = Issue::Type::CONVENTION;
                issue.severity = Issue::Severity::INFO;
                PortInfo p;
                p.instancePath = cap.scopePath;
                p.portName = cap.name;
                p.location = cap.location;
                issue.port = std::move(p);
                issue.ruleId = "typedef_suffix_pattern";
                issue.detail = fmt::format(
                    "typedef '{}' does not follow naming convention "
                    "(expected suffix pattern '{}')",
                    cap.name, rules_.typedefSuffixPattern);
                issues.push_back(std::move(issue));
            }
        }
    }

    // Round 38: surface ConnectionExtractor / scanner style observations.
    // Each style rule runs only when the convention YAML enables it (see
    // styleRuleEnabled), and the `_q` rule is reported once per register
    // (the extractor sees every assignment, e.g. the reset and the update
    // branch of the same always_ff).
    using Kind = StyleObservation::Kind;
    std::set<std::pair<std::string, std::string>> seenRegisters;
    for (const auto& obs : graph.styleObservations) {
        if (!styleRuleEnabled(obs.kind, rules_))
            continue;
        if (obs.kind == Kind::MissingQSuffix && !seenRegisters.emplace(obs.scopePath, obs.name).second)
            continue;

        Issue issue;
        issue.type = Issue::Type::CONVENTION;
        issue.severity = Issue::Severity::INFO;
        issue.port.location = obs.location;
        if (isFileScoped(obs.kind)) {
            // Source-text findings have a file and line but no port; their
            // report locator is `file:line` (see Issue::subject).
            issue.file = obs.scopePath;
        } else {
            issue.port.instancePath = obs.scopePath;
            issue.port.portName = obs.name.empty() ? std::string("<no-name>") : obs.name;
        }
        issue.ruleId = styleRuleId(obs.kind);
        issue.detail = obs.detail;
        // Propagate line/column so JSON consumers get structured
        // fields instead of having to regex-parse detail.
        issue.lineNumber = obs.lineNumber;
        issue.columnNumber = obs.columnNumber;
        issues.push_back(std::move(issue));
    }

    return issues;
}

} // namespace connect
