#include "ProtocolChecker.h"
#include <algorithm>
#include <cctype>
#include <fmt/core.h>
#include <map>
#include <set>

namespace connect {

ProtocolChecker::ProtocolChecker() {
    initProtocols();
}

void ProtocolChecker::initProtocols() {
    // AXI4
    {
        ProtocolDef axi4;
        axi4.name = "AXI4";
        axi4.channels = {
            {"AW", {"AWVALID", "AWREADY", "AWADDR", "AWLEN", "AWSIZE", "AWBURST"},
                   {"AWID", "AWLOCK", "AWCACHE", "AWPROT", "AWQOS", "AWREGION", "AWUSER"}},
            {"W",  {"WVALID", "WREADY", "WDATA", "WSTRB", "WLAST"},
                   {"WUSER"}},
            {"B",  {"BVALID", "BREADY", "BRESP"},
                   {"BID", "BUSER"}},
            {"AR", {"ARVALID", "ARREADY", "ARADDR", "ARLEN", "ARSIZE", "ARBURST"},
                   {"ARID", "ARLOCK", "ARCACHE", "ARPROT", "ARQOS", "ARREGION", "ARUSER"}},
            {"R",  {"RVALID", "RREADY", "RDATA", "RRESP", "RLAST"},
                   {"RID", "RUSER"}}
        };
        protocols_.push_back(std::move(axi4));
    }

    // AXI4-Lite
    {
        ProtocolDef axilite;
        axilite.name = "AXI4-Lite";
        axilite.channels = {{"AW", {"AWVALID", "AWREADY", "AWADDR"}, {"AWPROT"}},
                            {"W", {"WVALID", "WREADY", "WDATA", "WSTRB"}, {}},
                            {"B", {"BVALID", "BREADY", "BRESP"}, {}},
                            {"AR", {"ARVALID", "ARREADY", "ARADDR"}, {"ARPROT"}},
                            {"R", {"RVALID", "RREADY", "RDATA", "RRESP"}, {}}};
        protocols_.push_back(std::move(axilite));
    }

    // AXI-Stream
    {
        ProtocolDef axis;
        axis.name = "AXI-Stream";
        axis.channels = {
            {"data", {"TVALID", "TREADY", "TDATA"},
                     {"TLAST", "TKEEP", "TSTRB", "TID", "TDEST", "TUSER"}}
        };
        protocols_.push_back(std::move(axis));
    }

    // AHB
    {
        ProtocolDef ahb;
        ahb.name = "AHB";
        ahb.channels = {
            {"main", {"HSEL", "HADDR", "HTRANS", "HWRITE", "HSIZE", "HBURST",
                      "HWDATA", "HRDATA", "HREADY", "HRESP"},
                     {"HPROT", "HMASTLOCK", "HBUSREQ", "HGRANT"}}
        };
        protocols_.push_back(std::move(ahb));
    }

    // APB
    {
        ProtocolDef apb;
        apb.name = "APB";
        apb.channels = {
            {"main", {"PSEL", "PENABLE", "PWRITE", "PADDR", "PWDATA", "PRDATA", "PREADY"},
                     {"PSLVERR", "PPROT", "PSTRB"}}
        };
        protocols_.push_back(std::move(apb));
    }
}

bool ProtocolChecker::matchesSuffix(const std::string& portName, const std::string& signal) {
    return busPrefix(portName, signal).has_value();
}

std::optional<std::string> ProtocolChecker::busPrefix(const std::string& portName, const std::string& signal) {
    if (portName.size() < signal.size())
        return std::nullopt;
    // Case-insensitive suffix match
    std::string upperPort = portName;
    std::string upperSignal = signal;
    for (auto& c : upperPort) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (auto& c : upperSignal) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

    const auto pos = upperPort.size() - upperSignal.size();
    if (upperPort.compare(pos, std::string::npos, upperSignal) != 0)
        return std::nullopt;
    // Must be at start or preceded by underscore separator
    if (pos > 0 && upperPort[pos - 1] != '_')
        return std::nullopt;
    return portName.substr(0, pos);
}

namespace {

// AXI4 signals that AXI4-Lite does not have. A bus carrying none of them
// is checked as AXI4-Lite; a bus carrying any of them is checked as AXI4.
// Checking both would report a complete AXI4-Lite bus as an incomplete
// AXI4 bus, and report every partial AXI channel twice.
const std::set<std::string>& axi4OnlySignals() {
    static const std::set<std::string> signals = {
        "AWLEN",   "AWSIZE", "AWBURST",  "AWID",   "AWLOCK", "AWCACHE", "AWQOS",   "AWREGION", "AWUSER",
        "WLAST",   "WUSER",  "BID",      "BUSER",  "ARLEN",  "ARSIZE",  "ARBURST", "ARID",     "ARLOCK",
        "ARCACHE", "ARQOS",  "ARREGION", "ARUSER", "RLAST",  "RID",     "RUSER"};
    return signals;
}

bool isHandshake(const std::string& signal) {
    return signal.ends_with("VALID") || signal.ends_with("READY");
}

} // namespace

std::vector<Issue> ProtocolChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;

