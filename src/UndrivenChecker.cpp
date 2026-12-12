#include "UndrivenChecker.h"
#include <fmt/core.h>
#include <unordered_set>

namespace connect {

namespace {

bool isSuppressedOptionalInput(const ConnectionGraph& graph, const PortInfo& port) {
    if (port.portName != "exists_data_i" && port.portName != "exists_mask_i")
        return false;

    const auto reqPath = port.instancePath + ".exists_req_i";
    return graph.constantZeroTieOffPorts.contains(reqPath);
}

} // namespace

std::vector<Issue> UndrivenChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;
    std::unordered_set<std::string> drivenDests;
    for (auto& conn : graph.connections)
        drivenDests.insert(conn.dest.fullPath());

    auto report = [&](const PortInfo& port, const std::vector<BitRange>* missing, bool capture) {
        Issue issue;
        issue.type = Issue::Type::UNDRIVEN_INPUT;
        issue.severity = Issue::Severity::ERROR;
        issue.port = port;
        if (missing) {
            std::string ranges;
            for (const auto& range : *missing) {
                if (!ranges.empty())
                    ranges += ", ";
                ranges += range.low == range.high ? fmt::format("[{}]", range.low)
                                                  : fmt::format("[{}:{}]", range.high, range.low);
            }
            issue.detail =
                fmt::format("{}{} — no driver for bits {}", port.fullPath(), capture ? " register input" : "", ranges);
        } else if (port.width <= 1)
            issue.detail = fmt::format("{} — no driver (will propagate X)", port.fullPath());
        else
            issue.detail = fmt::format("{}[{}:0] — no driver (will propagate X)", port.fullPath(), port.width - 1);
        issues.push_back(std::move(issue));
    };
    for (auto& port : graph.allPorts) {
        if (port.direction != slang::ast::ArgumentDirection::In &&
            port.direction != slang::ast::ArgumentDirection::InOut)
            continue;
        // Round 37: top-module inputs are driven externally
        // (testbench/parent), so we cannot detect undriven here.
        if (port.instancePath == graph.topModule)
            continue;
        if (isSuppressedOptionalInput(graph, port))
            continue;
        const auto missing = graph.undrivenBits.find(port.fullPath());
        if (missing == graph.undrivenBits.end() &&
            (drivenDests.contains(port.fullPath()) || graph.connectedPorts.contains(port.fullPath())))
            continue;
        report(port, missing == graph.undrivenBits.end() ? nullptr : &missing->second, false);
    }
    for (const auto& [path, port] : graph.undrivenCaptures)
        report(port, &graph.undrivenBits.at(path), true);
    return issues;
}
} // namespace connect
