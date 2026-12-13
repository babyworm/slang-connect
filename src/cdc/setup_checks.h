#pragma once

#include "CdcRunnerUtils.h"

namespace cdccli {

void checkSetup(slang::ast::Compilation& compilation, const CdcInputs& inputs, const sv_cdccheck::ClockDatabase& db,
                const std::vector<sv_cdccheck::FFEdge>& edges,
                const std::vector<std::unique_ptr<sv_cdccheck::FFNode>>& nodes,
                const std::vector<sv_cdccheck::SdcDiagnostic>& unresolvedTargets, size_t skippedGroups,
                std::vector<sv_cdccheck::CrossingReport>& reports);

} // namespace cdccli
