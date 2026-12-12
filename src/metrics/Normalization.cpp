#include "Normalization.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace metrics {

namespace {

uint64_t mix(uint64_t h, uint64_t v) {
    // boost::hash_combine, widened to 64 bits
    return h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2));
}

uint64_t hashStr(const std::string& s) {
    return std::hash<std::string>{}(s);
}

bool isTemp(const ValueRef& ref) {
    return ref.hier_path.rfind("__t", 0) == 0;
}

// Signature with bit positions removed: slices of different lanes of the
// same bus compare equal.
std::string laneSignature(const TransformNode& node) {
    return node.op_kind == TransformNode::Slice ? "stride:" + node.strideKey() : node.signature();
}

// Signal path with generate-array and instance-array indices removed
// ("g[2].t" -> "g[].t", "u[1].o" -> "u[].o"): each entry of such an array
// is one lane, so lane-local signals of different entries compare equal.
// Bit selects are not part of hier_path.
std::string laneSignalPath(const std::string& path) {
    std::string out;
    out.reserve(path.size());
    bool inIndex = false;
    for (char c : path) {
        if (inIndex) {
            if (c == ']') {
                out += c;
                inIndex = false;
            }
            continue;
        }
        out += c;
        inIndex = c == '[';
    }
    return out;
}

// Dependencies between the nodes of one cone, built on first use. A lane
// group collapses only when its lanes are independent: no member reads,
// through the cone, the output of another member. Lanes of a serial chain
// (s[i+1] = s[i] + a[i], cascaded instances) are not repeated logic.
class ConeOrder {
public:
    ConeOrder(const TransformGraph& graph, const std::vector<uint32_t>& coneNodes)
        : graph_(graph), coneNodes_(coneNodes) {}

    bool independent(const std::vector<uint32_t>& members) {
        build();
        // A member that reads another member sits on a longer path from the
        // cone's sources, so members on one level are independent.
        int64_t lo = INT64_MAX, hi = INT64_MIN;
        for (uint32_t id : members) {
            lo = std::min(lo, level_[id]);
            hi = std::max(hi, level_[id]);
        }
        if (lo == hi)
            return true;
        // Otherwise walk back from the members' inputs; only nodes at or
        // above the lowest member level can lead to another member.
        const std::unordered_set<uint32_t> memberSet(members.begin(), members.end());
        std::unordered_set<uint32_t> seen;
        std::vector<uint32_t> stack;
        for (uint32_t id : members)
            for (uint32_t p : preds_[id])
                if (seen.insert(p).second)
                    stack.push_back(p);
        while (!stack.empty()) {
            const uint32_t id = stack.back();
            stack.pop_back();
            if (memberSet.count(id))
                return false;
            if (level_[id] <= lo)
                continue;
            for (uint32_t p : preds_[id])
                if (seen.insert(p).second)
                    stack.push_back(p);
        }
        return true;
    }

private:
    void build() {
        if (built_)
            return;
        built_ = true;
        const std::unordered_set<uint32_t> inCone(coneNodes_.begin(), coneNodes_.end());
        std::unordered_map<std::string, std::vector<uint32_t>> driversCache;
        for (uint32_t id : coneNodes_) {
            auto& preds = preds_[id];
            for (const auto& input : graph_.nodes[id].inputs) {
                if (input.kind == ValueRef::Const)
                    continue;
                auto [it, fresh] = driversCache.try_emplace(input.canonical());
                if (fresh)
                    for (uint32_t d : graph_.driversOf(input))
                        if (inCone.count(d))
                            it->second.push_back(d);
                preds.insert(preds.end(), it->second.begin(), it->second.end());
            }
        }
        // level = 1 + the highest level among a node's drivers (0 without
        // drivers in the cone); a driver on a loop back to the node is
        // skipped. Iterative, so long chains cannot exhaust the stack.
        enum : uint8_t { Unvisited = 0, Active, Done };
        std::unordered_map<uint32_t, uint8_t> state;
        std::vector<std::pair<uint32_t, bool>> stack;
        for (uint32_t start : coneNodes_) {
            if (state[start] != Unvisited)
                continue;
            stack.push_back({start, false});
            while (!stack.empty()) {
                const auto [id, expanded] = stack.back();
                if (!expanded) {
                    if (state[id] != Unvisited) {
                        stack.pop_back();
                        continue;
                    }
                    state[id] = Active;
                    stack.back().second = true;
                    for (uint32_t p : preds_[id])
                        if (state[p] == Unvisited)
                            stack.push_back({p, false});
                    continue;
                }
                stack.pop_back();
                int64_t level = 0;
                for (uint32_t p : preds_[id])
                    if (state[p] == Done)
                        level = std::max(level, level_[p] + 1);
                level_[id] = level;
                state[id] = Done;
            }
        }
    }

    const TransformGraph& graph_;
    const std::vector<uint32_t>& coneNodes_;
    bool built_ = false;
    std::unordered_map<uint32_t, std::vector<uint32_t>> preds_;
    std::unordered_map<uint32_t, int64_t> level_;
};

} // namespace

