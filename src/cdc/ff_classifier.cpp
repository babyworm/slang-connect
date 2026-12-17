#include "instance_members.h"
#include "slice_writers.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/ast/symbols/AttributeSymbol.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/ASTVisitor.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <set>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace sv_cdccheck {

FFClassifier::FFClassifier(slang::ast::Compilation& compilation,
                           ClockDatabase& clock_db)
    : compilation_(compilation), clock_db_(clock_db) {}

// Information extracted from one SignalEventControl
struct EventInfo {
    std::string signal_name;
    std::string signal_path;
    bool is_posedge = false;
    bool is_negedge = false;
};

static std::string eventSignalPath(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::NamedValue)
        return expr.as<slang::ast::NamedValueExpression>().symbol.getHierarchicalPath();
    if (expr.kind == EK::HierarchicalValue)
        return expr.as<slang::ast::HierarchicalValueExpression>().symbol.getHierarchicalPath();
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        const auto base = eventSignalPath(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == EK::ElementSelect) {
        const auto& value = expr.as<slang::ast::ElementSelectExpression>().value();
        if (auto index = selectedIndices(expr, value)) {
            auto base = eventSignalPath(value);
            if (!base.empty())
                return base + "[" + std::to_string(index->left) + "]";
        }
    }
    if (expr.kind == EK::Conversion)
        return eventSignalPath(expr.as<slang::ast::ConversionExpression>().operand());
    return {};
}

// Report labels such as mem[addr] distinguish write ports, but an SVA
// module must resolve the memory and address in their declaration scopes.
// Keep fields after the row select and ignore per-byte loop indices.
static std::string dynamicWriterPath(const slang::ast::Expression& target) {
    using namespace slang::ast;
    if (const auto* field = target.as_if<MemberAccessExpression>()) {
        const auto base = dynamicWriterPath(field->value());
        return base.empty() ? std::string{} : base + "." + std::string(field->member.name);
    }
    if (const auto* slice = target.as_if<RangeSelectExpression>())
        return dynamicWriterPath(slice->value());
    const auto* select = target.as_if<ElementSelectExpression>();
    if (!select)
        return {};
    const auto base = eventSignalPath(select->value());
    if (base.empty() || select->selector().getConstant())
        return dynamicWriterPath(select->value());

    // A procedural temporary has no usable path in the assertion module.
    bool visible = true;
    select->selector().visit(makeVisitor([&](auto&, const NamedValueExpression& ref) {
        const auto* scope = ref.symbol.getParentScope();
        visible &= scope && (scope->asSymbol().kind == SymbolKind::InstanceBody ||
                             scope->asSymbol().kind == SymbolKind::GenerateBlock);
    }));
    const auto address = eventSignalPath(select->selector());
    return visible && !address.empty() ? base + "[" + address + "]" : std::string{};
}

// Parse a single SignalEventControl into EventInfo
static EventInfo parseSignalEvent(const slang::ast::SignalEventControl& sec) {
    EventInfo info;
    info.signal_name = extractSignalName(sec.expr);
    info.signal_path = eventSignalPath(sec.expr);
    info.is_posedge = (sec.edge == slang::ast::EdgeKind::PosEdge);
    info.is_negedge = (sec.edge == slang::ast::EdgeKind::NegEdge);
    return info;
}

// Extract all signal events from a TimingControl (handles both single event and event list)
static std::vector<EventInfo> extractEvents(const slang::ast::TimingControl& timing) {
    std::vector<EventInfo> events;

    if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
        events.push_back(parseSignalEvent(timing.as<slang::ast::SignalEventControl>()));
    }
    else if (timing.kind == slang::ast::TimingControlKind::EventList) {
        auto& list = timing.as<slang::ast::EventListControl>();
        for (auto* ev : list.events) {
            if (ev && ev->kind == slang::ast::TimingControlKind::SignalEvent) {
                events.push_back(parseSignalEvent(ev->as<slang::ast::SignalEventControl>()));
            }
        }
    }
    return events;
}

// Classify events into clock and reset(s)
struct SensitivityInfo {
    std::string clock_name;
    std::string clock_path;
    Edge clock_edge = Edge::Posedge;
    std::string reset_name;
    std::string reset_path;
    bool reset_is_async = false;
    ResetSignal::Polarity reset_polarity = ResetSignal::Polarity::ActiveLow;
};

static SensitivityInfo classifyEvents(const std::vector<EventInfo>& events,
                                      bool* multi_clock_error = nullptr) {
    SensitivityInfo info;

    // Count clock-like signals in sensitivity list
    int clock_count = 0;
    for (auto& ev : events) {
        if (ClockTreeAnalyzer::isClockName(ev.signal_name) &&
            !ClockTreeAnalyzer::isResetName(ev.signal_name))
            clock_count++;
    }
    if (multi_clock_error)
        *multi_clock_error = (clock_count >= 2);

    // Heuristic: in always_ff @(posedge clk or negedge rst_n),
    // the clock is the posedge signal with a clock-like name,
    // the reset is the other signal.
    for (auto& ev : events) {
        bool looks_like_clock = ClockTreeAnalyzer::isClockName(ev.signal_name);
        bool looks_like_reset = ClockTreeAnalyzer::isResetName(ev.signal_name);

        if (looks_like_clock && !looks_like_reset) {
            if (info.clock_name.empty()) {
                info.clock_name = ev.signal_name;
                info.clock_path = ev.signal_path;
                info.clock_edge = ev.is_posedge ? Edge::Posedge : Edge::Negedge;
            }
        }
        else if (looks_like_reset && !looks_like_clock) {
            info.reset_name = ev.signal_name;
            info.reset_path = ev.signal_path;
            info.reset_is_async = true; // in sensitivity list = async reset
            info.reset_polarity = ev.is_negedge ?
                ResetSignal::Polarity::ActiveLow : ResetSignal::Polarity::ActiveHigh;
        }
    }

    // Fallback: if no clock found by name, use the first posedge signal
    if (info.clock_name.empty()) {
        for (auto& ev : events) {
            if (ev.is_posedge && !ClockTreeAnalyzer::isResetName(ev.signal_name)) {
                info.clock_name = ev.signal_name;
                info.clock_path = ev.signal_path;
                info.clock_edge = Edge::Posedge;
                break;
            }
        }
    }

    // Fallback: if still no clock, use first event
    if (info.clock_name.empty() && !events.empty()) {
        info.clock_name = events[0].signal_name;
        info.clock_path = events[0].signal_path;
        info.clock_edge = events[0].is_posedge ? Edge::Posedge : Edge::Negedge;
    }

    return info;
}

// Bit intervals [first, second) of one variable, sorted, disjoint and merged.
using BitIntervals = std::vector<std::pair<int64_t, int64_t>>;

// Upper bound of a write to the whole variable, whatever its width.
constexpr int64_t kAllBits = std::numeric_limits<int64_t>::max();

static BitIntervals uniteBits(BitIntervals bits, const BitIntervals& more) {
    bits.insert(bits.end(), more.begin(), more.end());
    std::sort(bits.begin(), bits.end());
    BitIntervals merged;
    for (const auto& interval : bits) {
        if (!merged.empty() && interval.first <= merged.back().second)
            merged.back().second = std::max(merged.back().second, interval.second);
        else
            merged.push_back(interval);
    }
    return merged;
}

// The bits of `bits` outside `removed` (both sorted and disjoint).
static BitIntervals subtractBits(const BitIntervals& bits, const BitIntervals& removed) {
    BitIntervals left;
    for (auto [low, high] : bits) {
        for (const auto& cut : removed) {
            if (cut.second <= low || cut.first >= high)
                continue;
            if (cut.first > low)
                left.emplace_back(low, cut.first);
            low = std::max(low, cut.second);
            if (low >= high)
                break;
        }
        if (low < high)
            left.emplace_back(low, high);
    }
    return left;
}

static bool coversAllBits(const BitIntervals& bits, int64_t width) {
    return std::any_of(bits.begin(), bits.end(),
                       [width](const auto& interval) { return interval.first <= 0 && interval.second >= width; });
}

// The bits a write to `target` sets, when it writes the whole variable (any
// width) or a constant part of it; empty for a dynamic index. `eval` holds
// the variables of the loops around the write.
static BitIntervals targetBits(const slang::ast::Expression& target, slang::ast::EvalContext& eval) {
    if (target.kind == slang::ast::ExpressionKind::NamedValue ||
        target.kind == slang::ast::ExpressionKind::MemberAccess)
        return {{0, kAllBits}};
    if (const auto span = constantBitSpan(target, &eval))
        return {{span->lsb, span->lsb + span->width}};
    return {};
}

// What controls a write: the signals its if/case conditions read, by name
// (FFNode::capture_conditions) and by declared path, and the terms the
// conditions whose true branch holds it imply (FFNode::load_gates).
struct WriteControls {
    std::vector<std::string> guards;
    std::vector<std::string> reads;
    std::vector<LoadGate> gates;
};

// Per-variable assignment info for FF classification (LHS variable + RHS fanin)
struct FFAssignInfo {
    const slang::ast::Expression* target = nullptr;
    std::string lhs_name;
    std::vector<std::string> rhs_signals;
    std::vector<std::string> guard_signals;
    std::vector<std::string> condition_reads; // WriteControls::reads, plus a hold select
    std::vector<LoadGate> gates;              // WriteControls::gates, plus a hold select's terms
    bool hold = false;                        // `q <= q`: not a load
    std::string declared_path;
    int lhs_width = 0;
};

static const slang::ast::Expression& withoutConversions(const slang::ast::Expression& expr) {
    const slang::ast::Expression* e = &expr;
    while (e->kind == slang::ast::ExpressionKind::Conversion)
        e = &e->as<slang::ast::ConversionExpression>().operand();
    return *e;
}

// Declared paths of the run-time signals `expr` reads.
static void collectReadPaths(const slang::ast::Expression& expr, std::vector<std::string>& paths) {
    auto add = [&paths](const slang::ast::ValueExpressionBase& named) {
        const auto kind = named.symbol.kind;
        if (kind == slang::ast::SymbolKind::Parameter || kind == slang::ast::SymbolKind::TypeParameter ||
            kind == slang::ast::SymbolKind::EnumValue)
            return;
        auto path = named.symbol.getHierarchicalPath();
        if (std::find(paths.begin(), paths.end(), path) == paths.end())
            paths.push_back(std::move(path));
    };
    expr.visit(
        slang::ast::makeVisitor([&](auto&, const slang::ast::NamedValueExpression& named) { add(named); },
                                [&](auto&, const slang::ast::HierarchicalValueExpression& named) { add(named); }));
}

// The terms a true condition implies (LoadGate): the condition itself when
// it is a signal, each side of `&&` / `&`, and `a != b` / `a ^ b` of two
// signals.
static void collectLoadGates(const slang::ast::Expression& cond, std::vector<LoadGate>& gates) {
    using EK = slang::ast::ExpressionKind;
    const auto& e = withoutConversions(cond);
    if (e.kind == EK::NamedValue || e.kind == EK::HierarchicalValue || e.kind == EK::MemberAccess) {
        if (auto path = eventSignalPath(e); !path.empty())
            gates.push_back({std::move(path), {}});
        return;
    }
    if (e.kind != EK::BinaryOp)
        return;
    using BO = slang::ast::BinaryOperator;
    const auto& binary = e.as<slang::ast::BinaryExpression>();
    if (binary.op == BO::LogicalAnd || binary.op == BO::BinaryAnd) {
        collectLoadGates(binary.left(), gates);
        collectLoadGates(binary.right(), gates);
    } else if (binary.op == BO::Inequality || binary.op == BO::CaseInequality || binary.op == BO::BinaryXor) {
        auto left = eventSignalPath(withoutConversions(binary.left()));
        auto right = eventSignalPath(withoutConversions(binary.right()));
        if (!left.empty() && !right.empty())
            gates.push_back({std::move(left), std::move(right)});
    }
}

static bool hasSequentialEdgeEvent(const std::vector<EventInfo>& events) {
    return std::any_of(events.begin(), events.end(), [](const EventInfo& ev) {
        return ev.is_posedge || ev.is_negedge;
    });
}

