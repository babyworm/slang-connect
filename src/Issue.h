#pragma once

#include "ConnectionGraph.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace connect {

// Provenance of a waived issue, so reports can show which waiver
// suppressed which finding (owner/date support re-review).
struct WaiverRef {
    std::string kind;  // "yaml" or "inline"
    std::string file;  // waiver YAML file, or the source file holding the inline directive
    uint32_t line = 0; // inline directive line (0 for YAML waivers)
    size_t index = 0;  // 1-based entry index in the YAML waiver list (0 for inline)
    std::string id;    // optional YAML `id`
    std::string match; // the `pattern`, `source`, or inline `path=` scope that matched
    std::string type;  // waiver `type` / inline rule id
    std::string reason;
    std::string owner; // optional YAML `owner`
    std::string date;  // optional YAML `date`
};

struct Issue {
    enum class Type {
        WIDTH_MISMATCH,
        TYPE_MISMATCH,
        DANGLING_OUTPUT,
        UNDRIVEN_INPUT,
        PROTOCOL_INCOMPLETE,
        CONVENTION,
        EXPECT_MISSING,
        EXPECT_FORBIDDEN,
        SYNTH_RISK
    };

    enum class Severity {
        ERROR,
        WARN,
        INFO
    };

    Type type;
    Severity severity;
    PortInfo port;
    std::optional<Connection> connection;
    std::string detail;
    // Surface line/column from upstream StyleObservation through Issue
    // so JSON consumers don't need to regex-parse the detail string.
    // Zero means "not available".
    uint32_t lineNumber = 0;
    uint32_t columnNumber = 0;
    std::string ruleId; // CONVENTION rule: a --user-rules checker id or a built-in convention rule id
    // Source file that `lineNumber` refers to, for findings that are
    // anchored to source text rather than to a port (line length,
    // bare literals, file naming). Empty for port-anchored findings.
    std::string file;
    std::optional<WaiverRef> waiver; // set only on waived issues

    // Stable locator used in reports, waiver matching, and --diff keys:
    // the port path for port-anchored findings, otherwise `file:line`.
    std::string subject() const {
        if (!port.instancePath.empty())
            return port.fullPath();
        if (!file.empty())
            return lineNumber ? file + ":" + std::to_string(lineNumber) : file;
        return port.portName;
    }

    static const char* typeToString(Type t) {
        switch (t) {
            case Type::WIDTH_MISMATCH:  return "WIDTH_MISMATCH";
            case Type::TYPE_MISMATCH:   return "TYPE_MISMATCH";
            case Type::DANGLING_OUTPUT: return "DANGLING_OUTPUT";
            case Type::UNDRIVEN_INPUT:  return "UNDRIVEN_INPUT";
            case Type::PROTOCOL_INCOMPLETE: return "PROTOCOL_INCOMPLETE";
            case Type::CONVENTION:       return "CONVENTION";
            case Type::EXPECT_MISSING:   return "EXPECT_MISSING";
            case Type::EXPECT_FORBIDDEN: return "EXPECT_FORBIDDEN";
            case Type::SYNTH_RISK:
                return "SYNTH_RISK";
        }
        return "UNKNOWN";
    }

    // Every built-in type name, in enum order. Used to validate waiver
    // `type:` values so a typo cannot silently disable a waiver.
    static const std::vector<std::string>& allTypeNames() {
        static const std::vector<std::string> names = {"WIDTH_MISMATCH", "TYPE_MISMATCH",       "DANGLING_OUTPUT",
                                                       "UNDRIVEN_INPUT", "PROTOCOL_INCOMPLETE", "CONVENTION",
                                                       "EXPECT_MISSING", "EXPECT_FORBIDDEN",    "SYNTH_RISK"};
        return names;
    }

    static const char* severityToString(Severity s) {
        switch (s) {
            case Severity::ERROR: return "ERROR";
            case Severity::WARN:  return "WARN";
            case Severity::INFO:  return "INFO";
        }
        return "UNKNOWN";
    }
};

} // namespace connect
