#include "clock_rules.h"
#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"

#include <algorithm>
#include <map>
#include <set>

namespace sv_cdccheck {
namespace {
using namespace slang::ast;
using namespace clock_detail;
using Path = std::vector<std::string>;

struct Driver {
    std::string alias;
    const Expression* value = nullptr;
    const Expression* latch = nullptr;
    const Expression* select = nullptr;
    const Expression* alternate = nullptr;
};

struct ClockRules {
    ClockRules(Compilation& comp, const ClockDatabase& db, const std::unordered_set<std::string>& safe, int stages,
               bool mux, std::vector<CrossingReport>& reports)
        : root(comp.getRoot()), db(db), safeMuxCells(safe), requiredStages(stages), checkClockMux(mux),
          reports(reports) {}

    const Symbol& root;
    const ClockDatabase& db;
    const std::unordered_set<std::string>& safeMuxCells;
    int requiredStages;
    bool checkClockMux;
    std::vector<CrossingReport>& reports;
    std::unordered_map<std::string, const Expression*> data;
    std::unordered_map<std::string, std::optional<bool>> levels;
    std::unordered_map<std::string, Driver> drivers;
    std::unordered_set<std::string> simplified, syncCells;
    std::unordered_map<std::string, const FFNode*> flops;
    std::unordered_map<const FFNode*, std::vector<const FFEdge*>> inputs;
    std::set<std::pair<std::string, std::string>> emitted;
    std::unordered_set<std::string> visited;

    void add(const std::string& name, Driver d) {
        if (name.empty())
            return;
        if (!drivers.emplace(name, std::move(d)).second)
            drivers[name] = {}; // never prove a gate through conflicting drivers
    }

    void write(const std::string& name, const Expression& e, const Expression* latch = nullptr) {
        if (!e.type || e.type->getBitWidth() != 1)
            return;
        const auto* value = &e.unwrapImplicitConversions();
        while (const auto* mux = value->as_if<ConditionalExpression>()) {
            if (!mux->knownSide())
                break;
            value = &mux->knownSide()->unwrapImplicitConversions();
        }
        if (const auto* mux = value->as_if<ConditionalExpression>();
            mux && mux->conditions.size() == 1 && !mux->conditions.front().pattern)
            add(name, {"", &mux->left(), latch, mux->conditions.front().expr, &mux->right()});
        else
            add(name, {latch ? "" : clockPath(*value), value, latch});
    }

