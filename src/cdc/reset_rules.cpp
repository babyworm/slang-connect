#include "reset_rules.h"

#include "instance_members.h"
#include "slice_writers.h"
#include "sv-cdccheck/ast_utils.h"
#include "sv-cdccheck/clock_tree.h"

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/LiteralExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"

#include <algorithm>
#include <algorithm>
#include <charconv>
#include <map>
#include <set>
#include <unordered_set>

namespace sv_cdccheck {
namespace {

using namespace slang::ast;
using Paths = std::vector<std::string>;

std::string reference(const Expression& expr) {
    if (expr.kind == ExpressionKind::NamedValue || expr.kind == ExpressionKind::HierarchicalValue) {
        const auto& symbol = expr.as<ValueExpressionBase>().symbol;
        if (symbol.kind != SymbolKind::Parameter && symbol.kind != SymbolKind::EnumValue)
            return symbol.getHierarchicalPath();
    } else if (const auto* field = expr.as_if<MemberAccessExpression>()) {
        auto base = reference(field->value());
        if (!base.empty())
            return base + "." + std::string(field->member.name);
    } else if (const auto* sel = expr.as_if<ElementSelectExpression>()) {
        if (const auto bit = selectedIndices(expr, sel->value())) {
            auto base = reference(sel->value());
            if (!base.empty())
                return base + "[" + std::to_string(bit->left) + "]";
        }
    }
    return {};
}

struct Level {
    std::string path;
    bool high = false;
    bool operator==(const Level&) const = default;
};

std::optional<bool> constantBit(const Expression& expr) {
    if (const auto* value = expr.getConstant(); value && value->isInteger()) {
        const auto bit = value->integer().as<uint64_t>();
        if (bit && *bit <= 1)
            return *bit == 1;
    }
    if (const auto* literal = expr.as_if<IntegerLiteral>()) {
        if (auto bit = literal->getValue().as<uint64_t>(); bit && *bit <= 1)
            return *bit == 1;
    }
    if (const auto* literal = expr.as_if<UnbasedUnsizedIntegerLiteral>()) {
        if (auto bit = literal->getValue().as<uint64_t>(); bit && *bit <= 1)
            return *bit == 1;
    }
    if (const auto* conv = expr.as_if<ConversionExpression>())
        return constantBit(conv->operand());
    return std::nullopt;
}

// Translate a level through only transparent scalar operations. In particular,
// a runtime mux cannot be collapsed to either of the resets feeding it.
Level level(const Expression& expr, bool high) {
    if (const auto* conv = expr.as_if<ConversionExpression>()) {
        if (conv->operand().type->getBitWidth() == 1)
            return level(conv->operand(), high);
    } else if (const auto* cond = expr.as_if<ConditionalExpression>()) {
        if (const auto* known = cond->knownSide())
            return level(*known, high);
    } else if (const auto* op = expr.as_if<UnaryExpression>()) {
        if ((op->op == UnaryOperator::LogicalNot || op->op == UnaryOperator::BitwiseNot) &&
            op->operand().type->getBitWidth() == 1)
            return level(op->operand(), !high);
    } else if (const auto* cmp = expr.as_if<BinaryExpression>()) {
        const bool equal = cmp->op == BinaryOperator::Equality || cmp->op == BinaryOperator::CaseEquality;
        if (equal || cmp->op == BinaryOperator::Inequality || cmp->op == BinaryOperator::CaseInequality) {
            if (auto bit = constantBit(cmp->right()))
                return level(cmp->left(), *bit == (high == equal));
            if (auto bit = constantBit(cmp->left()))
                return level(cmp->right(), *bit == (high == equal));
        }
    } else if (expr.type->getBitWidth() == 1) {
        return {reference(expr), high};
    }
    return {};
}

void reads(const Expression& expr, Paths& paths) {
    auto add = [&](auto& self, const auto& input) {
        auto name = reference(input);
        if (!name.empty())
            paths.push_back(std::move(name));
        else
            self.visitDefault(input);
    };
    auto visitor = makeVisitor([&](auto& self, const NamedValueExpression& e) { add(self, e); },
                               [&](auto& self, const HierarchicalValueExpression& e) { add(self, e); },
                               [&](auto& self, const MemberAccessExpression& e) { add(self, e); },
                               [&](auto& self, const ElementSelectExpression& e) { add(self, e); },
                               [&](auto& self, const ConditionalExpression& e) {
                                   if (const auto* side = e.knownSide())
                                       side->visit(self);
                                   else
                                       self.visitDefault(e);
                               });
    expr.visit(visitor);
}

struct Driver {
    Level alias; // high means the route inverts
    std::optional<bool> constant;
    Paths inputs;
    Paths selects;
};

struct Usage {
    Level test;
    std::optional<bool> asyncHigh;
    Paths data, controls;
    // Empty means that the async branch covers the complete register.
    std::vector<std::pair<int, int>> resetBits;
    struct Branch {
        int writes = 0;
        std::optional<bool> constant;
        Level copy;
        const Expression* rhs = nullptr;
    } sides[2];
};

struct ResetGraph {
    const ClockDatabase& clocks;
    std::unordered_map<const FFNode*, Usage> uses;
    std::map<std::string, const Expression*> candidates;
    std::vector<const ConditionalStatement*> conditionals;
    std::unordered_map<std::string, Driver> drivers;
    std::unordered_map<std::string, const FFNode*> flops;
    std::unordered_map<const FFNode*, Level> pins;

