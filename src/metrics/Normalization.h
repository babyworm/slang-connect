#pragma once

#include "TransformGraph.h"

#include <cstdint>
#include <string>
#include <vector>

namespace metrics {

struct NormalizationGroup {
    std::string signature;
    uint32_t multiplicity = 0;
    uint32_t representative_width = 0;
    uint32_t collapsed_from = 0; // how many raw nodes collapsed
};

struct NormalizationResult {
    bool enabled = false;
    int lane_min_width = 2;
    std::vector<NormalizationGroup> groups;
    uint32_t normalized_count = 0;
};

// Repeated bit-lane normalization for one cone: nodes that perform the same
// operation on different bit-lanes of the same signals (generate/for-loop
// lanes, per-byte assigns) collapse into one group of at least two nodes,
// each at least laneMinWidth bits wide, touching at least two different
// lanes (identical duplicates alone do not form a group), none of which
// reads another's output through the cone (a serial chain is not a set of
// lanes). normalized_count is the number of groups plus the nodes left
// ungrouped.
NormalizationResult normalizeCone(const TransformGraph& graph,
                                  const std::vector<uint32_t>& coneNodes,
                                  bool enabled,
                                  int laneMinWidth);

} // namespace metrics