    void collect(Compilation& compilation) {
        auto visitor = makeVisitor(
            [&](auto& self, const InstanceSymbol& inst) {
                if (safeMuxCells.contains(std::string(inst.getDefinition().name)) && !inst.isTopLevel())
                    return;
                for (const auto* conn : inst.getPortConnections()) {
                    if (!conn || !conn->getExpression())
                        continue;
                    const auto* port = conn->port.as_if<PortSymbol>();
                    if (!port || !port->internalSymbol || port->getType().getBitWidth() != 1)
                        continue;
                    const auto inside = port->internalSymbol->getHierarchicalPath();
                    if (port->direction == ArgumentDirection::In)
                        write(inside, *conn->getExpression());
                    if (port->direction == ArgumentDirection::Out)
                        add(clockPath(*conn->getExpression()), {inside});
                }
                self.visitDefault(inst);
            },
            [&](auto&, const ContinuousAssignSymbol& assign) {
                if (const auto* a = assign.getAssignment().as_if<AssignmentExpression>())
                    write(clockPath(a->left()), a->right());
            },
            [&](auto&, const NetSymbol& net) {
                if (const auto* e = net.getInitializer())
                    write(net.getHierarchicalPath(), *e);
            },
            [&](auto&, const ProceduralBlockSymbol& block) {
                const auto* body = &block.getBody();
                const Expression* latch = nullptr;
                if (block.procedureKind == ProceduralBlockKind::AlwaysFF ||
                    block.procedureKind == ProceduralBlockKind::Always) {
                    if (const auto* timed = body->as_if<TimedStatement>())
                        if (const auto* a = soleUnconditionalAssignment(timed->stmt);
                            a && !a->timingControl && !a->isCompound() && a->left().type->getBitWidth() == 1)
                            data.emplace(clockPath(a->left()), &a->right());
                    return;
                }
                if (block.procedureKind == ProceduralBlockKind::AlwaysLatch) {
                    while (const auto* b = body->as_if<BlockStatement>())
                        body = &b->body;
                    const auto* test = body->as_if<ConditionalStatement>();
                    if (!test || test->ifFalse || test->conditions.size() != 1 || test->conditions.front().pattern)
                        return;
                    latch = test->conditions.front().expr;
                    body = &test->ifTrue;
                } else if (block.procedureKind == ProceduralBlockKind::AlwaysComb) {
                    while (const auto* b = body->as_if<BlockStatement>())
                        body = &b->body;
                    if (const auto* test = body->as_if<ConditionalStatement>();
                        test && test->ifFalse && test->conditions.size() == 1 && !test->conditions.front().pattern) {
                        const auto* a = soleUnconditionalAssignment(test->ifTrue);
                        const auto* b = soleUnconditionalAssignment(*test->ifFalse);
                        if (a && b && !a->isCompound() && !b->isCompound() && a->left().type->getBitWidth() == 1 &&
                            clockPath(a->left()) == clockPath(b->left()))
                            add(clockPath(a->left()),
                                {"", &a->right(), nullptr, test->conditions.front().expr, &b->right()});
                        return;
                    }
                } else
                    return;
                if (const auto* a = soleUnconditionalAssignment(*body); a && !a->timingControl && !a->isCompound())
                    write(clockPath(a->left()), a->right(), latch);
            });
        compilation.getRoot().visit(visitor);
        // A constant mode can reach a mux or gate through parent pins.
        // Resolve those only after the complete alias graph is available.
        for (auto& [name, d] : drivers) {
            if (d.select) {
                if (auto sel = level(*d.select)) {
                    if (!*sel)
                        d.value = d.alternate;
                    d.select = d.alternate = nullptr;
                    if (!d.latch) {
                        d.alias = clockPath(*d.value);
                        if (!d.alias.empty())
                            simplified.insert(name);
                    }
                }
            }
            if (d.latch || d.select || !d.value)
                continue;
            const auto* op = d.value->as_if<BinaryExpression>();
            if (!op || (op->op != BinaryOperator::BinaryAnd && op->op != BinaryOperator::BinaryOr))
                continue;
            const bool pass = op->op == BinaryOperator::BinaryAnd;
            if (level(op->left()) == pass)
                d.alias = clockPath(op->right());
            else if (level(op->right()) == pass)
                d.alias = clockPath(op->left());
            if (!d.alias.empty())
                simplified.insert(name);
        }
    }

    const Driver* driver(const std::string& name) const {
        const auto it = drivers.find(name);
        return it == drivers.end() ? nullptr : &it->second;
    }

    std::string resolve(std::string name, bool* folded = nullptr) const {
        std::unordered_set<std::string> seen;
        while (const auto* d = driver(name)) {
            if (d->alias.empty())
                break;
            if (!seen.insert(name).second)
                return {};
            if (folded && simplified.contains(name))
                *folded = true;
            name = d->alias;
        }
        return name;
    }

    ClockDomain* domain(const std::string& clock) const {
        auto root = resolve(clock);
        if (auto branch = db.gate_branches.find(root); branch != db.gate_branches.end() && branch->second.gated)
            root = branch->second.origin;
        if (auto* d = db.domainForSignal(root))
            return d;
        for (const auto& d : db.domains)
            if (d->source && d->source->origin_signal == root)
                return d.get();
        return nullptr;
    }

    Path dependencies(const Driver& d) {
        Path result;
        for (auto* e : {d.value, d.alternate, d.select}) {
            if (!e || level(*e))
                continue;
            for (auto& dep : expressionDependencies(*e))
                result.push_back(std::move(dep));
        }
        return result;
    }

