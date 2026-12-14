#include "sv-cdccheck/sync_verifier.h"

#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>

namespace sv_cdccheck {

namespace {

struct Bits {
    int lo;
    int hi;

    std::string label() const {
        return "[" + (hi == lo + 1 ? "" : std::to_string(hi - 1) + ":") + std::to_string(lo) + "]";
    }
};

Bits project(Bits input, const BitRoute& route) {
    const int lo = std::max(input.lo, route.src_lo);
    const int hi = std::min(input.hi, route.src_hi);
    if (lo >= hi)
        return {0, 0};
    if (!route.positional)
        return {route.dst_lo, route.dst_hi};
    return {lo - route.src_lo + route.dst_lo, hi - route.src_lo + route.dst_lo};
}

struct Arrival {
    size_t index;
    int depth;
    std::string_view op;
    bool control;
};

struct Stage {
    const FFNode* ff;
    Bits bits;
    size_t index;
    int depth;
};

struct SourceGroup {
    // A source bit can feed distinct first-stage lanes in one packed register.
    // Count a lane only once even if its second stage copies it twice.
    using Lane = std::pair<size_t, int>; // crossing and first-stage offset relative to source
    std::map<int, std::vector<std::pair<Lane, bool>>> events;
    std::set<size_t> indices;

    void record(size_t index, Bits range, int offset = 0) {
        indices.insert(index);
        events[range.lo].emplace_back(Lane{index, offset}, true);
        events[range.hi].emplace_back(Lane{index, offset}, false);
    }
};

// Disjoint intervals keep a whole-register copy cheap. A later path
// meeting an occupied bit has a witness there. Only the fresh bits need
// to travel further, so feedback terminates without a depth limit.
struct Segment {
    int hi;
    Arrival path;
};
using Arrivals = std::map<int, Segment>;

void visitBits(Arrivals& seen, Bits bits, Arrival arrival, auto&& fresh, auto&& join) {
    auto it = seen.upper_bound(bits.lo);
    if (it != seen.begin() && std::prev(it)->second.hi > bits.lo)
        --it;
    while (bits.lo < bits.hi) {
        if (it == seen.end() || bits.lo < it->first) {
            const int end = it == seen.end() ? bits.hi : std::min(bits.hi, it->first);
            seen.emplace_hint(it, bits.lo, Segment{end, arrival});
            fresh(Bits{bits.lo, end});
            bits.lo = end;
        } else {
            if (it->second.path.index != arrival.index)
                join(it->second.path, arrival, Bits{bits.lo, std::min(it->second.hi, bits.hi)});
            bits.lo = it->second.hi;
            ++it;
        }
    }
}

} // namespace

void SyncVerifier::detectBitReconvergence() {
    std::deque<Stage> stages;
    std::vector<bool> joined(crossings_.size()), incomplete(crossings_.size());
    std::map<std::pair<const FFNode*, const ClockDomain*>, SourceGroup> groups;
    auto unknown = [&](size_t index) {
        if (!incomplete[index])
            crossings_[index].rationale += " Incomplete reconvergence analysis: unresolved bit mapping.";
        incomplete[index] = true;
    };
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!isFlopChainSync(c.sync_type) || !c.source_domain || !c.dest_domain || c.relationship == "gated")
            continue;
        const auto* edge = findEdge(c.source_signal, c.dest_signal);
        if (!edge || edge->bit_routes.empty()) {
            unknown(i);
            continue;
        }
        const auto* first = edge->dest;
        if (first->self_shift) {
            // The shift classifier requires all observable reads to be
            // from the last element for a counted shift chain.
            if (first->shift_stages) {
                stages.push_back({first, {0, first->width}, i, first->shift_stages});
                for (const auto& input : edge->bit_routes) {
                    if (!input.control && !edge->has_comb_logic)
                        groups[{edge->source, c.dest_domain}].record(i, {input.src_lo, input.src_hi});
                }
            } else
                unknown(i);
            continue;
        }
        const auto out = edges_from_.find(first);
        if (out == edges_from_.end()) {
            unknown(i);
            continue;
        }
        const auto count = stages.size();
        for (const auto* capture : out->second) {
            if (!isSyncCopy(*capture))
                continue;
            const auto* second = capture->dest;
            for (const auto& input : edge->bit_routes) {
                if (input.control)
                    continue;
                for (const auto& copy : capture->bit_routes) {
                    const auto bits = project({input.dst_lo, input.dst_hi}, copy);
                    if (copy.control || bits.lo >= bits.hi)
                        continue;
                    stages.push_back({second, bits, i, 2});
                    if (edge->has_comb_logic)
                        continue;
                    // A wider first stage may have bits that never reach the
                    // second. Count only the lanes that the chain captures.
                    Bits middle{std::max(input.dst_lo, copy.src_lo), std::min(input.dst_hi, copy.src_hi)};
                    Bits source{input.src_lo, input.src_hi};
                    if (input.positional) {
                        source.lo += middle.lo - input.dst_lo;
                        source.hi -= input.dst_hi - middle.hi;
                    }
                    groups[{edge->source, c.dest_domain}].record(i, source,
                                                                 input.positional ? input.dst_lo - input.src_lo : 0);
                    if (edge->source->width > 1)
                        c.rationale += " " + c.source_signal + source.label() + " -> " + c.dest_signal +
                                       middle.label() + " -> " + second->hier_path + bits.label() + ".";
                }
            }
        }
        if (stages.size() == count)
            unknown(i);
    }

    auto flag = [&](CrossingReport& c, const std::string& rule, const std::string& action) {
        if (!c.rule.empty() && c.rule != "Ac_cdc01")
            return;
        c.rule = rule;
        c.category = ViolationCategory::Caution;
        c.severity = Severity::Medium;
        c.id = "CAUTION-" + std::to_string(++caution_counter_);
        c.recommendation = "[" + rule + "] " + action;
    };

    // Account for each distinct bit synchronized from a source register
    // into this domain. A single selected bit is not a wide crossing.
    for (const auto& [key, group] : groups) {
        const auto* source = key.first;
        const auto& [events, indices] = group;
        std::map<SourceGroup::Lane, int> active;
        std::set<size_t> duplicated;
        int width = 0;
        for (auto it = events.begin(); it != events.end() && std::next(it) != events.end(); ++it) {
            for (auto [lane, start] : it->second) {
                active[lane] += start ? 1 : -1;
                if (active[lane] == 0)
                    active.erase(lane);
            }
            Bits bits{it->first, std::next(it)->first};
            if (!active.empty())
                width += bits.hi - bits.lo;
            if (active.size() < 2)
                continue;
            for (const auto& [lane, count] : active) {
                const auto index = lane.first;
                if (!duplicated.insert(index).second)
                    continue;
                auto& c = crossings_[index];
                c.rationale += " Independent synchronizers duplicate=" + c.source_signal + bits.label() +
                               " chains=" + std::to_string(active.size()) + ".";
                flag(c, "Ac_cdc03", "Share one synchronizer output for this source bit in the receiving domain.");
            }
        }
        if (width < 2)
            continue;
        const bool gray = isGrayCounter(*source);
        for (auto index : indices) {
            auto& c = crossings_[index];
            c.rationale += " bus=" + c.source_signal + " chains=" + std::to_string(indices.size()) + ".";
            if (gray || source->twisted_ring) {
                c.rationale += gray ? " Structural encoding=gray." : " Structural encoding=johnson.";
                continue;
            }
            flag(c, "Ac_cdc04",
                 "Verify coherent bus transfer. Independent bit synchronizers can resolve on different cycles.");
        }
    }

    auto reportJoin = [&](Arrival a, Arrival b, const std::string& sink, Bits bits) {
        if (joined[a.index] && joined[b.index])
            return;
        if (crossings_[a.index].dest_signal > crossings_[b.index].dest_signal)
            std::swap(a, b);
        const auto& left = crossings_[a.index];
        const auto& right = crossings_[b.index];
        // Equal latency can preserve a single-bit-change encoding across
        // lanes. Two independent copies of one lane can still disagree.
        if (a.depth == b.depth && left.source_signal == right.source_signal && left.rule != "Ac_cdc03" &&
            right.rule != "Ac_cdc03") {
            const auto& source = *ff_by_path_.at(left.source_signal);
            if (source.twisted_ring || isGrayCounter(source))
                return;
        }
        std::string op(a.op.empty() ? b.op : a.op);
        if (op.empty())
            op = a.control || b.control ? "control" : "data";
        const std::string evidence =
            " Independent synchronizers " + left.dest_signal + " (" + left.source_domain->canonical_name + ") and " +
            right.dest_signal + " (" + right.source_domain->canonical_name + ") share join=" + sink + bits.label() +
            " op=" + op + " roles=" + (a.control ? "control" : "data") + "," + (b.control ? "control" : "data") +
            " depths=" + std::to_string(a.depth) + "," + std::to_string(b.depth) + ".";
        for (auto index : {a.index, b.index}) {
            if (joined[index])
                continue;
            joined[index] = true;
            auto& c = crossings_[index];
            c.rationale += evidence;
            flag(c, "Ac_cdc03", "Verify coherent capture when independent synchronizers reconverge.");
        }
    };

    std::unordered_map<const FFNode*, Arrivals> arrivals;
    std::map<std::pair<const ClockDomain*, std::string>, Arrivals> ports;
    std::vector<bool> controls(crossings_.size());
    while (!stages.empty()) {
        const auto [ff, bits, index, depth] = stages.front();
        stages.pop_front();
        auto follow = [&](Arrivals& prior, const BitRoute& route, const std::string& sink, std::string_view op,
                          const FFNode* next) {
            const auto reached = project(bits, route);
            if (reached.lo >= reached.hi)
                return;
            if (route.control && !controls[index]) {
                crossings_[index].rationale += " Downstream control-use=" + sink + reached.label() + ".";
                controls[index] = true;
            }
            visitBits(
                prior, reached, {index, depth, op, route.control},
                [&](Bits fresh) {
                    if (next)
                        stages.push_back({next, fresh, index, depth + 1});
                },
                [&](Arrival a, Arrival b, Bits overlap) { reportJoin(a, b, sink, overlap); });
        };
        if (auto port = outputs_.find(ff); port != outputs_.end()) {
            for (const auto* route : port->second) {
                follow(ports[{ff->domain, route->port}], route->bits, route->port, route->operation, nullptr);
            }
        }
        const auto out = edges_from_.find(ff);
        if (out == edges_from_.end())
            continue;
        for (const auto* edge : out->second) {
            const auto* next = edge->dest;
            if (!next || next->domain != ff->domain)
                continue;
            if (edge->bit_routes.empty())
                unknown(index);
            for (const auto& route : edge->bit_routes)
                follow(arrivals[next], route, next->hier_path, edge->operation, next);
        }
    }
}

} // namespace sv_cdccheck
