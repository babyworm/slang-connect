#include "BaselineDiff.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <utility>

namespace metrics {

namespace {

namespace fs = std::filesystem;

// Minimal DOM for the parts of a baseline report the diff reads.
struct JsonValue {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::vector<JsonValue> items;
    std::vector<std::pair<std::string, JsonValue>> members;

    const JsonValue* member(std::string_view key) const {
        for (auto& [k, v] : members)
            if (k == key)
                return &v;
        return nullptr;
    }
};

// Strict RFC 8259 reader. Only the top-level members named in `keep` are
// stored; every other value is syntax-checked and dropped, so a baseline that
// carries a large raw_graph does not have to be held in memory twice.
class JsonReader {
public:
    explicit JsonReader(std::string_view text) : s_(text) {}

    bool readDocument(JsonValue& out, const std::vector<std::string_view>& keep) {
        if (s_.substr(0, 3) == "\xEF\xBB\xBF")
            pos_ = 3; // tolerate a UTF-8 BOM
        skipWs();
        // A top-level value that is not an object is syntax-checked but not
        // kept; the caller sees Kind::Null and reports "not a metrics report".
        if (peek('{') ? !object(&out, 0, &keep) : !value(nullptr, 0))
            return false;
        skipWs();
        if (pos_ != s_.size())
            return fail("unexpected characters after the JSON value");
        return true;
    }

    const std::string& error() const { return error_; }

private:
    static constexpr int kMaxDepth = 512;
    std::string_view s_;
    size_t pos_ = 0;
    std::string error_;

    bool peek(char c) const { return pos_ < s_.size() && s_[pos_] == c; }

    void skipWs() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r'))
            ++pos_;
    }

    bool fail(std::string_view what) {
        size_t line = 1, col = 1;
        for (size_t i = 0; i < pos_ && i < s_.size(); ++i) {
            if (s_[i] == '\n') {
                ++line;
                col = 1;
            } else
                ++col;
        }
        error_ = std::string(what) + " at line " + std::to_string(line) + ", column " + std::to_string(col);
        return false;
    }

    bool value(JsonValue* out, int depth) {
        if (depth > kMaxDepth)
            return fail("nesting too deep");
        skipWs();
        if (pos_ >= s_.size())
            return fail("unexpected end of input");
        switch (s_[pos_]) {
        case '{':
            return object(out, depth, nullptr);
        case '[':
            return array(out, depth);
        case '"':
            if (out)
                out->kind = JsonValue::Kind::String;
            return string(out ? &out->text : nullptr);
        case 't':
            return literal("true", out, JsonValue::Kind::Bool, true);
        case 'f':
            return literal("false", out, JsonValue::Kind::Bool, false);
        case 'n':
            return literal("null", out, JsonValue::Kind::Null, false);
        default:
            return number(out);
        }
    }

    bool literal(std::string_view word, JsonValue* out, JsonValue::Kind kind, bool b) {
        if (s_.substr(pos_, word.size()) != word)
            return fail("invalid literal");
        pos_ += word.size();
        if (out) {
            out->kind = kind;
            out->boolean = b;
        }
        return true;
    }

    bool object(JsonValue* out, int depth, const std::vector<std::string_view>* keep) {
        ++pos_; // '{'
        if (out)
            out->kind = JsonValue::Kind::Object;
        skipWs();
        if (peek('}')) {
            ++pos_;
            return true;
        }
        while (true) {
            skipWs();
            if (!peek('"'))
                return fail("expected a quoted member name");
            std::string key;
            if (!string(&key))
                return false;
            skipWs();
            if (!peek(':'))
                return fail("expected ':' after a member name");
            ++pos_;
            JsonValue* child = nullptr;
            bool wanted = out && (!keep || std::find(keep->begin(), keep->end(), key) != keep->end());
            if (wanted) {
                out->members.emplace_back(std::move(key), JsonValue{});
                child = &out->members.back().second;
            }
            if (!value(child, depth + 1))
                return false;
            skipWs();
            if (peek(',')) {
                ++pos_;
                continue;
            }
            if (peek('}')) {
                ++pos_;
                return true;
            }
            return fail("expected ',' or '}' in an object");
        }
    }