// Collect the assignments of a statement (the FF registers) with fanin info
static void collectAssignedVars(const slang::ast::Statement& stmt, std::vector<FFAssignInfo>& assign_infos,
                                const WriteControls& controls) {
    switch (stmt.kind) {
        case slang::ast::StatementKind::ExpressionStatement: {
            auto& exprStmt = stmt.as<slang::ast::ExpressionStatement>();
            auto& expr = exprStmt.expr;
            if (expr.kind == slang::ast::ExpressionKind::Assignment) {
                // LHS shape handling (NamedValue / paired Concatenation
                // / fallback broadcast) is shared with collectAssignments
                // in ast_utils.cpp -- both consumers need positional
                // bit-aware matching for the ZipCPU 2-FF concat idiom.
                const auto& assignment = expr.as<slang::ast::AssignmentExpression>();
                const auto& lhs = assignment.left();
                const bool directMember =
                    lhs.kind == slang::ast::ExpressionKind::MemberAccess && lhs.type && lhs.type->isIntegral();
                const std::string memberPath = directMember ? eventSignalPath(lhs) : std::string{};
                const int memberWidth = directMember ? static_cast<int>(lhs.type->getBitWidth()) : 0;
                // `q <= q` holds; `q <= c ? a : q` loads `a` only when `c` holds.
                const auto& target = withoutConversions(lhs);
                auto isTarget = [&target](const slang::ast::Expression& expr) {
                    const auto& e = withoutConversions(expr);
                    return target.kind == slang::ast::ExpressionKind::NamedValue &&
                           e.kind == slang::ast::ExpressionKind::NamedValue &&
                           &e.as<slang::ast::NamedValueExpression>().symbol ==
                               &target.as<slang::ast::NamedValueExpression>().symbol;
                };
                const auto& rhs = withoutConversions(assignment.right());
                const bool hold = isTarget(rhs);
                auto reads = controls.reads;
                auto gates = controls.gates;
                if (rhs.kind == slang::ast::ExpressionKind::ConditionalOp) {
                    const auto& select = rhs.as<slang::ast::ConditionalExpression>();
                    if (select.conditions.size() == 1 && !select.conditions[0].pattern &&
                        (isTarget(select.left()) || isTarget(select.right()))) {
                        collectReadPaths(*select.conditions[0].expr, reads);
                        if (isTarget(select.right()))
                            collectLoadGates(*select.conditions[0].expr, gates);
                    }
                }
                splitAssignmentTargets(assignment,
                                       [&](std::string lhs_name, std::vector<std::string> rhs_signals,
                                           const slang::ast::Expression& leaf, const slang::ast::Expression*) {
                                           FFAssignInfo info;
                                           info.target = &leaf;
                                           info.lhs_name = std::move(lhs_name);
                                           info.rhs_signals = std::move(rhs_signals);
                                           info.guard_signals = controls.guards;
                                           info.condition_reads = reads;
                                           info.gates = gates;
                                           info.hold = hold;
                                           info.declared_path = memberPath;
                                           info.lhs_width = memberWidth;
                                           assign_infos.push_back(std::move(info));
                                       });
            } else if (expr.kind == slang::ast::ExpressionKind::Call) {
                splitCallOutputs(expr.as<slang::ast::CallExpression>(),
                                 [&](const slang::ast::AssignmentExpression&, std::string lhs_name,
                                     std::vector<std::string> rhs_signals, const slang::ast::Expression& target,
                                     const slang::ast::Expression&,
                                     std::span<const slang::ast::Expression* const> guards) {
                                     FFAssignInfo info;
                                     info.target = &target;
                                     info.lhs_name = std::move(lhs_name);
                                     info.rhs_signals = std::move(rhs_signals);
                                     info.guard_signals = controls.guards;
                                     info.condition_reads = controls.reads;
                                     info.gates = controls.gates;
                                     // The task body's own conditions on this output.
                                     for (const auto* guard : guards) {
                                         collectReferencedSignals(*guard, info.guard_signals);
                                         collectReadPaths(*guard, info.condition_reads);
                                     }
                                     assign_infos.push_back(std::move(info));
                                 });
            }
            break;
        }
        case slang::ast::StatementKind::Timed: {
            auto& timed = stmt.as<slang::ast::TimedStatement>();
            collectAssignedVars(timed.stmt, assign_infos, controls);
            break;
        }
        case slang::ast::StatementKind::Block: {
            auto& block = stmt.as<slang::ast::BlockStatement>();
            collectAssignedVars(block.body, assign_infos, controls);
            break;
        }
        case slang::ast::StatementKind::List: {
            auto& list = stmt.as<slang::ast::StatementList>();
            for (auto* child : list.list)
                if (child)
                    collectAssignedVars(*child, assign_infos, controls);
            break;
        }
        case slang::ast::StatementKind::Conditional: {
            auto& cond = stmt.as<slang::ast::ConditionalStatement>();
            auto branch = controls;
            for (const auto& condition : cond.conditions) {
                collectReferencedSignals(*condition.expr, branch.guards);
                collectReadPaths(*condition.expr, branch.reads);
            }
            auto taken = branch;
            if (cond.conditions.size() == 1 && !cond.conditions[0].pattern)
                collectLoadGates(*cond.conditions[0].expr, taken.gates);
            collectAssignedVars(cond.ifTrue, assign_infos, taken);
            if (cond.ifFalse)
                collectAssignedVars(*cond.ifFalse, assign_infos, branch);
            break;
        }
        case slang::ast::StatementKind::Case: {
            const auto& caseStmt = stmt.as<slang::ast::CaseStatement>();
            auto items = controls;
            collectReferencedSignals(caseStmt.expr, items.guards);
            collectReadPaths(caseStmt.expr, items.reads);
            for (const auto& item : caseStmt.items)
                for (const auto* expr : item.expressions)
                    if (expr) {
                        collectReferencedSignals(*expr, items.guards);
                        collectReadPaths(*expr, items.reads);
                    }
            for (const auto& item : caseStmt.items)
                collectAssignedVars(*item.stmt, assign_infos, items);
            if (caseStmt.defaultCase)
                collectAssignedVars(*caseStmt.defaultCase, assign_infos, items);
            break;
        }
        case slang::ast::StatementKind::ForLoop:
            collectAssignedVars(stmt.as<slang::ast::ForLoopStatement>().body, assign_infos, controls);
            break;
        case slang::ast::StatementKind::ForeachLoop:
            collectAssignedVars(stmt.as<slang::ast::ForeachLoopStatement>().body, assign_infos, controls);
            break;
        default: break;
    }
}

// The asynchronous reset of an always block, from its sensitivity list.
struct AsyncReset {
    std::string path;            // eventSignalPath of the reset event
    bool asserted_level = false; // its value while asserted: 0 for negedge
};

// A 0 or 1 constant, through conversions.
static std::optional<bool> constantBit(const slang::ast::Expression& expr) {
    if (const auto* value = expr.getConstant(); value && value->isInteger()) {
        const auto bit = value->integer().as<uint64_t>();
        return bit && *bit <= 1 ? std::optional<bool>(*bit == 1) : std::nullopt;
    }
    if (expr.kind == slang::ast::ExpressionKind::Conversion)
        return constantBit(expr.as<slang::ast::ConversionExpression>().operand());
    return std::nullopt;
}

// The value of `cond` while `reset` is asserted, when `cond` tests that
// reset alone (`!rst_n`, `~rst_n`, `rst`, `rst_n == 1'b0`, ...).
static std::optional<bool> valueWhileReset(const slang::ast::Expression& cond, const AsyncReset& reset) {
    using EK = slang::ast::ExpressionKind;
    switch (cond.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess:
        if (cond.type && cond.type->getBitWidth() == 1 && eventSignalPath(cond) == reset.path)
            return reset.asserted_level;
        return std::nullopt;
    case EK::Conversion: {
        // Zero extension keeps a 1-bit value; sign extension does not.
        const auto& operand = cond.as<slang::ast::ConversionExpression>().operand();
        if (!operand.type || operand.type->isSigned())
            return std::nullopt;
        return valueWhileReset(operand, reset);
    }
    case EK::UnaryOp: {
        const auto& unary = cond.as<slang::ast::UnaryExpression>();
        const bool inverts =
            unary.op == slang::ast::UnaryOperator::LogicalNot ||
            (unary.op == slang::ast::UnaryOperator::BitwiseNot && cond.type && cond.type->getBitWidth() == 1);
        const auto value = inverts ? valueWhileReset(unary.operand(), reset) : std::nullopt;
        return value ? std::optional<bool>(!*value) : std::nullopt;
    }
    case EK::BinaryOp: {
        using BO = slang::ast::BinaryOperator;
        const auto& binary = cond.as<slang::ast::BinaryExpression>();
        const bool equal = binary.op == BO::Equality || binary.op == BO::CaseEquality;
        if (!equal && binary.op != BO::Inequality && binary.op != BO::CaseInequality)
            return std::nullopt;
        auto value = valueWhileReset(binary.left(), reset);
        auto constant = constantBit(binary.right());
        if (!value || !constant) {
            value = valueWhileReset(binary.right(), reset);
            constant = constantBit(binary.left());
        }
        if (!value || !constant)
            return std::nullopt;
        return (*value == *constant) == equal;
    }
    default:
        return std::nullopt;
    }
}

// What the last write on one pass through an always block set each bit of
// one flop to. A bit in none of the sets is not written on that pass: it
// holds its value.
struct PassBits {
    BitIntervals copied;    // the same bits of one other signal, unchanged (copiesUnchanged)
    BitIntervals constant;  // a constant
    BitIntervals computed;  // anything else, including the flop's own value
    BitIntervals uncertain; // maybe written: a write through a dynamic index may have set them
    bool operator==(const PassBits&) const = default;
};

// One decision a pass took (an if condition's value, or a case item, the
// default or no item): the 1-bit signal level it amounts to, sampled at the
// clock edge, or nullopt when svlens cannot state it.
using PassCondition = std::optional<SignalLevel>;

struct CapturePass {
    std::vector<PassCondition> conditions;
    PassBits bits;
    bool operator==(const CapturePass&) const = default;
};

static void writeBits(PassBits& state, const BitIntervals& written, BitIntervals PassBits::* kind) {
    for (auto member : {&PassBits::copied, &PassBits::constant, &PassBits::computed, &PassBits::uncertain})
        state.*member = subtractBits(state.*member, written);
    state.*kind = uniteBits(std::move(state.*kind), written);
}

// A write through a dynamic index: any bit may change. A bit written before
// stays written, with a value svlens no longer knows; any other bit is now
// maybe written.
static void writeAnyBit(PassBits& state) {
    auto written = uniteBits(uniteBits(state.copied, state.constant), state.computed);
    state.copied.clear();
    state.constant.clear();
    state.uncertain = subtractBits({{0, kAllBits}}, written);
    state.computed = std::move(written);
}

// The one 1-bit signal `cond` tests, as valueWhileReset accepts it.
static std::string testedSignal(const slang::ast::Expression& cond) {
    using EK = slang::ast::ExpressionKind;
    switch (cond.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess:
        return cond.type && cond.type->getBitWidth() == 1 ? eventSignalPath(cond) : std::string{};
    case EK::Conversion:
        return testedSignal(cond.as<slang::ast::ConversionExpression>().operand());
    case EK::UnaryOp:
        return testedSignal(cond.as<slang::ast::UnaryExpression>().operand());
    case EK::BinaryOp: {
        const auto& binary = cond.as<slang::ast::BinaryExpression>();
        if (constantBit(binary.right()))
            return testedSignal(binary.left());
        if (constantBit(binary.left()))
            return testedSignal(binary.right());
        return {};
    }
    default:
        return {};
    }
}

// The level of the one 1-bit signal `cond` tests at which `cond` is true,
// when it tests that signal alone (`srst`, `!srst`, `~srst_n`,
// `srst == 1'b0`, ...).
static std::optional<SignalLevel> levelWhenTrue(const slang::ast::Expression& cond) {
    auto path = testedSignal(cond);
    if (path.empty())
        return std::nullopt;
    const auto whenHigh = valueWhileReset(cond, AsyncReset{path, true});
    if (!whenHigh)
        return std::nullopt;
    return SignalLevel{std::move(path), *whenHigh};
}