    void driver(const std::string& name, const Expression& value, const std::vector<const Expression*>& guards = {},
                const Type* target = nullptr) {
        if (name.empty())
            return;
        if (value.type->getBitWidth() > 1) {
            const auto& type = target ? *target : *value.type;
            const auto* bundle = type.getCanonicalType().as_if<PackedStructType>();
            const auto& rhs = value.unwrapImplicitConversions();
            const auto parts = positionalOperands(rhs);
            if (!bundle) {
                // Preserve declared indices even for ascending packed ranges.
                // Only scalar operands can independently drive reset pins here.
                if (parts.empty() || !type.isIntegral() || !type.hasFixedRange() ||
                    type.getBitWidth() != rhs.type->getBitWidth())
                    return;
                const auto range = type.getFixedRange();
                if (range.fullWidth() != type.getBitWidth())
                    return;
                int64_t index = range.left;
                for (const auto* part : parts) {
                    if (!part)
                        break;
                    const auto width = part->type->getBitWidth();
                    if (width == 1)
                        driver(name + "[" + std::to_string(index) + "]", *part, guards);
                    index += (range.left > range.right ? -1LL : 1LL) * width;
                }
                return;
            }
            const auto source = reference(value.unwrapImplicitConversions());
            size_t index = 0;
            for (const auto& field : bundle->membersOfType<FieldSymbol>()) {
                const auto suffix = "." + std::string(field.name);
                if (index < parts.size() && parts[index] &&
                    field.getType().getBitWidth() == parts[index]->type->getBitWidth())
                    driver(name + suffix, *parts[index], guards);
                else if (!source.empty() && guards.empty())
                    drivers[name + suffix].alias = {source + suffix, false};
                ++index;
            }
            return;
        }
        candidates.erase(name);
        auto& entry = drivers[name];
        if (guards.empty()) {
            entry = {};
            entry.alias = level(value, false);
            if (!entry.alias.path.empty())
                return;
            entry.constant = constantBit(value);
            if (entry.constant)
                return;
        } else {
            entry.alias = {};
            entry.constant.reset();
        }
        for (const auto* guard : guards)
            if (guard)
                reads(*guard, entry.selects);
        const auto& rhs = value.unwrapImplicitConversions();
        if (const auto* cond = rhs.as_if<ConditionalExpression>(); cond && !cond->knownSide()) {
            if (guards.empty() && cond->conditions.size() == 1 && !cond->conditions.front().pattern)
                candidates[name] = cond;
            for (const auto& c : cond->conditions)
                reads(*c.expr, entry.selects);
            reads(cond->left(), entry.inputs);
            reads(cond->right(), entry.inputs);
        } else {
            if (guards.empty() && rhs.kind == ExpressionKind::BinaryOp)
                candidates[name] = &rhs;
            reads(rhs, entry.inputs);
        }
    }

    // Resolve the value at the expression, including any inversion on the
    // path to a tie-off. A selector with an unknown level stays dynamic.
    std::optional<bool> fixed(const Expression& expr) const {
        if (auto bit = constantBit(expr))
            return bit;
        auto pin = root(level(expr, true));
        if (auto bit = constant(pin))
            return *bit == pin.high;
        return std::nullopt;
    }

    bool simplify(const std::string& name, const Expression& expr) {
        if (const auto* mux = expr.as_if<ConditionalExpression>()) {
            const auto bit = fixed(*mux->conditions.front().expr);
            if (!bit)
                return false;
            driver(name, *bit ? mux->left() : mux->right());
            return true;
        }
        const auto& op = expr.as<BinaryExpression>();
        const bool isAnd = op.op == BinaryOperator::BinaryAnd || op.op == BinaryOperator::LogicalAnd;
        const bool isOr = op.op == BinaryOperator::BinaryOr || op.op == BinaryOperator::LogicalOr;
        if ((!isAnd && !isOr && op.op != BinaryOperator::BinaryXor) || op.left().type->getBitWidth() != 1 ||
            op.right().type->getBitWidth() != 1)
            return false;
        for (const auto* arg : {&op.left(), &op.right()}) {
            const auto bit = fixed(*arg);
            if (!bit)
                continue;
            const auto& other = arg == &op.left() ? op.right() : op.left();
            if ((isAnd && !*bit) || (isOr && *bit))
                drivers[name] = Driver{{}, *bit, {}, {}};
            else if (op.op == BinaryOperator::BinaryXor && *bit) {
                auto inverted = level(other, true);
                if (inverted.path.empty())
                    return false;
                drivers[name] = Driver{inverted, {}, {}, {}};
            } else
                driver(name, other);
            return true;
        }
        return false;
    }

