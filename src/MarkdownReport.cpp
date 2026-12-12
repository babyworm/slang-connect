#include "MarkdownReport.h"
#include <fmt/format.h>

namespace connect {

namespace {

// Markdown table cells must not contain raw pipes or newlines.
std::string cell(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '|')
            out += "\\|";
        else if (c == '\n')
            out += ' ';
        else
            out += c;
    }
    return out;
}

std::string waiverLabel(const WaiverRef& w) {
    if (w.kind == "inline")
        return fmt::format("inline {}:{}", w.file, w.line);
    std::string label = fmt::format("{} #{}", w.file, w.index);
    if (!w.id.empty())
        label += " (" + w.id + ")";
    return label;
}

} // namespace

void MarkdownReportGenerator::generate(const ReportData& data, std::ostream& out) const {
    int totalConnections = static_cast<int>(data.graph.connections.size());

    out << fmt::format("# Connection Report: {}\n\n", data.topModule);

    // Summary table
    out << "## Summary\n\n";
    out << "| Metric | Count |\n";
    out << "|--------|-------|\n";
    out << fmt::format("| Connections analyzed | {} |\n", totalConnections);
    out << fmt::format("| Errors | {} |\n", data.errorCount());
    out << fmt::format("| Warnings | {} |\n", data.warnCount());
    out << fmt::format("| Info | {} |\n", data.infoCount());
    out << fmt::format("| Bit-flow gaps | {} |\n", data.graph.bitFlowGapCount);
    out << fmt::format("| Waived | {} |\n", static_cast<int>(data.waived.size()));
    out << "\n";

    // Issues table
    if (!data.active.empty()) {
        out << "## Issues\n\n";
        out << "| Severity | Type | Port | Detail |\n";
        out << "|----------|------|------|--------|\n";
        for (const auto& issue : data.active) {
            out << fmt::format("| {} | {} | {} | {} |\n", Issue::severityToString(issue.severity),
                               Issue::typeToString(issue.type), cell(issue.subject()), cell(issue.detail));
        }
        out << "\n";
    }

    // Waived issues, with the waiver that suppressed each one so waivers
    // can be audited and re-reviewed.
    if (!data.waived.empty()) {
        out << fmt::format("## Waived Issues: {}\n\n", static_cast<int>(data.waived.size()));
        out << "| Severity | Type | Port | Waiver | Owner | Reason |\n";
        out << "|----------|------|------|--------|-------|--------|\n";
        for (const auto& issue : data.waived) {
            const WaiverRef none;
            const auto& w = issue.waiver ? *issue.waiver : none;
            out << fmt::format("| {} | {} | {} | {} | {} | {} |\n", Issue::severityToString(issue.severity),
                               Issue::typeToString(issue.type), cell(issue.subject()), cell(waiverLabel(w)),
                               cell(w.owner), cell(w.reason));
        }
        out << "\n";
    }

    if (!data.unusedWaivers.empty()) {
        out << "## Unused Waivers\n\n";
        out << "These waiver entries matched no issue in this run; delete them or update their patterns.\n\n";
        for (const auto& w : data.unusedWaivers)
            out << fmt::format("- {}: type `{}`, match `{}`\n", cell(waiverLabel(w)), cell(w.type), cell(w.match));
        out << "\n";
    }

    if (data.diff) {
        const auto& r = data.diff->result;
        out << fmt::format("## Diff vs {}\n\n", data.diff->baselinePath);
        out << fmt::format("Connections: +{} -{} ~{}; issues: +{} new, -{} resolved\n\n", r.added.size(),
                           r.removed.size(), r.changed.size(), r.issuesAdded.size(), r.issuesResolved.size());
        for (const auto& c : r.added)
            out << fmt::format("- ADDED connection `{}` -> `{}` [{}]\n", c.source, c.dest, c.status);
        for (const auto& c : r.removed)
            out << fmt::format("- REMOVED connection `{}` -> `{}` [was {}]\n", c.source, c.dest, c.status);
        for (const auto& c : r.changed)
            out << fmt::format(
                "- CHANGED connection `{}` -> `{}`: {} -> {}{}\n", c.source, c.dest, c.oldStatus, c.newStatus,
                c.oldWidths == c.newWidths ? "" : fmt::format("; widths `{}`, now `{}`", c.oldWidths, c.newWidths));
        for (const auto& d : r.issuesAdded)
            out << fmt::format("- NEW {} {} `{}`: {}\n", d.severity, d.type, d.port, d.detail);
        for (const auto& d : r.issuesResolved)
            out << fmt::format("- RESOLVED {} {} `{}`: {}\n", d.severity, d.type, d.port, d.detail);
        out << "\n";
    }
}

} // namespace connect