// Root signals (hierarchical paths) a statement writes with a blocking
// assignment or an increment. A condition on such a signal can differ from
// the value sampled at the clock edge.
class BlockingWriteRoots : public slang::ast::ASTVisitor<BlockingWriteRoots, true, true> {
public:
    std::vector<std::string> roots;

    void handle(const slang::ast::AssignmentExpression& assign) {
        if (!assign.isNonBlocking())
            addRoot(assign.left());
        visitDefault(assign);
    }
    void handle(const slang::ast::UnaryExpression& unary) {
        using UO = slang::ast::UnaryOperator;
        if (unary.op == UO::Preincrement || unary.op == UO::Predecrement || unary.op == UO::Postincrement ||
            unary.op == UO::Postdecrement)
            addRoot(unary.operand());
        visitDefault(unary);
    }

private:
    void addRoot(const slang::ast::Expression& lhs) {
        using EK = slang::ast::ExpressionKind;
        switch (lhs.kind) {
        case EK::NamedValue:
        case EK::HierarchicalValue:
            roots.push_back(lhs.as<slang::ast::ValueExpressionBase>().symbol.getHierarchicalPath());
            break;
        case EK::ElementSelect:
            addRoot(lhs.as<slang::ast::ElementSelectExpression>().value());
            break;
        case EK::RangeSelect:
            addRoot(lhs.as<slang::ast::RangeSelectExpression>().value());
            break;
        case EK::MemberAccess:
            addRoot(lhs.as<slang::ast::MemberAccessExpression>().value());
            break;
        case EK::Conversion:
            addRoot(lhs.as<slang::ast::ConversionExpression>().operand());
            break;
        case EK::Concatenation:
            for (const auto* operand : lhs.as<slang::ast::ConcatenationExpression>().operands())
                if (operand)
                    addRoot(*operand);
            break;
        default:
            break;
        }
    }
};

static std::vector<std::string> blockingWriteRoots(const slang::ast::Statement& stmt) {
    BlockingWriteRoots finder;
    stmt.visit(finder);
    return std::move(finder.roots);
}

// The variables a statement may write, by name: assignment targets,
// incremented variables and anything passed to a subroutine with output,
// inout or ref arguments (a call such as $display only reads its
// arguments), and whether it may change any variable: it can leave early
// (return, disable, or a break or continue not inside one of its own
// loops) or calls a user task or function, whose body is not walked.
// Computed once per statement of an always block and shared by every flop's
// walk, so a flop's walk skips what cannot change it.
class StatementWrites {
public:
    bool mayChange(const slang::ast::Statement& stmt, std::string_view root) {
        const auto& facts = factsOf(stmt);
        return facts.any || facts.written.contains(root);
    }

    // The statements of a statement list, or the item statements of a case
    // statement, that may change `root`, in order. Indexed once per list or
    // case statement, so in a block that writes many flops a flop's walk
    // visits only the statements that may write it.
    std::vector<const slang::ast::Statement*> changing(const slang::ast::Statement& owner, std::string_view root) {
        const auto& index = indexOf(owner);
        static const std::vector<size_t> kNone;
        const auto own = index.by_root.find(root);
        const auto& positions = own != index.by_root.end() ? own->second : kNone;
        std::vector<size_t> merged;
        std::merge(positions.begin(), positions.end(), index.any.begin(), index.any.end(), std::back_inserter(merged));
        std::vector<const slang::ast::Statement*> statements;
        statements.reserve(merged.size());
        for (const auto position : merged)
            statements.push_back(index.children[position]);
        return statements;
    }

private:
    struct Facts {
        std::unordered_set<std::string_view> written;
        bool any = false;
    };
    struct Index {
        std::vector<const slang::ast::Statement*> children;
        std::unordered_map<std::string_view, std::vector<size_t>> by_root; // root -> positions writing it
        std::vector<size_t> any;                                           // positions that may change anything
    };

    const Facts& factsOf(const slang::ast::Statement& stmt) {
        auto [entry, added] = cache_.try_emplace(&stmt);
        if (added) {
            Collector collector;
            stmt.visit(collector);
            entry->second = {std::move(collector.written), collector.any};
        }
        return entry->second;
    }

    const Index& indexOf(const slang::ast::Statement& owner) {
        auto [entry, added] = index_.try_emplace(&owner);
        auto& index = entry->second;
        if (!added)
            return index;
        if (owner.kind == slang::ast::StatementKind::List) {
            for (const auto* child : owner.as<slang::ast::StatementList>().list)
                if (child)
                    index.children.push_back(child);
        } else if (owner.kind == slang::ast::StatementKind::Case) {
            for (const auto& item : owner.as<slang::ast::CaseStatement>().items)
                if (item.stmt)
                    index.children.push_back(item.stmt);
        }
        for (size_t position = 0; position < index.children.size(); ++position) {
            // factsOf may rehash cache_, but its references stay valid.
            const auto& facts = factsOf(*index.children[position]);
            if (facts.any) {
                index.any.push_back(position);
                continue;
            }
            for (const auto written : facts.written)
                index.by_root[written].push_back(position);
        }
        return index;
    }
    class Collector : public slang::ast::ASTVisitor<Collector, true, true> {
    public:
        std::unordered_set<std::string_view> written;
        bool any = false;

        template <typename T>
            requires std::is_same_v<T, slang::ast::ForLoopStatement> ||
                     std::is_same_v<T, slang::ast::ForeachLoopStatement> ||
                     std::is_same_v<T, slang::ast::WhileLoopStatement> ||
                     std::is_same_v<T, slang::ast::DoWhileLoopStatement> ||
                     std::is_same_v<T, slang::ast::RepeatLoopStatement> ||
                     std::is_same_v<T, slang::ast::ForeverLoopStatement>
        void handle(const T& loop) {
            ++loops_;
            visitDefault(loop);
            --loops_;
        }
        void handle(const slang::ast::BreakStatement&) { any |= loops_ == 0; }
        void handle(const slang::ast::ContinueStatement&) { any |= loops_ == 0; }

        void handle(const slang::ast::AssignmentExpression& assign) {
            ++writing_;
            assign.left().visit(*this);
            --writing_;
            assign.right().visit(*this);
        }
        void handle(const slang::ast::UnaryExpression& unary) {
            using UO = slang::ast::UnaryOperator;
            const bool steps = unary.op == UO::Preincrement || unary.op == UO::Predecrement ||
                               unary.op == UO::Postincrement || unary.op == UO::Postdecrement;
            writing_ += steps;
            visitDefault(unary);
            writing_ -= steps;
        }
        void handle(const slang::ast::CallExpression& call) {
            any |= !call.isSystemCall();
            const bool outputs = call.hasOutputArgs();
            writing_ += outputs;
            visitDefault(call);
            writing_ -= outputs;
        }
        void handle(const slang::ast::NamedValueExpression& named) {
            if (writing_)
                written.insert(named.symbol.name);
        }
        void handle(const slang::ast::ReturnStatement&) { any = true; }
        void handle(const slang::ast::DisableStatement&) { any = true; }

    private:
        int writing_ = 0;
        int loops_ = 0;
    };
    std::unordered_map<const slang::ast::Statement*, Facts> cache_;
    std::unordered_map<const slang::ast::Statement*, Index> index_;
};

// A statement the pass walk does not model changes a flop only when it
// names it, leaves the block early (return, disable) or calls a user task
// or function.
class OpaqueEffect : public slang::ast::ASTVisitor<OpaqueEffect, true, true> {
public:
    explicit OpaqueEffect(std::string_view root) : root_(root) {}
    bool found = false;

    void handle(const slang::ast::NamedValueExpression& named) { found |= named.symbol.name == root_; }
    void handle(const slang::ast::CallExpression& call) {
        found |= !call.isSystemCall();
        visitDefault(call);
    }
    void handle(const slang::ast::ReturnStatement&) { found = true; }
    void handle(const slang::ast::DisableStatement&) { found = true; }

private:
    std::string_view root_;
};

// Every pass through an always block body, for one flop: the decisions it
// took and what its last writes set each bit to. While the asynchronous
// reset is asserted the block runs only its reset branch, so a test of that
// reset follows only the other branch. Conditions and case selectors that
// constants and loop variables decide take their one branch; for loops
// whose variables start, stop and step on constants, and foreach loops over
// fixed ranges, run every iteration. Gives up (nullopt) on anything else
// that may change the flop: a loop it cannot count, a break, continue,
// return or disable, a user task or function called as a statement, an
// unknown statement naming the flop, or too many passes. `unstated` holds
// the root signals whose level a condition cannot be stated by (see
// stateable()).
class CaptureWalk {
public:
    CaptureWalk(const std::string& var, const AsyncReset* reset, const std::vector<std::string>& unstated,
                StatementWrites& writes, const slang::ast::Symbol& block)
        : var_(var), root_(var_.substr(0, var_.find('.'))), reset_(reset), unstated_(unstated), writes_(writes),
          eval_(block) {
        eval_.pushEmptyFrame();
    }

    std::optional<std::vector<CapturePass>> run(const slang::ast::Statement& stmt) {
        std::vector<CapturePass> passes(1);
        if (!walk(stmt, passes))
            return std::nullopt;
        return passes;
    }

private:
    static constexpr size_t kMaxPasses = 64;
    static constexpr uint64_t kMaxLoopIterations = 1024;
    static constexpr size_t kMaxSteps = 100000;

    bool walk(const slang::ast::Statement& stmt, std::vector<CapturePass>& passes) {
        using SK = slang::ast::StatementKind;
        if (++steps_ > kMaxSteps)
            return false;
        if (!writes_.mayChange(stmt, root_))
            return true;
        switch (stmt.kind) {
        case SK::Empty:
            return true;
        case SK::ExpressionStatement: {
            const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
            if (expr.kind != slang::ast::ExpressionKind::Assignment)
                return opaque(stmt);
            assign(expr.as<slang::ast::AssignmentExpression>(), passes);
            return true;
        }
        case SK::Timed:
            return walk(stmt.as<slang::ast::TimedStatement>().stmt, passes);
        case SK::Block: {
            const auto& block = stmt.as<slang::ast::BlockStatement>();
            if (block.blockKind != slang::ast::StatementBlockKind::Sequential)
                return opaque(stmt);
            return walk(block.body, passes);
        }
        case SK::List:
            for (const auto* child : writes_.changing(stmt, root_))
                if (!walk(*child, passes))
                    return false;
            return true;
        case SK::Conditional:
            return conditional(stmt.as<slang::ast::ConditionalStatement>(), passes);
        case SK::Case:
            return caseStatement(stmt.as<slang::ast::CaseStatement>(), passes);
        case SK::ForLoop:
            return forLoop(stmt.as<slang::ast::ForLoopStatement>(), passes);
        case SK::ForeachLoop:
            return foreachLoop(stmt.as<slang::ast::ForeachLoopStatement>(), passes);
        case SK::Break:
        case SK::Continue:
        case SK::Return:
        case SK::Disable:
            return false;
        default:
            return opaque(stmt);
        }
    }

    bool opaque(const slang::ast::Statement& stmt) const {
        OpaqueEffect effect(root_);
        stmt.visit(effect);
        return !effect.found;
    }

    void assign(const slang::ast::AssignmentExpression& assignment, std::vector<CapturePass>& passes) {
        splitAssignmentTargets(assignment, [&](std::string lhs_name, std::vector<std::string> rhs_signals,
                                               const slang::ast::Expression& target,
                                               const slang::ast::Expression* rhs) {
            if (lhs_name != var_) {
                if (lhs_name.size() > var_.size() && lhs_name.starts_with(var_) && lhs_name[var_.size()] == '.')
                    assignMember(target, rhs ? *rhs : assignment.right(), assignment.isCompound(), passes);
                return;
            }
            const auto bits = targetBits(target, eval_);
            if (bits.empty()) {
                for (auto& pass : passes)
                    writeAnyBit(pass.bits);
                return;
            }
            // A copy of the flop's own bits holds them: an enable, not a copy.
            BitIntervals PassBits::* kind = &PassBits::computed;
            const bool readsItself = std::find(rhs_signals.begin(), rhs_signals.end(), var_) != rhs_signals.end();
            if (!assignment.isCompound() && !readsItself) {
                if (rhs && copiesUnchanged(target, *rhs, &eval_))
                    kind = &PassBits::copied;
                else if ((rhs ? *rhs : assignment.right()).eval(eval_))
                    kind = &PassBits::constant;
            }
            for (auto& pass : passes)
                writeBits(pass.bits, bits, kind);
        });
    }