    // Split the outer guard only. A second use of the same signal inside
    // the functional branch is a genuine enable or data dependency.
    void sequential(const TimedStatement& timed, const Scope& scope) {
        const auto* body = &timed.stmt;
        while (const auto* block = body->as_if<BlockStatement>())
            body = &block->body;
        const auto* branch = body->as_if<ConditionalStatement>();
        Level test;
        if (branch && branch->conditions.size() == 1 && !branch->conditions.front().pattern)
            test = level(*branch->conditions.front().expr, true);

        std::optional<bool> asyncHigh;
        const auto* events = timed.timing.as_if<EventListControl>();
        if (!test.path.empty() && events && events->events.size() == 2) {
            for (const auto* event : events->events) {
                const auto* signal = event->as_if<SignalEventControl>();
                if (signal && signal->edge != EdgeKind::None && reference(signal->expr) == test.path)
                    asyncHigh = signal->edge == EdgeKind::PosEdge;
            }
        }

        std::vector<AssignInfo> writes;
        if (!test.path.empty())
            collectAssignments(branch->ifTrue, writes);
        const auto split = writes.size();
        if (test.path.empty())
            collectAssignments(*body, writes);
        else if (branch->ifFalse)
            collectAssignments(*branch->ifFalse, writes);

        const SliceWriters writers(scope, writes);
        const auto prefix = scope.asSymbol().getHierarchicalPath() + ".";
        for (size_t i = 0; i < writes.size(); ++i) {
            const auto& write = writes[i];
            if (!write.target || !write.assignment)
                continue;
            const auto it = flops.find(prefix + write.lhs_name + writers.fixedSuffix(write.lhs_name, *write.target));
            if (it == flops.end())
                continue;
            const auto* ff = it->second;
            auto& use = uses[ff];
            use.test = test;
            if (ff->clock_path != test.path)
                use.asyncHigh = asyncHigh;
            const auto& value = write.value ? *write.value : write.assignment->right();
            reads(value, use.data);
            for (auto* guard : write.guards)
                if (guard)
                    reads(*guard, use.controls);
            if (test.path.empty())
                continue;
            auto& side = use.sides[i < split ? 1 : 0];
            if (ff->width > 1 && use.asyncHigh && (i < split) == (*use.asyncHigh == test.high) &&
                (!side.writes || !use.resetBits.empty())) {
                const auto span = constantBitSpan(*write.target);
                if (span && span->total == ff->width && span->width < ff->width)
                    use.resetBits.emplace_back(int(span->lsb), int(span->lsb + span->width));
                else
                    use.resetBits.clear();
            }
            ++side.writes;
            if (write.guards.empty() && write.value && !write.assignment->isCompound()) {
                side.rhs = &value;
                if (ff->width == 1) {
                    side.constant = constantBit(value);
                    side.copy = level(value, false);
                } else if (constantBit(value) == false) {
                    side.constant = false;
                } else if (const auto* bits = value.getConstant(); bits && bits->isInteger() && !bits->hasUnknown()) {
                    if (bits->isFalse())
                        side.constant = false;
                    else if (bits->integer().countOnes() == static_cast<unsigned>(ff->width))
                        side.constant = true;
                }
            }
        }
    }

    void combinational(const Statement& body) {
        std::vector<AssignInfo> writes;
        collectAssignments(body, writes);
        for (const auto& write : writes)
            if (write.target && write.value)
                driver(reference(*write.target), *write.value, write.guards, write.target->type);
    }

    void scope(const Scope& scope) {
        for (const auto& member : instanceMembers(scope)) {
            if (const auto* child = member.as_if<InstanceSymbol>()) {
                for (const auto* connection : child->getPortConnections()) {
                    if (!connection || connection->port.kind != SymbolKind::Port)
                        continue;
                    const auto& port = connection->port.as<PortSymbol>();
                    if (port.direction == ArgumentDirection::In && port.internalSymbol)
                        if (auto* value = connection->getExpression())
                            driver(port.internalSymbol->getHierarchicalPath(), *value, {}, &port.getType());
                }
                this->scope(child->body);
            } else if (const auto* gen = member.as_if<GenerateBlockSymbol>()) {
                if (!gen->isUninstantiated)
                    this->scope(*gen);
            } else if (const auto* array = member.as_if<GenerateBlockArraySymbol>()) {
                for (const auto* block : array->entries)
                    if (block && !block->isUninstantiated)
                        this->scope(*block);
            } else if (const auto* net = member.as_if<NetSymbol>()) {
                if (const auto* value = net->getInitializer())
                    driver(net->getHierarchicalPath(), *value, {}, &net->getType());
            } else if (const auto* stmt = member.as_if<ContinuousAssignSymbol>()) {
                const auto* assign = stmt->getAssignment().as_if<AssignmentExpression>();
                if (assign)
                    driver(reference(assign->left()), assign->right(), {}, assign->left().type);
            } else if (const auto* block = member.as_if<ProceduralBlockSymbol>()) {
                const auto* body = &block->getBody();
                if (const auto* timed = body->as_if<TimedStatement>()) {
                    if (!levelSensitive(timed->timing)) {
                        if (block->procedureKind == ProceduralBlockKind::AlwaysFF ||
                            block->procedureKind == ProceduralBlockKind::Always)
                            sequential(*timed, scope);
                        continue;
                    }
                    body = &timed->stmt;
                } else if (block->procedureKind != ProceduralBlockKind::AlwaysComb)
                    continue;
                while (const auto* wrapper = body->as_if<BlockStatement>())
                    body = &wrapper->body;
                const auto* cond = body->as_if<ConditionalStatement>();
                if (cond && cond->ifFalse && cond->conditions.size() == 1 && !cond->conditions.front().pattern)
                    conditionals.push_back(cond);
                combinational(*body);
            }
        }
    }