    bool array(JsonValue* out, int depth) {
        ++pos_; // '['
        if (out)
            out->kind = JsonValue::Kind::Array;
        skipWs();
        if (peek(']')) {
            ++pos_;
            return true;
        }
        while (true) {
            JsonValue* child = nullptr;
            if (out) {
                out->items.emplace_back();
                child = &out->items.back();
            }
            if (!value(child, depth + 1))
                return false;
            skipWs();
            if (peek(',')) {
                ++pos_;
                continue;
            }
            if (peek(']')) {
                ++pos_;
                return true;
            }
            return fail("expected ',' or ']' in an array");
        }
    }

    bool hex4(uint32_t& cp) {
        if (pos_ + 4 > s_.size())
            return fail("truncated \\u escape");
        cp = 0;
        for (int k = 0; k < 4; ++k) {
            char h = s_[pos_++];
            cp <<= 4;
            if (h >= '0' && h <= '9')
                cp |= static_cast<uint32_t>(h - '0');
            else if (h >= 'a' && h <= 'f')
                cp |= static_cast<uint32_t>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F')
                cp |= static_cast<uint32_t>(h - 'A' + 10);
            else
                return fail("invalid \\u escape");
        }
        return true;
    }

    static void appendUtf8(std::string& s, uint32_t cp) {
        if (cp < 0x80) {
            s += static_cast<char>(cp);
        } else if (cp < 0x800) {
            s += static_cast<char>(0xC0 | (cp >> 6));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            s += static_cast<char>(0xE0 | (cp >> 12));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            s += static_cast<char>(0xF0 | (cp >> 18));
            s += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    bool string(std::string* out) {
        ++pos_; // opening quote
        while (true) {
            if (pos_ >= s_.size())
                return fail("unterminated string");
            char c = s_[pos_++];
            if (c == '"')
                return true;
            if (static_cast<unsigned char>(c) < 0x20)
                return fail("control character in a string");
            if (c != '\\') {
                if (out)
                    *out += c;
                continue;
            }
            if (pos_ >= s_.size())
                return fail("unterminated string");
            char e = s_[pos_++];
            char decoded = 0;
            switch (e) {
            case '"':
                decoded = '"';
                break;
            case '\\':
                decoded = '\\';
                break;
            case '/':
                decoded = '/';
                break;
            case 'b':
                decoded = '\b';
                break;
            case 'f':
                decoded = '\f';
                break;
            case 'n':
                decoded = '\n';
                break;
            case 'r':
                decoded = '\r';
                break;
            case 't':
                decoded = '\t';
                break;
            case 'u': {
                uint32_t cp = 0;
                if (!hex4(cp))
                    return false;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    uint32_t lo = 0;
                    if (s_.substr(pos_, 2) != "\\u")
                        return fail("unpaired surrogate in \\u escape");
                    pos_ += 2;
                    if (!hex4(lo))
                        return false;
                    if (lo < 0xDC00 || lo > 0xDFFF)
                        return fail("unpaired surrogate in \\u escape");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return fail("unpaired surrogate in \\u escape");
                }
                if (out)
                    appendUtf8(*out, cp);
                continue;
            }
            default:
                return fail("invalid escape in a string");
            }
            if (out)
                *out += decoded;
        }
    }

    static bool isDigit(char c) { return c >= '0' && c <= '9'; }

    bool number(JsonValue* out) {
        size_t start = pos_;
        if (peek('-'))
            ++pos_;
        if (peek('0')) {
            ++pos_;
        } else if (pos_ < s_.size() && isDigit(s_[pos_])) {
            while (pos_ < s_.size() && isDigit(s_[pos_]))
                ++pos_;
        } else {
            pos_ = start;
            return fail("unexpected character");
        }
        if (peek('.')) {
            ++pos_;
            if (pos_ >= s_.size() || !isDigit(s_[pos_]))
                return fail("invalid number");
            while (pos_ < s_.size() && isDigit(s_[pos_]))
                ++pos_;
        }
        if (peek('e') || peek('E')) {
            ++pos_;
            if (peek('+') || peek('-'))
                ++pos_;
            if (pos_ >= s_.size() || !isDigit(s_[pos_]))
                return fail("invalid number");
            while (pos_ < s_.size() && isDigit(s_[pos_]))
                ++pos_;
        }
        if (out) {
            out->kind = JsonValue::Kind::Number;
            out->number = std::strtod(std::string(s_.substr(start, pos_ - start)).c_str(), nullptr);
        }
        return true;
    }
};

bool readCount(const JsonValue& obj, std::string_view key, uint64_t limit, uint64_t& out) {
    auto* v = obj.member(key);
    if (!v || v->kind != JsonValue::Kind::Number)
        return false;
    double n = v->number;
    if (!(n >= 0) || n != std::floor(n) || n > static_cast<double>(limit))
        return false;
    out = static_cast<uint64_t>(n);
    return true;
}

bool readRoot(const JsonValue& item, size_t index, RootMetrics& root, std::string& error) {
    std::string where = "roots[" + std::to_string(index) + "]";
    if (item.kind != JsonValue::Kind::Object) {
        error = where + " is not an object";
        return false;
    }
    for (auto key : {"root_id", "root_kind"}) {
        auto* v = item.member(key);
        if (!v || v->kind != JsonValue::Kind::String) {
            error = where + " has no string \"" + key + "\"";
            return false;
        }
    }
    root.root_id = item.member("root_id")->text;
    root.root_kind = item.member("root_kind")->text;

    struct Field {
        const char* name;
        uint32_t* dest;
    };
    const Field fields[] = {
        {"raw_node_count", &root.raw_node_count},
        {"logic_depth_est", &root.logic_depth_est},
        {"normalized_transform_count", &root.normalized_transform_count},
    };
    for (auto& f : fields) {
        uint64_t n = 0;
        if (!readCount(item, f.name, std::numeric_limits<uint32_t>::max(), n)) {
            error = where + " has no non-negative integer \"" + f.name + "\"";
            return false;
        }
        *f.dest = static_cast<uint32_t>(n);
    }
    // Absent (a hand-written report): the counts may be lower bounds, so a
    // root approximate now is not said to have become approximate.
    root.approximate = true;
    if (auto* a = item.member("approximate")) {
        if (a->kind != JsonValue::Kind::Bool) {
            error = where + " has a non-boolean \"approximate\"";
            return false;
        }
        root.approximate = a->boolean;
    }
    return true;
}

std::string rootKey(const RootMetrics& r) {
    return r.root_kind + "/" + r.root_id;
}

} // anonymous namespace

bool loadBaselineReport(const std::string& path, BaselineReport& out, std::string& error) {
    out = BaselineReport{};
    out.path = path;

    std::error_code ec;
    auto st = fs::status(path, ec);
    if (st.type() == fs::file_type::not_found) {
        error = "cannot open file";
        return false;
    }
    if (ec) {
        error = "cannot access file: " + ec.message();
        return false;
    }
    if (fs::is_directory(st)) {
        error = "is a directory, not a metrics_report.json file";
        return false;
    }
    // A pipe is accepted: `--baseline <(git show main:metrics_report.json)` and
    // `--baseline /dev/stdin` hand over a FIFO, and the JSON and report checks
    // below reject bad content. Devices and sockets are never report files
    // (reading /dev/zero would not end). The file is read exactly once.
    if (!fs::is_regular_file(st) && !fs::is_fifo(st)) {
        const char* kind = fs::is_character_file(st) ? "a character device"
                           : fs::is_block_file(st)   ? "a block device"
                           : fs::is_socket(st)       ? "a socket"
                                                     : "a special file";
        error = std::string("is ") + kind + ", not a metrics_report.json file or pipe";
        return false;
    }

    errno = 0;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        error = std::string("cannot open file") + (errno ? std::string(": ") + std::strerror(errno) : "");
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ifs.bad()) {
        error = "cannot read file";
        return false;
    }
    std::string json = oss.str();
    if (json.find_first_not_of(" \t\r\n") == std::string::npos) {
        error = "file is empty";
        return false;
    }