    using StageCounts = std::unordered_map<std::string, int>;

    void enable(const std::string& name, ClockDomain* clock, Path& path, int stages, StageCounts& seen) {
        if (name.empty())
            return;
        // A bypass of the final stage can revisit a net at a smaller depth.
        auto [previous, fresh] = seen.emplace(name, stages);
        if (!fresh && previous->second <= stages)
            return;
        previous->second = stages;
        auto f = flops.find(name);
        if (f == flops.end() && name.ends_with("]")) {
            const auto bit = name.rfind('[');
            if (bit != std::string::npos)
                f = flops.find(name.substr(0, bit));
        }
        if (f != flops.end() && clock && f->second->domain && f->second->domain->source == clock->source) {
            const auto* ff = f->second;
            if (syncCells.contains(ff->hier_path))
                return;
            stages += std::max(ff->shift_stages, 1);
            if (stages >= requiredStages)
                return;
            path.push_back(name);
            for (const auto* edge : inputs[ff]) {
                if (!edge->control_only && edge->source)
                    enable(edge->source->hier_path, clock, path, stages, seen);
            }
            path.pop_back();
            return;
        }
        if (const auto* d = driver(name); f == flops.end() && d && !d->latch) {
            path.push_back(name);
            if (!d->alias.empty())
                enable(d->alias, clock, path, stages, seen);
            else if (d->value)
                for (const auto& dep : dependencies(*d))
                    enable(dep, clock, path, stages, seen);
            path.pop_back();
            return;
        }
        auto* source = f == flops.end() ? nullptr : f->second->domain;
        if (source && clock && !db.isAsynchronous(source, clock))
            return;
        if (!emitted.emplace(path.front(), name).second)
            return;
        const bool caution = source && clock;
        CrossingReport r;
        r.rule = "Clock_enable";
        r.id = caution ? "CAUTION-0" : "INFO-0";
        r.category = caution ? ViolationCategory::Caution : ViolationCategory::Info;
        r.severity = caution ? Severity::Medium : Severity::Info;
        r.source_signal = name;
        r.dest_signal = path.front();
        r.source_domain = source;
        r.dest_domain = clock;
        r.path = {name};
        r.path.insert(r.path.end(), path.rbegin(), path.rend());
        r.relationship = caution ? "asynchronous" : "unknown";
        r.rationale = caution ? "The gate enable reaches the gate from another clock after " + std::to_string(stages) +
                                    " of " + std::to_string(requiredStages) + " required stages."
                              : "Gate enable or input clock domain is unresolved.";
        r.recommendation =
            "Check the enable and test mode constraints. Synchronize asynchronous controls before gating.";
        reports.push_back(std::move(r));
    }

    // Only known two-state levels can disable paths. Unknowns, undriven wires
    // and cycles are not constants. Stop at sequential cells.
    std::optional<bool> level(const Expression& expr, unsigned depth = 0) {
        if (depth > 64 || !expr.type || expr.type->getBitWidth() != 1)
            return {};
        if (auto* value = expr.getConstant(); value && *value && value->isInteger() && !value->hasUnknown())
            return value->isTrue();
        const auto& e = expr.unwrapImplicitConversions();
        if (e.type->getBitWidth() != 1)
            return {};
        if (const auto* op = e.as_if<BinaryExpression>()) {
            const bool isAnd = op->op == BinaryOperator::BinaryAnd || op->op == BinaryOperator::LogicalAnd;
            const bool isOr = op->op == BinaryOperator::BinaryOr || op->op == BinaryOperator::LogicalOr;
            if (!isAnd && !isOr)
                return {};
            const auto a = level(op->left(), depth + 1), b = level(op->right(), depth + 1);
            if (a == isOr || b == isOr)
                return isOr;
            if (a && b)
                return isAnd;
            return {};
        }
        if (const auto* op = e.as_if<UnaryExpression>();
            op && (op->op == UnaryOperator::BitwiseNot || op->op == UnaryOperator::LogicalNot)) {
            if (auto bit = level(op->operand(), depth + 1))
                return !*bit;
            return {};
        }
        if (const auto* mux = e.as_if<ConditionalExpression>(); mux && mux->conditions.size() == 1) {
            if (auto sel = level(*mux->conditions.front().expr, depth + 1))
                return level(*sel ? mux->left() : mux->right(), depth + 1);
            return {};
        }
        if (const auto name = clockPath(e); !name.empty()) {
            const auto* d = driver(name);
            if (!d || d->latch || !d->value)
                return {};
            auto [result, fresh] = levels.try_emplace(name);
            if (!fresh)
                return result->second;
            std::optional<bool> bit;
            if (!d->select)
                bit = level(*d->value, depth + 1);
            else if (auto sel = level(*d->select, depth + 1))
                bit = level(*(*sel ? d->value : d->alternate), depth + 1);
            levels[name] = bit;
            return bit;
        }
        if (!expressionDependencies(e).empty())
            return {};
        EvalContext context(root);
        if (const auto v = e.eval(context); v && v.isInteger() && !v.hasUnknown())
            return v.isTrue();
        return {};
    }

