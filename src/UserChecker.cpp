#include "UserChecker.h"

#include <yaml-cpp/yaml.h>

#include <set>
#include <stdexcept>

namespace connect {

namespace {

[[noreturn]] void badUserRules(const std::string& path, const std::string& why) {
    throw std::runtime_error("--user-rules '" + path + "': " + why);
}

} // namespace

std::vector<UserRule> loadUserRules(const std::string& yamlPath) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(yamlPath);
    } catch (const YAML::BadFile&) {
        badUserRules(yamlPath, "cannot open file");
    } catch (const YAML::Exception& error) {
        badUserRules(yamlPath, std::string("YAML parse error: ") + error.what());
    }
    if (!root || !root.IsMap())
        badUserRules(yamlPath, "expected a YAML mapping with a 'checkers' list");
    for (const auto& entry : root) {
        const auto key = entry.first.as<std::string>();
        if (key != "checkers")
            badUserRules(yamlPath, "unknown top-level key '" + key + "' (allowed: checkers)");
    }
    if (!root["checkers"] || !root["checkers"].IsSequence())
        badUserRules(yamlPath, "'checkers' must be a list of checker entries");

    static const std::set<std::string> kEntryKeys = {"id", "description", "target", "severity", "pattern", "forbidden"};
    std::vector<UserRule> rules;
    std::set<std::string> ids;
    size_t index = 0;
    for (const auto& entry : root["checkers"]) {
        ++index;
        const std::string where = "checker #" + std::to_string(index);
        if (!entry.IsMap())
            badUserRules(yamlPath, where + " must be a mapping");
        for (const auto& field : entry) {
            const auto key = field.first.as<std::string>();
            if (!kEntryKeys.contains(key))
                badUserRules(yamlPath, where + ": unknown key '" + key +
                                           "' (allowed: id, description, target, severity, pattern, forbidden)");
            if (!field.second.IsScalar())
                badUserRules(yamlPath, where + ": key '" + key + "' must be a string");
        }
        if (!entry["id"] || !entry["target"] || !entry["description"] || !entry["severity"])
            badUserRules(yamlPath, where + " needs id, target, description, and severity");
        UserRule rule;
        rule.id = entry["id"].as<std::string>();
        rule.target = entry["target"].as<std::string>();
        rule.description = entry["description"].as<std::string>();
        const auto severity = entry["severity"].as<std::string>();
        if (severity == "error")
            rule.severity = Issue::Severity::ERROR;
        else if (severity == "warning")
            rule.severity = Issue::Severity::WARN;
        else if (severity == "info")
            rule.severity = Issue::Severity::INFO;
        else
            badUserRules(yamlPath, "invalid severity '" + severity + "' for user checker " + rule.id +
                                       " (use error|warning|info)");
        if (rule.target != "module" && rule.target != "instance" && rule.target != "signal" && rule.target != "port")
            badUserRules(yamlPath, "invalid target '" + rule.target + "' for user checker " + rule.id +
                                       " (use module|instance|signal|port)");
        if (rule.id.empty() || !ids.insert(rule.id).second)
            badUserRules(yamlPath, "empty or duplicate user checker id: " + rule.id);
        if (static_cast<bool>(entry["pattern"]) == static_cast<bool>(entry["forbidden"]))
            badUserRules(yamlPath, "user checker needs exactly one of pattern or forbidden: " + rule.id);
        rule.forbidden = static_cast<bool>(entry["forbidden"]);
        try {
            rule.expression = std::regex(entry[rule.forbidden ? "forbidden" : "pattern"].as<std::string>());
        } catch (const std::regex_error& error) {
            badUserRules(yamlPath, "invalid user checker regex for " + rule.id + ": " + error.what());
        }
        rules.push_back(std::move(rule));
    }
    return rules;
}

std::vector<Issue> UserChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;
    auto inspect = [&](const UserRule& rule, const std::string& name, const PortInfo& port) {
        const bool matches = std::regex_match(name, rule.expression);
        if (rule.forbidden != matches)
            return;
        Issue issue;
        issue.type = Issue::Type::CONVENTION;
        issue.severity = rule.severity;
        issue.port = port;
        issue.detail = rule.description + ": " + name;
        issue.ruleId = rule.id;
        issues.push_back(std::move(issue));
    };

    for (const auto& rule : rules_) {
        if (rule.target == "port") {
            for (const auto& port : graph.allPorts)
                inspect(rule, port.portName, port);
            continue;
        }
        const auto& declarations = rule.target == "module"     ? graph.modules
                                   : rule.target == "instance" ? graph.instances
                                                               : graph.signals;
        std::set<std::string> seenModules;
        for (const auto& declaration : declarations) {
            if (rule.target == "module" && !seenModules.insert(declaration.name).second)
                continue;
            PortInfo port;
            port.instancePath = declaration.scopePath;
            port.portName = declaration.name;
            port.direction = slang::ast::ArgumentDirection::InOut;
            port.location = declaration.location;
            inspect(rule, declaration.name, port);
        }
    }
    return issues;
}

} // namespace connect