    // A write to a member of the flop (`s3.a <= 1'b0` after `s3 <= s2`)
    // overrides the member's bits, as a bit select does: a constant ties
    // them off, and any other value is not the stage's copy (it is the
    // member's own fanin, not the flop's). A member svlens cannot place in
    // the flop's bits (an unpacked struct, a dynamic index, a member of a
    // member flop) may have changed any bit.
    void assignMember(const slang::ast::Expression& target, const slang::ast::Expression& value, bool compound,
                      std::vector<CapturePass>& passes) {
        const auto bits = var_.find('.') == std::string::npos ? memberBits(target) : BitIntervals{};
        if (bits.empty()) {
            for (auto& pass : passes)
                writeAnyBit(pass.bits);
            return;
        }
        const auto kind = !compound && value.eval(eval_) ? &PassBits::constant : &PassBits::computed;
        for (auto& pass : passes)
            writeBits(pass.bits, bits, kind);
    }

    // The bits of the flop that `target` (a packed struct member of it, or a
    // constant select of one) names; empty when svlens cannot place them.
    BitIntervals memberBits(const slang::ast::Expression& target) {
        using EK = slang::ast::ExpressionKind;
        switch (target.kind) {
        case EK::NamedValue:
            if (!target.type || !target.type->isIntegral())
                return {};
            return {{0, static_cast<int64_t>(target.type->getBitWidth())}};
        case EK::MemberAccess: {
            const auto& access = target.as<slang::ast::MemberAccessExpression>();
            const auto outer = memberBits(access.value());
            if (outer.size() != 1 || access.member.kind != slang::ast::SymbolKind::Field || !access.value().type ||
                !access.value().type->isIntegral() || !target.type || !target.type->isIntegral())
                return {};
            const auto low =
                outer[0].first + static_cast<int64_t>(access.member.as<slang::ast::FieldSymbol>().bitOffset);
            return {{low, low + static_cast<int64_t>(target.type->getBitWidth())}};
        }
        case EK::ElementSelect:
        case EK::RangeSelect: {
            // constantBitSpan places the select in the member it selects from.
            const slang::ast::Expression* member = &target;
            while (member->kind == EK::ElementSelect || member->kind == EK::RangeSelect)
                member = member->kind == EK::ElementSelect ? &member->as<slang::ast::ElementSelectExpression>().value()
                                                           : &member->as<slang::ast::RangeSelectExpression>().value();
            const auto outer = memberBits(*member);
            const auto span = constantBitSpan(target, &eval_);
            if (outer.size() != 1 || !span)
                return {};
            return {{outer[0].first + span->lsb, outer[0].first + span->lsb + span->width}};
        }
        default:
            return {};
        }
    }

    // Adds a decision to a pass; false when it contradicts one the pass
    // already took on the same stated signal level.
    static bool decide(std::vector<PassCondition>& conditions, PassCondition decision) {
        if (decision) {
            for (const auto& taken : conditions) {
                if (taken && taken->path == decision->path)
                    return taken->high == decision->high;
            }
        }
        conditions.push_back(std::move(decision));
        return true;
    }

    // The passes that leave `pass` through its branches. When every branch
    // leaves the flop the same, the decision does not matter for it and the
    // pass stays one.
    bool join(const CapturePass& pass, std::vector<std::vector<CapturePass>>& branches,
              std::vector<CapturePass>& out) const {
        const PassBits* first = nullptr;
        bool same = true;
        for (const auto& branch : branches)
            for (const auto& taken : branch) {
                if (!first)
                    first = &taken.bits;
                else
                    same &= taken.bits == *first;
            }
        if (!first)
            return true;
        if (same) {
            out.push_back(CapturePass{pass.conditions, *first});
            return true;
        }
        // Passes that took the same decisions and leave the flop the same
        // are one pass.
        for (auto& branch : branches)
            for (auto& taken : branch) {
                if (std::find(out.begin(), out.end(), taken) != out.end())
                    continue;
                out.push_back(std::move(taken));
                if (out.size() > kMaxPasses)
                    return false;
            }
        return true;
    }

    // `stmt` run from `pass` after `decision`; empty when the decision
    // contradicts the pass.
    bool branch(const CapturePass& pass, PassCondition decision, const slang::ast::Statement* stmt,
                std::vector<std::vector<CapturePass>>& branches) {
        CapturePass start = pass;
        if (!decide(start.conditions, std::move(decision))) {
            branches.emplace_back();
            return true;
        }
        branches.push_back({std::move(start)});
        return !stmt || walk(*stmt, branches.back());
    }

    // The level a condition amounts to when it is `value`, from the level at
    // which it is true. None for a signal in `unstated_`: one this block
    // writes with a blocking assignment (the condition may not read the value
    // sampled at the edge) or another event of its sensitivity list (an
    // asynchronous control acts between edges, so no sampled level selects
    // what the flop holds).
    std::optional<SignalLevel> stateable(const std::optional<SignalLevel>& whenTrue, bool value) const {
        if (!whenTrue)
            return std::nullopt;
        for (const auto& root : unstated_) {
            const auto& path = whenTrue->path;
            if (path == root || (path.size() > root.size() && path.starts_with(root) &&
                                 (path[root.size()] == '.' || path[root.size()] == '[')))
                return std::nullopt;
        }
        return SignalLevel{whenTrue->path, whenTrue->high == value};
    }

    bool conditional(const slang::ast::ConditionalStatement& cond, std::vector<CapturePass>& passes) {
        if (cond.conditions.size() != 1 || cond.conditions[0].pattern)
            return opaque(cond);
        const auto& test = *cond.conditions[0].expr;
        if (reset_) {
            if (const auto inReset = valueWhileReset(test, *reset_)) {
                const slang::ast::Statement* running = *inReset ? cond.ifFalse : &cond.ifTrue;
                return !running || walk(*running, passes);
            }
        }
        if (const auto known = test.eval(eval_)) {
            const slang::ast::Statement* taken = known.isTrue() ? &cond.ifTrue : cond.ifFalse;
            return !taken || walk(*taken, passes);
        }
        const auto whenTrue = levelWhenTrue(test);
        std::vector<CapturePass> out;
        for (const auto& pass : passes) {
            std::vector<std::vector<CapturePass>> branches;
            if (!branch(pass, stateable(whenTrue, true), &cond.ifTrue, branches) ||
                !branch(pass, stateable(whenTrue, false), cond.ifFalse, branches) || !join(pass, branches, out))
                return false;
        }
        passes = std::move(out);
        return true;
    }

    // A case statement: each item that may change the flop, then the
    // default or, without one, the pass on which no item matches and nothing
    // is written. The items that cannot change the flop leave it as it is:
    // one pass for all of them.
    bool caseStatement(const slang::ast::CaseStatement& stmt, std::vector<CapturePass>& passes) {
        if (const auto [taken, known] = stmt.getKnownBranch(eval_); known)
            return !taken || walk(*taken, passes);
        const auto changing = writes_.changing(stmt, root_);
        const bool defaultChanges = stmt.defaultCase && writes_.mayChange(*stmt.defaultCase, root_);
        const bool holds = changing.size() < stmt.items.size() || !defaultChanges;
        std::vector<CapturePass> out;
        for (const auto& pass : passes) {
            std::vector<std::vector<CapturePass>> branches;
            for (const auto* item : changing)
                if (!branch(pass, std::nullopt, item, branches))
                    return false;
            if (defaultChanges && !branch(pass, std::nullopt, stmt.defaultCase, branches))
                return false;
            if ((holds && !branch(pass, std::nullopt, nullptr, branches)) || !join(pass, branches, out))
                return false;
        }
        passes = std::move(out);
        return true;
    }

    // A body that changes its own loop variables runs iterations the loop
    // header does not predict.
    static bool writesLoopVariable(const slang::ast::Statement& body,
                                   const std::vector<const slang::ast::ValueSymbol*>& vars) {
        const auto roots = blockingWriteRoots(body);
        return std::any_of(vars.begin(), vars.end(), [&](const slang::ast::ValueSymbol* var) {
            return std::find(roots.begin(), roots.end(), var->getHierarchicalPath()) != roots.end();
        });
    }

    // The loops below run `body` once per iteration with the loop variables
    // bound in `eval_`, and give up (opaque) when they cannot count the
    // iterations.
    bool forLoop(const slang::ast::ForLoopStatement& loop, std::vector<CapturePass>& passes) {
        std::vector<const slang::ast::ValueSymbol*> vars;
        auto release = [&](bool result) {
            for (const auto* var : vars)
                eval_.deleteLocal(var);
            return result;
        };
        for (const auto* var : loop.loopVars) {
            const auto* init = var->getInitializer();
            auto value = init ? init->eval(eval_) : slang::ConstantValue();
            if (!value)
                return release(opaque(loop));
            eval_.createLocal(var, std::move(value));
            vars.push_back(var);
        }
        for (const auto* init : loop.initializers) {
            if (init->kind != slang::ast::ExpressionKind::Assignment)
                return release(opaque(loop));
            const auto& assignment = init->as<slang::ast::AssignmentExpression>();
            if (assignment.isCompound() || assignment.left().kind != slang::ast::ExpressionKind::NamedValue)
                return release(opaque(loop));
            auto value = assignment.right().eval(eval_);
            if (!value)
                return release(opaque(loop));
            const auto& symbol = assignment.left().as<slang::ast::NamedValueExpression>().symbol;
            eval_.createLocal(&symbol, std::move(value));
            vars.push_back(&symbol);
        }
        if (vars.empty() || !loop.stopExpr || writesLoopVariable(loop.body, vars))
            return release(opaque(loop));
        for (uint64_t iteration = 0;; ++iteration) {
            const auto more = loop.stopExpr->eval(eval_);
            if (!more)
                return release(opaque(loop));
            if (!more.isTrue())
                break;
            if (iteration == kMaxLoopIterations)
                return release(opaque(loop));
            if (!walk(loop.body, passes))
                return release(false);
            for (const auto* step : loop.steps)
                if (!step->eval(eval_))
                    return release(opaque(loop));
        }
        return release(true);
    }

    bool foreachLoop(const slang::ast::ForeachLoopStatement& loop, std::vector<CapturePass>& passes) {
        std::vector<std::pair<const slang::ast::ValueSymbol*, slang::ConstantRange>> dims;
        uint64_t iterations = 1;
        for (const auto& dim : loop.loopDims) {
            if (!dim.loopVar)
                continue;
            if (!dim.range)
                return opaque(loop);
            dims.emplace_back(dim.loopVar, *dim.range);
            iterations *= dim.range->fullWidth();
            if (iterations > kMaxLoopIterations)
                return opaque(loop);
        }
        std::vector<const slang::ast::ValueSymbol*> vars;
        for (const auto& dim : dims)
            vars.push_back(dim.first);
        if (dims.empty() || writesLoopVariable(loop.body, vars))
            return opaque(loop);
        for (const auto* var : vars)
            eval_.createLocal(var);
        // Each dimension from its left bound to its right, outer first.
        std::function<bool(size_t)> iterate = [&](size_t depth) {
            if (depth == dims.size())
                return walk(loop.body, passes);
            const auto [var, range] = dims[depth];
            const int64_t step = range.left <= range.right ? 1 : -1;
            for (int64_t index = range.left;; index += step) {
                *eval_.findLocal(var) = slang::ConstantValue(slang::SVInt(32, static_cast<uint64_t>(index), true));
                if (!iterate(depth + 1))
                    return false;
                if (index == range.right)
                    return true;
            }
        };
        const bool walked = iterate(0);
        for (const auto* var : vars)
            eval_.deleteLocal(var);
        return walked;
    }