    void info(const FFNode& f, const std::string& rule, const std::string& source, std::string reason,
              bool caution = false) {
        CrossingReport r;
        r.id = caution ? "CAUTION-0" : "INFO-0";
        r.category = caution ? ViolationCategory::Caution : ViolationCategory::Info;
        r.severity = caution ? Severity::Medium : Severity::Info;
        r.rule = rule;
        r.source_signal = source;
        r.dest_signal = f.hier_path;
        r.dest_domain = f.domain;
        r.relationship = "not_applicable";
        r.rationale = std::move(reason);
        r.recommendation = caution ? "Check clock connectivity and mode constraints."
                                   : "Review the inferred clock topology and constraints.";
        reports.push_back(std::move(r));
    }

    struct Evidence {
        bool safe = false;
        std::string reason;
        Path path;
        std::string pair;
    };

    std::unordered_map<std::string, Evidence> clocks;
    std::map<std::string, std::set<std::string>> groups;

    // Walk each branch separately. A shared leaf is evidence of reconvergence
    // only if it can reach this operator along more than one branch.
    void leaves(const std::string& node, std::set<std::string>& found, std::unordered_set<std::string>& seen) {
        const auto name = resolve(node);
        if (name.empty() || !seen.insert(name).second)
            return;
        const auto* d = driver(name);
        if (!d || d->latch || !d->value) {
            found.insert(name);
            return;
        }
        for (const auto& dep : dependencies(*d))
            leaves(dep, found, seen);
    }

    Evidence upstream(const std::string& clk) {
        trace(clk);
        auto ev = clocks.at(clk);
        if (ev.reason.empty())
            ev.safe = true;
        else
            ev.reason = "Before the clock gate at " + clk + ": " + ev.reason;
        return ev;
    }

