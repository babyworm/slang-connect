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

// Map each reached bit back to the first flop. A reduction over
// multiple lanes loses the correspondence and cannot disprove a join.
struct Capture {
    int offset = 0;
    bool positional = true;

    Capture through(Bits input, const BitRoute& route) const {
        if (!positional)
            return *this;
        if (route.positional)
            return {offset + (route.src_lo - route.dst_lo), true};
        const int lo = std::max(input.lo, route.src_lo);
        const int hi = std::min(input.hi, route.src_hi);
        return {hi == lo + 1 ? offset + lo : -1, false};
    }

    bool sameLanes(Capture other, Bits overlap) const {
        if (positional == other.positional)
            return offset == other.offset && (positional || offset >= 0);
        return overlap.hi == overlap.lo + 1 &&
               offset + (positional ? overlap.lo : 0) == other.offset + (other.positional ? overlap.lo : 0);
    }
};

struct Arrival {
    size_t index;
    int depth;
    std::string_view op;
    bool control;
    Capture capture;
};

struct Stage {
    const FFNode* ff;
    Bits bits;
    size_t index;
    int depth;
    Capture capture;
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
    std::unordered_map<std::string, std::vector<size_t>> cellInputs;
    std::vector<bool> joined(crossings_.size()), incomplete(crossings_.size());
    // A named SGDC domain normally shares one set of arrivals. A pairwise
    // exception must not bridge two asynchronous clocks via a third.
    using Pair = std::pair<const ClockDomain*, const ClockDomain*>;
    std::unordered_map<const ClockDomain*, std::vector<Pair>> peers;
    if (clock_db_) {
        std::map<std::string, std::vector<const ClockDomain*>> named;
        for (const auto& d : clock_db_->domains) {
            if (d->source && !d->source->sgdc_domain.empty())
                named[d->source->sgdc_domain].push_back(d.get());
        }
        for (const auto& [name, domains] : named) {
            if (domains.size() < 2)
                continue;
            bool compatible = true;
            for (size_t i = 0; i < domains.size(); ++i) {
                for (size_t j = i + 1; j < domains.size(); ++j) {
                    const auto [a, b] = Pair{domains[i], domains[j]};
                    if (sameCaptureDomain(a, b)) {
                        peers[a].emplace_back(a, b);
                        peers[b].emplace_back(a, b);
                    } else
                        compatible = false;
                }
            }
            if (compatible) {
                for (const auto* d : domains)
                    peers[d] = {{domains.front(), domains.front()}};
            }
        }
    }
    auto forDomain = [&](const ClockDomain* domain, auto&& record) {
        const auto it = peers.find(domain);
        if (it == peers.end())
            record(Pair{domain, domain});
        else
            for (auto pair : it->second)
                record(pair);
    };
    std::map<std::pair<const FFNode*, Pair>, SourceGroup> groups;
    auto unknown = [&](size_t index) {
        if (!incomplete[index])
            crossings_[index].rationale += " Incomplete reconvergence analysis: unresolved bit mapping.";
        incomplete[index] = true;
    };
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        const bool cell = c.sync_type == SyncType::SyncCell;
        if ((!cell && !isFlopChainSync(c.sync_type)) || !c.source_domain || !c.dest_domain || c.relationship == "gated")
            continue;
        const auto* edge = findEdge(c.source_signal, c.dest_signal);
        if (cell) {
            // A trusted cell does not establish an input bit mapping. We can
            // still follow a visible scalar output copied inside that cell.
            const auto* instance = enclosingSyncCell(c.dest_signal);
            if (!instance || !edge || !edge->dest || edge->dest->width != 1 || edge->dest->self_shift)
                continue;
            const auto out = edges_from_.find(edge->dest);
            if (out == edges_from_.end())
                continue;
            const auto start = stages.size();
            for (const auto* copy : out->second) {
                if (!isSyncCopy(*copy, c.source_domain) || !copy->dest->hier_path.starts_with(*instance + "."))
                    continue;
                for (const auto& route : copy->bit_routes) {
                    const auto bits = project({0, 1}, route);
                    if (!route.control && bits.lo < bits.hi)
                        stages.push_back({copy->dest, bits, i, 2, {0, false}});
                }
            }
            if (stages.size() != start)
                cellInputs[c.dest_signal].push_back(i);
            continue;
        }
        if (!edge || edge->bit_routes.empty()) {
            unknown(i);
            continue;
        }
        const auto* first = edge->dest;
        if (first->self_shift) {
            // The shift classifier requires all observable reads to be
            // from the last element for a counted shift chain.
            if (first->shift_stages) {
                const int head = edge->bit_routes.front().dst_lo;
                const bool single = std::ranges::all_of(edge->bit_routes, [&](const BitRoute& input) {
                    return !input.control && input.dst_lo == head && input.dst_hi == head + 1;
                });
                stages.push_back({first, {0, first->width}, i, first->shift_stages, {single ? head : -1, false}});
                for (const auto& input : edge->bit_routes) {
                    if (!input.control && !edge->has_comb_logic)
                        forDomain(c.dest_domain, [&](Pair pair) {
                            groups[{edge->source, pair}].record(i, {input.src_lo, input.src_hi});
                        });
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
            if (!isSyncCopy(*capture, c.source_domain))
                continue;
            const auto* second = capture->dest;
            for (const auto& input : edge->bit_routes) {
                if (input.control)
                    continue;
                for (const auto& copy : capture->bit_routes) {
                    const auto bits = project({input.dst_lo, input.dst_hi}, copy);
                    if (copy.control || bits.lo >= bits.hi)
                        continue;
                    Bits middle{std::max(input.dst_lo, copy.src_lo), std::min(input.dst_hi, copy.src_hi)};
                    stages.push_back({second, bits, i, 2, Capture{}.through(middle, copy)});
                    if (edge->has_comb_logic)
                        continue;
                    // A wider first stage may have bits that never reach the
                    // second. Count only the lanes that the chain captures.
                    Bits source{input.src_lo, input.src_hi};
                    if (input.positional) {
                        source.lo += middle.lo - input.dst_lo;
                        source.hi -= input.dst_hi - middle.hi;
                    }
                    forDomain(c.dest_domain, [&](Pair pair) {
                        groups[{edge->source, pair}].record(i, source,
                                                            input.positional ? input.dst_lo - input.src_lo : 0);
                    });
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
    std::vector<bool> duplicated(crossings_.size()), bus(crossings_.size());
    for (const auto& [key, group] : groups) {
        const auto* source = key.first;
        const auto& [events, indices] = group;
        std::map<SourceGroup::Lane, int> active;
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
                if (duplicated[index])
                    continue;
                duplicated[index] = true;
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
            if (bus[index])
                continue;
            bus[index] = true;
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
        // Multiple launch flops can drive a single synchronizer through logic.
        if (left.dest_signal == right.dest_signal && a.capture.sameLanes(b.capture, bits))
            return;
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
            if (const auto it = cellInputs.find(c.dest_signal); it != cellInputs.end()) {
                for (auto peer : it->second) {
                    if (!joined[peer]) {
                        joined[peer] = true;
                        auto& other = crossings_[peer];
                        other.rationale += " Same scalar cell output shares join=" + sink + bits.label() + ".";
                        flag(other, "Ac_cdc03", "Verify coherent capture when independent synchronizers reconverge.");
                    }
                }
            }
        }
    };

    std::unordered_map<const FFNode*, Arrivals> arrivals;
    std::map<std::pair<Pair, std::string>, Arrivals> ports;
    std::vector<bool> controls(crossings_.size());
    while (!stages.empty()) {
        const auto [ff, bits, index, depth, capture] = stages.front();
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
            const auto lanes = capture.through(bits, route);
            visitBits(
                prior, reached, {index, depth, op, route.control, lanes},
                [&](Bits fresh) {
                    if (next)
                        stages.push_back({next, fresh, index, depth + 1, lanes});
                },
                [&](Arrival a, Arrival b, Bits overlap) { reportJoin(a, b, sink, overlap); });
        };
        if (auto port = outputs_.find(ff); port != outputs_.end()) {
            for (const auto* route : port->second) {
                forDomain(ff->domain, [&](Pair pair) {
                    follow(ports[{pair, route->port}], route->bits, route->port, route->operation, nullptr);
                });
            }
        }
        const auto out = edges_from_.find(ff);
        if (out == edges_from_.end())
            continue;
        for (const auto* edge : out->second) {
            const auto* next = edge->dest;
            if (!next || !sameCaptureDomain(next->domain, ff->domain) ||
                !sameCaptureDomain(next->domain, crossings_[index].dest_domain))
                continue;
            if (edge->bit_routes.empty())
                unknown(index);
            for (const auto& route : edge->bit_routes)
                follow(arrivals[next], route, next->hier_path, edge->operation, next);
        }
    }
}

} // namespace sv_cdccheck