    Level root(Level pin) const {
        std::unordered_set<std::string> seen;
        while (seen.insert(pin.path).second) {
            const auto it = drivers.find(pin.path);
            if (it == drivers.end() || it->second.alias.path.empty())
                break;
            pin = {it->second.alias.path, it->second.alias.high != pin.high};
        }
        return pin;
    }

    ResetGraph(Compilation& compilation, const ClockDatabase& clocks, const std::vector<std::unique_ptr<FFNode>>& nodes)
        : clocks(clocks) {
        for (const auto& [source, dests] : clocks.directed_aliases)
            for (const auto& dest : dests)
                drivers[dest].alias = {source, false};
        for (const auto& node : nodes) {
            flops[node->hier_path] = node.get();
            if (!node->declared_path.empty())
                flops[node->declared_path] = node.get();
        }
        for (auto* top : compilation.getRoot().topInstances)
            if (top)
                scope(top->body);
        // A selector may be tied off in the parent module. Follow only the
        // selected branch, after all directed port links have been indexed.
        for (const auto& [name, mux] : clocks.reset_mux_inputs) {
            if (mux.selected_input)
                drivers[name] = Driver{{*mux.selected_input ? mux.input1 : mux.input0, false}, {}, {}, {}};
            else if (!drivers.contains(name)) {
                drivers[name].inputs = {mux.input0, mux.input1};
                drivers[name].selects = {mux.select};
            }
        }
        for (const auto* cond : conditionals) {
            const auto select = root(level(*cond->conditions.front().expr, true));
            if (auto value = constant(select))
                combinational(*value == select.high ? cond->ifTrue : *cond->ifFalse);
        }
        // A reduced mux can expose a tied gate, or vice versa. Revisit
        // unresolved scalar expressions only while the graph changes.
        while (!candidates.empty()) {
            auto pending = std::move(candidates);
            candidates.clear();
            bool changed = false;
            for (const auto& [name, expr] : pending) {
                if (simplify(name, *expr))
                    changed = true;
                else
                    candidates.emplace(name, expr);
            }
            if (!changed)
                break;
        }
        for (const auto& node : nodes) {
            auto use = uses.find(node.get());
            if (use != uses.end() && use->second.asyncHigh) {
                auto& guard = use->second;
                std::sort(guard.resetBits.begin(), guard.resetBits.end());
                const bool asserted = *guard.asyncHigh;
                // A flop omitted from its block's reset branch only holds.
                if (guard.sides[asserted == guard.test.high].writes)
                    pins[node.get()] = root({guard.test.path, asserted});
            } else if (node->reset && node->reset->is_async) {
                const auto& pin = *node->reset;
                pins[node.get()] = root({pin.declared_path.empty() ? pin.hier_path : pin.declared_path,
                                         pin.polarity == ResetSignal::Polarity::ActiveHigh});
            }
        }
    }

    const FFNode* flop(const std::string& path) const {
        auto it = flops.find(path);
        if (it == flops.end() && path.ends_with(']'))
            it = flops.find(path.substr(0, path.rfind('[')));
        return it == flops.end() ? nullptr : it->second;
    }

    // A nonstandard event name can also be an outer asynchronous
    // guard. Keep any independent use through combinational logic.
    bool guardOnly(const FFNode* src, const FFNode* dst) const {
        const auto it = uses.find(dst);
        if (it == uses.end() || !it->second.asyncHigh || flop(root(it->second.test).path) != src)
            return false;
        Paths pending = it->second.controls;
        pending.insert(pending.end(), it->second.data.begin(), it->second.data.end());
        std::unordered_set<std::string> seen;
        while (!pending.empty()) {
            auto path = root({pending.back()}).path;
            pending.pop_back();
            if (!seen.insert(path).second)
                continue;
            if (const auto* ff = flop(path)) {
                if (ff == src)
                    return false;
                continue;
            }
            if (const auto d = drivers.find(path); d != drivers.end()) {
                pending.insert(pending.end(), d->second.inputs.begin(), d->second.inputs.end());
                pending.insert(pending.end(), d->second.selects.begin(), d->second.selects.end());
            }
        }
        return true;
    }