    const std::string& var_;
    std::string root_;
    const AsyncReset* reset_;
    const std::vector<std::string>& unstated_;
    StatementWrites& writes_;
    slang::ast::EvalContext eval_;
    size_t steps_ = 0;
};

// How one flop is written, from every pass through its always block.
struct CaptureShape {
    bool every_clock = false;                              // every bit written on every pass
    bool plain = false;                                    // FFNode::plain_capture
    std::vector<std::vector<SignalLevel>> copy_conditions; // FFNode::copy_conditions; empty unless plain
};

static CaptureShape captureShape(const slang::ast::Statement& body, const std::string& var, int64_t width,
                                 const AsyncReset* reset, const slang::ast::Symbol& block,
                                 const std::vector<std::string>& unstated, StatementWrites& writes) {
    CaptureShape shape;
    const auto passes = CaptureWalk(var, reset, unstated, writes, block).run(body);
    if (!passes)
        return shape;
    shape.every_clock = shape.plain = true;
    BitIntervals everCopied;
    bool everyEdge = false;
    for (const auto& pass : *passes) {
        const auto values = uniteBits(pass.bits.copied, pass.bits.constant);
        shape.every_clock &= coversAllBits(uniteBits(values, pass.bits.computed), width);
        shape.plain &= coversAllBits(values, width);
        everCopied = uniteBits(std::move(everCopied), pass.bits.copied);
        if (!coversAllBits(pass.bits.copied, width))
            continue;
        // A pass that copies every bit: the levels that select it, when
        // every decision on the way can be stated.
        std::vector<SignalLevel> levels;
        const bool stated = std::all_of(pass.conditions.begin(), pass.conditions.end(), [&](const PassCondition& c) {
            if (c)
                levels.push_back(*c);
            return c.has_value();
        });
        if (!stated)
            continue;
        everyEdge |= levels.empty();
        shape.copy_conditions.push_back(std::move(levels));
    }
    shape.plain &= coversAllBits(everCopied, width);
    if (!shape.plain)
        shape.copy_conditions.clear();
    else if (everyEdge)
        shape.copy_conditions = {{}};
    return shape;
}

namespace {

// Bit indices of one register read by a set of expressions. `whole` marks a
// read that is not one constant bit or a constant slice.
struct RegisterReads {
    std::set<int64_t> bits;
    bool whole = false;
};

// Reads of one self-shift register inside its module, split into the reads
// of its own writes (the shift) and every other read (its consumers). Port
// connections of child instances count; the children's bodies do not.
class ShiftRegisterReads : public slang::ast::ASTVisitor<ShiftRegisterReads, true, true> {
public:
    explicit ShiftRegisterReads(const slang::ast::ValueSymbol& reg) : reg_(reg) {}

    RegisterReads own;
    RegisterReads other;
    bool shift_shaped = true; // every own write is a constant, a plain copy, or a concat of copies and slices

    void handle(const slang::ast::AssignmentExpression& assign) {
        if (!writes(assign.left())) {
            visitDefault(assign);
            return;
        }
        const auto& rhs = assign.right().unwrapImplicitConversions();
        std::vector<std::string> signals;
        collectReferencedSignals(rhs, signals);
        if (!signals.empty() && reg_.getType().isStruct()) {
            shift_shaped &= isFieldShift(assign.left(), rhs);
        } else if (!signals.empty() && !isShiftOperand(rhs)) {
            if (rhs.kind != slang::ast::ExpressionKind::Concatenation) {
                shift_shaped = false;
            } else {
                for (const auto* operand : rhs.as<slang::ast::ConcatenationExpression>().operands())
                    shift_shaped &= operand && isShiftOperand(*operand);
            }
        }
        current_ = &own;
        rhs.visit(*this);
        current_ = &other;
    }
    void handle(const slang::ast::MemberAccessExpression& member) {
        if (isRegister(member.value()) && member.member.kind == slang::ast::SymbolKind::Field &&
            member.type->getBitWidth() == 1)
            current_->bits.insert(member.member.as<slang::ast::FieldSymbol>().bitOffset);
        else
            visitDefault(member);
    }
    void handle(const slang::ast::ElementSelectExpression& select) {
        if (!isRegister(select.value())) {
            visitDefault(select);
            return;
        }
        const auto* index = select.selector().getConstant();
        const auto bit = index && *index && index->isInteger() ? index->integer().as<int64_t>() : std::nullopt;
        if (bit)
            current_->bits.insert(*bit);
        else
            current_->whole = true;
        select.selector().visit(*this);
    }
    void handle(const slang::ast::RangeSelectExpression& select) {
        if (!isRegister(select.value())) {
            visitDefault(select);
            return;
        }
        const auto* left = select.left().getConstant();
        const auto* right = select.right().getConstant();
        const auto l = left && *left && left->isInteger() ? left->integer().as<int64_t>() : std::nullopt;
        const auto r = right && *right && right->isInteger() ? right->integer().as<int64_t>() : std::nullopt;
        if (select.getSelectionKind() != slang::ast::RangeSelectionKind::Simple || !l || !r) {
            current_->whole = true;
            return;
        }
        for (auto b = std::min(*l, *r); b <= std::max(*l, *r); ++b)
            current_->bits.insert(b);
    }
    void handle(const slang::ast::NamedValueExpression& named) {
        if (&named.symbol == &reg_)
            current_->whole = true;
    }
    void handle(const slang::ast::InstanceSymbol& inst) { inst.visitExprs(*this); }
    // A register that is itself a port is read outside this module, where
    // this scan cannot see which bits are used.
    void handle(const slang::ast::PortSymbol& port) {
        if (port.internalSymbol == &reg_)
            other.whole = true;
        visitDefault(port);
    }
    void handle(const slang::ast::GenerateBlockSymbol& block) {
        if (!block.isUninstantiated)
            visitDefault(block);
    }

private:
    bool isRegister(const slang::ast::Expression& expr) const {
        return expr.kind == slang::ast::ExpressionKind::NamedValue &&
               &expr.as<slang::ast::NamedValueExpression>().symbol == &reg_;
    }
    // Counting distinct reads alone would accept a feedback loop in
    // the middle of the struct. Require consecutive one-bit field copies.
    bool isFieldShift(const slang::ast::Expression& lhs, const slang::ast::Expression& rhs) const {
        using namespace slang::ast;
        const auto* concat = rhs.as_if<ConcatenationExpression>();
        if (!isRegister(lhs) || !concat || concat->operands().size() != lhs.type->getBitWidth())
            return false;
        const auto parts = concat->operands();
        bool left = true, right = true;
        for (size_t i = 0; i < parts.size(); ++i) {
            const auto& part = *parts[parts.size() - i - 1];
            if (!isPlainCopy(part) || part.type->getBitWidth() != 1)
                return false;
            const auto* member = part.as_if<MemberAccessExpression>();
            if (member && isRegister(member->value()) && member->member.kind == SymbolKind::Field) {
                const auto bit = member->member.as<FieldSymbol>().bitOffset;
                left &= bit + 1 == i;
                right &= bit == i + 1;
            } else {
                left &= i == 0;
                right &= i + 1 == parts.size();
            }
        }
        return left || right;
    }
    bool writes(const slang::ast::Expression& lhs) const {
        using EK = slang::ast::ExpressionKind;
        switch (lhs.kind) {
        case EK::NamedValue:
            return isRegister(lhs);
        case EK::ElementSelect:
            return writes(lhs.as<slang::ast::ElementSelectExpression>().value());
        case EK::RangeSelect:
            return writes(lhs.as<slang::ast::RangeSelectExpression>().value());
        case EK::Concatenation: {
            const auto operands = lhs.as<slang::ast::ConcatenationExpression>().operands();
            return std::any_of(operands.begin(), operands.end(),
                               [&](const slang::ast::Expression* operand) { return operand && writes(*operand); });
        }
        default:
            return false;
        }
    }
    // A plain copy, or a constant slice of a plain value (`q[N-2:0]`).
    static bool isShiftOperand(const slang::ast::Expression& expr) {
        if (isPlainCopy(expr))
            return true;
        if (expr.kind != slang::ast::ExpressionKind::RangeSelect)
            return false;
        const auto& select = expr.as<slang::ast::RangeSelectExpression>();
        return select.getSelectionKind() == slang::ast::RangeSelectionKind::Simple && select.left().getConstant() &&
               select.right().getConstant() && isPlainCopy(select.value());
    }

    const slang::ast::ValueSymbol& reg_;
    RegisterReads* current_ = &other;
};

} // namespace

// Require an actual shift even for the two-stage fallback. XOR feedback
// has the same fanin names. Only count every stage for an unconditional
// shift with no consumers of the intermediate elements.
static void classifyShift(FFNode& ff, const slang::ast::VariableSymbol& reg, const slang::ast::Scope& scope,
                          bool everyClock) {
    const auto& type = reg.getType();
    if (!type.isIntegral() || !type.hasFixedRange())
        return;
    const slang::ast::Scope* body = &scope;
    while (body && body->asSymbol().kind != slang::ast::SymbolKind::InstanceBody)
        body = body->asSymbol().getParentScope();
    if (!body)
        return;
    ShiftRegisterReads reads(reg);
    body->asSymbol().as<slang::ast::InstanceBodySymbol>().visit(reads);
    const auto range = type.getFixedRange();
    if (range.width() < 2 || !reads.shift_shaped || reads.own.whole ||
        reads.own.bits.size() + 1 != static_cast<size_t>(range.width()))
        return;
    std::optional<int64_t> tail;
    int missing = 0;
    for (int64_t element = range.lower(); element <= range.upper(); ++element) {
        if (!reads.own.bits.contains(element)) {
            tail = element;
            ++missing;
        }
    }
    ff.self_shift = missing == 1;
    const bool tailOnly =
        std::all_of(reads.other.bits.begin(), reads.other.bits.end(), [&](int64_t element) { return element == tail; });
    if (ff.self_shift && everyClock && !reads.other.whole && tailOnly)
        ff.shift_stages = static_cast<int>(range.width());
}

// The writes of a block statement `body` whose asynchronous reset is
// `reset`: those in the branch that reset selects, and every other one.
struct ResetSplitWrites {
    std::vector<AssignInfo> reset;
    std::vector<AssignInfo> running;
    // Per running write, the if/case branches around it (collectGuardedAssignments).
    std::vector<std::string> runningGuard;
    // The writes of each variable, in order, so a check costs its own writes.
    std::unordered_map<std::string, std::vector<const AssignInfo*>> resetOf;
    std::unordered_map<std::string, std::vector<const AssignInfo*>> runningOf;
};

static const std::vector<const AssignInfo*>&
writesOf(const std::unordered_map<std::string, std::vector<const AssignInfo*>>& writes, const std::string& var) {
    static const std::vector<const AssignInfo*> none;
    const auto it = writes.find(var);
    return it == writes.end() ? none : it->second;
}

// collectAssignments, with each write's enclosing if/case branches below
// `stmt` as a key: equal keys mean the same branches of the same
// statements, "" means none.
static void collectGuardedAssignments(const slang::ast::Statement& stmt, const std::string& guard,
                                      std::vector<AssignInfo>& writes, std::vector<std::string>& guards) {
    using SK = slang::ast::StatementKind;
    auto branch = [&guard](const slang::ast::Statement& at, const std::string& arm) {
        return guard + std::to_string(reinterpret_cast<std::uintptr_t>(&at)) + arm + "/";
    };
    switch (stmt.kind) {
    case SK::Block:
        collectGuardedAssignments(stmt.as<slang::ast::BlockStatement>().body, guard, writes, guards);
        return;
    case SK::List:
        for (const auto* child : stmt.as<slang::ast::StatementList>().list)
            if (child)
                collectGuardedAssignments(*child, guard, writes, guards);
        return;
    case SK::Conditional: {
        const auto& cond = stmt.as<slang::ast::ConditionalStatement>();
        collectGuardedAssignments(cond.ifTrue, branch(stmt, "t"), writes, guards);
        if (cond.ifFalse)
            collectGuardedAssignments(*cond.ifFalse, branch(stmt, "f"), writes, guards);
        return;
    }
    case SK::Case: {
        const auto& caseStmt = stmt.as<slang::ast::CaseStatement>();
        for (size_t i = 0; i < caseStmt.items.size(); ++i)
            collectGuardedAssignments(*caseStmt.items[i].stmt, branch(stmt, std::to_string(i)), writes, guards);
        if (caseStmt.defaultCase)
            collectGuardedAssignments(*caseStmt.defaultCase, branch(stmt, "d"), writes, guards);
        return;
    }
    case SK::ForLoop:
        collectGuardedAssignments(stmt.as<slang::ast::ForLoopStatement>().body, branch(stmt, "l"), writes, guards);
        return;
    case SK::ForeachLoop:
        collectGuardedAssignments(stmt.as<slang::ast::ForeachLoopStatement>().body, branch(stmt, "l"), writes, guards);
        return;
    default:
        collectAssignments(stmt, writes);
        guards.resize(writes.size(), guard);
        return;
    }
}

