#pragma once

#include <string>
#include <vector>
#include <optional>

namespace sv_cdccheck {

struct ClockDatabase;

/// A single clock output from a clock source in the YAML spec
struct YamlClockOutput {
    std::string signal;
    std::string frequency;       // e.g., "200MHz"
    std::string relationship;    // e.g., "independent" (informational)
};

/// A single clock source entry from the clock_sources section
struct YamlClockSource {
    std::string name;            // e.g., "pll0"
    std::vector<YamlClockOutput> outputs;
};

/// Domain group: a set of clocks with a named relationship
struct YamlDomainGroup {
    std::string type;            // "async" or "related"
    std::vector<std::vector<std::string>> groups;  // each inner vector is a clock group
};

/// Parsed result of a clock YAML file
struct ClockYamlConfig {
    std::vector<YamlClockSource> clock_sources;
    std::vector<YamlDomainGroup> domain_groups;
};

/// Parse a clock specification YAML (--clock-yaml) with yaml-cpp.
///
///   clock_sources:
///     - name: pll0                 # optional label
///       outputs:                   # required list
///         - signal: sys_clk        # required clock net name
///           frequency: 200MHz      # optional: number + Hz|kHz|MHz|GHz
///           relationship: independent  # optional, informational
///   domain_groups:
///     async:                       # members of a group are mutually asynchronous
///       - [sys_clk, pixel_clk]
///     related:                     # members share a source (same_source)
///       - [sys_clk, axi_clk]
///
/// Unknown keys, wrong value types, and unparseable frequencies are load
/// errors that name the offending key.
class ClockYamlParser {
public:
    /// Parse from file path; returns false (see error()) when the file cannot
    /// be read, does not match the format above, or defines neither clock
    /// sources nor domain groups.
    bool loadFile(const std::string& path);

    /// Parse from string; returns false on a format error or when the
    /// document defines neither clock sources nor domain groups.
    bool loadString(const std::string& yaml_content);

    /// Reason for the last load failure ("" when it succeeded).
    const std::string& error() const { return error_; }

    /// Get parsed config
    const ClockYamlConfig& getConfig() const { return config_; }

    /// Apply parsed clock info into a ClockDatabase. Returns the domain-group
    /// clock names that matched no clock source known at this point (their
    /// pairs are skipped).
    std::vector<std::string> applyTo(ClockDatabase& clock_db) const;

    // Sources must precede clock tracing. Groups can also name inferred
    // clocks, so the CLI resolves them after FF classification.
    void addSources(ClockDatabase& clock_db) const;
    std::vector<std::string> applyGroups(ClockDatabase& clock_db) const;

    /// Parse "200MHz", "1.5 GHz", "32768Hz" into MHz; nullopt if malformed.
    static std::optional<double> parseFrequencyMHz(const std::string& text);

private:
    ClockYamlConfig config_;
    std::string error_;

    bool parseYaml(const std::string& content);
    bool requireDefinitions();
};

} // namespace sv_cdccheck
