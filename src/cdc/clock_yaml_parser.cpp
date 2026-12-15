#include "sv-cdccheck/clock_yaml_parser.h"
#include "sv-cdccheck/types.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>

namespace sv_cdccheck {

namespace {

std::string lowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trimmed(const std::string& s) {
    const auto start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos)
        return "";
    const auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

std::string keyOf(const YAML::const_iterator::value_type& item) {
    return item.first.IsScalar() ? item.first.Scalar() : std::string("<non-scalar key>");
}

} // namespace

std::optional<double> ClockYamlParser::parseFrequencyMHz(const std::string& text) {
    const std::string value = trimmed(text);
    size_t unitStart = value.size();
    while (unitStart > 0 && std::isalpha(static_cast<unsigned char>(value[unitStart - 1])))
        --unitStart;
    const std::string unit = lowerCopy(value.substr(unitStart));
    const std::string number = trimmed(value.substr(0, unitStart));
    double scale = 0.0;
    if (unit == "hz")
        scale = 1e-6;
    else if (unit == "khz")
        scale = 1e-3;
    else if (unit == "mhz")
        scale = 1.0;
    else if (unit == "ghz")
        scale = 1e3;
    else
        return std::nullopt;
    if (number.empty())
        return std::nullopt;
    try {
        size_t parsed = 0;
        const double magnitude = std::stod(number, &parsed);
        if (parsed != number.size() || !std::isfinite(magnitude) || magnitude <= 0)
            return std::nullopt;
        return magnitude * scale;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

bool ClockYamlParser::loadFile(const std::string& path) {
    config_ = ClockYamlConfig{};
    error_.clear();
    std::ifstream file(path);
    if (!file.is_open()) {
        error_ = "cannot open file";
        return false;
    }
    std::stringstream content;
    content << file.rdbuf();
    return parseYaml(content.str()) && requireDefinitions();
}

bool ClockYamlParser::loadString(const std::string& yaml_content) {
    config_ = ClockYamlConfig{};
    error_.clear();
    return parseYaml(yaml_content) && requireDefinitions();
}

bool ClockYamlParser::requireDefinitions() {
    // An empty or comment-only file is almost always the wrong file; loading
    // it as "no clock intent" would hide that.
    if (!config_.clock_sources.empty() || !config_.domain_groups.empty())
        return true;
    error_ = "defines no clock_sources or domain_groups";
    return false;
}

bool ClockYamlParser::parseYaml(const std::string& content) {
    YAML::Node root;
    try {
        root = YAML::Load(content);
    } catch (const YAML::Exception& ex) {
        error_ = "invalid YAML at line " + std::to_string(ex.mark.line + 1) + ": " + ex.msg;
        return false;
    }
    if (!root || root.IsNull())
        return true;
    if (!root.IsMap()) {
        error_ = "expected top-level keys 'clock_sources' and/or 'domain_groups'";
        return false;
    }

    ClockYamlConfig config;
    for (const auto& item : root) {
        const std::string key = keyOf(item);
        const YAML::Node& value = item.second;
        if (key == "clock_sources") {
            if (value.IsNull())
                continue;
            if (!value.IsSequence()) {
                error_ = "'clock_sources' must be a list";
                return false;
            }
            for (size_t i = 0; i < value.size(); ++i) {
                const std::string where = "clock_sources[" + std::to_string(i) + "]";
                const YAML::Node source = value[i];
                if (!source.IsMap()) {
                    error_ = where + " must be a mapping with 'name' and 'outputs'";
                    return false;
                }
                YamlClockSource parsedSource;
                bool haveOutputs = false;
                for (const auto& field : source) {
                    const std::string fieldKey = keyOf(field);
                    if (fieldKey == "name") {
                        if (!field.second.IsScalar()) {
                            error_ = where + ".name must be a string";
                            return false;
                        }
                        parsedSource.name = trimmed(field.second.Scalar());
                    } else if (fieldKey == "outputs") {
                        if (!field.second.IsSequence()) {
                            error_ = where + ".outputs must be a list";
                            return false;
                        }
                        haveOutputs = true;
                        for (size_t j = 0; j < field.second.size(); ++j) {
                            const std::string outWhere = where + ".outputs[" + std::to_string(j) + "]";
                            const YAML::Node output = field.second[j];
                            if (!output.IsMap()) {
                                error_ = outWhere + " must be a mapping with 'signal'";
                                return false;
                            }
                            YamlClockOutput parsedOutput;
                            for (const auto& outField : output) {
                                const std::string outKey = keyOf(outField);
                                std::string* target = nullptr;
                                if (outKey == "signal")
                                    target = &parsedOutput.signal;
                                else if (outKey == "frequency")
                                    target = &parsedOutput.frequency;
                                else if (outKey == "relationship")
                                    target = &parsedOutput.relationship;
                                else {
                                    error_ = outWhere + ": unknown key '" + outKey +
                                             "' (expected signal, frequency, relationship)";
                                    return false;
                                }
                                if (!outField.second.IsScalar()) {
                                    error_ = outWhere + "." + outKey + " must be a single value";
                                    return false;
                                }
                                *target = trimmed(outField.second.Scalar());
                            }
                            if (parsedOutput.signal.empty()) {
                                error_ = outWhere + " has no 'signal'";
                                return false;
                            }
                            if (!parsedOutput.frequency.empty() && !parseFrequencyMHz(parsedOutput.frequency)) {
                                error_ = outWhere + ".frequency '" + parsedOutput.frequency +
                                         "' is not a frequency (use a positive number with Hz, kHz, MHz or GHz, "
                                         "e.g. 200MHz)";
                                return false;
                            }
                            parsedSource.outputs.push_back(std::move(parsedOutput));
                        }
                    } else {
                        error_ = where + ": unknown key '" + fieldKey + "' (expected name, outputs)";
                        return false;
                    }
                }
                if (!haveOutputs) {
                    error_ = where + " has no 'outputs' list";
                    return false;
                }
                config.clock_sources.push_back(std::move(parsedSource));
            }
        } else if (key == "domain_groups") {
            if (value.IsNull())
                continue;
            if (!value.IsMap()) {
                error_ = "'domain_groups' must map 'async' and/or 'related' to lists of clock groups";
                return false;
            }
            for (const auto& groupItem : value) {
                const std::string type = keyOf(groupItem);
                if (type != "async" && type != "related") {
                    error_ = "domain_groups: unknown key '" + type + "' (expected async, related)";
                    return false;
                }
                const YAML::Node& groups = groupItem.second;
                if (!groups.IsSequence()) {
                    error_ = "domain_groups." + type + " must be a list of clock groups, e.g. - [clk_a, clk_b]";
                    return false;
                }
                YamlDomainGroup parsedGroup;
                parsedGroup.type = type;
                for (size_t i = 0; i < groups.size(); ++i) {
                    const std::string where = "domain_groups." + type + "[" + std::to_string(i) + "]";
                    const YAML::Node group = groups[i];
                    if (!group.IsSequence() || group.size() < 2) {
                        error_ = where + " must be a list of at least two clock names";
                        return false;
                    }
                    std::vector<std::string> names;
                    for (const auto& name : group) {
                        if (!name.IsScalar() || trimmed(name.Scalar()).empty()) {
                            error_ = where + " must contain only clock names";
                            return false;
                        }
                        names.push_back(trimmed(name.Scalar()));
                    }
                    parsedGroup.groups.push_back(std::move(names));
                }
                config.domain_groups.push_back(std::move(parsedGroup));
            }
        } else {
            error_ = "unknown top-level key '" + key + "' (expected clock_sources, domain_groups)";
            return false;
        }
    }
    config_ = std::move(config);
    return true;
}

std::vector<std::string> ClockYamlParser::applyTo(ClockDatabase& clock_db) const {
    addSources(clock_db);
    return applyGroups(clock_db);
}

void ClockYamlParser::addSources(ClockDatabase& clock_db) const {
    for (auto& yaml_src : config_.clock_sources) {
        for (auto& out : yaml_src.outputs) {
            // Check if source already exists
            ClockSource* existing = nullptr;
            for (auto& s : clock_db.sources) {
                if (s->name == out.signal || s->yaml_signal == out.signal) {
                    existing = s.get();
                    break;
                }
            }

            if (!existing) {
                auto src = std::make_unique<ClockSource>();
                src->name = out.signal;
                src->declaration = ClockSource::Declaration::Yaml;
                src->id = yaml_src.name + "_" + out.signal;
                src->origin_signal = out.signal;
                src->type = ClockSource::Type::Primary;
                if (const auto mhz = parseFrequencyMHz(out.frequency))
                    src->period_ns = 1000.0 / *mhz;
                clock_db.addSource(std::move(src));
            }
        }
    }
}

std::vector<std::string> ClockYamlParser::applyGroups(ClockDatabase& clock_db) const {
    std::vector<std::string> unresolved;
    for (auto& dg : config_.domain_groups) {
        DomainRelationship::Type rel_type;
        if (dg.type == "async")
            rel_type = DomainRelationship::Type::Asynchronous;
        else if (dg.type == "related")
            rel_type = DomainRelationship::Type::SameSource;
        else
            continue;

        for (auto& group : dg.groups) {
            auto findSource = [&](const std::string& name) -> ClockSource* {
                for (auto& s : clock_db.sources)
                    if (s->name == name || s->yaml_signal == name)
                        return s.get();
                return nullptr;
            };
            for (const auto& name : group) {
                if (!findSource(name) && std::find(unresolved.begin(), unresolved.end(), name) == unresolved.end())
                    unresolved.push_back(name);
            }
            // For each pair in the group, add a relationship
            for (size_t i = 0; i < group.size(); ++i) {
                for (size_t j = i + 1; j < group.size(); ++j) {
                    ClockSource* src_a = findSource(group[i]);
                    ClockSource* src_b = findSource(group[j]);
                    if (src_a && src_b && src_a != src_b)
                        clock_db.relationships.push_back({src_a, src_b, rel_type});
                }
            }
        }
    }
    return unresolved;
}

} // namespace sv_cdccheck
