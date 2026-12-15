#pragma once

#include "sv-cdccheck/types.h"

#include <unordered_map>
#include <unordered_set>

namespace slang::ast {
class Compilation;
class Expression;
class AssignmentExpression;
class Statement;
} // namespace slang::ast

namespace sv_cdccheck {

void appendClockRules(slang::ast::Compilation& compilation, const ClockDatabase& db,
                      const std::vector<std::unique_ptr<FFNode>>& nodes, const std::vector<FFEdge>& edges,
                      int requiredStages, std::vector<CrossingReport>& reports,
                      const std::unordered_set<std::string>& safeMuxCells, bool checkClockMux);

// Shared with the clock tree walk to preserve generate indices, selected clock
// bits, constant mux arms and casts when tracing a gate back to its enable.
namespace clock_detail {
std::unordered_map<std::string, std::string> clockAliases(slang::ast::Compilation& compilation, const ClockDatabase& db,
                                                          const std::unordered_set<std::string>& safeMuxCells,
                                                          const std::unordered_set<std::string>& events,
                                                          const std::unordered_set<std::string>& plainEvents);
std::string clockPath(const slang::ast::Expression& expr, const std::string& scope = {});
std::string oneBitInversionSource(const slang::ast::Expression& expr, const std::string& scope = {});
std::vector<std::string> expressionDependencies(const slang::ast::Expression& expr, const std::string& scope = {});
const slang::ast::AssignmentExpression* soleUnconditionalAssignment(const slang::ast::Statement& stmt);
} // namespace clock_detail
} // namespace sv_cdccheck
