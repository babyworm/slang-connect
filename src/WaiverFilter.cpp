#include "WaiverFilter.h"
#include "ConventionChecker.h"
#include "GlobUtil.h"
#include "InlineWaiver.h"
#include <algorithm>
#include <fmt/core.h>
#include <stdexcept>
#include <yaml-cpp/yaml.h>

namespace connect {

namespace {

[[noreturn]] void badWaiver(const std::string& path, const std::string& why) {
    throw std::runtime_error(fmt::format("--waiver '{}': {}", path, why));
}

} // namespace

WaiverFilter::WaiverFilter(const std::string& yamlPath, const std::set<std::string>& userRuleIds) : file_(yamlPath) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(yamlPath);
    } catch (const YAML::BadFile&) {
        badWaiver(yamlPath, "cannot open file");
    } catch (const YAML::Exception& e) {
        badWaiver(yamlPath, std::string("YAML parse error: ") + e.what());
    }

    if (!root.IsMap() || !root["waivers"])
        badWaiver(yamlPath, "expected a top-level 'waivers:' list");
    for (const auto& entry : root) {
        const auto key = entry.first.as<std::string>();
        if (key != "waivers")
            badWaiver(yamlPath, fmt::format("unknown top-level key '{}' (expected 'waivers')", key));
    }
    const auto list = root["waivers"];
    if (!list.IsSequence() && !list.IsNull())
        badWaiver(yamlPath, "'waivers' must be a list");

    size_t index = 0;
    for (const auto& node : list) {
        ++index;
        const auto where = fmt::format("waiver #{}", index);
        if (!node.IsMap())
            badWaiver(yamlPath, where + " is not a mapping");
        WaiverRule rule;
        rule.index = index;
        for (const auto& field : node) {
            const auto key = field.first.as<std::string>();
            std::string* dst = key == "pattern"  ? &rule.pattern
                               : key == "type"   ? &rule.type
                               : key == "reason" ? &rule.reason
                               : key == "source" ? &rule.source
                               : key == "id"     ? &rule.id
                               : key == "owner"  ? &rule.owner
                               : key == "date"   ? &rule.date
                                                 : nullptr;
            if (!dst)
                badWaiver(yamlPath, fmt::format("{} has unknown key '{}' (allowed: pattern, source, type, reason, "
                                                "id, owner, date){}",
                                                where, key,
                                                key == "crossing" ? "; this looks like a CDC waiver file -- in "
                                                                    "'svlens all' pass it as --cdc-waiver"
                                                                  : ""));
            // `reason:` with no value means "", as in the convention loader;
            // a null pattern or type becomes "" and still fails the checks
            // below (an empty type must not widen to the "*" default).
            if (field.second.IsNull()) {
                dst->clear();
                continue;
            }
            if (!field.second.IsScalar())
                badWaiver(yamlPath, fmt::format("{} key '{}' must be a string", where, key));
            *dst = field.second.as<std::string>();
        }
        if (rule.pattern.empty() && rule.source.empty())
            badWaiver(yamlPath, where + " needs a 'pattern' or 'source'");
        const auto& builtins = Issue::allTypeNames();
        const auto& conventionIds = conventionRuleIds();
        const bool knownType =
            rule.type == "*" || std::find(builtins.begin(), builtins.end(), rule.type) != builtins.end() ||
            std::find(conventionIds.begin(), conventionIds.end(), rule.type) != conventionIds.end() ||
            userRuleIds.contains(rule.type);
        if (!knownType)
            badWaiver(yamlPath, fmt::format("{} has unknown type '{}' (use '*', a built-in issue type such as "
                                            "DANGLING_OUTPUT, a convention rule id such as input_naming, or a "
                                            "--user-rules checker id)",
                                            where, rule.type));
        rules_.push_back(std::move(rule));
    }
}

WaiverFilter::WaiverResult WaiverFilter::apply(const std::vector<Issue>& issues,
                                               const slang::SourceManager* sourceManager) const {
    WaiverResult result;
    svlens::InlineWaiver inlineWaiver;
    std::vector<bool> used(rules_.size(), false);

    for (auto issue : issues) {
        const std::string subject = issue.subject();
        for (size_t r = 0; r < rules_.size(); ++r) {
            const auto& rule = rules_[r];
            bool typeMatch = (rule.type == "*") || (rule.type == Issue::typeToString(issue.type)) ||
                             (!issue.ruleId.empty() && rule.type == issue.ruleId);
            bool pathMatch;
            if (!rule.source.empty())
                pathMatch = (subject == rule.source);
            else
                pathMatch = globMatch(rule.pattern, subject);
            if (!typeMatch || !pathMatch)
                continue;
            used[r] = true;
            if (!issue.waiver)
                issue.waiver = WaiverRef{.kind = "yaml",
                                         .file = file_,
                                         .index = rule.index,
                                         .id = rule.id,
                                         .match = rule.source.empty() ? rule.pattern : rule.source,
                                         .type = rule.type,
                                         .reason = rule.reason,
                                         .owner = rule.owner,
                                         .date = rule.date};
        }
        if (!issue.waiver) {
            const auto match = inlineWaiver.find(
                sourceManager, issue.port.location, {Issue::typeToString(issue.type), issue.ruleId}, subject,
                issue.type != Issue::Type::CONVENTION && issue.type != Issue::Type::SYNTH_RISK);
            if (match)
                issue.waiver = WaiverRef{.kind = "inline",
                                         .file = match->file,
                                         .line = static_cast<uint32_t>(match->line),
                                         .match = match->scope,
                                         .type = match->rule,
                                         .reason = match->reason};
        }
        if (issue.waiver)
            result.waived.push_back(std::move(issue));
        else
            result.active.push_back(std::move(issue));
    }
    for (size_t r = 0; r < rules_.size(); ++r) {
        if (used[r])
            continue;
        const auto& rule = rules_[r];
        result.unused.push_back(WaiverRef{.kind = "yaml",
                                          .file = file_,
                                          .index = rule.index,
                                          .id = rule.id,
                                          .match = rule.source.empty() ? rule.pattern : rule.source,
                                          .type = rule.type,
                                          .reason = rule.reason,
                                          .owner = rule.owner,
                                          .date = rule.date});
    }
    return result;
}
} // namespace connect