    JsonValue doc;
    JsonReader reader(json);
    if (!reader.readDocument(doc, {"version", "tool_version", "top", "summary", "options", "roots"})) {
        error = "not valid JSON (" + reader.error() + ")";
        return false;
    }

    if (doc.kind != JsonValue::Kind::Object) {
        error = "not a metrics report (the top-level JSON value is not an object)";
        return false;
    }
    auto* version = doc.member("version");
    auto* roots = doc.member("roots");
    auto* summary = doc.member("summary");
    if (!version || version->kind != JsonValue::Kind::String || !roots || roots->kind != JsonValue::Kind::Array ||
        !summary || summary->kind != JsonValue::Kind::Object) {
        error = "not a metrics report (expected \"version\", \"summary\" and a \"roots\" array, "
                "as written by 'svlens metrics')";
        return false;
    }
    if (version->text.rfind("1.", 0) != 0) {
        error = "unsupported metrics report version \"" + version->text + "\" (expected 1.x)";
        return false;
    }
    out.version = version->text;
    for (auto [key, dest] : {std::pair{"tool_version", &out.tool_version}, std::pair{"top", &out.top}})
        if (auto* v = doc.member(key); v && v->kind == JsonValue::Kind::String)
            *dest = v->text;

    // Roots are matched on (root_kind, root_id), so each must be listed
    // once. Reports of svlens 0.3.x named roots by leaf signal and could
    // repeat an id ('nxt' in two instances, '__unknown').
    out.roots.reserve(roots->items.size());
    std::map<std::string, size_t> seen; // rootKey -> index
    for (size_t i = 0; i < roots->items.size(); ++i) {
        RootMetrics r;
        if (!readRoot(roots->items[i], i, r, error)) {
            error = "not a metrics report (" + error + ")";
            return false;
        }
        if (auto [it, fresh] = seen.emplace(rootKey(r), i); !fresh) {
            error = "roots[" + std::to_string(it->second) + "] and roots[" + std::to_string(i) + "] are both " +
                    r.root_kind + " '" + r.root_id +
                    "', so roots cannot be matched; this baseline was written by an older "
                    "svlens (0.3.x names roots by leaf signal), regenerate it with this version";
            return false;
        }
        out.roots.push_back(std::move(r));
    }

