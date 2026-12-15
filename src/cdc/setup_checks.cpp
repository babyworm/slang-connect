#include "setup_checks.h"
#include "instance_members.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace cdccli {
namespace {
using namespace sv_cdccheck;

struct Setup {
    const CdcInputs& inputs;
    std::vector<CrossingReport>& reports;
    std::set<std::string> definitions;
    std::map<std::string, double> periods;

    void note(std::string rule, std::string name, std::string target, std::string reason, bool conflict = false) {
        CrossingReport r;
        r.rule = std::move(rule);
        r.id = conflict ? "CAUTION-SETUP-0" : "INFO-SETUP-0";
        r.category = conflict ? ViolationCategory::Caution : ViolationCategory::Info;
        r.severity = conflict ? Severity::Medium : Severity::Info;
        r.source_signal = std::move(name);
        r.dest_signal = std::move(target);
        r.relationship = "not_applicable";
        r.rationale = std::move(reason);
        r.recommendation = "[" + r.rule + "] Check the active design and its clock and cell declarations.";
        reports.push_back(std::move(r));
    }

    void instances(const slang::ast::Scope& scope) {
        using namespace slang::ast;
        for (const auto& member : instanceMembers(scope)) {
            if (const auto* child = member.as_if<InstanceSymbol>()) {
                definitions.emplace(child->getDefinition().name);
                instances(child->body);
            } else if (const auto* unknown = member.as_if<UninstantiatedDefSymbol>()) {
                note("Setup_blackbox", unknown->getHierarchicalPath(), std::string(unknown->definitionName),
                     "Missing module definition. CDC paths stop at this instance.");
            } else if (const auto* block = member.as_if<GenerateBlockSymbol>()) {
                if (!block->isUninstantiated)
                    instances(*block);
            } else if (const auto* array = member.as_if<GenerateBlockArraySymbol>()) {
                for (const auto* entry : array->entries)
                    if (entry && !entry->isUninstantiated)
                        instances(*entry);
            }
        }
    }

    void period(const std::string& target, double ns) {
        if (target.empty() || !std::isfinite(ns) || ns <= 0)
            return;
        const auto [it, inserted] = periods.emplace(target, ns);
        if (!inserted && std::abs(it->second - ns) > 1e-9 * std::max(it->second, ns))
            note("Setup_clock", target, target,
                 "Conflicting periods " + std::to_string(it->second) + " and " + std::to_string(ns) +
                     " ns for the same clock target.",
                 true);
    }

