#include "TraceEngine.h"
#include "GlobUtil.h"

#include <algorithm>
#include <fmt/core.h>
#include <optional>
#include <queue>
#include <sstream>
#include <unordered_set>

namespace connect {

TraceEngine::TraceEngine(const ConnectionGraph& graph) : graph_(graph) {
    // Build adjacency indices for O(degree) BFS
    for (const auto& conn : graph_.connections) {
        fwdIndex_[conn.source.instancePath].push_back(&conn);
        revIndex_[conn.dest.instancePath].push_back(&conn);
    }
}

std::vector<TraceHop> TraceEngine::traceFanOut(const std::string& portPattern,
                                                int maxDepth) const {
    return trace(portPattern, maxDepth, true);
}

std::vector<TraceHop> TraceEngine::traceFanIn(const std::string& portPattern,
                                               int maxDepth) const {
    return trace(portPattern, maxDepth, false);
}

// Breadth-first from every connection whose near end (source for fan-out,
// dest for fan-in) matches the pattern; through an instance, continue only
// with the ports whose dependence on the port reached is possible. The hops
// come back in pre-order, each right after the hop that reached it, so
// formatTrace's indentation shows the real parent.
std::vector<TraceHop> TraceEngine::trace(const std::string& portPattern, int maxDepth, bool fanOut) const {
    const auto& index = fanOut ? fwdIndex_ : revIndex_;
    auto nearEnd = [fanOut](const Connection& c) -> const PortInfo& { return fanOut ? c.source : c.dest; };
    auto farEnd = [fanOut](const Connection& c) -> const PortInfo& { return fanOut ? c.dest : c.source; };

    auto bits = [](const Connection& c, bool source) {
        const auto width = source ? c.source.width : c.dest.width;
        return (source ? c.sourceBits : c.destBits).value_or(BitRange{0, static_cast<int64_t>(width) - 1});
    };

    std::vector<TraceHop> hops;
    std::vector<std::vector<size_t>> children;
    std::vector<size_t> roots;
    std::unordered_set<std::string> visited;
    struct Step {
        const PortInfo* reached; // far end of the hop, inside the next instance
        int depth;
        size_t hop;
    };
    std::queue<Step> frontier;
    auto add = [&](const Connection& conn, int depth, std::optional<size_t> parent,
                   std::optional<BitRange> allowed = std::nullopt) {
        auto near = bits(conn, fanOut);
        auto far = bits(conn, !fanOut);
        // Carry the intersected slice through equal-width copies. A full
        // intermediate bus must not restore lanes excluded by a previous hop.
        if (allowed && (near.high < allowed->low || near.low > allowed->high))
            return;
        if (allowed && conn.kind == ConnectionKind::Direct && !conn.narrowing && !conn.extendedFrom &&
            near.width() == far.width()) {
            const auto low = std::max(near.low, allowed->low);
            const auto high = std::min(near.high, allowed->high);
            far = {far.low + (low - near.low), far.low + (high - near.low)};
            near = {low, high};
        }
        auto key = fmt::format("{}[{}:{}]->{}[{}:{}]", nearEnd(conn).fullPath(), near.high, near.low,
                               farEnd(conn).fullPath(), far.high, far.low);
        if (!visited.insert(std::move(key)).second)
            return;
        hops.push_back({conn, depth});
        auto& clipped = hops.back().connection;
        if (near.width() < bits(conn, fanOut).width()) {
            clipped.sourceBits = fanOut ? near : far;
            clipped.destBits = fanOut ? far : near;
        }
        children.emplace_back();
        (parent ? children[*parent] : roots).push_back(hops.size() - 1);
        frontier.push({&farEnd(conn), depth + 1, hops.size() - 1});
    };

    for (const auto& conn : graph_.connections)
        if (globMatch(portPattern, nearEnd(conn).fullPath()))
            add(conn, 0, std::nullopt);

    while (!frontier.empty()) {
        const auto [reached, depth, hop] = frontier.front();
        frontier.pop();
        if (depth > maxDepth)
            continue;
        auto it = index.find(reached->instancePath);
        if (it == index.end())
            continue;
        // An output with no entry (unknown dependence) is followed; a known
        // one only if its set has the input. The instance and the reached
        // port are looked up once per step: a wide instance has inputs x
        // outputs candidate pairs.
        const auto deps = graph_.portDependencies.find(reached->instancePath);
        if (deps == graph_.portDependencies.end()) {
            for (const auto* conn : it->second)
                add(*conn, depth, hop);
            continue;
        }
        const auto active = bits(hops[hop].connection, !fanOut);
        const auto& known = deps->second;
        const auto reachedBit = fanOut ? known.inputBit.find(reached->portName) : known.inputBit.end();
        const auto reachedOut = fanOut ? known.outputs.end() : known.outputs.find(reached->portName);
        for (const auto* conn : it->second) {
            const auto out = fanOut ? known.outputs.find(conn->source.portName) : reachedOut;
            const auto bit =
                fanOut || out == known.outputs.end() ? reachedBit : known.inputBit.find(conn->dest.portName);
            if (out != known.outputs.end() &&
                (bit == known.inputBit.end() || !PortDependencies::has(out->second, bit->second)))
                continue;
            const auto copy = known.copies.find(fanOut ? conn->source.portName : reached->portName);
            if (copy == known.copies.end() ||
                copy->second.input != (fanOut ? reached->portName : conn->dest.portName)) {
                add(*conn, depth, hop);
                continue;
            }
            const auto offset = copy->second.inputBits.low * (fanOut ? -1 : 1);
            add(*conn, depth, hop, BitRange{active.low + offset, active.high + offset});
        }
    }

    std::vector<TraceHop> ordered;
    ordered.reserve(hops.size());
    std::vector<size_t> stack(roots.rbegin(), roots.rend());
    while (!stack.empty()) {
        const auto hop = stack.back();
        stack.pop_back();
        ordered.push_back(hops[hop]);
        stack.insert(stack.end(), children[hop].rbegin(), children[hop].rend());
    }
    return ordered;
}

std::string TraceEngine::formatTrace(const std::vector<TraceHop>& hops,
                                      const std::string& pattern,
                                      bool fanOut) {
    std::ostringstream os;

    if (fanOut) {
        os << "=== Fan-Out Trace: " << pattern << " ===\n";
    } else {
        os << "=== Fan-In Trace: " << pattern << " ===\n";
    }

    if (hops.empty()) {
        os << "  (no connections found)\n";
        return os.str();
    }

    for (const auto& hop : hops) {
        // Indentation: 2 spaces per depth level, plus base 2 spaces
        std::string indent(2 + static_cast<size_t>(hop.depth) * 2, ' ');

        const auto& conn = hop.connection;
        const auto sourceWidth = conn.narrowing      ? conn.source.width
                                 : conn.extendedFrom ? conn.extendedFrom
                                 : conn.sourceBits   ? conn.sourceBits->width()
                                                     : conn.source.width;
        const auto destWidth = conn.narrowing                        ? conn.narrowing->width
                               : !conn.extendedFrom && conn.destBits ? conn.destBits->width()
                                                                     : conn.dest.width;
        auto describe = [](const PortInfo& port, const std::optional<BitRange>& bits, uint64_t width) {
            if (bits && bits->width() == width && width < port.width)
                return fmt::format("{}[{}:{}] [{}b]", port.fullPath(), bits->high, bits->low, width);
            return fmt::format("{} [{}b]", port.fullPath(), width);
        };
        const auto src = describe(conn.source, conn.sourceBits, sourceWidth);
        const auto dst = describe(conn.dest, conn.destBits, destWidth);
        if (fanOut)
            os << indent << src << " -> " << dst;
        else
            os << indent << dst << " <- " << src;

        if (conn.kind != ConnectionKind::Approximate && sourceWidth != destWidth)
            os << "  \u26a0 " << sourceWidth << "b\u2192" << destWidth << "b";

        os << "\n";
    }

    return os.str();
}

} // namespace connect
