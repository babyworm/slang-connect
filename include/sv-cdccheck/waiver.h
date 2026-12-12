#pragma once

#include <cstddef>
#include <string>
#include <vector>
#include <optional>

namespace sv_cdccheck {

/// A single waiver entry from the YAML waiver file
struct WaiverEntry {
    std::string id;       // e.g., "WAIVE-001" (required)
    std::string crossing; // "src -> dest"; each side is a glob
    std::string pattern;  // glob matched against either endpoint: "top.u_debug.*"
    std::string reason;   // required, non-empty
    std::string owner;
    std::string date;         // e.g., "2025-01-15"
};

/// Manages waivers loaded from YAML files.
///
/// File format (parsed with yaml-cpp, so comments and quoting follow YAML):
///   waivers:
///     - id: WAIVE-001                       # required
///       crossing: "top.a.q -> top.b.q"      # and/or pattern:
///       pattern: "top.u_dbg.*"
///       reason: "quasi-static config"        # required, non-empty
///       owner: "alice"                       # optional
///       date: "2026-01-15"                   # optional
///
/// Patterns use the same globs as conn waivers: '*' matches any run of
/// characters (dots included), '?' matches one character, and a pattern
/// without wildcards must match exactly.
class WaiverManager {
public:
    /// Load a waiver file. Returns false (see error()) when the file cannot be
    /// read, is not valid YAML, is an empty document (0 bytes, comments only,
    /// '---'), or contains an entry that is not usable. 'waivers: []' loads.
    bool loadFile(const std::string& path);

    /// Parse waiver YAML from a string. Returns false on a validation error
    /// or when the document defines no waivers.
    bool loadString(const std::string& yaml_content);

    /// Human-readable reason for the last load failure ("" when it succeeded).
    const std::string& error() const { return error_; }

    /// Check if a crossing from source_signal to dest_signal is waived
    bool isWaived(const std::string& source_signal,
                  const std::string& dest_signal) const;

    /// Get the waiver entry that matches, if any
    std::optional<WaiverEntry> findWaiver(const std::string& source_signal,
                                           const std::string& dest_signal) const;

    /// Index into getWaivers() of the first matching entry, if any
    std::optional<size_t> findWaiverIndex(const std::string& source_signal, const std::string& dest_signal) const;

    /// Indices into getWaivers() of every matching entry, in file order. The
    /// first one is the waiver that applies; the rest are shadowed by it.
    std::vector<size_t> findWaiverIndices(const std::string& source_signal, const std::string& dest_signal) const;

    const std::vector<WaiverEntry>& getWaivers() const { return waivers_; }

    /// Glob match shared with conn waivers ('*' and '?'; no glob = exact)
    static bool matchPattern(const std::string& pattern,
                             const std::string& signal);

    /// Check if a "src -> dst" crossing string matches source->dest
    static bool matchCrossing(const std::string& crossing, const std::string& source, const std::string& dest);

private:
    std::vector<WaiverEntry> waivers_;
    std::string error_;

    bool parseYaml(const std::string& content);
};

} // namespace sv_cdccheck