    std::optional<bool> constant(const Level& pin) const {
        if (auto it = drivers.find(pin.path); it != drivers.end())
            return it->second.constant;
        return std::nullopt;
    }
};

CrossingReport& report(std::vector<CrossingReport>& reports, std::string rule, const std::string& source,
                       const FFNode& dest, ClockDomain* from, std::string rationale, std::string action,
                       bool caution = true) {
    auto& hit = reports.emplace_back();
    hit.rule = std::move(rule);
    hit.id = caution ? "CAUTION-" : "INFO-";
    hit.category = caution ? ViolationCategory::Caution : ViolationCategory::Info;
    hit.severity = caution ? Severity::Medium : Severity::Info;
    hit.source_signal = source;
    hit.dest_signal = dest.hier_path;
    hit.source_domain = from;
    hit.dest_domain = dest.domain;
    hit.rationale = std::move(rationale);
    hit.recommendation = "[" + hit.rule + "] " + action;
    hit.relationship = "reset";
    return hit;
}

std::string label(const Level& pin) {
    return pin.path + (pin.high ? " (active high)" : " (active low)");
}

std::string bits(int lo, int hi) {
    return "[" + (hi - lo > 1 ? std::to_string(hi - 1) + ":" : "") + std::to_string(lo) + "]";
}

int shiftedStages(const FFNode& stage, const std::string& path, const Usage::Branch& capture, bool asserted) {
    if (!capture.rhs || !path.ends_with(']'))
        return 0;
    const auto* concat = capture.rhs->unwrapImplicitConversions().as_if<ConcatenationExpression>();
    if (!concat || concat->operands().size() != 2)
        return 0;
    const auto parts = concat->operands();
    const bool towardMsb = constantBit(*parts.back()) == !asserted;
    if (!towardMsb && constantBit(*parts.front()) != !asserted)
        return 0;
    const auto& moving = *(towardMsb ? parts.front() : parts.back());
    if (moving.kind != ExpressionKind::ElementSelect && moving.kind != ExpressionKind::RangeSelect)
        return 0;
    const auto span = constantBitSpan(moving);
    if (!span || span->total != stage.width || span->width != stage.width - 1 || span->lsb != !towardMsb)
        return 0;
    const auto& value = moving.kind == ExpressionKind::ElementSelect ? moving.as<ElementSelectExpression>().value()
                                                                     : moving.as<RangeSelectExpression>().value();
    const auto index = path.rfind('[');
    if (index == std::string::npos || reference(value) != path.substr(0, index))
        return 0;
    const auto range = value.type->getFixedRange();
    int32_t bit = 0;
    const auto* end = path.data() + path.size() - 1;
    if (std::from_chars(path.data() + index + 1, end, bit).ptr != end || !range.containsPoint(bit))
        return 0;
    const int offset = range.translateIndex(bit);
    return towardMsb ? offset + 1 : stage.width - offset;
}

struct Chain {
    std::vector<const FFNode*> stages;
    int depth = 0;