static ResetSplitWrites splitAtReset(const slang::ast::Statement& body, const AsyncReset* reset) {
    ResetSplitWrites writes;
    const slang::ast::Statement* running = &body;
    while (running->kind == slang::ast::StatementKind::Block)
        running = &running->as<slang::ast::BlockStatement>().body;
    if (reset && running->kind == slang::ast::StatementKind::Conditional) {
        const auto& cond = running->as<slang::ast::ConditionalStatement>();
        const auto inReset = cond.conditions.size() == 1 && !cond.conditions[0].pattern
                                 ? valueWhileReset(*cond.conditions[0].expr, *reset)
                                 : std::nullopt;
        if (inReset) {
            if (const auto* branch = *inReset ? &cond.ifTrue : cond.ifFalse)
                collectAssignments(*branch, writes.reset);
            running = *inReset ? cond.ifFalse : &cond.ifTrue;
        }
    }
    if (running)
        collectGuardedAssignments(*running, {}, writes.running, writes.runningGuard);
    for (const auto& write : writes.reset)
        writes.resetOf[write.lhs_name].push_back(&write);
    for (const auto& write : writes.running)
        writes.runningOf[write.lhs_name].push_back(&write);
    return writes;
}

// FFNode::update_guard for `var`: the branches all its running writes share.
static std::optional<std::string> updateGuard(const ResetSplitWrites& writes, const std::string& var) {
    std::optional<std::string> guard;
    for (const auto* write : writesOf(writes.runningOf, var)) {
        const auto& key = writes.runningGuard[static_cast<size_t>(write - writes.running.data())];
        if (guard && *guard != key)
            return std::nullopt;
        guard = key;
    }
    return guard;
}

// True when `write` sets all of `reg` at once.
static bool writesWholeRegister(const AssignInfo& write, const slang::ast::VariableSymbol& reg) {
    return write.target && write.value && write.target->kind == slang::ast::ExpressionKind::NamedValue &&
           &write.target->as<slang::ast::NamedValueExpression>().symbol == &reg;
}

// FFNode::twisted_ring for `reg`, from the writes of its block. Only the
// asynchronous reset branch may load a constant (it must): a synchronous load
// or clear changes several bits in one clock.
static bool isTwistedRing(const ResetSplitWrites& writes, const std::string& var,
                          const slang::ast::VariableSymbol& reg) {
    using EK = slang::ast::ExpressionKind;
    // The bits of `reg` an expression names, when it is `reg` or a constant select of it.
    auto bitsOfReg = [&reg](const slang::ast::Expression& expr) -> std::optional<BitSpan> {
        const slang::ast::Expression* base = &expr;
        while (base->kind == EK::ElementSelect || base->kind == EK::RangeSelect)
            base = base->kind == EK::ElementSelect ? &base->as<slang::ast::ElementSelectExpression>().value()
                                                   : &base->as<slang::ast::RangeSelectExpression>().value();
        if (base->kind != EK::NamedValue || &base->as<slang::ast::NamedValueExpression>().symbol != &reg)
            return std::nullopt;
        return constantBitSpan(expr);
    };
    auto invertedOperand = [](const slang::ast::Expression& expr) -> const slang::ast::Expression* {
        if (expr.kind != EK::UnaryOp)
            return nullptr;
        const auto& unary = expr.as<slang::ast::UnaryExpression>();
        return unary.op == slang::ast::UnaryOperator::BitwiseNot || unary.op == slang::ast::UnaryOperator::LogicalNot
                   ? &unary.operand()
                   : nullptr;
    };
    // {q[N-2:0], ~q[N-1]} shifts left, {~q[0], q[N-1:1]} shifts right.
    auto twistedStep = [&](const slang::ast::Expression& value) {
        if (value.kind != EK::Concatenation)
            return false;
        const auto operands = value.as<slang::ast::ConcatenationExpression>().operands();
        if (operands.size() != 2 || !operands[0] || !operands[1])
            return false;
        const auto* headInverted = invertedOperand(*operands[0]);
        const auto* inverted = headInverted ? headInverted : invertedOperand(*operands[1]);
        if (!inverted)
            return false;
        const auto bit = bitsOfReg(*inverted);
        const auto rest = bitsOfReg(headInverted ? *operands[1] : *operands[0]);
        if (!bit || !rest || bit->width != 1 || rest->width + 1 != rest->total)
            return false;
        return headInverted ? bit->lsb == 0 && rest->lsb == 1 : bit->lsb == rest->total - 1 && rest->lsb == 0;
    };
    // At most one place where neighbouring bits differ.
    auto johnsonState = [](const slang::ConstantValue& value) {
        if (!value.isInteger() || value.integer().hasUnknown())
            return false;
        const auto& bits = value.integer();
        int changes = 0;
        for (int32_t i = 1; i < static_cast<int32_t>(bits.getBitWidth()); ++i)
            changes += bits[i].value != bits[i - 1].value;
        return changes <= 1;
    };
    // Without a reset to a Johnson state the ring may start in, and keep, a
    // state that changes several bits per clock.
    slang::ast::EvalContext eval(reg);
    const auto& resets = writesOf(writes.resetOf, var);
    const auto& steps = writesOf(writes.runningOf, var);
    return !resets.empty() && !steps.empty() && std::all_of(resets.begin(), resets.end(), [&](const AssignInfo* write) {
        return writesWholeRegister(*write, reg) && johnsonState(write->value->eval(eval));
    }) && std::all_of(steps.begin(), steps.end(), [&](const AssignInfo* write) {
        return writesWholeRegister(*write, reg) && twistedStep(*write->value);
    });
}

// The right-hand side of the one continuous assignment that drives each
// symbol of an instance body, its generate blocks included (nullptr for a
// symbol more than one assignment, or a part-select, drives).
using ContinuousDrivers = std::unordered_map<const slang::ast::Symbol*, const slang::ast::Expression*>;

static ContinuousDrivers continuousDrivers(const slang::ast::InstanceBodySymbol& body) {
    using EK = slang::ast::ExpressionKind;
    ContinuousDrivers drivers;
    std::function<void(const slang::ast::Scope&)> walk = [&](const slang::ast::Scope& scope) {
        for (const auto& member : scope.members()) {
            if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
                if (!member.as<slang::ast::GenerateBlockSymbol>().isUninstantiated)
                    walk(member.as<slang::ast::GenerateBlockSymbol>());
            } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
                for (const auto* entry : member.as<slang::ast::GenerateBlockArraySymbol>().entries)
                    if (entry && !entry->isUninstantiated)
                        walk(*entry);
            } else if (member.kind == slang::ast::SymbolKind::ContinuousAssign) {
                const auto& expr = member.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
                if (expr.kind != EK::Assignment)
                    continue;
                const auto& assign = expr.as<slang::ast::AssignmentExpression>();
                const slang::ast::Expression* lhs = &withoutConversions(assign.left());
                const bool whole = lhs->kind == EK::NamedValue;
                while (lhs->kind == EK::ElementSelect || lhs->kind == EK::RangeSelect)
                    lhs = lhs->kind == EK::ElementSelect ? &lhs->as<slang::ast::ElementSelectExpression>().value()
                                                         : &lhs->as<slang::ast::RangeSelectExpression>().value();
                if (lhs->kind != EK::NamedValue)
                    continue;
                const auto [it, inserted] =
                    drivers.emplace(&lhs->as<slang::ast::NamedValueExpression>().symbol, &assign.right());
                if (!inserted || !whole)
                    it->second = nullptr;
            }
        }
    };
    walk(body);
    return drivers;
}

// What one continuous assignment or a net declaration drives `symbol` with.
static const slang::ast::Expression* driverOf(const slang::ast::Symbol& symbol, const ContinuousDrivers& drivers) {
    if (symbol.kind == slang::ast::SymbolKind::Net)
        if (const auto* init = symbol.as<slang::ast::NetSymbol>().getInitializer())
            return init;
    const auto it = drivers.find(&symbol);
    return it == drivers.end() ? nullptr : it->second;
}

static const slang::ast::Symbol* namedSymbol(const slang::ast::Expression& expr) {
    const auto& e = withoutConversions(expr);
    return e.kind == slang::ast::ExpressionKind::NamedValue ? &e.as<slang::ast::NamedValueExpression>().symbol
                                                            : nullptr;
}

// The symbol `x` of `x + step`, where step is 1 or a 0/1 value (a 1-bit
// signal, zero-extended or `{'0, en}`).
static const slang::ast::Symbol* unitIncrementOf(const slang::ast::Expression& expr, slang::ast::EvalContext& eval) {
    using EK = slang::ast::ExpressionKind;
    auto oneBit = [](const slang::ast::Expression& e) { return e.type && e.type->getBitWidth() == 1; };
    auto unitStep = [&](const slang::ast::Expression& step) {
        const auto& e = withoutConversions(step);
        if (const auto value = e.eval(eval); value.isInteger())
            return value.integer().as<int64_t>() == 1;
        if (oneBit(e))
            return true;
        if (e.kind != EK::Concatenation)
            return false;
        const auto operands = e.as<slang::ast::ConcatenationExpression>().operands();
        return !operands.empty() && operands.back() && oneBit(withoutConversions(*operands.back())) &&
               std::all_of(operands.begin(), operands.end() - 1, [&](const slang::ast::Expression* operand) {
                   const auto value = operand ? operand->eval(eval) : slang::ConstantValue();
                   return value.isInteger() && value.integer().as<int64_t>() == 0;
               });
    };
    const auto& e = withoutConversions(expr);
    if (e.kind != EK::BinaryOp || e.as<slang::ast::BinaryExpression>().op != slang::ast::BinaryOperator::Add)
        return nullptr;
    const auto& add = e.as<slang::ast::BinaryExpression>();
    if (const auto* x = namedSymbol(add.left()); x && unitStep(add.right()))
        return x;
    if (const auto* x = namedSymbol(add.right()); x && unitStep(add.left()))
        return x;
    return nullptr;
}

// FFNode::unit_counter for `reg`: every write outside the asynchronous
// reset (which loads a constant) loads `reg + step`, directly or through a
// net or variable one continuous assignment drives with it.
static bool isUnitCounter(const ResetSplitWrites& writes, const std::string& var, const slang::ast::VariableSymbol& reg,
                          const ContinuousDrivers& drivers) {
    slang::ast::EvalContext eval(reg);
    const auto& resets = writesOf(writes.resetOf, var);
    const auto& steps = writesOf(writes.runningOf, var);
    return !steps.empty() && std::all_of(resets.begin(), resets.end(), [&](const AssignInfo* write) {
        const auto value = writesWholeRegister(*write, reg) ? write->value->eval(eval) : slang::ConstantValue();
        return value.isInteger() && !value.integer().hasUnknown();
    }) && std::all_of(steps.begin(), steps.end(), [&](const AssignInfo* write) {
        if (!writesWholeRegister(*write, reg))
            return false;
        const auto* next = namedSymbol(*write->value);
        const auto* driver = next ? driverOf(*next, drivers) : nullptr;
        return unitIncrementOf(driver ? *driver : *write->value, eval) == &reg;
    });
}

