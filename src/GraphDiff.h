#pragma once

#include "ConnectionGraph.h"

#include <cstdint>
#include <string>
#include <vector>

namespace connect {

struct DiffConnection {
    std::string source; // port path without its range, e.g. "top.u_a.o_data"
    std::string dest;
    std::string status;
    // Declared ranges and connected bits, e.g. "[7:0] -> [15:0]" or
    // "[7:0] bits 3:0 -> [7:0] bits 3:0". Not part of the identity: a
    // change on the same source and dest is a changed connection.
    std::string widths;
};

// One connect_report.json `connections[*]` row as computeDiff compares it.
// `source`/`dest` are the report's "path[msb:lsb]" text and `sourceBits` /
// `destBits` its optional source_bits / dest_bits as "high:low" ("" when
// absent). Both the baseline and the current run are built here so that an
// unchanged design compares equal.
DiffConnection diffConnection(const std::string& source, const std::string& dest, std::string status,
                              const std::string& sourceBits, const std::string& destBits);

// One connect_report.json `issues[*]` entry, reduced to the fields that
// identify it across runs. `source`/`dest` are "instance.port" paths.
struct DiffIssue {
    std::string type;
    std::string severity;
    std::string ruleId;
    std::string port;
    std::string source;
    std::string dest;
    std::string detail;
    std::string file;
    uint32_t line = 0;
    std::vector<BitRange> undrivenBits; // absent on older reports without recoverable ranges

    // Identity across runs for port-anchored findings: type + severity +
    // rule id + port path + endpoints. `detail` is deliberately excluded so
    // a reworded message does not read as resolved-plus-new; a width change
    // shows on the connection, and a severity change is resolved-plus-new.
    // A baseline CONVENTION finding without rule id (report format 1.0)
    // pairs with a current built-in convention finding with the same detail
    // on the other fields, once exact keys are exhausted.
    std::string key() const;

    // True for findings anchored to source text rather than to a port:
    // `file` is set and `port` is "<file>:<line>" (or the file itself).
    // That locator moves when lines are inserted above the finding and
    // when svlens runs from another directory, so computeDiff pairs these
    // findings by type, severity, rule id, file (matching path tail) and
    // message without the locator echo, nearest line first -- never by
    // `key()`.
    bool fileAnchored() const;
};

struct DiffInput {
    std::vector<DiffConnection> connections;
    std::vector<DiffIssue> issues;
};

struct ChangedConnection {
    std::string source;
    std::string dest;
    std::string oldStatus;
    std::string newStatus;
    std::string oldWidths; // DiffConnection::widths of every row, ", "-joined
    std::string newWidths;
};

struct DiffResult {
    std::vector<DiffConnection> added;
    std::vector<DiffConnection> removed;
    std::vector<ChangedConnection> changed;
    std::vector<DiffIssue> issuesAdded;    // active now, absent from the baseline
    std::vector<DiffIssue> issuesResolved; // in the baseline, no longer active
    bool empty() const {
        return added.empty() && removed.empty() && changed.empty() && issuesAdded.empty() && issuesResolved.empty();
    }
    // Changes that count as findings under --fail-on-diff: every added,
    // removed, or changed connection plus every newly appearing issue.
    // Resolved issues are improvements and never count.
    size_t regressionCount() const { return added.size() + removed.size() + changed.size() + issuesAdded.size(); }
};

DiffResult computeDiff(const DiffInput& baseline, const DiffInput& current);

// Load a baseline connect_report.json. Throws std::runtime_error naming
// the file when it is missing, unreadable, not JSON/YAML, or not a
// connect_report (no `connections` array, or a malformed `issues` list).
DiffInput loadDiffInputFromJson(const std::string& jsonPath);

} // namespace connect
