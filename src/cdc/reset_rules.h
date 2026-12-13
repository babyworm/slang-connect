#pragma once

#include "sv-cdccheck/types.h"

namespace slang::ast {
class Compilation;
}

namespace sv_cdccheck {

void appendResetRules(slang::ast::Compilation& compilation, const ClockDatabase& clocks,
                      const std::vector<std::unique_ptr<FFNode>>& nodes, const std::vector<FFEdge>& edges,
                      int requiredStages, std::vector<CrossingReport>& reports, StructuralSummary& summary);

} // namespace sv_cdccheck