NormalizationResult normalizeCone(const TransformGraph& graph,
                                  const std::vector<uint32_t>& coneNodes,
                                  bool enabled,
                                  int laneMinWidth) {
    NormalizationResult result;
    result.enabled = enabled;
    result.lane_min_width = laneMinWidth;

    if (!enabled || coneNodes.empty()) {
        result.normalized_count = static_cast<uint32_t>(coneNodes.size());
        return result;
    }

    // Lane fingerprint: the node's expression tree inside one statement
    // (followed through temporaries, stopping at named signals) with bit
    // positions and generate/instance-array indices erased. Two nodes share
    // a fingerprint only when they compute the same operation on the same
    // named signals and differ at most in which bit-lane or array entry they
    // touch, e.g. y[7:0] = a[7:0] ^ b[7:0] and y[15:8] = a[15:8] ^ b[15:8],
    // or g[0].t & m[7:0] and g[1].t & m[15:8]. Distinct operators on
    // different operands and separately named instances do not collapse,
    // and neither do serial chains (see ConeOrder). The exact
    // fingerprint keeps the bit positions and indices; nodes that agree on
    // it are the same lane computed twice (e.g. two identical width
    // extensions of one operand), not two lanes.
    const std::unordered_set<uint32_t> inCone(coneNodes.begin(), coneNodes.end());
    std::unordered_map<uint32_t, uint64_t> fingerprint;
    std::unordered_map<uint32_t, uint64_t> exact;
    auto tempDrivers = [&](const ValueRef& input) -> const std::vector<uint32_t>* {
        if (!isTemp(input))
            return nullptr;
        auto it = graph.drivers_by_value.find(input.canonical());
        return it == graph.drivers_by_value.end() ? nullptr : &it->second;
    };
    std::vector<std::pair<uint32_t, bool>> stack;
    for (uint32_t start : coneNodes) {
        if (fingerprint.count(start))
            continue;
        stack.push_back({start, false});
        while (!stack.empty()) {
            const auto [id, expanded] = stack.back();
            if (fingerprint.count(id)) {
                stack.pop_back();
                continue;
            }
            const auto& node = graph.nodes[id];
            if (!expanded) {
                stack.back().second = true;
                for (const auto& input : node.inputs)
                    if (auto* ds = tempDrivers(input))
                        for (uint32_t d : *ds)
                            if (inCone.count(d) && !fingerprint.count(d))
                                stack.push_back({d, false});
                continue;
            }
            stack.pop_back();
            uint64_t h = hashStr(laneSignature(node));
            uint64_t e = hashStr(node.signature());
            for (const auto& input : node.inputs) {
                const bool isConst = input.kind == ValueRef::Const;
                uint64_t ih = hashStr(isConst ? "__const" : laneSignalPath(input.hier_path));
                uint64_t ie = hashStr(isConst ? "__const" : input.canonical());
                if (auto* ds = tempDrivers(input)) {
                    ih = ie = hashStr("temp");
                    for (uint32_t d : *ds) {
                        auto it = fingerprint.find(d);
                        ih = mix(ih, it == fingerprint.end() ? 0 : it->second);
                        auto ex = exact.find(d);
                        ie = mix(ie, ex == exact.end() ? 0 : ex->second);
                    }
                }
                h = mix(h, ih);
                e = mix(e, ie);
            }
            fingerprint[id] = h;
            exact[id] = e;
        }
    }

    // Group by (lane signature, fingerprint); keep first-seen order inside
    // the deterministic std::map.
    std::map<std::pair<std::string, uint64_t>, std::vector<uint32_t>> lanes;
    for (uint32_t id : coneNodes)
        lanes[{laneSignature(graph.nodes[id]), fingerprint[id]}].push_back(id);

    ConeOrder order(graph, coneNodes);
    uint32_t normalizedCount = 0;
    for (auto& [key, nodeIds] : lanes) {
        std::unordered_set<uint64_t> distinctLanes;
        bool qualifies = true;
        for (auto id : nodeIds) {
            distinctLanes.insert(exact[id]);
            if (graph.nodes[id].bit_width < static_cast<uint32_t>(laneMinWidth))
                qualifies = false;
        }
        qualifies = qualifies && distinctLanes.size() >= 2 && order.independent(nodeIds);
        if (!qualifies) {
            normalizedCount += static_cast<uint32_t>(nodeIds.size());
            continue;
        }
        NormalizationGroup group;
        group.signature = key.first;
        group.multiplicity = static_cast<uint32_t>(nodeIds.size());
        group.representative_width = graph.nodes[nodeIds.front()].bit_width;
        group.collapsed_from = static_cast<uint32_t>(nodeIds.size());
        result.groups.push_back(std::move(group));
        normalizedCount += 1;
    }

    // Sort groups for deterministic output: signature, representative_width, multiplicity
    std::sort(result.groups.begin(), result.groups.end(),
              [](const NormalizationGroup& a, const NormalizationGroup& b) {
                  if (a.signature != b.signature) return a.signature < b.signature;
                  if (a.representative_width != b.representative_width)
                      return a.representative_width < b.representative_width;
                  return a.multiplicity < b.multiplicity;
              });

    result.normalized_count = normalizedCount;
    return result;
}

} // namespace metrics
