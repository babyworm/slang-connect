#include "sv-cdccheck/waiver.h"
#include "GlobUtil.h"

#include <yaml-cpp/yaml.h>

#include <fstream>
#include <sstream>

namespace sv_cdccheck {

namespace {

std::string trimmed(const std::string& s) {
    const auto start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos)
        return "";
    const auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

std::string entryLabel(size_t index, const std::string& id) {
    std::string label = "waiver entry #" + std::to_string(index + 1);
    if (!id.empty())
        label += " (id " + id + ")";
    return label;
}

} // namespace

bool WaiverManager::loadFile(const std::string& path) {
    waivers_.clear();
    error_.clear();
    std::ifstream file(path);
    if (!file.is_open()) {
        error_ = "cannot open file";
        return false;
    }
    std::stringstream content;
    content << file.rdbuf();
    if (file.bad()) {
        error_ = "cannot read file";
        return false;
    }
    return parseYaml(content.str());
}

bool WaiverManager::loadString(const std::string& yaml_content) {
    waivers_.clear();
    error_.clear();
    return parseYaml(yaml_content) && !waivers_.empty();
}

bool WaiverManager::parseYaml(const std::string& content) {
    YAML::Node root;
    try {
        root = YAML::Load(content);
    } catch (const YAML::Exception& ex) {
        error_ = "invalid YAML at line " + std::to_string(ex.mark.line + 1) + ": " + ex.msg;
        return false;
    }
    // An empty document (a 0-byte file, comments, '---', '~') is almost always
    // the wrong path; a gating input must not silently waive nothing. The
    // check is on the parsed text, so a pipe read once loads normally.
    if (!root || root.IsNull()) {
        error_ = "the file is empty or holds only comments (an empty YAML document); expected a top-level "
                 "'waivers:' list (write 'waivers: []' to waive nothing)";
        return false;
    }
    if (!root.IsMap()) {
        error_ = "expected a top-level 'waivers:' list";
        return false;
    }
    for (const auto& item : root) {
        const auto key = item.first.as<std::string>("");
        if (key != "waivers") {
            error_ = "unknown top-level key '" + key + "' (expected 'waivers')";
            return false;
        }
    }
    const YAML::Node list = root["waivers"];
    if (!list || list.IsNull())
        return true; // "waivers:" with no entries, e.g. a template for a clean design
    if (!list.IsSequence()) {
        error_ = "'waivers' must be a list of entries";
        return false;
    }

    std::vector<WaiverEntry> parsed;
    for (size_t index = 0; index < list.size(); ++index) {
        const YAML::Node node = list[index];
        if (!node.IsMap()) {
            error_ = entryLabel(index, "") + " is not a key/value mapping";
            return false;
        }
        WaiverEntry entry;
        if (const auto id = node["id"]; id && id.IsScalar())
            entry.id = trimmed(id.Scalar());
        for (const auto& field : node) {
            const auto key = field.first.as<std::string>("");
            std::string* target = nullptr;
            if (key == "id")
                target = &entry.id;
            else if (key == "crossing")
                target = &entry.crossing;
            else if (key == "pattern")
                target = &entry.pattern;
            else if (key == "reason")
                target = &entry.reason;
            else if (key == "owner")
                target = &entry.owner;
            else if (key == "date")
                target = &entry.date;
            else {
                error_ = entryLabel(index, entry.id) + ": unknown key '" + key +
                         "' (expected id, crossing, pattern, reason, owner, date)";
                // conn waiver entries carry 'type' / 'source'; in 'svlens all'
                // a plain --waiver reaches both analyses.
                if (key == "type" || key == "source")
                    error_ += "; this looks like a conn waiver file -- in 'svlens all' pass it as --conn-waiver";
                return false;
            }
            if (field.second.IsNull()) {
                target->clear();
            } else if (field.second.IsScalar()) {
                *target = trimmed(field.second.Scalar());
            } else {
                error_ = entryLabel(index, entry.id) + ": '" + key + "' must be a single value";
                return false;
            }
        }
        if (entry.id.empty()) {
            error_ = entryLabel(index, "") + " has no 'id'";
            return false;
        }
        if (entry.reason.empty()) {
            error_ = entryLabel(index, entry.id) +
                     " has an empty 'reason'; state why the crossing is safe before waiving it";
            return false;
        }
        if (entry.crossing.empty() && entry.pattern.empty()) {
            error_ = entryLabel(index, entry.id) + " needs a 'crossing' or a 'pattern'";
            return false;
        }
        if (!entry.crossing.empty() && entry.crossing.find("->") == std::string::npos) {
            error_ =
                entryLabel(index, entry.id) + ": crossing '" + entry.crossing + "' must have the form 'source -> dest'";
            return false;
        }
        parsed.push_back(std::move(entry));
    }
    waivers_ = std::move(parsed);
    return true;
}

bool WaiverManager::isWaived(const std::string& source_signal,
                              const std::string& dest_signal) const {
    return findWaiverIndex(source_signal, dest_signal).has_value();
}

std::optional<WaiverEntry> WaiverManager::findWaiver(
    const std::string& source_signal,
    const std::string& dest_signal) const
{
    if (const auto index = findWaiverIndex(source_signal, dest_signal))
        return waivers_[*index];
    return std::nullopt;
}

std::optional<size_t> WaiverManager::findWaiverIndex(const std::string& source_signal,
                                                     const std::string& dest_signal) const {
    const auto matches = findWaiverIndices(source_signal, dest_signal);
    if (matches.empty())
        return std::nullopt;
    return matches.front();
}

std::vector<size_t> WaiverManager::findWaiverIndices(const std::string& source_signal,
                                                     const std::string& dest_signal) const {
    std::vector<size_t> matches;
    for (size_t i = 0; i < waivers_.size(); ++i) {
        const auto& w = waivers_[i];
        // A pattern matches either endpoint of the crossing.
        if ((!w.crossing.empty() && matchCrossing(w.crossing, source_signal, dest_signal)) ||
            (!w.pattern.empty() && (matchPattern(w.pattern, source_signal) || matchPattern(w.pattern, dest_signal))))
            matches.push_back(i);
    }
    return matches;
}

bool WaiverManager::matchCrossing(const std::string& crossing,
                                    const std::string& source,
                                    const std::string& dest) {
    // Format: "source -> dest"; each side may use the same globs as pattern.
    const auto arrow = crossing.find("->");
    if (arrow == std::string::npos)
        return false;
    const std::string cross_src = trimmed(crossing.substr(0, arrow));
    const std::string cross_dst = trimmed(crossing.substr(arrow + 2));
    return matchPattern(cross_src, source) && matchPattern(cross_dst, dest);
}

bool WaiverManager::matchPattern(const std::string& pattern,
                                   const std::string& signal) {
    if (pattern.empty())
        return false;
    return connect::globMatch(pattern, signal);
}

} // namespace sv_cdccheck