    uint64_t cones = 0;
    if (readCount(*summary, "cones_analyzed", uint64_t{1} << 53, cones))
        out.cones_analyzed = cones;
    if (auto* t = summary->member("roots_truncated"); t && t->kind == JsonValue::Kind::Bool)
        out.roots_truncated = t->boolean;
    if (out.cones_analyzed > out.roots.size())
        out.roots_truncated = true;

    if (auto* opts = doc.member("options"); opts && opts->kind == JsonValue::Kind::Object) {
        if (auto* sel = opts->member("roots"); sel && sel->kind == JsonValue::Kind::String)
            out.root_selection = sel->text;
        uint64_t topk = 0;
        if (readCount(*opts, "topk", std::numeric_limits<int32_t>::max(), topk))
            out.topk = static_cast<int64_t>(topk);
        for (auto& [key, v] : opts->members) {
            uint64_t n = 0;
            if (v.kind == JsonValue::Kind::Bool)
                out.options[key] = v.boolean ? "true" : "false";
            else if (readCount(*opts, key, std::numeric_limits<int32_t>::max(), n))
                out.options[key] = std::to_string(n);
        }
    }
    return true;
}

std::string baselineComparabilityError(const BaselineReport& baseline, std::string_view rootSelection,
                                       const std::vector<RunOption>& runOptions, std::string_view top) {
    if (!top.empty() && !baseline.top.empty() && baseline.top != top) {
        return "was written with --top " + baseline.top + " but this run uses --top " + std::string(top) +
               "; compare runs of the same --top";
    }
    if (baseline.roots_truncated) {
        std::string how = baseline.topk > 0 ? "--topk " + std::to_string(baseline.topk) : "--topk";
        return "lists only " + std::to_string(baseline.roots.size()) + " of " +
               std::to_string(baseline.cones_analyzed) + " roots because it was written with " + how +
               "; regenerate the baseline without --topk";
    }
    if (!baseline.root_selection.empty() && baseline.root_selection != rootSelection) {
        return "was written with --roots " + baseline.root_selection + " but this run uses --roots " +
               std::string(rootSelection) + "; compare runs that use the same --roots";
    }
    // "--max-depth 1"; a boolean option is the flag or its --no- form.
    auto shown = [](const RunOption& o, const std::string& value) {
        if (value == "true")
            return o.option;
        if (value == "false")
            return "--no-" + o.option.substr(2);
        return o.option + " " + value;
    };
    for (auto& o : runOptions) {
        auto it = baseline.options.find(o.key);
        if (it != baseline.options.end() && it->second != o.value)
            return "was written with " + shown(o, it->second) + " but this run uses " + shown(o, o.value) +
                   "; compare runs that use the same " + o.option;
    }
    return {};
}