// FFNode::reset_value for `var`: the one constant its asynchronous-reset
// writes load into the whole of `reg`.
static std::optional<uint64_t> resetValueOf(const ResetSplitWrites& writes, const std::string& var,
                                            const slang::ast::VariableSymbol& reg) {
    slang::ast::EvalContext eval(reg);
    std::optional<uint64_t> value;
    for (const auto* write : writesOf(writes.resetOf, var)) {
        const auto constant = writesWholeRegister(*write, reg) ? write->value->eval(eval) : slang::ConstantValue();
        const auto bits =
            constant.isInteger() && !constant.integer().hasUnknown() ? constant.integer().as<uint64_t>() : std::nullopt;
        if (!bits || (value && *value != *bits))
            return std::nullopt;
        value = bits;
    }
    return value;
}

// FFNode::counter_next for `var`: the net or variable every running write
// loads, when they all load the same one.
static std::string counterNextOf(const ResetSplitWrites& writes, const std::string& var) {
    const slang::ast::Symbol* next = nullptr;
    for (const auto* write : writesOf(writes.runningOf, var)) {
        const auto* symbol = namedSymbol(*write->value);
        if (!symbol || (next && next != symbol))
            return {};
        next = symbol;
    }
    return next ? next->getHierarchicalPath() : std::string{};
}

// FFNode::gray_counter for `reg`: the counter every write outside the
// asynchronous reset (which loads a constant) loads the gray code of,
// `b ^ (b >> 1)` directly or through a net or variable one continuous
// assignment drives with it, where b is the counter or a net or variable
// driven with `counter + step` (then `next` gets b, FFNode::gray_next).
// Empty when the writes do not agree.
static std::string grayCounterOf(const ResetSplitWrites& writes, const std::string& var,
                                 const slang::ast::VariableSymbol& reg, const ContinuousDrivers& drivers,
                                 std::string& next) {
    using EK = slang::ast::ExpressionKind;
    slang::ast::EvalContext eval(reg);
    // b of b ^ (b >> 1) or (b >> 1) ^ b.
    auto grayOperand = [&](const slang::ast::Expression& expr) -> const slang::ast::Symbol* {
        const auto& e = withoutConversions(expr);
        if (e.kind != EK::BinaryOp || e.as<slang::ast::BinaryExpression>().op != slang::ast::BinaryOperator::BinaryXor)
            return nullptr;
        const auto& x = e.as<slang::ast::BinaryExpression>();
        auto halfOf = [&](const slang::ast::Expression& shifted,
                          const slang::ast::Expression& value) -> const slang::ast::Symbol* {
            const auto& sh = withoutConversions(shifted);
            if (sh.kind != EK::BinaryOp)
                return nullptr;
            const auto& shift = sh.as<slang::ast::BinaryExpression>();
            const auto amount = shift.right().eval(eval);
            const auto* b = namedSymbol(value);
            return shift.op == slang::ast::BinaryOperator::LogicalShiftRight && amount.isInteger() &&
                           amount.integer().as<int64_t>() == 1 && b && b == namedSymbol(shift.left())
                       ? b
                       : nullptr;
        };
        if (const auto* b = halfOf(x.right(), x.left()))
            return b;
        return halfOf(x.left(), x.right());
    };
    for (const auto* write : writesOf(writes.resetOf, var)) {
        const auto value = writesWholeRegister(*write, reg) ? write->value->eval(eval) : slang::ConstantValue();
        if (!value.isInteger() || value.integer().hasUnknown())
            return {};
    }
    const slang::ast::Symbol* counter = nullptr;
    const slang::ast::Symbol* operand = nullptr;
    for (const auto* write : writesOf(writes.runningOf, var)) {
        if (!writesWholeRegister(*write, reg))
            return {};
        const auto* b = grayOperand(*write->value);
        if (const auto* gray = namedSymbol(*write->value); !b && gray)
            if (const auto* driver = driverOf(*gray, drivers))
                b = grayOperand(*driver);
        if (!b || (operand && operand != b))
            return {};
        const auto* driver = driverOf(*b, drivers);
        const auto* incremented = driver ? unitIncrementOf(*driver, eval) : nullptr;
        if (driver && !incremented)
            return {};
        counter = incremented ? incremented : b;
        operand = b;
    }
    if (!counter)
        return {};
    next = counter == operand ? std::string{} : operand->getHierarchicalPath();
    return counter->getHierarchicalPath();
}

// Forward declarations
static void processInstance(const slang::ast::InstanceSymbol& inst,
                            const std::string& prefix,
                            const std::string& primitive_name,
                            ClockDatabase& clock_db,
                            std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                            std::vector<LatchWarning>& latch_warnings,
                            std::vector<FFClassificationError>& errors);

static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, ClockDatabase& clock_db,
                           std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                           std::vector<FFClassificationError>& errors, const ContinuousDrivers& drivers);

// Walk an instance and extract FFs from always_ff blocks
static void processInstance(const slang::ast::InstanceSymbol& inst,
                            const std::string& prefix,
                            const std::string& primitive_name,
                            ClockDatabase& clock_db,
                            std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                            std::vector<LatchWarning>& latch_warnings,
                            std::vector<FFClassificationError>& errors) {
    std::string inst_path = prefix.empty() ? instanceName(inst) : prefix + "." + instanceName(inst);

    processMembers(inst.body, inst_path, inst_path, primitive_name, clock_db, ff_nodes, latch_warnings, errors,
                   continuousDrivers(inst.body));
}