    void check(const ClockDatabase& db, const std::vector<FFEdge>& edges) {
        for (const auto& cell : inputs.declaredCells) {
            if (!definitions.contains(cell))
                note("Setup_cell", cell, cell, "No instance of this declared cell in the elaborated design.");
            if (inputs.safeSyncCells.contains(cell) && inputs.safeMuxCells.contains(cell))
                note("Setup_cell", cell, cell, "Cell declared as both a synchronizer and a glitch-free clock mux.",
                     true);
        }
        std::set<std::pair<std::string, std::string>> pairs;
        std::set<std::string> clocks;
        for (const auto& src : db.sources) {
            clocks.insert(src->name);
            if (!src->yaml_signal.empty())
                clocks.insert(src->yaml_signal);
        }
        const auto selected = db.constraintSources();
        for (const auto& edge : edges) {
            if (!edge.source || !edge.dest || !edge.source->domain || !edge.dest->domain ||
                !edge.source->domain->source || !edge.dest->domain->source || edge.source->domain == edge.dest->domain)
                continue;
            const auto* from = edge.source->domain->source;
            const auto* to = edge.dest->domain->source;
            if (selected.at(from->name) == from && selected.at(to->name) == to)
                pairs.emplace(from->name, to->name);
        }
        if (inputs.sdc) {
            const auto& sdc = *inputs.sdc;
            std::set<std::string> names;
            for (const auto& src : sdc.clocks) {
                if (!names.insert(src.name).second)
                    note("Setup_clock", src.name, src.target, "Duplicate SDC clock name.", true);
                if (src.period)
                    period(src.target, *src.period);
                else
                    note("Setup_clock", src.name, src.target, "No usable clock period.");
            }
            for (const auto& src : sdc.generated_clocks) {
                if (!names.insert(src.name).second)
                    note("Setup_clock", src.name, src.target, "Duplicate SDC clock name.", true);
                const auto resolved = std::any_of(db.sources.begin(), db.sources.end(), [&](const auto& c) {
                    return c->type == ClockSource::Type::Generated && c->name == src.name && c->master;
                });
                if (!resolved)
                    note("Setup_clock", src.name, src.source_clock,
                         "Generated clock master is missing, ambiguous, invalid or cyclic.", true);
            }
            for (const auto& fp : sdc.false_paths) {
                if (!fp.clock_to_clock)
                    note("Setup_false_path", fp.from, fp.to, "Only clock pairs can annotate CDC reports.");
                else if (!pairs.contains({fp.from, fp.to}))
                    note("Setup_false_path", fp.from, fp.to, "No directed FF crossing matches this clock pair.");
            }
            std::set<std::pair<std::string, std::string>> delays;
            for (const auto& md : sdc.max_delays) {
                if (!delays.emplace(md.from, md.to).second)
                    note("Setup_constraint", md.from, md.to, "Multiple max delays for one directed clock pair.", true);
                else if (!pairs.contains({md.from, md.to}))
                    note("Setup_constraint", md.from, md.to, "No directed FF crossing matches this max delay.");
            }
            if (sdc.skipped_clock_groups)
                note("Setup_constraint", "SDC", "clock groups",
                     std::to_string(sdc.skipped_clock_groups) + " unsupported or conflicting clock group commands.");
            if (sdc.skipped_max_delays)
                note("Setup_constraint", "SDC", "max delay",
                     std::to_string(sdc.skipped_max_delays) + " unsupported or invalid max delay commands.");
            for (const auto& warn : sdc.warnings)
                note("Setup_constraint", sdc.sgdc ? "SGDC" : "SDC", std::to_string(warn.line), warn.message);
        }
        if (inputs.clockYaml) {
            const auto& yaml = inputs.clockYaml->getConfig();
            for (const auto& src : yaml.clock_sources)
                for (const auto& out : src.outputs)
                    if (const auto mhz = ClockYamlParser::parseFrequencyMHz(out.frequency)) {
                        auto target = out.signal;
                        for (const auto& clock : db.sources)
                            if (clock->yaml_signal == out.signal)
                                target = clock->origin_signal;
                        period(target, 1000.0 / *mhz);
                    }
            for (const auto& dg : yaml.domain_groups)
                for (const auto& group : dg.groups)
                    for (const auto& name : group)
                        if (!clocks.contains(name))
                            note("Setup_clock", name, dg.type, "Unresolved clock in YAML domain group.");
        }
        std::map<std::pair<std::string, std::string>, DomainRelationship::Type> declarations;
        for (const auto& rel : db.relationships) {
            if (rel.inferred || !rel.a || !rel.b)
                continue;
            const auto key = std::minmax(rel.a->name, rel.b->name);
            const auto [it, inserted] = declarations.emplace(key, rel.relationship);
            if (!inserted && it->second != rel.relationship)
                note("Setup_constraint", key.first, key.second, "Conflicting domain relationships.", true);
        }
    }
};
} // namespace

void checkSetup(slang::ast::Compilation& compilation, const CdcInputs& inputs, const ClockDatabase& db,
                const std::vector<FFEdge>& edges, const std::vector<std::unique_ptr<FFNode>>& nodes,
                const std::vector<SdcDiagnostic>& unresolvedTargets, size_t skippedGroups,
                std::vector<CrossingReport>& reports) {
    Setup setup{inputs, reports};
    for (const auto* top : compilation.getRoot().topInstances)
        if (top)
            setup.instances(top->body);
    setup.check(db, edges);
    std::set<std::string> used;
    for (const auto& node : nodes) {
        if (!node || !node->domain)
            continue;
        for (const auto* source = node->domain->source; source && used.insert(source->name).second;
             source = source->master) {
            used.insert(source->origin_signal);
            if (!source->yaml_signal.empty())
                used.insert(source->yaml_signal);
        }
    }
    if (inputs.clockYaml) {
        for (const auto& source : inputs.clockYaml->getConfig().clock_sources)
            for (const auto& out : source.outputs)
                if (!used.contains(out.signal))
                    setup.note("Setup_clock", out.signal, source.name,
                               "No FF clock or master matches this YAML output.");
    }
    for (const auto& target : unresolvedTargets)
        setup.note("Setup_port", inputs.sdc && inputs.sdc->sgdc ? "SGDC" : "SDC", std::to_string(target.line),
                   target.message);
    if (skippedGroups)
        setup.note("Setup_constraint", "SDC", "clock groups",
                   std::to_string(skippedGroups) + " unresolved or overlapping clock groups.");
}
} // namespace cdccli