    // Group ports by instance path
    std::map<std::string, std::vector<const PortInfo*>> instancePorts;
    for (auto& port : graph.allPorts) {
        instancePorts[port.instancePath].push_back(&port);
    }

    for (auto& [instPath, ports] : instancePorts) {
        // Split each instance's ports into buses by the prefix in front of
        // the protocol signal name (m_axi_awvalid -> "m_axi_"), so two buses
        // on one instance are judged apart. Per bus: signal -> port.
        std::map<std::string, std::map<std::string, const PortInfo*>> buses;
        for (auto& proto : protocols_)
            for (auto& channel : proto.channels)
                for (const auto* list : {&channel.required, &channel.optional})
                    for (auto& sig : *list)
                        for (auto* port : ports)
                            if (auto prefix = busPrefix(port->portName, sig))
                                buses[*prefix].emplace(sig, port);

        for (auto& [prefix, signals] : buses) {
            bool hasAxi4Only = false;
            for (const auto& sig : axi4OnlySignals())
                hasAxi4Only |= signals.contains(sig);

            for (auto& proto : protocols_) {
                if ((proto.name == "AXI4" && !hasAxi4Only) || (proto.name == "AXI4-Lite" && hasAxi4Only))
                    continue;
                for (auto& channel : proto.channels) {
                    std::vector<std::string> foundRequired;
                    std::vector<std::string> missingRequired;
                    bool handshake = false;
                    for (auto& sig : channel.required) {
                        if (signals.contains(sig)) {
                            foundRequired.push_back(sig);
                            handshake |= isHandshake(sig);
                        } else {
                            missingRequired.push_back(sig);
                        }
                    }

                    // Report a partial channel only with evidence that it is
                    // meant to be one: a VALID/READY handshake or at least two
                    // of its required signals. A lone data port such as
                    // o_rdata is ordinary memory naming, not a broken bus.
                    if (foundRequired.empty() || missingRequired.empty() || (!handshake && foundRequired.size() < 2))
                        continue;

                    std::string missingStr;
                    for (size_t i = 0; i < missingRequired.size(); ++i) {
                        if (i > 0) missingStr += ", ";
                        missingStr += missingRequired[i];
                    }

                    Issue issue;
                    issue.type = Issue::Type::PROTOCOL_INCOMPLETE;
                    issue.severity = Issue::Severity::WARN;
                    issue.port = *signals.at(foundRequired[0]);
                    issue.detail = fmt::format("{} {} channel '{}'{}: found {}/{} required signals, missing: {}",
                                               proto.name, instPath, channel.channelName,
                                               prefix.empty() ? std::string{} : fmt::format(" (prefix '{}')", prefix),
                                               foundRequired.size(), channel.required.size(), missingStr);
                    issues.push_back(std::move(issue));
                }
            }
        }
    }

    return issues;
}

} // namespace connect