    Evidence inspect(const std::string& name) {
        Evidence ret;
        const auto* d = driver(name);
        if (!d || !d->value)
            return ret;
        const auto& value = *d->value;
        if (d->latch) {
            ret.reason = "A latch directly drives the clock pin.";
            ret.path = {name};
            return ret;
        }
        const auto* op = d->select ? nullptr : value.as_if<BinaryExpression>();
        const bool isAnd = op && op->op == BinaryOperator::BinaryAnd;
        const bool isOr = op && op->op == BinaryOperator::BinaryOr;
        if (isAnd || isOr) {
            auto gate = [&](const Expression& clock, const Expression& held) {
                const auto clk = resolve(clockPath(clock)), net = resolve(clockPath(held));
                if (clk.empty() || net.empty())
                    return false;
                const auto* latch = driver(net);
                if (latch && latch->latch) {
                    const bool low = resolve(oneBitInversionSource(*latch->latch)) == clk;
                    const bool high = resolve(clockPath(*latch->latch)) == clk;
                    if (isAnd ? low : high) {
                        StageCounts seen;
                        Path path{name, net};
                        for (const auto& dep : dependencies(*latch))
                            enable(dep, domain(clk), path, 0, seen);
                        ret = upstream(clk);
                    } else {
                        ret.reason = "Gate enable latch is transparent " +
                                     std::string(low    ? "low"
                                                 : high ? "high"
                                                        : "under an unrelated condition") +
                                     "; the gate needs the " + (isAnd ? "low" : "high") + " phase.";
                        ret.path = {clk, net};
                    }
                    return true;
                }
                const auto ff = flops.find(net);
                if (ff != flops.end() && ff->second->domain && resolve(ff->second->clock_path) == clk) {
                    if (ff->second->domain->edge == (isAnd ? Edge::Negedge : Edge::Posedge) && !ff->second->reset) {
                        StageCounts seen;
                        Path path{name};
                        enable(net, ff->second->domain, path, 0, seen);
                        ret = upstream(clk);
                    } else {
                        ret.reason = "Gate enable FF may change during the active clock phase.";
                        ret.path = {clk, net};
                    }
                    return true;
                }
                return false;
            };
            if (gate(op->left(), op->right()) || gate(op->right(), op->left()))
                return ret;
            ret.reason = "Clock gate has an unlatched input.";
        } else if (d->select) {
            const auto& sel = *d->select;
            ret.reason = "Dynamic clock mux.";
            auto a = resolve(clockPath(*d->value)), b = resolve(clockPath(*d->alternate));
            if (!a.empty() && !b.empty()) {
                if (a > b)
                    std::swap(a, b);
                ret.pair = a + " " + b;
                groups[ret.pair].insert(name);
            }
            if (!domain(a) || !domain(b))
                ret.reason += " A mux input has no resolved clock.";
            for (const auto& control : expressionDependencies(sel)) {
                ret.reason += " Select " + control + ".";
                auto f = flops.find(resolve(control));
                if (f != flops.end() && resolve(f->second->clock_path) == name)
                    ret.reason += " Selector feedback from the mux output clock.";
            }
        } else if (op) {
            ret.reason = (op->op == BinaryOperator::BinaryXor || op->op == BinaryOperator::BinaryXnor)
                             ? "XOR/XNOR on the clock path."
                             : "Combinational clock driver.";
        } else
            return ret;
        std::set<std::string> roots;
        bool joined = false;
        for (const auto& branch : dependencies(*d)) {
            std::set<std::string> found;
            std::unordered_set<std::string> seen;
            leaves(branch, found, seen);
            for (const auto& root : found)
                if (!roots.insert(root).second)
                    joined = true;
        }
        if (joined)
            ret.reason += " Multiple paths from the same source reconverge.";
        if (std::count_if(roots.begin(), roots.end(), [&](const auto& s) { return flops.contains(s); }) >= 2)
            ret.reason += " Several FF outputs drive this clock cone.";
        ret.path.assign(roots.begin(), roots.end());
        return ret;
    }

    void trace(const std::string& clock) {
        if (clocks.try_emplace(clock).second)
            clocks.at(clock) = inspect(clock);
    }