    bool matches(const ClockDatabase& clocks, const ClockDomain& domain) const {
        // An explicit asynchronous pair overrides a shared SGDC domain.
        // A matching intermediate clock cannot bridge that pair.
        return std::ranges::all_of(stages,
                                   [&](const auto* stage) { return clocks.sameCaptureDomain(*stage->domain, domain); });
    }
};

// A release chain is a set of unconditional copies with a common async
// assertion and a constant of the opposite value at the head.
Chain releaseChain(const ResetGraph& graph, const Level& pin, const FFNode* stage) {
    if (!stage || !graph.pins.contains(stage))
        return {};
    const auto& reset = graph.pins.at(stage);
    Chain chain;
    auto path = pin.path;
    std::unordered_set<const FFNode*> seen;
    while (stage && seen.insert(stage).second && stage->domain && graph.pins.contains(stage) &&
           graph.pins.at(stage) == reset) {
        if (!chain.stages.empty() && chain.stages.back()->domain != stage->domain &&
            !chain.matches(graph.clocks, *stage->domain))
            break;
        const auto it = graph.uses.find(stage);
        if (it == graph.uses.end())
            break;
        const auto& use = it->second;
        const auto test = graph.root(use.test);
        if (test.path != reset.path)
            break;
        const auto& assertion = use.sides[test.high == reset.high];
        const auto& capture = use.sides[test.high != reset.high];
        if (!use.resetBits.empty() || assertion.writes != 1 || assertion.constant != pin.high || capture.writes != 1)
            break;
        chain.stages.push_back(stage);
        if (stage->width > 1) {
            if (const auto depth = shiftedStages(*stage, path, capture, pin.high)) {
                chain.depth += depth;
                return chain;
            }
            break;
        }
        ++chain.depth;
        if (capture.constant == !pin.high)
            return chain;
        const auto copy = graph.root(capture.copy);
        if (copy.high || copy.path.empty())
            break;
        path = copy.path;
        stage = graph.flop(path);
    }
    return {};
}

struct Fanout {
    Level pin;
    const FFNode* dest = nullptr;
    int count = 0;
};

bool logic(const ResetGraph& graph, const Fanout& group, std::vector<CrossingReport>& reports) {
    const auto& pin = group.pin;
    const auto& dst = *group.dest;
    std::unordered_set<std::string> expanded;
    std::set<std::string> leaves, joins, selects;
    Paths pending{pin.path};
    while (!pending.empty()) {
        auto path = graph.root({pending.back()}).path;
        pending.pop_back();
        if (!expanded.insert(path).second) {
            joins.insert(path);
            continue;
        }
        const auto it = graph.drivers.find(path);
        if (it == graph.drivers.end() || (it->second.inputs.empty() && it->second.selects.empty())) {
            if (!graph.constant({path}))
                leaves.insert(path);
            continue;
        }
        for (const auto& name : it->second.selects) {
            auto select = graph.root({name});
            if (!graph.constant(select))
                selects.insert(select.path);
        }
        for (const auto& name : it->second.inputs)
            pending.push_back(name);
    }
    if (leaves.contains(pin.path) || (leaves.empty() && selects.empty() && joins.empty()))
        return false;
    Paths path;
    std::string rationale = "Combinational reset " + label(pin) + " drives " + std::to_string(group.count) + " pins.";
    auto describe = [&](const std::string& name, const char* role) {
        path.push_back(name);
        rationale += " " + std::string(role) + " " + name;
        if (const auto* ff = graph.flop(name); ff && ff->domain)
            rationale += " (" + ff->domain->canonical_name + ")";
        rationale += ".";
    };
    for (const auto& name : leaves)
        describe(name, "Input");
    for (const auto& select : selects)
        describe(select, "Select");
    for (const auto& join : joins)
        rationale += " " + join + " reconverges.";
    auto& hit = report(reports, "Reset_logic", pin.path, dst, nullptr, std::move(rationale),
                       "Check selection stability, glitch protection and synchronized release for each reset source.");
    path.push_back(pin.path);
    path.push_back(dst.hier_path);
    hit.path = std::move(path);
    return true;
}

void usage(const ResetGraph& graph, const std::vector<std::unique_ptr<FFNode>>& nodes,
           const std::unordered_set<const FFNode*>& stages, std::vector<CrossingReport>& reports) {
    std::unordered_map<std::string, Level> resets;
    std::unordered_set<std::string> mixed, styles;
    for (const auto& ff : nodes) {
        auto it = graph.pins.find(ff.get());
        if (it == graph.pins.end() || graph.constant(it->second))
            continue;
        const auto& pin = it->second;
        const auto [first, inserted] = resets.emplace(pin.path, pin);
        if (!inserted && first->second.high != pin.high && mixed.insert(pin.path).second)
            report(reports, "Reset_polarity", pin.path, *ff, nullptr,
                   "The same reset has both active levels after accounting for route inversions.",
                   "Check pin polarity against the reset source.");
    }

    // Also look for a branch of the reset cone reaching data on the very
    // same endpoint. A mode input alone is not a reset.
    std::unordered_set<std::string> tracked;
    Paths pending;
    for (const auto& [path, pin] : resets)
        pending.push_back(path);
    std::unordered_set<std::string> traced;
    while (!pending.empty()) {
        auto path = graph.root({pending.back()}).path;
        pending.pop_back();
        if (!traced.insert(path).second)
            continue;
        if (resets.contains(path) || ClockTreeAnalyzer::isResetName(path.substr(path.rfind('.') + 1)))
            tracked.insert(path);
        if (const auto it = graph.drivers.find(path); it != graph.drivers.end())
            pending.insert(pending.end(), it->second.inputs.begin(), it->second.inputs.end());
    }

    // Propagate reset influence through combinational logic once. Stop at
    // sequential storage. Reset-release stages use their own output as a
    // distinct origin, not the asynchronous input they synchronize.
    std::unordered_map<std::string, Paths> successors;
    for (const auto& [name, driver] : graph.drivers) {
        if (!driver.alias.path.empty())
            successors[driver.alias.path].push_back(name);
        for (const auto& input : driver.inputs)
            successors[input].push_back(name);
        for (const auto& select : driver.selects)
            successors[select].push_back(name);
    }
    std::unordered_map<std::string, Paths> origins;
    for (const auto& origin : tracked) {
        std::unordered_set<std::string> seen;
        Paths queue{origin};
        while (!queue.empty()) {
            auto path = std::move(queue.back());
            queue.pop_back();
            if (!seen.insert(path).second)
                continue;
            if (path != origin && resets.contains(path))
                continue;
            origins[path].push_back(origin);
            if (auto it = successors.find(path); it != successors.end())
                queue.insert(queue.end(), it->second.begin(), it->second.end());
        }
    }
    for (const auto& ff : nodes) {
        const auto it = graph.uses.find(ff.get());
        if (it == graph.uses.end() || stages.contains(ff.get()))
            continue;
        const auto& use = it->second;
        const auto pin = graph.pins.find(ff.get());
        std::map<std::string, std::string> uses;
        auto observe = [&](const std::string& path, const char* role) {
            if (auto found = origins.find(path); found != origins.end())
                for (const auto& root : found->second)
                    uses.try_emplace(root, role);
        };
        for (const auto& value : use.data)
            observe(value, "data");
        for (const auto& guard : use.controls)
            observe(guard, "control");
        if (!use.test.path.empty()) {
            const auto guard = graph.root(use.test);
            if (pin == graph.pins.end() && resets.contains(guard.path) &&
                use.sides[guard.high == resets.at(guard.path).high].constant) {
                if (styles.insert(guard.path).second)
                    report(reports, "Reset_style", guard.path, *ff, nullptr,
                           "The asynchronous reset also controls a clocked constant load.",
                           "Verify that mixed synchronous and asynchronous reset use is intentional.");
            } else if (pin == graph.pins.end() || pin->second.path != guard.path)
                observe(use.test.path, "control");
        }
        for (const auto& [source, role] : uses) {
            const auto* driver = graph.flop(source);
            std::string rationale = "Reset also reaches the " + role + " input.";
            if (pin != graph.pins.end() && pin->second.path == source)
                rationale += " It drives the asynchronous pin of this same flop.";
            report(reports, "Reset_data", source, *ff, driver ? driver->domain : nullptr, std::move(rationale),
                   "Check reset reconvergence and how release is sampled.");
        }
    }
}

void releases(const ResetGraph& graph, const std::vector<std::unique_ptr<FFNode>>& nodes, int requiredStages,
              std::vector<CrossingReport>& reports) {
    std::map<std::tuple<std::string, bool, std::string, Edge>, Fanout> pins;
    std::unordered_map<std::string, Chain> chains;
    std::unordered_set<const FFNode*> stages;
    for (const auto& node : nodes) {
        if (!graph.pins.contains(node.get()) || !node->domain)
            continue;
        const auto& pin = graph.pins.at(node.get());
        const auto* driver = graph.flop(pin.path);
        if (!driver)
            continue;
        auto [it, inserted] = chains.try_emplace(label(pin));
        if (inserted) {
            it->second = releaseChain(graph, pin, driver);
            stages.insert(it->second.stages.begin(), it->second.stages.end());
        }
    }

    for (const auto& node : nodes) {
        if (!graph.pins.contains(node.get()) || !node->domain)
            continue;
        const auto& pin = graph.pins.at(node.get());
        auto& group = pins[{pin.path, pin.high, node->domain->canonical_name, node->domain->edge}];
        if (!group.dest || (stages.contains(group.dest) && !stages.contains(node.get()))) {
            group.pin = pin;
            group.dest = node.get();
        }
        ++group.count;
    }

    std::unordered_set<std::string> foreign;
    for (const auto& crossing : reports)
        if (crossing.rule == "Ac_cdc06")
            foreign.insert(crossing.dest_signal);

    std::map<std::pair<std::string, bool>, std::vector<const Chain*>> independent;
    std::unordered_set<const Chain*> checked;
    for (const auto& [key, group] : pins) {
        const auto& pin = group.pin;
        const auto& dest = *group.dest;
        const auto prefix = label(pin) + " drives " + std::to_string(group.count) + " pins. ";
        if (auto constant = graph.constant(pin)) {
            report(reports, "Reset_constant", pin.path, dest, nullptr,
                   prefix + "Constant " + std::to_string(*constant) +
                       (*constant == pin.high ? " keeps reset asserted." : " keeps reset inactive."),
                   "Verify the reset tie-off in this elaborated mode.");
            continue;
        }
        const auto* driver = graph.flop(pin.path);
        if (!driver) {
            if (logic(graph, group, reports) || stages.contains(&dest))
                continue;
            report(reports, "Reset_release", pin.path, dest, nullptr, prefix + "Release synchronization is unknown.",
                   "Check the incoming reset contract and recovery/removal timing.", false);
            continue;
        }
        if (stages.contains(&dest))
            continue;
        const auto& release = chains.at(label(pin));
        if (!driver->domain || !graph.clocks.sameCaptureDomain(*driver->domain, *dest.domain) ||
            !release.matches(graph.clocks, *dest.domain)) {
            // Existing Ac_cdc06 covers direct pins. Keep only new routes.
            if (!foreign.contains(dest.hier_path))
                report(reports, "Reset_release", pin.path, dest, driver->domain,
                       prefix + "A reset stage is outside the destination clock domain.",
                       "Check release synchronization at the receiving clock.");
            continue;
        }
        const auto& [chain, count] = release;
        const auto review = count < requiredStages;
        auto& hit = report(reports, "Reset_release", pin.path, dest, driver->domain,
                           prefix + (chain.empty() ? "No unconditional constant-release chain found."
                                                   : std::to_string(count) + " release stages, required " +
                                                         std::to_string(requiredStages) + "."),
                           review ? "Check for a bypass or missing destination reset stages."
                                  : "Check recovery/removal timing on the synchronized release.",
                           review);
        if (chain.empty())
            continue;
        hit.sync_stages = count;
        const auto& source = graph.pins.at(driver);
        hit.path.push_back(source.path);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            hit.path.push_back((*it)->hier_path);
        hit.path.push_back(dest.hier_path);
        if (review || !checked.insert(&release).second)
            continue;
        auto& previous = independent[{source.path, source.high}];
        auto it = std::ranges::find_if(previous, [&](const Chain* other) {
            return other->stages.back() != chain.back() &&
                   graph.clocks.sameCaptureDomain(*other->stages.front()->domain, *driver->domain);
        });
        if (it != previous.end()) {
            const auto* other = (*it)->stages.front();
            report(reports, "Reset_duplicate", other->hier_path, *driver, other->domain,
                   "Independent release outputs for " + label(source) + " can deassert on different cycles.",
                   "Share the final reset stage or check that independently released regions are isolated.");
        }
        previous.push_back(&release);
    }
    usage(graph, nodes, stages, reports);
}

// Split only at reset coverage boundaries. FFs without a partial write
// take a single interval, regardless of register width.
void resetSlices(const ResetGraph& graph, const FFNode* ff, int lo, int hi, auto&& visit) {
    const auto use = graph.uses.find(ff);
    if (use == graph.uses.end() || use->second.resetBits.empty()) {
        visit(lo, hi, graph.pins.contains(ff));
        return;
    }
    for (auto [start, end] : use->second.resetBits) {
        if (start >= hi)
            break;
        if (start > lo)
            visit(lo, start, false);
        lo = std::max(lo, start);
        if (end > lo)
            visit(lo, std::min(end, hi), true);
        lo = std::max(lo, end);
    }
    if (lo < hi)
        visit(lo, hi, false);
}

void crossings(const ResetGraph& graph, const std::vector<FFEdge>& edges, std::vector<CrossingReport>& reports,
               StructuralSummary& summary) {
    for (const auto& edge : edges) {
        const auto* src = edge.source;
        const auto* dst = edge.dest;
        if (!src || !dst || !src->domain || !dst->domain || !graph.clocks.sameCaptureDomain(*src->domain, *dst->domain))
            continue;
        const auto from = graph.pins.find(src);
        const auto to = graph.pins.find(dst);
        if (from == graph.pins.end() || graph.constant(from->second))
            continue;
        if (edge.control_only && graph.guardOnly(src, dst))
            continue;
        const auto fixed = to == graph.pins.end() ? std::optional<bool>{} : graph.constant(to->second);
        const bool protectedPin = to != graph.pins.end() && (to->second == from->second || fixed == to->second.high);
        std::string routes[2];
        for (const auto& route : edge.bit_routes) {
            const auto offset = route.dst_lo - route.src_lo;
            resetSlices(graph, src, route.src_lo, route.src_hi, [&](int lo, int hi, bool active) {
                if (!active)
                    return;
                auto record = [&](int left, int right, bool reset) {
                    if (reset && protectedPin)
                        return;
                    routes[reset && !fixed] +=
                        " " + bits(route.positional ? left - offset : lo, route.positional ? right - offset : hi) +
                        " -> " + bits(left, right) + (route.control ? " control" : " data");
                };
                resetSlices(graph, dst, route.positional ? lo + offset : route.dst_lo,
                            route.positional ? hi + offset : route.dst_hi, record);
            });
        }
        if (edge.bit_routes.empty() && !protectedPin)
            routes[to != graph.pins.end() && !fixed] = edge.control_only ? " control" : " data";
        for (bool reset : {false, true}) {
            if (routes[reset].empty())
                continue;
            const auto dest = reset ? label(to->second) : "none";
            ++summary.rdc_edges[{label(from->second), dest}];
            auto& hit = report(reports, "Rdc_crossing", src->hier_path, *dst, src->domain,
                               "Same-clock" + routes[reset] + " path with asynchronous resets " + label(from->second) +
                                   " -> " + dest + ". Source assertion can change the sampled value.",
                               "Check reset sequencing and isolation while the receiver is active.");
            hit.path = {from->second.path, src->hier_path, dst->hier_path};
            if (reset)
                hit.path.push_back(to->second.path);
        }
    }
}

} // namespace

void appendResetRules(Compilation& compilation, const ClockDatabase& clocks,
                      const std::vector<std::unique_ptr<FFNode>>& nodes, const std::vector<FFEdge>& edges,
                      int requiredStages, std::vector<CrossingReport>& reports, StructuralSummary& summary) {
    const ResetGraph graph(compilation, clocks, nodes);
    crossings(graph, edges, reports, summary);
    releases(graph, nodes, requiredStages, reports);
}

} // namespace sv_cdccheck