// Walk members of any scope (InstanceBody, GenerateBlock, etc.)
static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, ClockDatabase& clock_db,
                           std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                           std::vector<FFClassificationError>& errors, const ContinuousDrivers& drivers) {
    DynamicWriters dynamic(scope);
    // The scope's variables by name, for the flops' widths (the first of a
    // name, as a scan of the members finds it).
    std::unordered_map<std::string_view, const slang::ast::VariableSymbol*> variables;
    for (auto& sm : scope.members())
        if (sm.kind == slang::ast::SymbolKind::Variable)
            variables.emplace(sm.name, &sm.as<slang::ast::VariableSymbol>());

    for (auto& member : instanceMembers(scope)) {
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = member.as<slang::ast::ProceduralBlockSymbol>();

            // Flag latches as warnings (spec 4.2.3)
            if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysLatch) {
                latch_warnings.push_back({inst_path,
                    "[Ac_conv03] always_latch detected — not a proper FF for CDC analysis"});
                continue;
            }

            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;

            auto& body = block.getBody();

            // The body of always_ff is typically a TimedStatement
            const slang::ast::TimingControl* timing = nullptr;
            const slang::ast::Statement* inner_stmt = nullptr;

            if (body.kind == slang::ast::StatementKind::Timed) {
                auto& timed = body.as<slang::ast::TimedStatement>();
                timing = &timed.timing;
                inner_stmt = &timed.stmt;
            }

            if (!timing) continue;

            // Extract clock and reset from sensitivity list
            auto events = extractEvents(*timing);
            if (block.procedureKind == slang::ast::ProceduralBlockKind::Always &&
                !hasSequentialEdgeEvent(events))
                continue;
            bool multi_clock = false;
            auto sens = classifyEvents(events, &multi_clock);

            if (multi_clock) {
                std::string clock_names;
                for (auto& ev : events) {
                    if (ClockTreeAnalyzer::isClockName(ev.signal_name) &&
                        !ClockTreeAnalyzer::isResetName(ev.signal_name)) {
                        if (!clock_names.empty()) clock_names += ", ";
                        clock_names += ev.signal_name;
                    }
                }
                errors.push_back({inst_path,
                    "[Ac_cdc11] Multiple clock edges in sensitivity list: " + clock_names +
                    ". FF may have ambiguous clocking."});
            }

            if (sens.clock_name.empty()) continue;

            // The elaborated declaration already accounts for generate scopes.
            // A same-named net in a parent instance can be a different clock.
            const auto path = sens.clock_path.empty() ? inst_path + "." + sens.clock_name : sens.clock_path;
            ClockSource* source = nullptr;
            if (auto net = clock_db.net_by_path.find(path); net != clock_db.net_by_path.end())
                source = net->second->source;

            // A generated clock can be registered after propagation. Only an
            // exact match at this pin overrides the propagated net.
            for (const auto& candidate : clock_db.sources) {
                if (candidate->origin_signal != path)
                    continue;
                if (candidate->type == ClockSource::Type::Generated) {
                    source = candidate.get();
                    break;
                }
                if (!source)
                    source = candidate.get();
            }
            if (!source && inst_path.find('.') == std::string::npos &&
                sens.clock_path == inst_path + "." + sens.clock_name) {
                for (const auto& candidate : clock_db.sources) {
                    if (candidate->origin_signal == sens.clock_name) {
                        source = candidate.get();
                        break;
                    }
                }
            }
            if (!source) {
                auto src = std::make_unique<ClockSource>();
                src->id = "auto_ff_" + path;
                src->name = sens.clock_name;
                src->origin_signal = path;
                source = clock_db.addSource(std::move(src));
            }
            auto* domain = clock_db.findOrCreateDomain(source, sens.clock_edge);

            // Create reset signal if present
            ResetSignal* reset_ptr = nullptr;
            if (!sens.reset_name.empty()) {
                auto reset = std::make_unique<ResetSignal>();
                reset->hier_path = inst_path + "." + sens.reset_name;
                reset->declared_path = sens.reset_path;
                reset->is_async = sens.reset_is_async;
                reset->polarity = sens.reset_polarity;
                reset_ptr = reset.get();
                clock_db.resets.push_back(std::move(reset));
            }

            std::optional<AsyncReset> asyncReset;
            if (sens.reset_is_async && !sens.reset_path.empty())
                asyncReset = AsyncReset{sens.reset_path, sens.reset_polarity == ResetSignal::Polarity::ActiveHigh};

            // Collect variables assigned in this always_ff → these are FFs
            // Also collect per-variable fanin signals (RHS references)
            std::vector<std::string> assigned_vars;
            std::vector<FFAssignInfo> assign_infos;
            // Signals a condition on which cannot be stated as a level
            // sampled at the clock edge (CaptureWalk::stateable): the block's
            // blocking writes and its sensitivity-list events other than the
            // clock, recognized as a reset or not (an unrecognized name such
            // as por_n is still an asynchronous control).
            std::vector<std::string> unstated;
            StatementWrites statementWrites;
            if (inner_stmt) {
                collectAssignedVars(*inner_stmt, assign_infos, {});
                const SliceWriters writers(scope, assign_infos);
                for (auto& info : assign_infos) {
                    const auto port = dynamic.suffix(*info.target);
                    const auto slice = writers.fixedSuffix(info.lhs_name, *info.target);
                    if (port.empty() && slice.empty())
                        continue;
                    info.lhs_name += port + slice;
                    if (port.empty() || port.starts_with("[*]"))
                        info.declared_path = inst_path + "." + info.lhs_name;
                    else {
                        info.declared_path = dynamicWriterPath(*info.target);
                        if (!info.declared_path.empty())
                            info.declared_path += slice;
                    }
                    info.lhs_width = static_cast<int>(info.target->type->getBitWidth());
                }
                unstated = blockingWriteRoots(*inner_stmt);
                if (!unstated.empty()) {
                    std::vector<AssignInfo> writes;
                    collectAssignments(*inner_stmt, writes);
                    const auto temps = blockTemporaries(writes);
                    std::erase_if(assign_infos, [&](const FFAssignInfo& info) {
                        const auto* ref = info.target->as_if<slang::ast::NamedValueExpression>();
                        return ref && std::find(temps.begin(), temps.end(), &ref->symbol) != temps.end();
                    });
                }
            }
            // The assignments to each variable, in order; the variables in
            // the order of their first assignment.
            std::unordered_map<std::string_view, std::vector<const FFAssignInfo*>> infos_by_var;
            for (const auto& info : assign_infos) {
                auto& infos = infos_by_var[info.lhs_name];
                if (infos.empty())
                    assigned_vars.push_back(info.lhs_name);
                infos.push_back(&info);
            }
            for (const auto& ev : events)
                if (!ev.signal_path.empty() && ev.signal_path != sens.clock_path)
                    unstated.push_back(ev.signal_path);

            if (assigned_vars.empty()) {
                // Fallback: create a single FF node for the entire block.
                // The body WAS walked but every LHS extraction produced
                // an empty name (e.g., bit-selects on packed structs not
                // yet supported, or all assignments were to parameters
                // and got filtered). Mark fanin_populated=true so
                // findNextFF treats this as "walked but no inputs"
                // (suspicious -> reject) rather than "library-cell stub
                // never walked" (accept). The library-cell stub path
                // creates FFs from Instance kind (lines ~400+), not from
                // ProceduralBlock kind, so it's a separate path and
                // remains fanin_populated=false.
                auto ff = std::make_unique<FFNode>();
                ff->hier_path = inst_path + ".__always_ff_" +
                    std::to_string(ff_nodes.size());
                ff->domain = domain;
                ff->clock_path = sens.clock_path;
                ff->reset = reset_ptr;
                ff->primitive_name = primitive_name;
                ff->module_path = module_path;
                ff->fanin_populated = true;
                ff->location = block.location;
                ff_nodes.push_back(std::move(ff));
            } else {
                std::optional<ResetSplitWrites> blockWrites; // split once per block, on first use
                for (auto& var_name : assigned_vars) {
                    auto ff = std::make_unique<FFNode>();
                    ff->hier_path = inst_path + "." + var_name;
                    ff->domain = domain;
                    ff->clock_path = sens.clock_path;
                    ff->reset = reset_ptr;
                    ff->primitive_name = primitive_name;
                    ff->module_path = module_path;
                    ff->location = block.location;

                    // Look up the slang VariableSymbol for `var_name` in
                    // the enclosing scope so we can record the bit width.
                    // Width feeds the wide-bus-CDC rule (Ac_cdc04) in
                    // sync_verifier.
                    const slang::ast::VariableSymbol* varSymbol = nullptr;
                    if (const auto var = variables.find(var_name); var != variables.end()) {
                        varSymbol = var->second;
                        ff->location = varSymbol->location;
                        ff->declared_path = varSymbol->getHierarchicalPath();
                        auto& type = varSymbol->getType();
                        if (type.isIntegral()) {
                            ff->width = static_cast<int>(type.getBitWidth());
                        } else if (type.isUnpackedArray() && type.hasFixedRange() &&
                                   type.getArrayElementType()->isIntegral()) {
                            const auto bits = type.getBitstreamWidth();
                            if (bits <= std::numeric_limits<int>::max())
                                ff->storage_bits = static_cast<int>(bits);
                        }
                    }
                    const auto& var_infos = infos_by_var[var_name];
                    if (ff->declared_path.empty()) {
                        for (const auto* ai : var_infos) {
                            if (ai->lhs_width > 0) {
                                ff->declared_path = ai->declared_path;
                                ff->width = ai->lhs_width;
                                break;
                            }
                            // A generate block can write a scalar declared in its
                            // module. Keep the writer label but use the real Q path.
                            if (inst_path != module_path &&
                                ai->target->kind == slang::ast::ExpressionKind::NamedValue &&
                                ai->target->type->isIntegral() && ai->target->type->getBitWidth() == 1) {
                                const auto& symbol = ai->target->as<slang::ast::NamedValueExpression>().symbol;
                                const auto* owner = symbol.getParentScope();
                                if (owner && owner->asSymbol().kind == slang::ast::SymbolKind::InstanceBody) {
                                    ff->declared_path = symbol.getHierarchicalPath();
                                    ff->location = symbol.location;
                                    break;
                                }
                            }
                        }
                    }

                    // Populate fanin_signals from all assignments to this variable
                    for (const auto* ai : var_infos) {
                        for (auto& rhs : ai->rhs_signals) {
                            if (std::find(ff->fanin_signals.begin(), ff->fanin_signals.end(), rhs) ==
                                ff->fanin_signals.end()) {
                                ff->fanin_signals.push_back(rhs);
                            }
                        }
                        for (const auto& guard : ai->guard_signals) {
                            if (std::find(ff->capture_conditions.begin(), ff->capture_conditions.end(), guard) ==
                                ff->capture_conditions.end())
                                ff->capture_conditions.push_back(guard);
                        }
                    }
                    // FFNode::load_condition_reads and load_gates, over the loads.
                    for (const auto* ai : var_infos) {
                        if (ai->rhs_signals.empty() || ai->hold)
                            continue;
                        ff->load_gates.push_back(ai->gates);
                        for (const auto& path : ai->condition_reads)
                            if (std::find(ff->load_condition_reads.begin(), ff->load_condition_reads.end(), path) ==
                                ff->load_condition_reads.end())
                                ff->load_condition_reads.push_back(path);
                    }
                    // Mark that the always_ff body was walked. If
                    // fanin_signals is empty AFTER this walk, the FF
                    // genuinely has no runtime data inputs (e.g., its
                    // only assignment is to a parameter which was
                    // filtered) -- distinct from "fanin not collected
                    // because we didn't walk the body".
                    ff->fanin_populated = true;

                    // Synchronizer stage shape: every bit written every clock
                    // outside an asynchronous reset, the last write to each a
                    // copy or a constant, and every bit copied on some pass (a
                    // bit only ever set to a constant is a tie-off, not a
                    // stage): a plain copy (plain_capture), or a
                    // shift-register synchronizer with fanin {self, input}.
                    const auto shape =
                        inner_stmt ? captureShape(*inner_stmt, var_name, ff->width, asyncReset ? &*asyncReset : nullptr,
                                                  block, unstated, statementWrites)
                                   : CaptureShape{};
                    ff->plain_capture = shape.plain;
                    ff->copy_conditions = shape.copy_conditions;
                    if (varSymbol && ff->width >= 2) {
                        const bool vectorShift =
                            ff->fanin_signals.size() == 2 &&
                            std::ranges::find(ff->fanin_signals, var_name) != ff->fanin_signals.end();
                        const bool fieldShift = varSymbol->getType().isStruct() &&
                                                ff->fanin_signals.size() == static_cast<size_t>(ff->width) &&
                                                std::ranges::count_if(ff->fanin_signals, [&](const auto& name) {
                                                    return !name.starts_with(var_name + ".");
                                                }) == 1;
                        if (vectorShift || fieldShift)
                            classifyShift(*ff, *varSymbol, scope, shape.every_clock);
                    }
                    // A twisted ring reads only itself, a gray conversion only its binary
                    // value or net, a counter itself and its step or its next-value net.
                    if (inner_stmt && varSymbol && !ff->fanin_signals.empty() && ff->fanin_signals.size() <= 2) {
                        if (!blockWrites)
                            blockWrites = splitAtReset(*inner_stmt, asyncReset ? &*asyncReset : nullptr);
                        if (ff->fanin_signals.size() == 1) {
                            ff->twisted_ring =
                                ff->fanin_signals[0] == var_name && isTwistedRing(*blockWrites, var_name, *varSymbol);
                            if (!ff->twisted_ring)
                                ff->gray_counter =
                                    grayCounterOf(*blockWrites, var_name, *varSymbol, drivers, ff->gray_next);
                        }
                        ff->unit_counter = isUnitCounter(*blockWrites, var_name, *varSymbol, drivers);
                        if (ff->unit_counter)
                            ff->counter_next = counterNextOf(*blockWrites, var_name);
                        if (ff->unit_counter || !ff->gray_counter.empty()) {
                            ff->update_guard = updateGuard(*blockWrites, var_name);
                            ff->reset_value = resetValueOf(*blockWrites, var_name, *varSymbol);
                        }
                    }

                    ff_nodes.push_back(std::move(ff));
                }
            }
        }

        // Library cell FF recognition: check instance definition name for FF patterns
        if (member.kind == slang::ast::SymbolKind::Instance) {
            auto& child_inst = member.as<slang::ast::InstanceSymbol>();
            auto& def = child_inst.getDefinition();
            std::string def_name(def.name);
            std::string def_lower = def_name;
            std::transform(def_lower.begin(), def_lower.end(),
                           def_lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            bool is_lib_ff = false;
            // Use alpha-boundary matching to avoid false positives
            // e.g., "fd" should match "FD1", "FDRE" but not "FIFO_DATA"
            for (auto& pat : {"dff", "sdff", "dffr", "fdre", "fdce", "fdrse"}) {
                size_t plen = std::strlen(pat);
                auto pos = def_lower.find(pat);
                while (pos != std::string::npos) {
                    bool start_ok = (pos == 0 || !std::isalpha(static_cast<unsigned char>(def_lower[pos - 1])));
                    size_t end = pos + plen;
                    bool end_ok = (end == def_lower.size() || !std::isalpha(static_cast<unsigned char>(def_lower[end])));
                    if (start_ok && end_ok) { is_lib_ff = true; break; }
                    pos = def_lower.find(pat, pos + 1);
                }
                if (is_lib_ff) break;
            }

            // Also check for (* cdc_ff *) attribute
            if (!is_lib_ff) {
                auto attrs = child_inst.getParentScope()->getCompilation().getAttributes(child_inst);
                for (auto* attr : attrs) {
                    if (attr->name == "cdc_ff") {
                        is_lib_ff = true;
                        break;
                    }
                }
            }

            if (is_lib_ff) {
                std::string child_path = inst_path + "." + instanceName(child_inst);
                // Try to find clock domain from port connections
                ClockDomain* domain = nullptr;
                for (auto* conn : child_inst.getPortConnections()) {
                    if (!conn) continue;
                    std::string port_name(conn->port.name);
                    std::string lower_port = port_name;
                    std::transform(lower_port.begin(), lower_port.end(),
                                   lower_port.begin(),
                        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ClockTreeAnalyzer::isClockName(lower_port)) {
                        auto* expr = conn->getExpression();
                        if (expr) {
                            std::string clk_sig = extractSignalName(*expr);
                            if (!clk_sig.empty()) {
                                for (auto& src : clock_db.sources) {
                                    if (src->origin_signal == clk_sig) {
                                        domain = clock_db.findOrCreateDomain(
                                            src.get(), Edge::Posedge);
                                        break;
                                    }
                                }
                            }
                        }
                        break;
                    }
                }

                auto ff = std::make_unique<FFNode>();
                ff->hier_path = child_path;
                ff->domain = domain;
                ff->primitive_name = def_name;
                ff->module_path = child_path;
                ff->location = child_inst.location;
                ff->plain_capture = true; // a flip-flop cell: D to Q, no logic svlens can see
                ff_nodes.push_back(std::move(ff));
            } else {
                // Recurse into child instances (non-library cells)
                processInstance(child_inst,
                              inst_path, def_name, clock_db, ff_nodes, latch_warnings, errors);
            }
        }

        // Recurse into generate blocks
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (!gen.isUninstantiated) {
                std::string gen_name = gen.getExternalName();
                std::string gen_path = inst_path;
                if (!gen_name.empty())
                    gen_path = inst_path + "." + gen_name;
                processMembers(gen, gen_path, module_path, primitive_name, clock_db, ff_nodes, latch_warnings, errors,
                               drivers);
            }
        }

        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (entry && !entry->isUninstantiated) {
                    std::string entry_path = inst_path + "." + generateBlockName(*entry);
                    processMembers(*entry, entry_path, module_path, primitive_name, clock_db, ff_nodes, latch_warnings,
                                   errors, drivers);
                }
            }
        }
    }
}

void FFClassifier::analyze() {
    // Only the elaborated hierarchy: root.members() also holds the
    // placeholder instances slang builds for modules nothing instantiates
    // (under --top, the other modules of the same file), whose flops are
    // not in the design.
    for (const auto* inst : compilation_.getRoot().topInstances) {
        if (!inst)
            continue;
        processInstance(*inst, "", std::string(inst->getDefinition().name), clock_db_, ff_nodes_, latch_warnings_,
                        errors_);
    }
}

const std::vector<std::unique_ptr<FFNode>>& FFClassifier::getFFNodes() const {
    return ff_nodes_;
}

std::vector<std::unique_ptr<FFNode>> FFClassifier::releaseFFNodes() {
    return std::move(ff_nodes_);
}

const std::vector<LatchWarning>& FFClassifier::getLatchWarnings() const {
    return latch_warnings_;
}

const std::vector<FFClassificationError>& FFClassifier::getErrors() const {
    return errors_;
}

} // namespace sv_cdccheck