    void review(const std::vector<std::unique_ptr<FFNode>>& nodes) {
        // Ac_cdc05 also covers early fan-out from a synchronizer. A folded
        // gate can clear a clock diagnosis without clearing that data path.
        auto clockFinding = [](const CrossingReport& r) {
            return r.rule == "Ac_cdc05" && r.relationship == "not_applicable";
        };
        std::unordered_map<std::string, size_t> existing;
        std::unordered_set<std::string> suppressed;
        for (size_t i = 0; i < reports.size(); i++) {
            if (clockFinding(reports[i]))
                existing.emplace(reports[i].dest_signal, i);
            if (reports[i].sync_type == SyncType::SyncCell)
                syncCells.insert(reports[i].dest_signal);
        }
        std::unordered_map<std::string, int> edges;
        for (const auto& f : nodes) {
            if (!f->domain || f->clock_path.empty())
                continue;
            const auto name = resolve(f->clock_path);
            edges[name] |= f->domain->edge == Edge::Posedge ? 1 : 2;
            trace(name);
        }
        for (const auto& ff : nodes) {
            const auto& f = *ff;
            if (!f.domain || f.clock_path.empty())
                continue;
            bool folded = false;
            const auto name = resolve(f.clock_path, &folded);
            if (name.empty())
                continue;
            const auto* d = driver(name);
            auto prior = existing.find(f.hier_path);
            auto clear = [&] {
                if (prior != existing.end())
                    suppressed.insert(f.hier_path);
            };
            if (const auto it = data.find(f.declared_path.empty() ? f.hier_path : f.declared_path);
                it != data.end() && !f.reset) {
                if (const auto bit = level(*it->second))
                    info(f, "Clock_data_constant", f.clock_path,
                         "The D input is constant " + std::to_string(*bit) + ".");
            }
            if (d && !d->latch && !d->select && d->value) {
                if (auto bit = level(*d->value)) {
                    clear();
                    info(f, "Clock_constant", name, "The clock pin is constant " + std::to_string(*bit) + ".", true);
                    continue;
                }
            }
            if (visited.insert(name).second) {
                if (edges[name] == 3)
                    info(f, "Clock_edges", name, "Both edges of this clock are used.");
                std::unordered_set<ClockSource*> seen;
                int depth = 0;
                for (auto* c = f.domain->source; c && seen.insert(c).second; c = c->master)
                    if (c->divide_by > 1)
                        ++depth;
                if (depth >= 2)
                    info(f, "Clock_divider", name, "Cascaded clock dividers at depth " + std::to_string(depth) + ".");
                if (name.ends_with("]"))
                    info(f, "Clock_driver", name, "A selected bus bit drives the clock pin.");
                else if (!depth && flops.contains(name))
                    info(f, "Clock_driver", name, "An FF output drives the clock pin without a recognized divider.");
            }
            if (!checkClockMux)
                continue;
            const auto& ev = clocks.at(name);
            if (ev.safe || (folded && ev.reason.empty())) {
                clear();
                continue;
            }
            if (ev.reason.empty())
                continue;
            if (prior == existing.end()) {
                if (f.domain->source && (f.domain->source->type == ClockSource::Type::Generated ||
                                         f.domain->source->type == ClockSource::Type::Primary))
                    continue;
                CrossingReport r;
                r.id = "VIOLATION-CLKMUX-0";
                r.rule = "Ac_cdc05";
                r.category = ViolationCategory::Violation;
                r.severity = Severity::High;
                r.relationship = "not_applicable";
                r.source_signal = f.clock_path;
                r.dest_signal = f.hier_path;
                r.dest_domain = f.domain;
                r.recommendation = "Review the clock driver. Use a glitch-free primitive for clock switching.";
                reports.push_back(std::move(r));
            }
            auto& r = prior == existing.end() ? reports.back() : reports[prior->second];
            r.rationale = ev.reason;
            if (!ev.pair.empty() && groups[ev.pair].size() > 1)
                r.rationale += " Multiple muxes use the same inputs.";
            r.path = ev.path;
        }
        std::erase_if(reports, [&](const auto& r) { return clockFinding(r) && suppressed.contains(r.dest_signal); });
    }
};
} // namespace

void appendClockRules(Compilation& compilation, const ClockDatabase& db,
                      const std::vector<std::unique_ptr<FFNode>>& nodes, const std::vector<FFEdge>& edges,
                      int requiredStages, std::vector<CrossingReport>& reports,
                      const std::unordered_set<std::string>& safeMuxCells, bool checkClockMux) {
    ClockRules checks{compilation, db, safeMuxCells, requiredStages, checkClockMux, reports};
    checks.collect(compilation);
    for (const auto& f : nodes) {
        checks.flops[f->hier_path] = f.get();
        if (!f->declared_path.empty())
            checks.flops.emplace(f->declared_path, f.get());
    }
    for (const auto& e : edges)
        checks.inputs[e.dest].push_back(&e);
    checks.review(nodes);
}
} // namespace sv_cdccheck