std::vector<std::string> baselineWarnings(const BaselineReport& baseline, const std::vector<RunOption>& runOptions) {
    std::vector<std::string> warnings;
    // Names only what differs: the svlens version, the report version, or both.
    std::string differs;
    if (baseline.tool_version != SVLENS_VERSION)
        differs = "was written by " +
                  (baseline.tool_version.empty() ? std::string("an unknown svlens version")
                                                 : "svlens " + baseline.tool_version) +
                  ", not this svlens " SVLENS_VERSION;
    if (baseline.version != kReportVersion)
        differs += (differs.empty() ? "is" : ", and is") + std::string(" in report version ") + baseline.version +
                   ", not " + kReportVersion;
    if (!differs.empty())
        warnings.push_back(differs + "; cone rules can change between versions, so a delta can "
                                     "come from the tool rather than the design; regenerate "
                                     "the baseline with this version");
    // A report without options.roots (v0.3.x) cannot have its --roots checked.
    std::string missing = baseline.root_selection.empty() ? "--roots" : "";
    for (auto& o : runOptions)
        if (!baseline.options.count(o.key))
            missing += (missing.empty() ? "" : ", ") + o.option;
    if (!missing.empty())
        warnings.push_back("does not record " + missing +
                           " (written by an older svlens), so they are not checked; "
                           "regenerate the baseline with this version");
    return warnings;
}

BaselineDiffResult computeBaselineDiff(const BaselineReport& baseline, const std::vector<RootMetrics>& currentRoots) {
    BaselineDiffResult result;
    result.has_baseline = true;
    result.baseline_path = baseline.path;

    // key -> baseline roots with that key. A loaded baseline lists each key
    // once; repeated keys would be paired with current roots by occurrence.
    std::map<std::string, std::vector<const RootMetrics*>> pending;
    for (auto& br : baseline.roots)
        pending[rootKey(br)].push_back(&br);
    std::map<std::string, size_t> consumed;

    for (auto& cur : currentRoots) {
        RootDiff diff;
        diff.root_id = cur.root_id;
        diff.root_kind = cur.root_kind;

        auto key = rootKey(cur);
        auto it = pending.find(key);
        size_t& used = consumed[key];
        if (it == pending.end() || used >= it->second.size()) {
            diff.is_new = true;
            diff.raw_delta = static_cast<int32_t>(cur.raw_node_count);
            diff.depth_delta = static_cast<int32_t>(cur.logic_depth_est);
            diff.norm_delta = static_cast<int32_t>(cur.normalized_transform_count);
            diff.regression = cur.raw_node_count > 0;
            ++result.new_roots;
        } else {
            const RootMetrics& base = *it->second[used++];
            diff.raw_delta = static_cast<int32_t>(cur.raw_node_count) - static_cast<int32_t>(base.raw_node_count);
            diff.depth_delta = static_cast<int32_t>(cur.logic_depth_est) - static_cast<int32_t>(base.logic_depth_est);
            diff.norm_delta = static_cast<int32_t>(cur.normalized_transform_count) -
                              static_cast<int32_t>(base.normalized_transform_count);
            diff.became_approximate = cur.approximate && !base.approximate;
            diff.regression = diff.raw_delta > 0 || diff.depth_delta > 0 || diff.became_approximate;
            // Lower bounds cannot show that a root shrank.
            diff.improvement = !diff.regression && !cur.approximate && (diff.raw_delta < 0 || diff.depth_delta < 0);
            ++result.matched_roots;
        }
        if (diff.regression)
            ++result.regressions;
        if (diff.improvement)
            ++result.improvements;
        result.total_raw_delta += diff.raw_delta;
        result.total_norm_delta += diff.norm_delta;
        result.root_diffs.push_back(std::move(diff));
    }

    // Baseline roots that were not matched no longer exist.
    for (auto& [key, roots] : pending) {
        size_t used = consumed.count(key) ? consumed[key] : 0;
        for (size_t i = used; i < roots.size(); ++i) {
            const RootMetrics& base = *roots[i];
            RootDiff diff;
            diff.root_id = base.root_id;
            diff.root_kind = base.root_kind;
            diff.is_removed = true;
            diff.improvement = true;
            diff.raw_delta = -static_cast<int32_t>(base.raw_node_count);
            diff.depth_delta = -static_cast<int32_t>(base.logic_depth_est);
            diff.norm_delta = -static_cast<int32_t>(base.normalized_transform_count);
            result.total_raw_delta += diff.raw_delta;
            result.total_norm_delta += diff.norm_delta;
            ++result.removed_roots;
            ++result.improvements;
            result.root_diffs.push_back(std::move(diff));
        }
    }

    return result;
}

} // namespace metrics
