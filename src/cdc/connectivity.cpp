#include "instance_members.h"
#include "slice_writers.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/ast_utils.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/LiteralExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/types/Type.h"
#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"
#include "slang/ast/ASTVisitor.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <deque>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace sv_cdccheck {

ConnectivityBuilder::ConnectivityBuilder(slang::ast::Compilation& compilation,
                                         const std::vector<std::unique_ptr<FFNode>>& ff_nodes)
    : compilation_(compilation), ff_nodes_(ff_nodes) {}

std::unordered_map<std::string, FFNode*> ConnectivityBuilder::buildFFOutputMap() const {
    std::unordered_map<std::string, FFNode*> map;
    for (auto& ff : ff_nodes_) {
        // Primary key: full hierarchical path (unique, no collisions)
        map[ff->hier_path] = ff.get();
    }
    return map;
}

// Extract signal name from a NamedValueExpression. Also unwraps a single
// bit-select / range-select / conversion so a port connection written as
// `.d_src_i(wptr_q[i])` or `.d_src_i(wptr_q[3:0])` still maps the port to
// the underlying register name `wptr_q`.
static std::string extractExprSignalName(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    const slang::ast::Expression* current = &expr;
    while (true) {
        if (current->kind == EK::NamedValue) {
            return std::string(
                current->as<slang::ast::NamedValueExpression>().symbol.name);
        }
        if (current->kind == EK::HierarchicalValue) {
            // For hierarchical port connections like
            // `.d_i(u_a.q)`, return the FULL hierarchical path so
            // findFFByName can resolve the FFNode directly via
            // output_map. Returning just the leaf name "q" would
            // be ambiguous when multiple submodules share the
            // same internal signal name.
            return current->as<slang::ast::ValueExpressionBase>()
                .symbol.getHierarchicalPath();
        }
        if (current->kind == EK::ElementSelect) {
            const auto& select = current->as<slang::ast::ElementSelectExpression>();
            if (!select.selector().getConstant())
                return {}; // A runtime mux has more than one input.
            current = &select.value();
            continue;
        }
        if (current->kind == EK::RangeSelect) {
            const auto& select = current->as<slang::ast::RangeSelectExpression>();
            if (!select.left().getConstant())
                return {};
            current = &select.value();
            continue;
        }
        if (current->kind == EK::Conversion) {
            current = &current->as<slang::ast::ConversionExpression>().operand();
            continue;
        }
        return "";
    }
}

// Build port-to-actual-signal map for an instance: port_name -> actual_signal_name
static std::unordered_map<std::string, std::string> buildPortMap(
    const slang::ast::InstanceSymbol& inst)
{
    std::unordered_map<std::string, std::string> port_map;
    for (auto* conn : inst.getPortConnections()) {
        if (!conn) continue;
        auto* expr = conn->getExpression();
        if (!expr) continue;
        std::string actual = extractExprSignalName(*expr);
        if (!actual.empty()) {
            port_map[std::string(conn->port.name)] = actual;
        }
    }
    return port_map;
}

// Extract signal name from an expression, handling Assignment expressions
// (slang models output port connections as assignments: wire = port_internal)
static std::string extractWireNameFromExpr(const slang::ast::Expression& expr) {
    // Simple named value
    if (expr.kind == slang::ast::ExpressionKind::NamedValue) {
        return std::string(expr.as<slang::ast::NamedValueExpression>().symbol.name);
    }
    // Output port: Assignment expression where LHS is the wire
    if (expr.kind == slang::ast::ExpressionKind::Assignment) {
        auto& assign = expr.as<slang::ast::AssignmentExpression>();
        if (assign.left().kind == slang::ast::ExpressionKind::NamedValue) {
            return std::string(
                assign.left().as<slang::ast::NamedValueExpression>().symbol.name);
        }
    }
    return "";
}

// Build a map: wire/signal name -> FFNode* for output ports of child instances
// E.g., if child u_a has output q connected to wire_ab, map wire_ab -> u_a.q FF
static void buildWireToFFMap(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    std::unordered_map<std::string, FFNode*>& wire_map)
{
    for (auto& member : inst.body.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& child = member.as<slang::ast::InstanceSymbol>();
        std::string child_path = inst_path + "." + instanceName(child);

        for (auto* conn : child.getPortConnections()) {
            if (!conn) continue;
            // Only care about output ports
            if (conn->port.kind != slang::ast::SymbolKind::Port) continue;
            auto& port_sym = conn->port.as<slang::ast::PortSymbol>();
            if (port_sym.direction != slang::ast::ArgumentDirection::Out) continue;
            auto* expr = conn->getExpression();
            if (!expr) continue;
            std::string wire_name = extractWireNameFromExpr(*expr);
            if (wire_name.empty()) continue;
            // A wider connection needs the port's sign and the requested
            // bits. The name-only shortcut cannot represent that extension.
            if (const auto* assign = expr->as_if<slang::ast::AssignmentExpression>();
                assign && assign->left().type->getBitWidth() > port_sym.getType().getBitWidth())
                continue;

            // Check if the port corresponds to an FF output directly
            std::string ff_path = child_path + "." + std::string(conn->port.name);
            auto it = output_map.find(ff_path);
            if (it != output_map.end()) {
                wire_map[wire_name] = it->second;
                continue;
            }

            // Otherwise, the output port may be driven by a continuous
            // assign inside the child: `assign port_name = local_ff;`.
            // Chase one level of cont-assign indirection so that the
            // wire still resolves back to the underlying FF.
            std::string port_name(conn->port.name);
            for (auto& child_member : child.body.members()) {
                if (child_member.kind != slang::ast::SymbolKind::ContinuousAssign)
                    continue;
                auto& ca = child_member.as<slang::ast::ContinuousAssignSymbol>();
                auto& ca_expr = ca.getAssignment();
                if (ca_expr.kind != slang::ast::ExpressionKind::Assignment) continue;
                auto& assign_expr = ca_expr.as<slang::ast::AssignmentExpression>();
                if (assign_expr.left().kind != slang::ast::ExpressionKind::NamedValue)
                    continue;
                std::string lhs_name(
                    assign_expr.left().as<slang::ast::NamedValueExpression>().symbol.name);
                if (lhs_name != port_name) continue;
                // RHS should be a NamedValue or simple expression naming the source FF
                std::string rhs_name = extractExprSignalName(assign_expr.right());
                if (rhs_name.empty()) continue;
                auto src_it = output_map.find(child_path + "." + rhs_name);
                if (src_it != output_map.end()) {
                    wire_map[wire_name] = src_it->second;
                    break;
                }
            }
        }
    }
}

// A net or variable driven as a whole by continuous assigns, net declaration
// assignments or the writes of combinational always blocks: the signals they
// read and the values they assign. One value reading one signal is an alias
// that the ancestor resolution in findFFByName follows.
struct ContAssign {
    std::vector<std::string> signals;
    std::vector<const slang::ast::Expression*> values;
};
using ContAssigns = std::unordered_map<std::string, ContAssign>;

// Stack of ancestor cont_assigns maps, parallel to parent_port_chain.
// Maintained by processInstanceEdges via push/pop around the recursive
// descent so findFFByName can chase `assign d_o = d_i;` /
// `always_comb d_o = d_i;` renames at any ancestor level. File-scope
// rather than threaded through every function signature because the
// chain is conceptually 1:1 with parent_port_chain and refactoring
// every helper signature would hurt readability for a localized
// detail. Each entry points at the map of an instance whose children are
// being walked, so it outlives its place on the stack.
namespace {
thread_local std::vector<const ContAssigns*> g_parent_cont_chain;
}

// Find an FFNode by signal name within a given instance scope.
// Uses port_map to resolve port names to actual parent signals,
// and wire_map to resolve parent wires to FF outputs.
// `parent_port_chain` is a stack of (port_map, parent_path) for ancestors
// that lets the resolver walk port chains across multiple submodule
// boundaries when a port maps to another port (Finding 2 fix).
static FFNode* findFFByName(
    const std::string& sig_name,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, std::string>& port_map,
    const std::unordered_map<std::string, FFNode*>& wire_map,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain = {})
{
    // Try full scoped path first (same instance)
    std::string full_name = inst_path + "." + sig_name;
    auto it = output_map.find(full_name);
    if (it != output_map.end())
        return it->second;

    // Try just the signal name as a full path
    it = output_map.find(sig_name);
    if (it != output_map.end())
        return it->second;

    // Resolve through port connection: sig_name is a port, trace to actual signal.
    // Walk up the parent_port_chain so that a port wired to another port at
    // the next level is also resolved (multi-level submodule traversal).
    std::string current = sig_name;
    auto pit = port_map.find(current);
    if (pit == port_map.end()) {
        // Only a non-port signal may use a local/ancestor wire map by its
        // unqualified name. An input port with the same spelling can be
        // connected to a different parent net.
        auto wit = wire_map.find(sig_name);
        if (wit != wire_map.end())
            return wit->second;
    }
    if (pit != port_map.end()) {
        current = pit->second;
        // If port_map produced a fully hierarchical path (e.g., a
        // hierarchical port connection like `.d_i(u_a.q)` whose
        // extractExprSignalName resolved to `top.u_a.q`), try a
        // direct output_map lookup before any further qualification.
        if (current.find('.') != std::string::npos) {
            it = output_map.find(current);
            if (it != output_map.end())
                return it->second;
        }
        // Try wire_map / output_map at each ancestor level.
        auto wit_local = wire_map.find(current);
        if (wit_local != wire_map.end())
            return wit_local->second;

        std::string parent_path;
        auto last_dot = inst_path.rfind('.');
        if (last_dot != std::string::npos) {
            parent_path = inst_path.substr(0, last_dot);
            std::string parent_full = parent_path + "." + current;
            it = output_map.find(parent_full);
            if (it != output_map.end())
                return it->second;
        }

        // Walk up through the ancestor port_maps -- each iteration takes
        // the current resolved name and tries to translate it through the
        // next parent's port_map. Bounded by chain length so this is O(D).
        // Before attempting port_map at each level, try the ancestor's
        // cont_assigns (continuous assigns and `always_comb wire = signal`
        // collected at that level) to chase internal-wire renames such
        // as the OpenTitan prim_flop_2sync `always_comb d_o = d_i;`
        // pattern.
        // Invariant guard: g_parent_cont_chain and parent_port_chain
        // are two parallel stacks pushed/popped at separate call
        // sites in processInstanceEdges and processScopeForEdges.
        // The cidx walk below assumes one entry of cont-assigns per
        // entry of port-chain. If the parallel push/pop ever
        // diverges, the index arithmetic silently reads a wrong
        // ancestor's cont-assigns. Assert the invariant here so any
        // future refactor that breaks it surfaces in tests instead
        // of producing silent misclassification. The "or empty"
        // branch lets the no-ancestor case (root-level call) pass.
        // (Code-reviewer Round 12 #4.)
        assert((g_parent_cont_chain.size() == parent_port_chain.size()) ||
               g_parent_cont_chain.empty());
        size_t cidx = g_parent_cont_chain.size();
        for (auto rit = parent_port_chain.rbegin();
             rit != parent_port_chain.rend(); ++rit) {
            const auto& [ancestor_port_map, ancestor_path] = *rit;
            // Try ancestor's cont_assigns first: if `current` is the LHS
            // of an `assign x = y;` style binding, follow to the RHS and
            // continue the resolution from there. Each alias target may
            // itself be a sibling instance's output net (wire_map) or an
            // FF in the ancestor scope, so check both before requiring a
            // port mapping; otherwise `assign w2 = w1;` between two child
            // instances hides the crossing.
            if (cidx > 0) {
                --cidx;
                const auto& ancestor_cont = *g_parent_cont_chain[cidx];
                constexpr int kMaxAliasHops = 8;
                for (int hop = 0; hop < kMaxAliasHops; ++hop) {
                    auto cit = ancestor_cont.find(current);
                    if (cit == ancestor_cont.end() || cit->second.signals.size() != 1 || cit->second.values.size() != 1)
                        break;
                    current = cit->second.signals.front();
                    auto wit_alias = wire_map.find(current);
                    if (wit_alias != wire_map.end())
                        return wit_alias->second;
                    it = output_map.find(ancestor_path + "." + current);
                    if (it != output_map.end())
                        return it->second;
                }
            }
            auto ait = ancestor_port_map.find(current);
            if (ait == ancestor_port_map.end()) break;
            current = ait->second;
            auto wit_anc = wire_map.find(current);
            if (wit_anc != wire_map.end())
                return wit_anc->second;
            std::string anc_parent;
            auto adot = ancestor_path.rfind('.');
            if (adot != std::string::npos) {
                anc_parent = ancestor_path.substr(0, adot);
                std::string anc_full = anc_parent + "." + current;
                it = output_map.find(anc_full);
                if (it != output_map.end())
                    return it->second;
            }
        }
    }

    // Last-resort fallback: walk every ancestor scope (current path with
    // the last segment chopped off, repeatedly) and try `<ancestor>.<sig>`
    // against the output_map. This catches cases where a port maps to a
    // bare signal name that lives several levels up the hierarchy --
    // notably the genfor + sub-module instance combination from
    // cdc_fifo_gray, where `i_sync` is in `gen_sync[i]` but the source
    // flop `wptr_q` lives at the enclosing module body's level.
    std::string ancestor = inst_path;
    while (true) {
        auto pos = ancestor.rfind('.');
        if (pos == std::string::npos) break;
        ancestor = ancestor.substr(0, pos);
        auto cand_it = output_map.find(ancestor + "." + current);
        if (cand_it != output_map.end())
            return cand_it->second;
    }

    return nullptr;
}

static void collectConnectionNames(const slang::ast::Expression& value, std::vector<std::string>& names);

// Collect what drives nets and variables of the instance body as a whole:
// continuous assigns, net declaration assignments (`wire w = a ^ b;`) and
// the writes of always_comb / always_latch blocks. Every write of such a
// block counts, so `mix = '0; if (sel) mix = a ^ b;` reads a and b. A
// variable a block writes only in part (`bus[0] = a;`) is left to the
// bit-aware hierarchy walk below, which keeps its slices apart.
static void collectContinuousAssigns(const slang::ast::InstanceSymbol& inst, ContAssigns& cont_assigns) {
    auto add = [](ContAssign& entry, const slang::ast::Expression& value) {
        collectConnectionNames(value, entry.signals);
        entry.values.push_back(&value);
    };
    ContAssigns comb;
    std::unordered_set<std::string> partial;
    for (auto& member : inst.body.members()) {
        if (member.kind == slang::ast::SymbolKind::ContinuousAssign) {
            const auto& assignRaw = member.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
            if (assignRaw.kind != slang::ast::ExpressionKind::Assignment)
                continue;
            const auto& assign_expr = assignRaw.as<slang::ast::AssignmentExpression>();
            if (assign_expr.left().kind != slang::ast::ExpressionKind::NamedValue)
                continue;
            add(cont_assigns[std::string(assign_expr.left().as<slang::ast::NamedValueExpression>().symbol.name)],
                assign_expr.right());
            continue;
        }
        if (member.kind == slang::ast::SymbolKind::Net) {
            const auto& net = member.as<slang::ast::NetSymbol>();
            if (const auto* init = net.getInitializer())
                add(cont_assigns[std::string(net.name)], *init);
            continue;
        }
        // always_comb / always_latch blocks behave like continuous assigns
        // for connectivity purposes, so propagation through the OpenTitan
        // prim_flop_2sync `always_comb d_o = d_i;` pattern works.
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            const auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysComb &&
                block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysLatch)
                continue;
            std::vector<AssignInfo> infos;
            collectAssignments(block.getBody(), infos);
            for (const auto& info : infos) {
                if (info.lhs_name.empty() || !info.value)
                    continue;
                if (!info.guards.empty() ||
                    (info.target && (info.target->kind == slang::ast::ExpressionKind::MemberAccess ||
                                     info.target->kind == slang::ast::ExpressionKind::ElementSelect ||
                                     info.target->kind == slang::ast::ExpressionKind::RangeSelect)))
                    partial.insert(info.lhs_name);
                else
                    add(comb[info.lhs_name], *info.value);
            }
        }
    }
    // A continuous assign of the same name wins.
    for (auto& [name, entry] : comb)
        if (!partial.contains(name) && !cont_assigns.contains(name))
            cont_assigns.emplace(name, std::move(entry));
}

// ─── Bits of a signal ───
//
// Resolution follows bits where an expression names them: a reader of
// `bus[1]` is fed only by what drives bit 1 of `bus`, not by the drivers of
// its other slices.

namespace {

// Bits [lo, hi) of a value, counted from its least significant bit. hi is
// kAllBits for "up to the top" when svlens does not know the width (an
// unpacked array, a string).
constexpr int64_t kAllBits = std::numeric_limits<int64_t>::max();
// Larger arrays keep the conservative whole-array dependency to bound
// the number of candidate drivers per dynamic select.
constexpr int64_t kMaxIndexedRows = 256;

struct BitRange {
    int64_t lo = 0;
    int64_t hi = kAllBits;
    bool empty() const { return lo >= hi; }
};

BitRange intersect(const BitRange& a, const BitRange& b) {
    return {std::max(a.lo, b.lo), std::min(a.hi, b.hi)};
}

// `bits` moved up by `delta`: where a part of one value lands in another.
BitRange shifted(const BitRange& bits, int64_t delta) {
    return {bits.lo + delta, bits.hi == kAllBits ? kAllBits : bits.hi + delta};
}

int64_t widthOf(const slang::ast::Type* type) {
    return type && type->isIntegral() ? static_cast<int64_t>(type->getBitWidth()) : kAllBits;
}

int64_t widthOf(const slang::ast::Expression& expr) {
    return widthOf(expr.type);
}

// A signal read or written: a variable, net or port of an instance, or a
// hierarchical reference by its path, and its bits.
struct SignalBits {
    const slang::ast::ValueSymbol* symbol = nullptr;
    std::string path;
    BitRange bits;
    bool exact = true; // false: a dynamic index or an unpacked element picks some of `bits`
    std::string name;  // collectReads only: the read's name, as referenceName gives it
    // A member of rows[i] can come from the same field of any row.
    int64_t stride = 0;
    int64_t count = 1;
    // Read in the body of a called subroutine, where its name is looked up
    // from the subroutine's declaration, not from the reader.
    bool in_body = false;

    // Contiguous full rows share one interval. Keep partial fields separate.
    void mergeWholeRows() {
        if (stride && bits.hi - bits.lo == stride) {
            bits.hi += (count - 1) * stride;
            count = 1;
        }
    }
};

// The bits of `value` that the constant select `select` of it names.
std::optional<BitRange> selectedBits(const slang::ast::Expression& select, const slang::ast::Expression& value) {
    const auto selected = selectedIndices(select, value);
    if (!selected)
        return std::nullopt;
    const auto range = value.type->getFixedRange();
    const int64_t element = value.type->isUnpackedArray() ? widthOf(value.type->getArrayElementType())
                                                          : widthOf(value) / static_cast<int64_t>(range.width());
    if (element <= 0)
        return std::nullopt;
    const int64_t low = range.translateIndex(selected->right);
    return BitRange{low * element, (low + selected->width()) * element};
}

// The signal `expr` names, through selects and packed struct members, and
// its bits; nullopt for anything else, a constant included (parameters,
// type parameters and enum values, as in collectReferencedSignals).
std::optional<SignalBits> signalBits(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue: {
        const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::TypeParameter ||
            symbol.kind == slang::ast::SymbolKind::EnumValue)
            return std::nullopt;
        SignalBits signal;
        if (expr.kind == EK::HierarchicalValue)
            signal.path = symbol.getHierarchicalPath();
        else
            signal.symbol = &symbol;
        signal.bits = {0, widthOf(expr)};
        return signal;
    }
    case EK::MemberAccess: {
        const auto& access = expr.as<slang::ast::MemberAccessExpression>();
        auto signal = signalBits(access.value());
        if (!signal)
            return std::nullopt;
        // A packed struct member is a fixed part of the struct's bits.
        if (signal->exact && access.member.kind == slang::ast::SymbolKind::Field &&
            widthOf(access.value()) != kAllBits && widthOf(expr) != kAllBits) {
            const auto lo =
                signal->bits.lo + static_cast<int64_t>(access.member.as<slang::ast::FieldSymbol>().bitOffset);
            signal->bits = {lo, lo + widthOf(expr)};
        } else {
            signal->exact = false;
        }
        return signal;
    }
    case EK::ElementSelect:
    case EK::RangeSelect: {
        const auto& value = expr.kind == EK::ElementSelect ? expr.as<slang::ast::ElementSelectExpression>().value()
                                                           : expr.as<slang::ast::RangeSelectExpression>().value();
        auto signal = signalBits(value);
        if (!signal)
            return std::nullopt;
        // Use the declared row offset even across a copy. A later field
        // read must see the same bits as a direct read of that field.
        const auto part = signal->exact ? selectedBits(expr, value) : std::nullopt;
        if (part) {
            signal->bits = shifted(*part, signal->bits.lo);
        } else if (signal->exact && !signal->stride && expr.kind == EK::ElementSelect && expr.type &&
                   expr.type->isIntegral() && !expr.type->isScalar() && value.type && value.type->hasFixedRange() &&
                   value.type->getFixedRange().width() <= kMaxIndexedRows) {
            signal->count = value.type->getFixedRange().width();
            signal->stride = widthOf(expr);
            signal->bits.hi = signal->bits.lo + signal->stride;
        } else {
            signal->exact = false;
        }
        return signal;
    }
    default:
        return std::nullopt;
    }
}

// The name collectReferencedSignals gives a read: a signal's name, a
// hierarchical reference's path or a struct member's path (`pair.lo`); a
// select takes the name of what it selects from. Empty when it gives none.
std::string referenceName(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
        return std::string(expr.as<slang::ast::NamedValueExpression>().symbol.name);
    case EK::HierarchicalValue:
        return expr.as<slang::ast::HierarchicalValueExpression>().symbol.getHierarchicalPath();
    case EK::MemberAccess: {
        const auto& access = expr.as<slang::ast::MemberAccessExpression>();
        const auto inner = access.value().kind;
        if (inner != EK::NamedValue && inner != EK::HierarchicalValue && inner != EK::MemberAccess)
            return referenceName(access.value());
        auto base = referenceName(access.value());
        return base.empty() ? std::string{} : base + "." + std::string(access.member.name);
    }
    case EK::ElementSelect:
        return referenceName(expr.as<slang::ast::ElementSelectExpression>().value());
    case EK::RangeSelect:
        return referenceName(expr.as<slang::ast::RangeSelectExpression>().value());
    default:
        return {};
    }
}

void collectReads(const slang::ast::Expression& expr, std::vector<SignalBits>& reads);

// A variable index selects data through a mux. Its clock can be different
// from those of the data inputs, including for nested member selects.
void collectIndexReads(const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::MemberAccess) {
        collectIndexReads(expr.as<slang::ast::MemberAccessExpression>().value(), reads);
    } else if (expr.kind == EK::ElementSelect) {
        const auto& select = expr.as<slang::ast::ElementSelectExpression>();
        collectIndexReads(select.value(), reads);
        if (!select.selector().getConstant())
            collectReads(select.selector(), reads);
    } else if (expr.kind == EK::RangeSelect) {
        const auto& select = expr.as<slang::ast::RangeSelectExpression>();
        collectIndexReads(select.value(), reads);
        if (!select.left().getConstant())
            collectReads(select.left(), reads);
    }
}

void appendSignalReads(SignalBits signal, const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    signal.name = referenceName(expr);
    if (!signal.exact || signal.stride)
        collectIndexReads(expr, reads);
    signal.mergeWholeRows();
    for (int64_t i = 1; i < signal.count; ++i) {
        auto& copy = reads.emplace_back(signal);
        copy.bits = shifted(copy.bits, i * signal.stride);
    }
    reads.push_back(std::move(signal));
}

// Every signal `expr` reads and the bits it names.
void collectReads(const slang::ast::Expression& expr, std::vector<SignalBits>& reads) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess:
    case EK::ElementSelect:
    case EK::RangeSelect:
        if (auto signal = signalBits(expr)) {
            appendSignalReads(std::move(*signal), expr, reads);
        } else if (expr.kind == EK::MemberAccess)
            collectReads(expr.as<slang::ast::MemberAccessExpression>().value(), reads);
        else if (expr.kind == EK::ElementSelect) {
            const auto& select = expr.as<slang::ast::ElementSelectExpression>();
            collectReads(select.value(), reads);
            if (!select.selector().getConstant())
                collectReads(select.selector(), reads);
        } else if (expr.kind == EK::RangeSelect) {
            const auto& select = expr.as<slang::ast::RangeSelectExpression>();
            collectReads(select.value(), reads);
            if (!select.left().getConstant())
                collectReads(select.left(), reads);
        }
        return;
    case EK::UnaryOp:
        collectReads(expr.as<slang::ast::UnaryExpression>().operand(), reads);
        return;
    case EK::BinaryOp: {
        const auto& binary = expr.as<slang::ast::BinaryExpression>();
        collectReads(binary.left(), reads);
        collectReads(binary.right(), reads);
        return;
    }
    case EK::ConditionalOp: {
        const auto& conditional = expr.as<slang::ast::ConditionalExpression>();
        for (const auto& condition : conditional.conditions)
            collectReads(*condition.expr, reads);
        collectReads(conditional.left(), reads);
        collectReads(conditional.right(), reads);
        return;
    }
    case EK::Inside: {
        const auto& inside = expr.as<slang::ast::InsideExpression>();
        collectReads(inside.left(), reads);
        for (const auto* range : inside.rangeList())
            collectReads(*range, reads);
        return;
    }
    case EK::ValueRange: {
        const auto& range = expr.as<slang::ast::ValueRangeExpression>();
        collectReads(range.left(), reads);
        collectReads(range.right(), reads);
        return;
    }
    case EK::SimpleAssignmentPattern:
    case EK::StructuredAssignmentPattern:
    case EK::ReplicatedAssignmentPattern:
    case EK::Concatenation:
        for (const auto* operand : positionalOperands(expr))
            if (operand)
                collectReads(*operand, reads);
        return;
    case EK::Replication:
        collectReads(expr.as<slang::ast::ReplicationExpression>().concat(), reads);
        return;
    case EK::Conversion:
        collectReads(expr.as<slang::ast::ConversionExpression>().operand(), reads);
        return;
    case EK::Call: {
        const auto& call = expr.as<slang::ast::CallExpression>();
        const auto task = taskOutputReads(call);
        for (const auto* arg : task ? std::span<const slang::ast::Expression* const>(task->arguments) : callReads(call))
            if (arg)
                collectReads(*arg, reads);
        // No output taskOutputReads follows reads an inout's incoming value.
        if (!task)
            for (const auto* arg : inoutReads(call))
                collectReads(*arg, reads);
        const auto body = reads.size();
        for (const auto& read : subroutineReads(call)) {
            if (task && !task->keeps(*read.expr))
                continue;
            const FixedIndices fixed(read.fixed);
            collectReads(*read.expr, reads);
        }
        for (auto i = body; i < reads.size(); ++i)
            reads[i].in_body = true;
        return;
    }
    default:
        return;
    }
}

// The signals feeding bits `want` of `expr`'s value. Selects, packed struct
// members, concatenations, replications and conversions pass bits on
// unchanged; any other expression reading a signal is logic: it sets
// `logic` and reads every bit it names. A constant feeds nothing.
void feedingBits(const slang::ast::Expression& expr, BitRange want, std::vector<SignalBits>& reads, bool& logic) {
    using EK = slang::ast::ExpressionKind;
    want = intersect(want, {0, widthOf(expr)});
    if (want.empty())
        return;
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess:
    case EK::ElementSelect:
    case EK::RangeSelect:
        if (auto signal = signalBits(expr)) {
            if (signal->exact)
                signal->bits = intersect(shifted(want, signal->bits.lo), signal->bits);
            logic |= !signal->exact || signal->stride != 0;
            appendSignalReads(std::move(*signal), expr, reads);
            return;
        }
        break;
    case EK::SimpleAssignmentPattern:
    case EK::StructuredAssignmentPattern:
    case EK::ReplicatedAssignmentPattern:
    case EK::Concatenation: {
        const auto operands = positionalOperands(expr);
        if (std::any_of(operands.begin(), operands.end(),
                        [](const auto* operand) { return !operand || widthOf(*operand) == kAllBits; }))
            break;
        // In source order; the last operand holds the least significant bits.
        int64_t offset = 0;
        for (const auto* operand : operands)
            offset += widthOf(*operand);
        for (const auto* operand : operands) {
            offset -= widthOf(*operand);
            feedingBits(*operand, shifted(want, -offset), reads, logic);
        }
        return;
    }
    case EK::Replication:
        // Every copy holds all bits of the replicated value.
        feedingBits(expr.as<slang::ast::ReplicationExpression>().concat(), {}, reads, logic);
        return;
    case EK::Conversion: {
        const auto& operand = expr.as<slang::ast::ConversionExpression>().operand();
        const auto width = widthOf(operand);
        if (width == kAllBits || widthOf(expr) == kAllBits)
            break;
        // Bits past the operand's width are a zero or a sign extension.
        feedingBits(operand, want, reads, logic);
        if (want.hi > width && operand.type->isSigned())
            feedingBits(operand, {width - 1, width}, reads, logic);
        return;
    }
    default:
        break;
    }
    const auto before = reads.size();
    collectReads(expr, reads);
    logic |= reads.size() > before;
}

std::vector<BitRange> merged(std::vector<BitRange> ranges) {
    std::sort(ranges.begin(), ranges.end(), [](const BitRange& a, const BitRange& b) { return a.lo < b.lo; });
    std::vector<BitRange> result;
    for (const auto& range : ranges) {
        if (!result.empty() && range.lo <= result.back().hi)
            result.back().hi = std::max(result.back().hi, range.hi);
        else
            result.push_back(range);
    }
    return result;
}

void appendReadNames(const std::vector<SignalBits>& reads, std::vector<std::string>& names) {
    for (const auto& read : reads)
        if (!read.name.empty() && std::find(names.begin(), names.end(), read.name) == names.end())
            names.push_back(read.name);
}

// The bits read of `name` (a signal, or a struct member path
// such as `pair.lo`, counted in the bits of `pair`), merged; every bit when
// they read none under that name.
std::vector<BitRange> readRanges(const std::vector<SignalBits>& reads, const std::string& name) {
    std::vector<BitRange> ranges;
    for (const auto& read : reads)
        if (read.name == name)
            ranges.push_back(read.bits);
    if (ranges.empty())
        return {BitRange{}};
    return merged(std::move(ranges));
}

// The bits of `name` (named as in readRanges) feeding bits `wanted` of the
// value of `values`, the writes of one net, merged: none when it feeds none
// of them, and every bit when `values` read nothing under that name.
std::vector<BitRange> feedRanges(const std::vector<const slang::ast::Expression*>& values, const std::string& name,
                                 const std::vector<BitRange>& wanted) {
    std::vector<SignalBits> reads;
    bool logic = false;
    for (const auto* value : values)
        if (value)
            for (const auto& want : wanted)
                feedingBits(*value, want, reads, logic);
    std::vector<BitRange> ranges;
    for (const auto& read : reads)
        if (read.name == name)
            ranges.push_back(read.bits);
    if (!ranges.empty())
        return merged(std::move(ranges));
    reads.clear();
    for (const auto* value : values)
        if (value)
            collectReads(*value, reads);
    const bool named =
        std::any_of(reads.begin(), reads.end(), [&](const SignalBits& read) { return read.name == name; });
    return named ? std::vector<BitRange>{} : std::vector<BitRange>{BitRange{}};
}

} // namespace

static void collectConnectionNames(const slang::ast::Expression& value, std::vector<std::string>& names) {
    std::vector<SignalBits> reads;
    collectReads(value, reads);
    appendReadNames(reads, names);
}

// ─── Resolution through the elaborated instance hierarchy ───
//
// The name maps above follow a signal through plain port connections,
// single-source aliases and child outputs that are flops (or one alias of a
// flop). A crossing can also pass through logic at a module boundary: an
// expression on an input port (`.i_data(data ^ key)`), an assign with several
// sources in an ancestor, or logic driving a child's output port. When the
// maps find no flop for a signal, resolveThroughHierarchy walks the
// elaborated instances themselves, by declaration (a net of one generate
// block is not a same-named net of another) and by bits.

namespace {

// One driver of some bits of a net or variable of an instance: an assign, a
// write in a combinational always block, a net declaration assignment, a
// child instance's output port, or a flop written in a generate block.
struct Driver {
    BitRange target;          // the bits of the net it drives
    bool exact = true;        // false: a dynamic index picks which of `target`
    int64_t offset = 0;       // where `target` starts in the value driven (an LHS concatenation splits one)
    int64_t width = kAllBits; // the width of the part of the LHS driving `target`
    bool logic = false;       // a compound assignment (`x |= y`) computes its value
    const slang::ast::Expression* target_expr = nullptr; // a dynamic write: its index controls
    const slang::ast::Expression* value = nullptr;       // an assign: the value it writes
    const slang::ast::InstanceSymbol* child = nullptr;   // a child output: the child,
    const slang::ast::ValueSymbol* port = nullptr;       // the port's net or variable inside it,
    std::string child_path;                              // and the child's path below the instance
    // A clocked write in a generate block to a variable declared outside it:
    // the flop's path below the instance (the writing scope, then the name).
    std::string flop_path;
    std::vector<const slang::ast::Expression*> guards;
    const slang::ast::Statement* block = nullptr;
    const slang::ast::Statement* choice = nullptr;
    const slang::ast::Statement* arm = nullptr;
    bool loop = false;
};

// A net's drivers by their lowest bit, and the highest bit any of them up to
// each place reaches: a read of a few bits of a net that a generate loop
// writes bit by bit finds its drivers without scanning every entry's.
struct DriverIndex {
    std::vector<uint32_t> order; // positions in the net's driver list
    std::vector<int64_t> reach;
};

// Facts about one instance that do not depend on its hierarchical path.
struct InstanceFacts {
    std::unordered_map<const slang::ast::Symbol*, std::vector<Driver>> drivers;
    std::unordered_map<const slang::ast::Symbol*, DriverIndex> driver_index;
    // Input port (its net or variable) -> its connection in the instantiating scope.
    std::unordered_map<const slang::ast::Symbol*, const slang::ast::Expression*> inputs;
    // The body and its generate blocks -> path below the instance, and back.
    std::unordered_map<const slang::ast::Scope*, std::string> scope_paths;
    std::unordered_map<std::string, const slang::ast::Scope*> scopes;
};
using InstanceFactsCache = std::unordered_map<const slang::ast::InstanceSymbol*, InstanceFacts>;

// The instance being walked and the one instantiating it.
struct InstanceFrame {
    const slang::ast::InstanceSymbol& inst;
    std::string path;
    const InstanceFrame* parent = nullptr;
};

// Records that `lhs` takes the bits of what `source` drives from `offset`
// up, splitting an LHS concatenation into its operands.
void addDriver(const slang::ast::Expression& lhs, int64_t offset, const Driver& source, InstanceFacts& facts) {
    if (lhs.kind == slang::ast::ExpressionKind::Concatenation) {
        const auto operands = lhs.as<slang::ast::ConcatenationExpression>().operands();
        const bool sized = std::none_of(operands.begin(), operands.end(),
                                        [](const auto* operand) { return !operand || widthOf(*operand) == kAllBits; });
        if (sized)
            for (const auto* operand : operands)
                offset += widthOf(*operand);
        // In source order; the last operand takes the least significant bits.
        for (const auto* operand : operands) {
            if (!operand)
                continue;
            if (sized) {
                offset -= widthOf(*operand);
                addDriver(*operand, offset, source, facts);
            } else {
                // Without every width the split is unknown: each operand may
                // take any bit of the value.
                Driver anywhere = source;
                anywhere.exact = false;
                addDriver(*operand, 0, anywhere, facts);
            }
        }
        return;
    }
    auto target = signalBits(lhs);
    if (!target || !target->symbol)
        return;
    Driver driver = source;
    driver.exact = source.exact && target->exact;
    if (!target->exact || target->stride) {
        driver.target_expr = &lhs;
        driver.logic = true;
    }
    driver.offset = offset;
    driver.width = widthOf(lhs);
    // Only FF writes have no operand bits to project back to each row.
    if (!driver.flop_path.empty())
        target->mergeWholeRows();
    for (int64_t i = 0; i < target->count; ++i) {
        driver.target = shifted(target->bits, i * target->stride);
        facts.drivers[target->symbol].push_back(driver);
    }
}

class DriverCollector : public slang::ast::ASTVisitor<DriverCollector, true, true> {
public:
    explicit DriverCollector(InstanceFacts& facts) : facts_(facts) {}

    void handle(const slang::ast::AssignmentExpression& assign) {
        Driver source;
        source.value = &assign.right();
        source.logic = assign.isCompound();
        addDriver(assign.left(), 0, source, facts_);
    }

private:
    InstanceFacts& facts_;
};

// The combinational drivers and child output connections of `scope` and
// the generate blocks inside it.
void collectScopeFacts(const slang::ast::Scope& scope, const std::string& rel_path, InstanceFacts& facts) {
    using SK = slang::ast::SymbolKind;
    DynamicWriters dynamic(scope);
    facts.scope_paths.emplace(&scope, rel_path);
    facts.scopes.emplace(rel_path, &scope);
    for (const auto& member : instanceMembers(scope)) {
        switch (member.kind) {
        case SK::ContinuousAssign: {
            DriverCollector collector(facts);
            member.as<slang::ast::ContinuousAssignSymbol>().getAssignment().visit(collector);
            break;
        }
        case SK::Net: {
            // A net declaration assignment drives the net continuously.
            const auto& net = member.as<slang::ast::NetSymbol>();
            if (const auto* init = net.getInitializer()) {
                Driver driver;
                driver.target = {0, widthOf(&net.getType())};
                driver.width = driver.target.hi;
                driver.value = init;
                facts.drivers[&net].push_back(std::move(driver));
            }
            break;
        }
        case SK::ProceduralBlock: {
            const auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
            using PK = slang::ast::ProceduralBlockKind;
            const auto& body = block.getBody();
            const bool combinational =
                block.procedureKind == PK::AlwaysComb || block.procedureKind == PK::AlwaysLatch ||
                (block.procedureKind == PK::Always && body.kind == slang::ast::StatementKind::Timed &&
                 levelSensitive(body.as<slang::ast::TimedStatement>().timing));
            if (combinational) {
                std::vector<AssignInfo> writes;
                collectAssignments(body, writes);
                const AssignInfo* last = nullptr;
                for (const auto& write : writes) {
                    // One driver per assignment; a task output has one per value it can take.
                    if (last && write.assignment == last->assignment &&
                        (!write.assignment->isLValueArg() ||
                         (write.value == last->value && write.guards == last->guards)))
                        continue;
                    last = &write;
                    Driver source;
                    // A task's output argument is written with the value the call gives it.
                    source.value = write.assignment->isLValueArg() ? write.value : &write.assignment->right();
                    source.guards = write.guards;
                    if (block.procedureKind == PK::AlwaysComb && !write.assignment->isCompound() &&
                        !write.assignment->isNonBlocking()) {
                        source.block = &body;
                        source.choice = write.outer_choice;
                        source.arm = write.outer_arm;
                        source.loop = write.in_loop;
                    }
                    source.logic = write.assignment->isCompound() || !source.guards.empty();
                    addDriver(write.assignment->left(), 0, source, facts);
                }
            } else if (block.procedureKind == PK::AlwaysFF || block.procedureKind == PK::Always) {
                // Field and slice writers can have a different name from
                // the aggregate read, even in the same scope.
                std::vector<AssignInfo> writes;
                collectAssignments(body, writes);
                const SliceWriters writers(scope, writes);
                for (const auto& write : writes) {
                    if (!write.target || write.lhs_name.empty() ||
                        (rel_path.empty() && write.target->kind == slang::ast::ExpressionKind::NamedValue))
                        continue;
                    Driver driver;
                    driver.flop_path =
                        rel_path + "." + write.lhs_name + writers.suffix(write.lhs_name, *write.target, dynamic);
                    addDriver(*write.target, 0, driver, facts);
                }
            }
            break;
        }
        case SK::Instance: {
            const auto& child = member.as<slang::ast::InstanceSymbol>();
            Driver source;
            source.child = &child;
            source.child_path = rel_path + "." + instanceName(child);
            for (const auto* conn : child.getPortConnections()) {
                if (!conn || conn->port.kind != SK::Port)
                    continue;
                const auto& port = conn->port.as<slang::ast::PortSymbol>();
                if (port.direction != slang::ast::ArgumentDirection::Out || !port.internalSymbol ||
                    !slang::ast::ValueSymbol::isKind(port.internalSymbol->kind))
                    continue;
                const auto* expr = conn->getExpression();
                if (!expr || expr->kind != slang::ast::ExpressionKind::Assignment)
                    continue;
                // slang models an output connection as `net = port`.
                source.port = &port.internalSymbol->as<slang::ast::ValueSymbol>();
                addDriver(expr->as<slang::ast::AssignmentExpression>().left(), 0, source, facts);
            }
            break;
        }
        case SK::GenerateBlock: {
            const auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated)
                break;
            const auto name = gen.getExternalName();
            collectScopeFacts(gen, name.empty() ? rel_path : rel_path + "." + name, facts);
            break;
        }
        case SK::GenerateBlockArray: {
            const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (const auto* entry : array.entries) {
                if (!entry || entry->isUninstantiated)
                    continue;
                collectScopeFacts(*entry, rel_path + "." + generateBlockName(*entry), facts);
            }
            break;
        }
        default:
            break;
        }
    }
}

InstanceFacts collectInstanceFacts(const slang::ast::InstanceSymbol& inst) {
    InstanceFacts facts;
    for (const auto* conn : inst.getPortConnections()) {
        if (!conn || conn->port.kind != slang::ast::SymbolKind::Port)
            continue;
        const auto& port = conn->port.as<slang::ast::PortSymbol>();
        if (port.direction != slang::ast::ArgumentDirection::In || !port.internalSymbol)
            continue;
        if (const auto* expr = conn->getExpression())
            facts.inputs.emplace(port.internalSymbol, expr);
    }
    collectScopeFacts(inst.body, "", facts);
    for (const auto& [symbol, drivers] : facts.drivers) {
        auto& index = facts.driver_index[symbol];
        index.order.resize(drivers.size());
        std::iota(index.order.begin(), index.order.end(), 0u);
        std::ranges::stable_sort(index.order, {}, [&](uint32_t i) { return drivers[i].target.lo; });
        int64_t reach = std::numeric_limits<int64_t>::min();
        for (const auto i : index.order)
            index.reach.push_back(reach = std::max(reach, drivers[i].target.hi));
    }
    return facts;
}

// The drivers of any of `bits`, in the order they were collected.
std::vector<const Driver*> driversOf(const std::vector<Driver>& drivers, const DriverIndex& index,
                                     const BitRange& bits) {
    std::vector<uint32_t> found;
    // Every driver before `i` ends at or below bits.lo.
    for (auto i = size_t(std::ranges::partition_point(index.reach, [&](int64_t hi) { return hi <= bits.lo; }) -
                         index.reach.begin());
         i < index.order.size() && drivers[index.order[i]].target.lo < bits.hi; ++i)
        if (!intersect(bits, drivers[index.order[i]].target).empty())
            found.push_back(index.order[i]);
    std::ranges::sort(found);
    std::vector<const Driver*> active;
    for (const auto i : found)
        active.push_back(&drivers[i]);
    return active;
}

// In extended mode, retain both ends of a route. The output offsets here
// are relative to the signal currently being resolved, never to its caller.
struct Origin {
    FFNode* ff = nullptr;
    const slang::ast::ValueSymbol* port = nullptr;
    BitRange source;
    BitRange output;
    bool positional = true;
    bool control = false;
    bool repeated = false;
    bool inactive = false;
    std::string_view operation;
};

struct Projection {
    BitRange output{};
    bool positional = false;
    bool control = false;
    std::string_view operation{};
    bool inactive = false;
    bool splitRows = false;
};

// Keep the regular graph intact while resolving bit routes. Removing a
// read during traversal changes memoization on cycles. Instead, record
// which paths a constant blocked and prune only proven dead edges at the end.
const slang::ast::Expression* maskedOperand(const slang::ast::BinaryExpression& op, BitRange want,
                                            std::vector<BitRange>& live) {
    using namespace slang::ast;
    if (op.op != BinaryOperator::BinaryAnd && op.op != BinaryOperator::BinaryOr)
        return nullptr;
    for (const auto* arg : {&op.left(), &op.right()}) {
        const auto* unary = arg->as_if<UnaryExpression>();
        const bool inverted = unary && unary->op == UnaryOperator::BitwiseNot;
        const auto& value = inverted ? unary->operand() : *arg;
        const auto* fixed = value.getConstant();
        if (const auto* ref = value.as_if<ValueExpressionBase>(); ref && ref->symbol.kind == SymbolKind::Parameter)
            fixed = &ref->symbol.as<ParameterSymbol>().getValue();
        const auto* literal = value.as_if<IntegerLiteral>();
        if (!literal && (!fixed || !fixed->isInteger()))
            continue;
        const auto bits = literal ? literal->getValue() : fixed->integer();
        if (bits.hasUnknown() || bits.getBitWidth() != widthOf(op))
            continue;
        const auto* operand = arg == &op.left() ? &op.right() : &op.left();
        const bool pass = (op.op == BinaryOperator::BinaryAnd) != inverted;
        const auto ones = bits.countOnes();
        if (ones == (pass ? 0u : bits.getBitWidth()))
            return operand;
        // Avoid expanding a huge alternating mask into one route per live bit.
        constexpr int64_t maxMaskBits = 4096;
        if (ones == (pass ? bits.getBitWidth() : 0u) || want.hi - want.lo > maxMaskBits)
            return nullptr;
        for (auto i = want.lo; i < want.hi; ++i) {
            if (bool(bits[int32_t(i)]) != pass)
                continue;
            if (live.empty() || live.back().hi != i)
                live.push_back({i, i + 1});
            else
                ++live.back().hi;
        }
        return operand;
    }
    return nullptr;
}

// Carry a destination slice through each expression to the reads that
// contribute to it. Arithmetic and reductions may mix all operand bits.
using ReadSink = std::function<void(SignalBits, Projection)>;
void routeReads(const slang::ast::Expression& expr, BitRange want, Projection via, const ReadSink& push) {
    using namespace slang::ast;
    using EK = ExpressionKind;
    const auto selected = intersect(want, {0, widthOf(expr)});
    if (selected.empty())
        return;
    if (via.positional)
        via.output = shifted(selected, via.output.lo - want.lo);
    want = selected;
    auto blocked = [&](const Expression& inactive) {
        std::vector<SignalBits> reads;
        collectReads(inactive, reads);
        for (auto& read : reads)
            push(std::move(read), {via.output, false, false, {}, true});
    };
    if (auto signal = signalBits(expr)) {
        signal->name = referenceName(expr);
        if (signal->exact)
            signal->bits = intersect(shifted(want, signal->bits.lo), signal->bits);
        if (!signal->exact || signal->stride) {
            std::vector<SignalBits> indices;
            collectIndexReads(expr, indices);
            for (auto& index : indices)
                push(std::move(index), {via.output, false, true, "index"});
            via.positional &= signal->exact;
            if (!via.splitRows)
                signal->mergeWholeRows();
            for (int64_t row = 1; row < signal->count; ++row) {
                auto copy = *signal;
                copy.bits = shifted(copy.bits, row * signal->stride);
                push(std::move(copy), via);
            }
        }
        push(std::move(*signal), via);
        return;
    }
    switch (expr.kind) {
    case EK::ConditionalOp: {
        const auto& mux = expr.as<ConditionalExpression>();
        if (const auto* chosen = mux.knownSide()) {
            blocked(chosen == &mux.left() ? mux.right() : mux.left());
            routeReads(*chosen, want, via, push);
            return;
        }
        for (const auto& c : mux.conditions)
            routeReads(*c.expr, {}, {via.output, false, true, "?:"}, push);
        via.operation = "?:";
        routeReads(mux.left(), want, via, push);
        routeReads(mux.right(), want, via, push);
        return;
    }
    case EK::BinaryOp: {
        const auto& op = expr.as<BinaryExpression>();
        if (via.operation.empty())
            via.operation = OpInfo::getText(op.op);
        std::vector<BitRange> live;
        if (const auto* masked = maskedOperand(op, want, live)) {
            blocked(*masked);
            for (const auto range : live) {
                auto part = via;
                if (part.positional)
                    part.output = shifted(range, via.output.lo - want.lo);
                routeReads(*masked, range, part, push);
            }
            return;
        }
        if (!OpInfo::isBitwise(op.op)) {
            via.positional = false;
            want = {};
        }
        routeReads(op.left(), want, via, push);
        routeReads(op.right(), want, via, push);
        return;
    }
    case EK::UnaryOp: {
        const auto& op = expr.as<UnaryExpression>();
        if (via.operation.empty()) {
            switch (op.op) {
            case UnaryOperator::BitwiseAnd:
                via.operation = "&";
                break;
            case UnaryOperator::BitwiseOr:
                via.operation = "|";
                break;
            case UnaryOperator::BitwiseXor:
                via.operation = "^";
                break;
            case UnaryOperator::BitwiseNand:
                via.operation = "~&";
                break;
            case UnaryOperator::BitwiseNor:
                via.operation = "~|";
                break;
            case UnaryOperator::BitwiseXnor:
                via.operation = "~^";
                break;
            case UnaryOperator::LogicalNot:
                via.operation = "!";
                break;
            default:
                break;
            }
        }
        if (op.op != UnaryOperator::BitwiseNot) {
            via.positional = false;
            want = {};
        }
        routeReads(op.operand(), want, via, push);
        return;
    }
    case EK::SimpleAssignmentPattern:
    case EK::StructuredAssignmentPattern:
    case EK::ReplicatedAssignmentPattern:
    case EK::Concatenation: {
        const auto operands = positionalOperands(expr);
        if (std::any_of(operands.begin(), operands.end(),
                        [](const auto* op) { return !op || widthOf(*op) == kAllBits; }))
            break;
        int64_t offset = widthOf(expr);
        if (offset == kAllBits)
            break;
        for (const auto* op : operands) {
            offset -= widthOf(*op);
            routeReads(*op, shifted(want, -offset), via, push);
        }
        return;
    }
    case EK::Conversion: {
        const auto& value = expr.as<ConversionExpression>().operand();
        routeReads(value, want, via, push);
        auto width = widthOf(value);
        if (want.hi > width && width && value.type->isSigned()) {
            if (via.positional)
                via.output.lo += std::max<int64_t>(0, width - want.lo);
            via.positional = false;
            routeReads(value, {width - 1, width}, via, push);
        }
        return;
    }
    case EK::Replication: {
        const auto& value = expr.as<ReplicationExpression>().concat();
        const auto width = widthOf(value);
        if (width > 0 && width != kAllBits && want.hi / width - want.lo / width <= kMaxIndexedRows) {
            for (auto offset = want.lo / width * width; offset < want.hi; offset += width)
                routeReads(value, shifted(want, -offset), via, push);
            return;
        }
        break;
    }
    default:
        break;
    }
    std::vector<SignalBits> reads;
    collectReads(expr, reads);
    via.positional = false;
    for (auto& read : reads)
        push(std::move(read), via);
}

// Logic: an operator, or a user function that does more than return a
// signal or a select of one (a module signal, or an argument that is no
// logic itself), as the same value written in place would be.
bool computedValue(const slang::ast::Expression& expr, int depth = 0) {
    using namespace slang::ast;
    using EK = ExpressionKind;
    const auto& value = expr.unwrapImplicitConversions();
    if (value.kind != EK::Call)
        return value.kind == EK::UnaryOp || value.kind == EK::BinaryOp || value.kind == EK::Inside;
    const auto& call = value.as<CallExpression>();
    if (call.isSystemCall())
        return false;
    const auto* sub = std::get<0>(call.subroutine);
    // A function's value is its return value; a task's, its one output.
    const ValueSymbol* target = sub ? sub->returnValVar : nullptr;
    if (sub && !target) {
        std::vector<const ValueSymbol*> outputs;
        for (const auto* formal : sub->getArguments())
            if (formal->direction == ArgumentDirection::Out)
                outputs.push_back(formal);
        if (outputs.size() == 1)
            target = outputs.front();
    }
    const auto* result = target && depth < 8 ? subroutineResult(*sub, *target) : nullptr;
    if (!result || computedValue(*result, depth + 1))
        return true;
    const auto* root = &result->unwrapImplicitConversions();
    while (true) {
        if (const auto* member = root->as_if<MemberAccessExpression>())
            root = &member->value();
        else if (const auto* element = root->as_if<ElementSelectExpression>())
            root = &element->value();
        else if (const auto* range = root->as_if<RangeSelectExpression>())
            root = &range->value();
        else
            break;
    }
    const auto* ref = root->as_if<NamedValueExpression>();
    if (!ref)
        return false;
    const auto formals = sub->getArguments();
    for (size_t i = 0; i < formals.size() && i < call.arguments().size(); ++i)
        if (&ref->symbol == formals[i])
            return !call.arguments()[i] || computedValue(*call.arguments()[i], depth + 1);
    // A local holds what the body computed into it.
    for (const auto* scope = ref->symbol.getParentScope(); scope; scope = scope->asSymbol().getParentScope())
        if (&scope->asSymbol() == sub)
            return true;
    return false;
}

struct BlockValue {
    std::vector<SignalBits> reads;
    std::vector<std::string> data;
    bool computed = false;
};
struct LocalValue {
    std::vector<std::pair<SignalBits, Projection>> routes;
    bool computed = false;
};
using LocalValues = std::unordered_map<const slang::ast::ValueSymbol*, LocalValue>;

// Snapshot each blocking assignment before the next one can replace its
// operands. A later field read sees only routes into the selected bits.
void expandLocal(const LocalValue& local, BitRange bits, Projection via, const ReadSink& push) {
    for (const auto& [source, route] : local.routes) {
        const auto overlap = intersect(bits, route.output);
        if (overlap.empty())
            continue;
        auto read = source;
        if (route.positional)
            read.bits = shifted(overlap, source.bits.lo - route.output.lo);
        auto part = via;
        if (via.positional)
            part.output = shifted(overlap, via.output.lo - bits.lo);
        part.positional &= route.positional;
        part.control |= route.control;
        if (part.operation.empty())
            part.operation = route.operation;
        push(std::move(read), part);
    }
}

LocalValue captureLocal(const slang::ast::Expression& expr, const LocalValues& locals) {
    LocalValue result;
    result.computed = computedValue(expr);
    auto save = [&](SignalBits read, Projection via) {
        if (!via.inactive)
            result.routes.emplace_back(std::move(read), via);
    };
    routeReads(expr, {}, {{0, widthOf(expr)}, true}, [&](SignalBits read, Projection via) {
        if (const auto it = locals.find(read.symbol); it != locals.end()) {
            result.computed |= it->second.computed;
            expandLocal(it->second, read.bits, via, save);
        } else
            save(std::move(read), via);
    });
    return result;
}

BlockValue connectionReads(const AssignInfo& assign, const LocalValues& locals) {
    BlockValue value;
    // A task call standing for an output reads only what reaches that output.
    const CallOutputScope output(assign.assignment && assign.assignment->isLValueArg() ? assign.assignment : nullptr);
    if (assign.value) {
        collectReads(*assign.value, value.reads);
        value.computed = computedValue(*assign.value);
    }
    if (assign.target)
        collectIndexReads(*assign.target, value.reads);
    for (const auto* guard : assign.guards)
        collectReads(*guard, value.reads);
    // A task output's value can read the task body's module signals: look
    // each up where the task is declared.
    if (assign.assignment && assign.assignment->isLValueArg())
        for (auto& read : value.reads)
            read.in_body = true;
    value.data = assign.rhs_signals;
    if (!locals.empty()) {
        std::vector<SignalBits> expanded;
        for (const auto& read : value.reads) {
            const auto it = locals.find(read.symbol);
            if (it == locals.end()) {
                expanded.push_back(read);
                continue;
            }
            const auto& input = it->second;
            const bool data =
                std::find(assign.rhs_signals.begin(), assign.rhs_signals.end(), read.name) != assign.rhs_signals.end();
            if (data) {
                std::erase(value.data, read.name);
                value.computed |= input.computed;
            }
            expandLocal(input, read.bits, {read.bits, true}, [&](SignalBits source, Projection via) {
                if (data && !via.control && !source.name.empty() &&
                    std::find(value.data.begin(), value.data.end(), source.name) == value.data.end())
                    value.data.push_back(source.name);
                expanded.push_back(std::move(source));
            });
        }
        value.reads = std::move(expanded);
    }
    return value;
}

struct Feed {
    bool incomplete = false;
    std::vector<Origin> origins;
    std::vector<FFNode*> flops;
    bool logic = false;

    // Only completed entries in the bit-tracing memo can lend their
    // storage. They are immutable and live until the walk finishes.
    const std::vector<Origin>* shared = nullptr;
    const std::vector<Origin>& routes() const { return shared ? *shared : origins; }
};

// Merge duplicate dependencies once per net. A linear search per path
// makes every large mux tree quadratic, even through transparent aliases.
void coalesce(Feed& feed) {
    auto& paths = feed.origins;
    if (paths.size() < 2)
        return;
    struct Key {
        FFNode* ff;
        const slang::ast::ValueSymbol* port;
        int64_t srcLo, srcHi, dstLo, dstHi;
        bool control, positional, inactive;
        auto operator<=>(const Key&) const = default;
    };
    auto key = [](const Origin& o) {
        return Key{o.ff,        o.port,    o.source.lo,  o.source.hi, o.output.lo,
                   o.output.hi, o.control, o.positional, o.inactive};
    };
    std::stable_sort(paths.begin(), paths.end(), [&](const auto& l, const auto& r) {
        // Most comparisons in large muxes involve different source flops.
        if (l.ff != r.ff)
            return std::less{}(l.ff, r.ff);
        return key(l) < key(r);
    });
    size_t count = 0;
    for (const auto& origin : paths) {
        if (count && key(paths[count - 1]) == key(origin)) {
            auto& prior = paths[count - 1];
            prior.repeated = true;
            // Equal routes can reach both a guard and an index. Preserve
            // mux evidence and choose a stable witness across sort orders.
            auto rank = [](std::string_view op) { return std::tuple{op != "if" && op != "?:", op.empty(), op}; };
            if (origin.operation != prior.operation && rank(origin.operation) < rank(prior.operation))
                prior.operation = origin.operation;
        } else
            paths[count++] = origin;
    }
    paths.resize(count);
}

void project(Feed& into, const Feed& from, BitRange input, const Projection& via, bool soleCachedInput = false) {
    assert(!into.shared);
    into.incomplete |= from.incomplete;
    const auto& routes = from.routes();
    // A pathological expression can produce a Cartesian product of slices.
    // Bound only supplemental bit evidence, never the regular FF graph.
    constexpr size_t maxOrigins = 4096;
    if (into.origins.size() + routes.size() > maxOrigins) {
        into.incomplete = true;
        return;
    }
    // A sole, unmodified input can reuse even a large mux cone.
    // Partial overlaps and shifts still need per-origin projection.
    if (soleCachedInput && into.origins.empty() && via.positional && !via.control && !via.inactive &&
        via.operation.empty() && input.lo == via.output.lo && std::ranges::all_of(routes, [&](const Origin& o) {
            return !o.output.empty() && input.lo <= o.output.lo && o.output.hi <= input.hi;
        })) {
        into.shared = &routes;
        return;
    }
    if (into.origins.empty())
        into.origins.reserve(routes.size());
    for (auto origin : routes) {
        const auto overlap = intersect(origin.output, input);
        if (overlap.empty())
            continue;
        if (origin.positional)
            origin.source = shifted(overlap, origin.source.lo - origin.output.lo);
        origin.output = via.positional ? shifted(overlap, via.output.lo - input.lo) : via.output;
        origin.positional &= via.positional;
        origin.control |= via.control;
        origin.inactive |= via.inactive;
        if (!via.operation.empty())
            origin.operation = via.operation;
        into.origins.push_back(origin);
    }
}

// Adds what feeds a signal reached on the way, `through_logic` when logic
// lies between the two.
void addFeed(Feed& into, const Feed& from, bool through_logic) {
    if (from.flops.empty())
        return;
    into.logic |= through_logic || from.logic;
    // A transparent alias inherits an already deduplicated list.
    if (into.flops.empty()) {
        into.flops = from.flops;
        return;
    }
    for (auto* ff : from.flops)
        if (std::find(into.flops.begin(), into.flops.end(), ff) == into.flops.end())
            into.flops.push_back(ff);
}

struct PortUse {
    BitRange bits;
    FFNode* ff;
};
struct Boundary {
    std::string path;
    bool input = false;
    int64_t width = 1;
    std::vector<PortUse> uses;
};

// A resolution, kept for the rest of the run once final.
struct WalkEntry {
    Feed feed;
    size_t depth = 0;
    bool done = false;
};
using WalkMemo = std::unordered_map<std::string, WalkEntry>;

struct ExtendedWalk {
    std::vector<PortSummary>* summary;
    const ClockDatabase* clocks;
    std::set<std::string> incomplete;
    std::unordered_set<size_t> masked, unmapped;
    WalkMemo memo;
    std::unordered_map<const slang::ast::ValueSymbol*, Boundary> ports;
};

thread_local ExtendedWalk* g_extended = nullptr;
thread_local const InstanceFrame* g_instance_frame = nullptr;
thread_local InstanceFactsCache* g_instance_facts = nullptr;
thread_local WalkMemo* g_walk_memo = nullptr;

// A memory port can select requests from several clients. Only the
// selected write request can supply the write address and data. Derive
// constraints per assignment so a read or a second write stays independent.
struct WriteConditions {
    using Expr = slang::ast::Expression;
    using Symbol = slang::ast::ValueSymbol;
    using Stmt = slang::ast::Statement;
    static constexpr size_t maxAlternatives = 8;
    InstanceFactsCache& cache;
    const InstanceFrame& root;
    const size_t alternative;
    size_t alternatives = 1;
    bool feasible = true;
    std::unordered_set<const Symbol*> high{};
    std::map<std::pair<std::string, const Stmt*>, const Stmt*> arms{};
    std::map<std::pair<std::string, const Driver*>, std::vector<BitRange>> blockedRows{};
    int budget = 2048;

    bool needed(const AssignInfo& assign, const std::vector<SignalBits>& reads) const {
        if (!arms.empty() || !blockedRows.empty())
            return true;
        if (high.empty())
            return false;
        for (auto* guard : assign.guards)
            if (simplify(*guard))
                return true;
        const auto it = cache.find(&root.inst);
        if (it == cache.end())
            return false;
        for (const auto& read : reads) {
            const auto drivers = it->second.drivers.find(read.symbol);
            if (drivers != it->second.drivers.end())
                for (const auto& d : drivers->second)
                    if (d.value && simplify(*d.value))
                        return true;
        }
        return false;
    }

    void require(const Expr& expr) {
        using namespace slang::ast;
        if (const auto* op = expr.as_if<BinaryExpression>(); op && op->op == BinaryOperator::LogicalAnd) {
            require(op->left());
            require(op->right());
        } else if (widthOf(expr) == 1) {
            if (const auto* ref = expr.as_if<NamedValueExpression>())
                high.insert(&ref->symbol);
            if (zero(root, expr, 0, 0, true))
                feasible = false;
        }
    }

    // Follow a single bit through exact connections. Unknowns, dynamic
    // drivers and depth limits prove nothing.
    bool zero(const InstanceFrame& frame, const Expr& expr, int64_t bit, int depth, bool required) {
        using namespace slang::ast;
        if (depth > 64 || --budget < 0 || bit < 0 || bit >= widthOf(expr))
            return false;
        if (const auto* fixed = expr.getConstant(); fixed && fixed->isInteger())
            return fixed->integer()[int32_t(bit)].value == 0;
        if (const auto* lit = expr.as_if<IntegerLiteral>())
            return lit->getValue()[int32_t(bit)].value == 0;
        if (const auto* lit = expr.as_if<UnbasedUnsizedIntegerLiteral>())
            return lit->getLiteralValue().value == 0;
        if (const auto* cast = expr.as_if<ConversionExpression>();
            cast && expr.type->isIntegral() && cast->operand().type->isIntegral())
            return zero(frame, cast->operand(), bit, depth + 1, required);
        if (const auto* concat = expr.as_if<ConcatenationExpression>()) {
            auto offset = widthOf(expr);
            for (const auto* part : concat->operands()) {
                if (widthOf(*part) == kAllBits)
                    return false;
                offset -= widthOf(*part);
                if (bit >= offset)
                    return zero(frame, *part, bit - offset, depth + 1, required);
            }
        }
        const auto sig = signalBits(expr);
        return sig && sig->symbol && sig->exact && !sig->stride &&
               zeroBit(frame, *sig->symbol, sig->bits.lo + bit, depth + 1, required);
    }

    // The final value of a priority grant does not constrain an earlier
    // value sampled by another assignment within the same block.
    static bool readsIntermediate(const Stmt& block, const Symbol& symbol) {
        std::vector<AssignInfo> writes;
        collectAssignments(block, writes);
        bool overwritten = false;
        for (auto it = writes.rbegin(); it != writes.rend(); ++it) {
            const auto target = signalBits(*it->target);
            overwritten |= target && target->symbol == &symbol;
            if (!overwritten && !it->in_loop)
                continue;
            if (std::ranges::any_of(connectionReads(*it, {}).reads,
                                    [&](const SignalBits& r) { return r.symbol == &symbol; }))
                return true;
        }
        return false;
    }

    bool zeroBit(const InstanceFrame& frame, const Symbol& symbol, int64_t bit, int depth, bool required) {
        if (depth > 64 || --budget < 0)
            return false;
        if (!cache.contains(&frame.inst))
            cache.emplace(&frame.inst, collectInstanceFacts(frame.inst));
        const auto& facts = cache.at(&frame.inst);
        const auto found = facts.drivers.find(&symbol);
        if (found == facts.drivers.end()) {
            const auto input = facts.inputs.find(&symbol);
            return frame.parent && input != facts.inputs.end() &&
                   zero(*frame.parent, *input->second, bit, depth + 1, required);
        }
        const auto unique = std::ranges::count_if(found->second, [&](const Driver& d) {
                                return bit >= d.target.lo && bit < d.target.hi;
                            }) == 1;
        std::vector<const Driver*> candidates;
        const Stmt* block = nullptr;
        bool defaultZero = false;
        for (const auto& d : found->second) {
            if (bit < d.target.lo || bit >= d.target.hi)
                continue;
            if (!d.exact || d.target_expr || !d.flop_path.empty() || (d.logic && !d.block))
                return false;
            const auto lane = bit - d.target.lo + d.offset;
            if (d.child) {
                const InstanceFrame child{*d.child, frame.path + d.child_path, &frame};
                return unique && zeroBit(child, *d.port, lane, depth + 1, required);
            }
            if (!d.value)
                return false;
            if (unique && !d.choice && !d.loop)
                return zero(frame, *d.value, lane, depth + 1, required);
            if (!d.block || (block && block != d.block) || (!block && readsIntermediate(*d.block, symbol)))
                return false;
            block = d.block;
            if (zero(frame, *d.value, lane, depth + 1, false)) {
                defaultZero |= !d.choice && !d.loop;
            } else {
                if (!required || !d.choice || candidates.size() >= maxAlternatives)
                    return false;
                const auto selected = arms.find({frame.path, d.choice});
                if (d.loop || selected == arms.end() || selected->second == d.arm)
                    candidates.push_back(&d);
            }
        }
        if (!defaultZero)
            return false;
        if (candidates.empty())
            return true;
        // Enumerate one mutually exclusive choice per write. Independent
        // or repeated decisions retain all their dependencies.
        const auto* live = candidates.front();
        if (candidates.size() > 1) {
            if (alternatives != 1 ||
                std::ranges::any_of(candidates, [&](const Driver* d) { return d->loop || d->choice != live->choice; }))
                return false;
            alternatives = candidates.size();
            live = candidates.at(alternative);
        }
        const auto lane = bit - live->target.lo + live->offset;
        if (!live->loop) {
            arms.emplace(std::make_pair(frame.path, live->choice), live->arm);
            return zero(frame, *live->value, lane, depth + 1, true);
        } else {
            // A priority loop copies a packed request as a unit. A row
            // with a zero write bit cannot win a write. Keep every grant.
            const auto row = signalBits(live->value->unwrapImplicitConversions());
            if (row && row->symbol && row->stride && row->exact && row->stride == live->width &&
                row->bits.hi - row->bits.lo == row->stride && lane < row->stride) {
                for (int64_t i = 0; i < row->count; ++i) {
                    auto bits = shifted(row->bits, i * row->stride);
                    if (zeroBit(frame, *row->symbol, bits.lo + lane, depth + 1, false))
                        blockedRows[{frame.path, live}].push_back(bits);
                }
            }
        }
        return false;
    }

    bool excluded(const InstanceFrame& frame, const Driver& driver, const std::vector<Driver>& drivers) const {
        if (!driver.choice || driver.loop)
            return false;
        const auto selected = arms.find({frame.path, driver.choice});
        // Without a default this may be a latch holding an earlier value.
        return selected != arms.end() && selected->second != driver.arm &&
               std::ranges::any_of(drivers, [&](const Driver& d) {
                   return d.block == driver.block && !d.choice && !d.loop && d.exact &&
                          d.target.lo <= driver.target.lo && d.target.hi >= driver.target.hi;
               });
    }

    // An asserted guard is already traced separately as a control.
    const Expr* simplify(const Expr& expr) const {
        using namespace slang::ast;
        auto asserted = [&](const Expr& arg) {
            const auto* ref = arg.as_if<NamedValueExpression>();
            return ref && high.contains(&ref->symbol);
        };
        if (const auto* mux = expr.as_if<ConditionalExpression>(); mux && mux->conditions.size() == 1 &&
                                                                   !mux->conditions.front().pattern &&
                                                                   asserted(*mux->conditions.front().expr))
            return &mux->left();
        if (const auto* op = expr.as_if<BinaryExpression>(); op && op->op == BinaryOperator::LogicalOr) {
            if (asserted(op->left()))
                return &op->left();
            if (asserted(op->right()))
                return &op->right();
        }
        return nullptr;
    }
};

// Resolves signals through the instance hierarchy, depth first on a stack of
// its own, so a long chain of assigns does not deepen the call stack. Each
// (instance, signal, bits) is resolved once per run and kept, except while
// it lies on a combinational loop through a signal still being resolved
// (Tarjan-style: only the loop's first signal is kept). A resolution stops
// taking up new signals after kMaxExpansions; what it found before is kept
// as final.
class HierarchyWalk {
public:
    HierarchyWalk(const std::unordered_map<std::string, FFNode*>& output_map, WalkMemo& memo, InstanceFactsCache& facts,
                  const WriteConditions* write = nullptr)
        : output_map_(output_map), memo_(memo), facts_(facts), write_(write) {}

    // Bits `bits` of `name` as read in `scope` (a generate path, empty for
    // the body) of `frame`'s instance. A struct member's path (`pair.lo`,
    // with `bits` counted in `pair`) starts at a signal of the scope; any
    // other name with a dot is a hierarchical reference, naming its flop.
    Feed resolveName(const InstanceFrame& frame, const std::string& scope, const std::string& name,
                     const BitRange& bits) {
        const auto dot = name.find('.');
        if (const auto* symbol = lookup(frame, scope, name.substr(0, dot)))
            return resolve(frame, SignalBits{symbol, {}, bits});
        Feed feed;
        if (dot != std::string::npos)
            if (auto it = output_map_.find(name); it != output_map_.end())
                feed.flops.push_back(it->second);
        return feed;
    }

    Feed trace(const InstanceFrame& frame, const SignalBits& signal) { return resolve(frame, signal); }

    // Inspect both the excluded and surviving routes. A loop (for example
    // a prefix arbiter) can prevent exact bit projection, but reachability
    // only needs to visit each signal slice once per state.
    std::unordered_set<FFNode*> excludedSources(const AssignInfo& assign) {
        std::vector<Pending> todo;
        auto push = [&](SignalBits read, Projection via) {
            todo.push_back({&write_->root, std::move(read), false, via});
        };
        routeReads(*assign.value, {}, {}, push);
        std::vector<SignalBits> indices;
        collectIndexReads(*assign.target, indices);
        for (auto& index : indices)
            push(std::move(index), {});
        for (const auto* guard : assign.guards) {
            const auto* selected = write_->simplify(*guard);
            routeReads(*guard, {}, {.inactive = selected != nullptr}, push);
            if (selected)
                routeReads(*selected, {}, {}, push);
        }
        std::unordered_set<std::string> visited;
        std::unordered_set<FFNode*> blocked, live;
        while (!todo.empty()) {
            auto here = std::move(todo.back());
            todo.pop_back();
            auto key = keyOf(*here.frame, here.signal);
            key += here.via.inactive ? '0' : '1';
            if (!visited.insert(std::move(key)).second)
                continue;
            if (visited.size() > 4096)
                return {};
            Task task;
            expand(*here.frame, here.signal, task);
            for (const auto& origin : task.feed.origins)
                if (origin.ff)
                    (here.via.inactive ? blocked : live).insert(origin.ff);
            for (auto& step : task.pending) {
                step.via.inactive |= here.via.inactive;
                todo.push_back(std::move(step));
            }
        }
        for (auto* ff : live)
            blocked.erase(ff);
        return blocked;
    }

private:
    static constexpr size_t kMaxExpansions = 100000;
    static constexpr size_t kNoLoop = std::numeric_limits<size_t>::max();

    // A signal to resolve for the one being resolved, and whether logic lies
    // between the two.
    struct Pending {
        const InstanceFrame* frame;
        SignalBits signal;
        bool logic = false;
        Projection via;
    };

    // A signal being resolved: what it found so far and what is left.
    struct Task {
        std::string key;
        Feed feed;
        std::vector<Pending> pending;
        size_t next = 0;
        size_t low = kNoLoop; // the lowest depth of a signal still being resolved that it reaches
    };

    const InstanceFacts& factsOf(const slang::ast::InstanceSymbol& inst) {
        auto it = facts_.find(&inst);
        if (it == facts_.end())
            it = facts_.emplace(&inst, collectInstanceFacts(inst)).first;
        return it->second;
    }

    // The net or variable `name` names in `scope` of `frame`'s instance or a
    // scope enclosing it there; null for anything else.
    const slang::ast::ValueSymbol* lookup(const InstanceFrame& frame, const std::string& scope,
                                          const std::string& name) {
        const auto& facts = factsOf(frame.inst);
        for (std::string at = scope;;) {
            if (const auto it = facts.scopes.find(at); it != facts.scopes.end()) {
                if (const auto* symbol = it->second->find(name)) {
                    if (symbol->kind == slang::ast::SymbolKind::Port)
                        symbol = symbol->as<slang::ast::PortSymbol>().internalSymbol;
                    if (!symbol || !slang::ast::ValueSymbol::isKind(symbol->kind))
                        return nullptr;
                    return &symbol->as<slang::ast::ValueSymbol>();
                }
            }
            if (at.empty())
                return nullptr;
            at.erase(at.rfind('.'));
        }
    }

    static std::string keyOf(const InstanceFrame& frame, const SignalBits& signal) {
        std::string key = frame.path;
        key += '\n';
        key += signal.symbol ? std::to_string(reinterpret_cast<std::uintptr_t>(signal.symbol)) : signal.path;
        key += '\n';
        key += std::to_string(signal.bits.lo);
        key += ':';
        key += std::to_string(signal.bits.hi);
        return key;
    }

    static void acceptRoutes(Feed& into, const Feed& cached, const std::deque<Task>& stack) {
        if (stack.empty()) {
            into.incomplete = cached.incomplete;
            into.shared = &cached.routes();
            return;
        }
        const auto& parent = stack.back();
        const auto& step = parent.pending[parent.next - 1];
        project(into, cached, step.signal.bits, step.via, parent.pending.size() == 1);
    }

    Feed resolve(const InstanceFrame& frame, const SignalBits& signal) {
        Feed result;
        size_t result_low = kNoLoop;
        std::deque<Task> stack; // growing it keeps references to its tasks
        visit(Pending{&frame, signal}, result, result_low, stack);
        while (!stack.empty()) {
            auto& task = stack.back();
            if (task.next < task.pending.size()) {
                const auto pending = task.pending[task.next++];
                visit(pending, task.feed, task.low, stack);
                continue;
            }
            const size_t depth = stack.size() - 1;
            Task done = std::move(task);
            stack.pop_back();
            Feed& into = stack.empty() ? result : stack.back().feed;
            size_t& into_low = stack.empty() ? result_low : stack.back().low;
            if (tracing()) {
                done.feed.incomplete |= done.low < depth;
                if (done.pending.size() > 1)
                    coalesce(done.feed);
            }
            if (const auto entry = memo_.find(done.key); tracing() || done.low >= depth) {
                entry->second.feed = done.feed;
                entry->second.done = true;
                if (tracing()) {
                    acceptRoutes(into, entry->second.feed, stack);
                    continue;
                }
            } else {
                // On a loop through a signal below it on the stack: resolved
                // anew when reached again.
                memo_.erase(entry);
                into_low = std::min(into_low, done.low);
            }
            const bool logic = !stack.empty() && stack.back().pending[stack.back().next - 1].logic;
            addFeed(into, done.feed, logic);
        }
        return result;
    }

    // Takes up `pending` for the signal whose feed is `into`: a kept
    // resolution, a loop back to a signal still being resolved, or a new
    // task on the stack.
    void visit(const Pending& pending, Feed& into, size_t& into_low, std::deque<Task>& stack) {
        auto key = keyOf(*pending.frame, pending.signal);
        if (const auto found = memo_.find(key); found != memo_.end()) {
            if (found->second.done) {
                if (tracing())
                    acceptRoutes(into, found->second.feed, stack);
                else
                    addFeed(into, found->second.feed, pending.logic);
            } else {
                into.incomplete = true;
                into_low = std::min(into_low, found->second.depth);
            }
            return;
        }
        if (expansions_ >= kMaxExpansions) {
            into.incomplete = true;
            return;
        }
        ++expansions_;
        memo_[key].depth = stack.size();
        Task task;
        task.key = std::move(key);
        expand(*pending.frame, pending.signal, task);
        stack.push_back(std::move(task));
    }

    bool tracing() const { return g_extended && &memo_ == &g_extended->memo; }

    void addFlop(Feed& feed, FFNode* ff, BitRange bits, int64_t base = 0) {
        if (tracing())
            feed.origins.push_back({ff, nullptr, shifted(bits, -base), bits});
        else if (std::find(feed.flops.begin(), feed.flops.end(), ff) == feed.flops.end())
            feed.flops.push_back(ff);
    }

    // The flop `signal` is, or the signals feeding it.
    void expand(const InstanceFrame& frame, const SignalBits& signal, Task& task) {
        if (!signal.symbol) {
            if (auto it = output_map_.find(signal.path); it != output_map_.end())
                addFlop(task.feed, it->second, signal.bits);
            return;
        }
        const auto& symbol = *signal.symbol;
        const auto& facts = factsOf(frame.inst);
        // The generate scope declaring the signal; none: not of this instance.
        auto declared = facts.scope_paths.end();
        for (const auto* scope = symbol.getParentScope(); scope && declared == facts.scope_paths.end();
             scope = scope->asSymbol().getParentScope())
            declared = facts.scope_paths.find(scope);
        if (declared == facts.scope_paths.end())
            return;
        if (auto it = output_map_.find(frame.path + declared->second + "." + std::string(symbol.name));
            it != output_map_.end()) {
            addFlop(task.feed, it->second, signal.bits);
            return;
        }
        const auto bits = intersect(signal.bits, {0, widthOf(&symbol.getType())});
        if (bits.empty())
            return;

        if (tracing() && !frame.parent) {
            const auto port = g_extended->ports.find(&symbol);
            if (port != g_extended->ports.end() && port->second.input) {
                task.feed.origins.push_back({nullptr, &symbol, bits, bits});
                return;
            }
        }

        // A driven net takes the drivers of the bits read: child outputs,
        // assigns and combinational writes.
        if (const auto drivers = facts.drivers.find(&symbol); drivers != facts.drivers.end()) {
            const auto active = driversOf(drivers->second, facts.driver_index.at(&symbol), bits);
            for (const auto* driver : active) {
                if (!driver->flop_path.empty()) {
                    if (const auto it = output_map_.find(frame.path + driver->flop_path);
                        it != output_map_.end() &&
                        std::find(task.feed.flops.begin(), task.feed.flops.end(), it->second) == task.feed.flops.end())
                        addFlop(task.feed, it->second, intersect(bits, driver->target), driver->target.lo);
                    continue;
                }
                // Another driver of some of the same bits makes a multiplexer.
                bool logic = driver->logic || !driver->exact;
                for (const auto* other : active)
                    logic |= other != driver && !intersect(intersect(driver->target, other->target), bits).empty();
                const auto value_bits =
                    driver->exact ? shifted(intersect(bits, driver->target), driver->offset - driver->target.lo)
                                  : BitRange{driver->offset,
                                             driver->width == kAllBits ? kAllBits : driver->offset + driver->width};
                if (driver->child) {
                    const auto& child = frames_.emplace_back(*driver->child, frame.path + driver->child_path, &frame);
                    const auto& type = driver->port->getType();
                    const auto width = widthOf(&type);
                    const auto target = intersect(bits, driver->target);
                    const auto direct = intersect(value_bits, {0, width});
                    if (!direct.empty())
                        task.pending.push_back(
                            {&child, SignalBits{driver->port, {}, direct}, logic, {target, driver->exact}});
                    if (value_bits.hi > width && width > 0 && type.isSigned()) {
                        auto extension = target;
                        if (driver->exact)
                            extension.lo += std::max<int64_t>(0, width - value_bits.lo);
                        task.pending.push_back(
                            {&child, SignalBits{driver->port, {}, {width - 1, width}}, logic, {extension, false}});
                    }
                    continue;
                }
                if (tracing()) {
                    const bool disabled = write_ && write_->excluded(frame, *driver, drivers->second);
                    auto push = [&](SignalBits read, Projection via) {
                        via.inactive |= disabled;
                        task.pending.push_back({&frame, std::move(read), logic, via});
                    };
                    const auto target = intersect(bits, driver->target);
                    const auto* selected = write_ && frame.path == write_->root.path && !driver->block && !driver->logic
                                               ? write_->simplify(*driver->value)
                                               : nullptr;
                    if (selected) {
                        routeReads(*driver->value, value_bits, {target, driver->exact, false, {}, true}, push);
                        routeReads(*selected, value_bits, {target, driver->exact}, push);
                    } else if (write_ && driver->loop && write_->blockedRows.contains({frame.path, driver})) {
                        const auto& blocked = write_->blockedRows.at({frame.path, driver});
                        routeReads(*driver->value, value_bits, {target, driver->exact, false, {}, false, true},
                                   [&](SignalBits read, Projection via) {
                                       if (!via.control && read.stride) {
                                           for (auto row : blocked)
                                               if (row.lo <= read.bits.lo && row.hi >= read.bits.hi)
                                                   via.inactive = true;
                                       }
                                       push(std::move(read), via);
                                   });
                    } else
                        routeReads(*driver->value, value_bits, {target, driver->exact}, push);
                    for (const auto* guard : driver->guards)
                        routeReads(*guard, {}, {target, false, true, "if"}, push);
                    if (driver->target_expr) {
                        std::vector<SignalBits> indices;
                        collectIndexReads(*driver->target_expr, indices);
                        for (auto& index : indices)
                            push(std::move(index), {target, false, true, "index"});
                    }
                    continue;
                }
                std::vector<SignalBits> reads;
                feedingBits(*driver->value, value_bits, reads, logic);
                if (driver->target_expr)
                    collectIndexReads(*driver->target_expr, reads);
                for (const auto* guard : driver->guards)
                    collectReads(*guard, reads);
                for (auto& read : reads)
                    task.pending.push_back(Pending{&frame, std::move(read), logic});
            }
            return;
        }

        // An input port takes its connection in the instantiating scope.
        if (const auto input = facts.inputs.find(&symbol); input != facts.inputs.end() && frame.parent) {
            std::vector<SignalBits> reads;
            bool logic = false;
            if (tracing()) {
                routeReads(*input->second, bits, {bits, true}, [&](SignalBits read, Projection via) {
                    task.pending.push_back({frame.parent, std::move(read), false, via});
                });
                return;
            }
            feedingBits(*input->second, bits, reads, logic);
            for (auto& read : reads)
                task.pending.push_back(Pending{frame.parent, std::move(read), logic});
        }
    }

    const std::unordered_map<std::string, FFNode*>& output_map_;
    WalkMemo& memo_;
    InstanceFactsCache& facts_;
    const WriteConditions* write_;
    std::deque<InstanceFrame> frames_; // the child instances entered, kept while the walk runs
    size_t expansions_ = 0;
};

// A source must be blocked in every possible write. If any walk cannot
// prove an exclusion, keep all dependencies.
std::unordered_set<FFNode*> excludedWriteSources(const AssignInfo& assign, const std::vector<SignalBits>& reads,
                                                 const std::unordered_map<std::string, FFNode*>& output_map) {
    std::unordered_set<FFNode*> excluded;
    size_t alternatives = 1;
    for (size_t i = 0; i < alternatives; ++i) {
        WriteConditions conditions{*g_instance_facts, *g_instance_frame, i};
        for (const auto* guard : assign.required)
            conditions.require(*guard);
        alternatives = conditions.alternatives;
        // Another required guard may be zero on this arm (req && we).
        if (!conditions.feasible)
            continue;
        if (!conditions.needed(assign, reads))
            return {};
        HierarchyWalk walk(output_map, g_extended->memo, *g_instance_facts, &conditions);
        auto blocked = walk.excludedSources(assign);
        if (excluded.empty())
            excluded = std::move(blocked);
        else
            std::erase_if(excluded, [&](FFNode* ff) { return !blocked.contains(ff); });
        if (excluded.empty())
            break;
    }
    return excluded;
}

// Enters an instance for the hierarchy walk while its edges are collected.
class InstanceFrameScope {
public:
    InstanceFrameScope(const slang::ast::InstanceSymbol& inst, const std::string& path)
        : frame_{inst, path, g_instance_frame}, saved_(g_instance_frame) {
        g_instance_frame = &frame_;
    }
    ~InstanceFrameScope() { g_instance_frame = saved_; }
    InstanceFrameScope(const InstanceFrameScope&) = delete;
    InstanceFrameScope& operator=(const InstanceFrameScope&) = delete;

private:
    InstanceFrame frame_;
    const InstanceFrame* saved_;
};

} // namespace

// The flops feeding bits `ranges` of `sig_name`, read at `scope_path` (the
// instance being walked or a generate block inside it), found by walking the
// instance hierarchy (see above). Sets has_comb when the path goes through
// logic.
static void resolveThroughHierarchy(const std::string& sig_name, const std::string& scope_path,
                                    const std::vector<BitRange>& ranges,
                                    const std::unordered_map<std::string, FFNode*>& output_map,
                                    std::vector<FFNode*>& result, bool& has_comb) {
    const auto* frame = g_instance_frame;
    if (!frame || !g_instance_facts || !g_walk_memo || !scope_path.starts_with(frame->path))
        return;
    const auto scope = scope_path.substr(frame->path.size());
    if (!scope.empty() && scope.front() != '.')
        return;
    HierarchyWalk walk(output_map, *g_walk_memo, *g_instance_facts);
    for (const auto& bits : ranges) {
        const auto feed = walk.resolveName(*frame, scope, sig_name, bits);
        for (auto* ff : feed.flops)
            if (std::find(result.begin(), result.end(), ff) == result.end())
                result.push_back(ff);
        has_comb |= feed.logic;
    }
}

// Resolve a signal name through continuous assigns to find underlying FF sources.
// Returns all FF sources reachable through combinational logic.
// Sets has_comb to true if resolution went through a continuous assign.
// `ranges` are the bits of `sig_name` read (one range of every bit when the
// reader names the whole signal): an assign's operand feeding none of them
// (`w[0]` of `assign w = {a, b};`) is no source.
static void resolveToFFs(
    const std::string& sig_name, const std::vector<BitRange>& ranges, const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, std::string>& port_map,
    const std::unordered_map<std::string, FFNode*>& wire_map, const ContAssigns& cont_assigns,
    std::vector<FFNode*>& result, bool& has_comb, int depth = 0,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>, std::string>>& parent_port_chain = {}) {
    // Let the cycle-aware iterative walk finish long chains of aliases.
    if (depth > 10) {
        resolveThroughHierarchy(sig_name, inst_path, ranges, output_map, result, has_comb);
        return;
    }

    // Try direct FF lookup first
    FFNode* ff = findFFByName(sig_name, inst_path, output_map, port_map, wire_map,
                              parent_port_chain);
    if (ff) {
        if (std::find(result.begin(), result.end(), ff) == result.end())
            result.push_back(ff);
        return;
    }

    // Try resolving through continuous assigns
    auto it = cont_assigns.find(sig_name);
    if (it != cont_assigns.end()) {
        has_comb = true;
        // The assigns are the instance body's: a generate scope's flop of the
        // same name holds only the bits that scope writes.
        const auto& body = g_instance_frame ? g_instance_frame->path : inst_path;
        for (auto& rhs : it->second.signals) {
            const auto rhs_ranges = feedRanges(it->second.values, rhs, ranges);
            if (rhs_ranges.empty())
                continue;
            resolveToFFs(rhs, rhs_ranges, body, output_map, port_map, wire_map, cont_assigns, result, has_comb,
                         depth + 1, parent_port_chain);
        }
        return;
    }

    // Neither a flop the name maps find nor a local assign: follow the
    // signal through port connections, ancestor assigns and child outputs.
    resolveThroughHierarchy(sig_name, inst_path, ranges, output_map, result, has_comb);
}

namespace {

void traceAssignment(const AssignInfo& assign, FFNode* dest, const std::unordered_map<FFNode*, size_t>& incoming,
                     std::vector<FFEdge>& edges, const std::unordered_map<std::string, FFNode*>& outputs,
                     const LocalValues& locals) {
    auto target = signalBits(*assign.target);
    const auto width = std::max(dest->bitSpan(), 1);
    const bool fixed = target && target->exact && !target->stride && target->bits.hi <= width;
    const auto slice = fixed ? target->bits : BitRange{0, width};
    HierarchyWalk walk(outputs, g_extended->memo, *g_instance_facts);
    Feed feed;
    auto resolve = [&](const SignalBits& signal, Projection via) {
        const auto from = walk.trace(*g_instance_frame, signal);
        project(feed, from, signal.bits, via);
    };
    auto push = [&](const SignalBits& signal, Projection via) {
        if (const auto local = locals.find(signal.symbol); local != locals.end()) {
            expandLocal(local->second, signal.bits, via, resolve);
        } else
            resolve(signal, via);
    };
    if (assign.value)
        routeReads(*assign.value, {}, {slice, fixed && widthOf(*assign.value) == slice.hi - slice.lo}, push);
    else if (assign.assignment)
        routeReads(assign.assignment->right(), {}, {slice, false}, push);
    // Inspect the sampled expression before adding the assignment guards.
    // A local FF and an unconstrained input can share one RHS wire.
    dest->samples_input |= feed.incomplete || std::ranges::any_of(feed.origins, [](const Origin& origin) {
                               return origin.port && !origin.inactive;
                           });
    bool indexed = false;
    if (target && (!target->exact || target->stride)) {
        std::vector<SignalBits> indices;
        collectIndexReads(*assign.target, indices);
        // A bounded loop can still be an unconditional bit-for-bit copy.
        indexed = !dest->plain_capture && !indices.empty();
        for (const auto& index : indices)
            push(index, {slice, false, true, "index"});
    }
    for (const auto* guard : assign.guards) {
        if (dest->reset && dest->reset->is_async) {
            std::vector<SignalBits> reads;
            collectReads(*guard, reads);
            if (reads.size() == 1 && reads[0].symbol &&
                reads[0].symbol->getHierarchicalPath() == dest->reset->declared_path)
                continue;
        }
        routeReads(*guard, {}, {slice, false, true, "if"}, push);
    }
    if (feed.incomplete)
        g_extended->incomplete.insert(dest->hier_path);
    coalesce(feed);
    for (const auto& origin : feed.origins) {
        if (origin.inactive) {
            if (const auto it = incoming.find(origin.ff); it != incoming.end())
                g_extended->masked.insert(it->second);
            continue;
        }
        if (origin.port) {
            if (g_extended->summary)
                g_extended->ports.at(origin.port).uses.push_back({origin.source, dest});
            continue;
        }
        const auto it = incoming.find(origin.ff);
        if (it == incoming.end())
            continue;
        auto& edge = edges[it->second];
        edge.indexed_write |= indexed;
        edge.mux_select |= origin.control && (origin.operation == "?:" || origin.operation == "if");
        edge.reconvergent |= origin.repeated;
        if (!origin.operation.empty())
            edge.operation = origin.operation;
        auto src = intersect(origin.source, {0, std::max(1, origin.ff->bitSpan())});
        auto dst = intersect(origin.output, slice);
        if (src.empty() || dst.empty()) {
            // A dynamic memory write can represent multiple rows in one
            // FF node. A live read outside its recorded width still counts.
            g_extended->unmapped.insert(it->second);
            continue;
        }
        BitRoute route{int(src.lo), int(src.hi),    int(dst.lo),
                       int(dst.hi), origin.control, origin.positional && src.hi - src.lo == dst.hi - dst.lo};
        if (std::find(edge.bit_routes.begin(), edge.bit_routes.end(), route) == edge.bit_routes.end())
            edge.bit_routes.push_back(route);
    }
}

void registerPorts(const slang::ast::InstanceSymbol& inst) {
    using namespace slang::ast;
    for (const auto* sym : inst.body.getPortList()) {
        if (!sym || sym->kind != SymbolKind::Port)
            continue;
        const auto& port = sym->as<PortSymbol>();
        if (!port.internalSymbol || !ValueSymbol::isKind(port.internalSymbol->kind) ||
            (port.direction != ArgumentDirection::In && port.direction != ArgumentDirection::Out))
            continue;
        const auto& value = port.internalSymbol->as<ValueSymbol>();
        g_extended->ports.emplace(&value, Boundary{std::string(inst.name) + "." + std::string(port.name),
                                                   port.direction == ArgumentDirection::In, widthOf(&value.getType())});
    }
}

void reportPorts(const slang::ast::InstanceSymbol& inst, const std::unordered_map<std::string, FFNode*>& outputs,
                 std::vector<CrossingReport>& results, std::vector<OutputRoute>& routes) {
    const InstanceFrame frame{inst, std::string(inst.name)};
    HierarchyWalk walk(outputs, g_extended->memo, *g_instance_facts);
    std::map<std::string, CrossingReport> findings;
    for (auto& [symbol, port] : g_extended->ports) {
        if (!port.input) {
            const auto from = walk.trace(frame, {symbol, {}, {0, port.width}});
            if (from.incomplete)
                g_extended->incomplete.insert(port.path);
            for (const auto& origin : from.routes())
                if (origin.ff && !origin.inactive) {
                    port.uses.push_back({origin.output, origin.ff});
                    const auto src = intersect(origin.source, {0, std::max(1, origin.ff->bitSpan())});
                    if (src.empty() || origin.output.hi > std::numeric_limits<int>::max())
                        continue;
                    routes.push_back({origin.ff,
                                      port.path,
                                      {int(src.lo), int(src.hi), int(origin.output.lo), int(origin.output.hi),
                                       origin.control, origin.positional},
                                      std::string(origin.operation)});
                }
        }
        if (!g_extended->summary)
            continue;
        std::set<std::string> names;
        for (const auto& use : port.uses)
            if (use.ff->domain)
                names.insert(use.ff->domain->canonical_name);
        g_extended->summary->push_back({port.path, port.input, {names.begin(), names.end()}});
        std::set<int64_t> cuts;
        for (auto& use : port.uses) {
            cuts.insert(use.bits.lo);
            cuts.insert(use.bits.hi);
        }
        for (auto lo = cuts.begin(); lo != cuts.end() && std::next(lo) != cuts.end(); ++lo) {
            const auto hi = *std::next(lo);
            std::map<std::string, FFNode*> endpoints;
            std::set<ClockDomain*> domains;
            for (auto& use : port.uses) {
                if (!use.ff->domain || use.bits.lo > *lo || use.bits.hi < hi)
                    continue;
                domains.insert(use.ff->domain);
                endpoints.emplace(use.ff->hier_path, use.ff);
            }
            if (domains.size() < 2)
                continue;
            // A tag-pair exception can make only two of three clocks
            // asynchronous. Comparing every clock to one reference misses it.
            if (g_extended->clocks && std::ranges::all_of(domains, [&](const auto* a) {
                    return std::ranges::all_of(
                        domains, [&](const auto* b) { return g_extended->clocks->sameCaptureDomain(*a, *b); });
                }))
                continue;
            std::string key = port.path;
            if (port.width > 1 && port.width != kAllBits) {
                // A packed struct or multidimensional array has no single
                // index for a bit. Only simple vectors use declared indices.
                const auto& type = symbol->getType();
                auto index = [&](int64_t bit) {
                    if (type.hasFixedRange()) {
                        const auto range = type.getFixedRange();
                        if (range.width() == port.width)
                            bit = range.right + (range.isLittleEndian() ? bit : -bit);
                    }
                    return std::to_string(bit);
                };
                key += "[" + (hi > *lo + 1 ? index(hi - 1) + ":" : "") + index(*lo) + "]";
            }
            auto& r = findings[key];
            r.rule = port.input ? "Port_input" : "Port_output";
            r.id = "CAUTION-PORT-0";
            r.category = ViolationCategory::Caution;
            r.severity = Severity::Medium;
            r.relationship = "port_boundary";
            r.rationale = port.input ? "Input sampled by multiple clock domains. First captures: "
                                     : "Output combines multiple clock domains. Last drivers: ";
            for (const auto& [path, ff] : endpoints) {
                if (!r.path.empty())
                    r.rationale += ", ";
                r.path.push_back(path);
                r.rationale += path + " (" + ff->domain->canonical_name + ")";
            }
            auto* first = endpoints.begin()->second;
            r.source_signal = port.input ? key : first->hier_path;
            r.dest_signal = port.input ? first->hier_path : key;
            r.source_domain = port.input ? nullptr : first->domain;
            r.dest_domain = port.input ? first->domain : nullptr;
            r.recommendation =
                "[" + r.rule + "] Review the external timing contract and synchronization in every receiving domain.";
        }
    }
    for (auto& [_, r] : findings)
        results.push_back(std::move(r));
}
} // namespace

// The signals that reads in a called subroutine's body name by `name` where
// the reading block's scope names another signal or none by it: a module
// function's `a`, called in a generate block that declares its own `a`.
static std::vector<const slang::ast::ValueSymbol*>
hiddenBodyReads(const std::vector<SignalBits>& reads, const std::string& name, const slang::ast::Scope& scope) {
    using SK = slang::ast::SymbolKind;
    std::vector<const slang::ast::ValueSymbol*> hidden;
    const auto root = std::string_view(name).substr(0, name.find('.'));
    const slang::ast::Symbol* visible = nullptr;
    for (const auto* at = &scope; at && !visible; at = at->asSymbol().getParentScope()) {
        visible = at->find(root);
        if (at->asSymbol().kind == SK::InstanceBody)
            break;
    }
    for (const auto& read : reads) {
        if (!read.in_body || !read.symbol || read.name != name || read.symbol == visible ||
            std::find(hidden.begin(), hidden.end(), read.symbol) != hidden.end())
            continue;
        const auto kind = read.symbol->getParentScope()->asSymbol().kind;
        if (kind == SK::InstanceBody || kind == SK::GenerateBlock)
            hidden.push_back(read.symbol);
    }
    return hidden;
}

// The flops feeding the bits `reads` read of `symbol`, found from where the
// symbol is declared.
static void resolveSymbol(const slang::ast::ValueSymbol& symbol, const std::vector<SignalBits>& reads,
                          const std::unordered_map<std::string, FFNode*>& output_map, std::vector<FFNode*>& result,
                          bool& has_comb) {
    if (!g_instance_frame || !g_instance_facts || !g_walk_memo)
        return;
    std::vector<BitRange> ranges;
    for (const auto& read : reads)
        if (read.symbol == &symbol)
            ranges.push_back(read.bits);
    HierarchyWalk walk(output_map, *g_walk_memo, *g_instance_facts);
    for (const auto& bits : merged(std::move(ranges))) {
        const auto feed = walk.trace(*g_instance_frame, SignalBits{&symbol, {}, bits});
        for (auto* ff : feed.flops)
            if (std::find(result.begin(), result.end(), ff) == result.end())
                result.push_back(ff);
        has_comb |= feed.logic;
    }
}

// The module body and generate scopes use the same rules for indexed
// destinations and for controls shared with the data being written.
static void processBlockEdges(
    const slang::ast::Statement& body, const slang::ast::Scope& scope, DynamicWriters& dynamic, const std::string& path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, std::string>& port_map,
    const std::unordered_map<std::string, FFNode*>& wire_map, const ContAssigns& cont_assigns,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>, std::string>>& parent_port_chain,
    std::vector<FFEdge>& edges) {
    std::vector<AssignInfo> assignments;
    collectAssignments(body, assignments);
    const auto temps = blockTemporaries(assignments);
    LocalValues localValues;
    const SliceWriters writers(scope, assignments);
    std::unordered_map<FFNode*, std::unordered_map<FFNode*, size_t>> incoming;
    for (auto& assign : assignments) {
        if (assign.target)
            assign.lhs_name += writers.suffix(assign.lhs_name, *assign.target, dynamic);
        const auto* ref = assign.target->as_if<slang::ast::NamedValueExpression>();
        if (ref && std::find(temps.begin(), temps.end(), &ref->symbol) != temps.end()) {
            localValues[&ref->symbol] = captureLocal(*assign.value, localValues);
            continue;
        }
        auto value = connectionReads(assign, localValues);
        const auto dataCount = value.data.size();
        assign.rhs_signals = std::move(value.data);
        appendReadNames(value.reads, assign.rhs_signals);
        auto* dest = findFFByName(assign.lhs_name, path, output_map, port_map, wire_map, parent_port_chain);
        if (!dest)
            continue;
        std::unordered_set<FFNode*> excluded;
        if (g_extended && g_instance_frame && localValues.empty() && !assign.required.empty() && assign.value) {
            const auto target = signalBits(*assign.target);
            if (target && (!target->exact || target->stride))
                excluded = excludedWriteSources(assign, value.reads, output_map);
        }
        auto& sources = incoming[dest];
        for (size_t i = 0; i < assign.rhs_signals.size(); ++i) {
            const auto& name = assign.rhs_signals[i];
            const bool control = i >= dataCount;
            // Asynchronous reset pins have their own provenance checks.
            if (control && dest->reset && dest->reset->is_async && dest->reset->hier_path == path + "." + name)
                continue;
            std::vector<FFNode*> resolved;
            bool logic = !control && value.computed;
            const auto ranges = readRanges(value.reads, name);
            const auto hidden = hiddenBodyReads(value.reads, name, scope);
            for (const auto* symbol : hidden)
                resolveSymbol(*symbol, value.reads, output_map, resolved, logic);
            const bool named =
                hidden.empty() || std::any_of(value.reads.begin(), value.reads.end(), [&](const auto& read) {
                    return read.name == name && std::find(hidden.begin(), hidden.end(), read.symbol) == hidden.end();
                });
            // A generate-local wire can shadow a flop in the enclosing module.
            // A flop of a variable declared further out, written in this or an
            // enclosing generate scope, holds only the bits written there.
            bool walk = g_instance_frame && path != g_instance_frame->path && scope.find(name);
            for (auto at = path; !walk && g_instance_frame && at.size() > g_instance_frame->path.size();
                 at.resize(at.rfind('.')))
                walk = output_map.contains(at + "." + name);
            if (named && walk)
                resolveThroughHierarchy(name, path, ranges, output_map, resolved, logic);
            else if (named)
                resolveToFFs(name, ranges, path, output_map, port_map, wire_map, cont_assigns, resolved, logic, 0,
                             parent_port_chain);
            for (auto* source : resolved) {
                if (!source || source == dest || excluded.contains(source))
                    continue;
                auto [it, inserted] = sources.emplace(source, edges.size());
                if (!inserted) {
                    auto& prior = edges[it->second];
                    prior.has_comb_logic |= logic;
                    prior.control_only &= control;
                    continue;
                }
                FFEdge edge;
                edge.source = source;
                edge.dest = dest;
                edge.comb_path = assign.rhs_signals;
                edge.has_comb_logic = logic;
                edge.control_only = control;
                edges.push_back(std::move(edge));
            }
        }
        if (g_extended && g_instance_frame)
            traceAssignment(assign, dest, sources, edges, output_map, localValues);
    }
}

// Recursive: process an instance and its children for FF-to-FF edges
// Forward declaration: walk a Scope (InstanceBody, GenerateBlockSymbol, ...)
// looking for procedural blocks and recursing into nested generate blocks.
// Reuses the surrounding instance's port_map / wire_map / cont_assigns since
// generate blocks share scope with their enclosing module body.
static void processScopeForEdges(
    const slang::ast::Scope& scope, const slang::ast::InstanceSymbol& enclosing_inst, const std::string& path_prefix,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& combined_wire_map, std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>, std::string>>& parent_port_chain,
    const std::unordered_map<std::string, std::string>& enclosing_port_map, const ContAssigns& cont_assigns);

static void processGenerateBlocks(
    const slang::ast::Scope& scope, const slang::ast::InstanceSymbol& enclosing_inst, const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& combined_wire_map, std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>, std::string>>& parent_port_chain,
    const std::unordered_map<std::string, std::string>& enclosing_port_map, const ContAssigns& cont_assigns) {
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated) continue;
            std::string gen_name = gen.getExternalName();
            std::string gen_path = inst_path;
            if (!gen_name.empty())
                gen_path = inst_path + "." + gen_name;
            processScopeForEdges(gen, enclosing_inst, gen_path, output_map,
                                 combined_wire_map, edges, parent_port_chain,
                                 enclosing_port_map, cont_assigns);
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (!entry || entry->isUninstantiated) continue;
                std::string entry_path = inst_path + "." + generateBlockName(*entry);
                processScopeForEdges(*entry, enclosing_inst, entry_path,
                                     output_map, combined_wire_map, edges,
                                     parent_port_chain, enclosing_port_map,
                                     cont_assigns);
            }
        }
    }
}

static void processInstanceEdges(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& parent_wire_map,
    std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain);

static void processScopeForEdges(
    const slang::ast::Scope& scope, const slang::ast::InstanceSymbol& enclosing_inst, const std::string& path_prefix,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& combined_wire_map, std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>, std::string>>& parent_port_chain,
    const std::unordered_map<std::string, std::string>& enclosing_port_map, const ContAssigns& cont_assigns) {
    DynamicWriters dynamic(scope);
    for (auto& body_member : instanceMembers(scope)) {
        // Module instances inside a generate block must still be walked
        // so their cross-clock crossings are reported. The `i_sync` inside
        // `for (genvar i = 0; i < N; i++) begin : g sync u_sync (...); end`
        // is the canonical example.
        if (body_member.kind == slang::ast::SymbolKind::Instance) {
            auto& child = body_member.as<slang::ast::InstanceSymbol>();
            std::string child_path = path_prefix + "." + instanceName(child);
            auto child_chain = parent_port_chain;
            child_chain.emplace_back(enclosing_port_map,
                                     enclosing_inst.body.name.empty()
                                         ? path_prefix
                                         : path_prefix);
            // Push the enclosing scope's cont_assigns so the child can
            // chase ancestor always_comb / assign renames during port
            // resolution. Round 34 CDC-3 fix: surface depth-cap drifts
            // before they OOM on pathological generators (deeply
            // nested generate-for or recursive submodule patterns).
            constexpr size_t kMaxParentChain = 32;
            if (g_parent_cont_chain.size() >= kMaxParentChain) {
                static std::atomic<bool> warned{false};
                if (!warned.exchange(true)) {
                    std::cerr << "svlens cdc: warning: parent-context "
                              << "chain depth >= " << kMaxParentChain
                              << " in connectivity recursion; deeper "
                              << "ancestor renames will be skipped\n";
                }
            } else {
                g_parent_cont_chain.push_back(&cont_assigns);
                processInstanceEdges(child, child_path, output_map,
                                     combined_wire_map, edges, child_chain);
                g_parent_cont_chain.pop_back();
            }
            continue;
        }

        if (body_member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = body_member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;
            processBlockEdges(block.getBody(), scope, dynamic, path_prefix, output_map, enclosing_port_map,
                              combined_wire_map, cont_assigns, parent_port_chain, edges);
        }
    }
    // Recurse into nested generate blocks.
    processGenerateBlocks(scope, enclosing_inst, path_prefix, output_map,
                          combined_wire_map, edges, parent_port_chain,
                          enclosing_port_map, cont_assigns);
}

static void processInstanceEdges(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path,
    const std::unordered_map<std::string, FFNode*>& output_map,
    const std::unordered_map<std::string, FFNode*>& parent_wire_map,
    std::vector<FFEdge>& edges,
    const std::vector<std::pair<std::unordered_map<std::string, std::string>,
                                std::string>>& parent_port_chain = {})
{
    const InstanceFrameScope frame(inst, inst_path);
    DynamicWriters dynamic(inst.body);

    // Build port map for this instance (port_name -> actual_signal in parent)
    auto port_map = buildPortMap(inst);

    // Build wire-to-FF map for wires in this instance's scope
    std::unordered_map<std::string, FFNode*> wire_map;
    buildWireToFFMap(inst, inst_path, output_map, wire_map);

    // Merge parent wire map for port resolution
    // (parent_wire_map is used when resolving port signals to wires in grandparent)
    std::unordered_map<std::string, FFNode*> combined_wire_map = parent_wire_map;
    for (auto& [k, v] : wire_map)
        combined_wire_map[k] = v;

    // Collect continuous assigns for combinational path resolution
    ContAssigns cont_assigns;
    collectContinuousAssigns(inst, cont_assigns);

    for (auto& body_member : instanceMembers(inst.body)) {
        if (body_member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = body_member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;

            processBlockEdges(block.getBody(), inst.body, dynamic, inst_path, output_map, port_map, combined_wire_map,
                              cont_assigns, parent_port_chain, edges);
        }

        // Recurse into child instances. Append the current port_map to the
        // chain so deeper descendants can chase a port-to-port connection
        // back through this level. Pass combined_wire_map so wires from
        // any ancestor remain visible. Also push the current instance's
        // cont_assigns onto the parallel ancestor stack so descendants
        // can chase ancestor `assign d_o = d_i;` /
        // `always_comb d_o = d_i;` renames.
        if (body_member.kind == slang::ast::SymbolKind::Instance) {
            auto& child = body_member.as<slang::ast::InstanceSymbol>();
            std::string child_path = inst_path + "." + instanceName(child);
            auto child_chain = parent_port_chain;
            child_chain.emplace_back(port_map, inst_path);
            // Round 34 CDC-3 fix (mirror of the recursion-cap added at
            // the other push site): bound g_parent_cont_chain to avoid
            // unbounded TLS growth on pathological hierarchies.
            constexpr size_t kMaxParentChain = 32;
            if (g_parent_cont_chain.size() >= kMaxParentChain) {
                static std::atomic<bool> warned{false};
                if (!warned.exchange(true)) {
                    std::cerr << "svlens cdc: warning: parent-context "
                              << "chain depth >= " << kMaxParentChain
                              << " in scope recursion; deeper ancestor "
                              << "renames will be skipped\n";
                }
            } else {
                g_parent_cont_chain.push_back(&cont_assigns);
                processInstanceEdges(child, child_path, output_map, combined_wire_map,
                                     edges, child_chain);
                g_parent_cont_chain.pop_back();
            }
        }
    }

    // Walk generate blocks at this instance level. slang elaborates a
    // `for (genvar i = 0; i < N; i++) begin : gen_x ... end` block into a
    // GenerateBlockArray containing N GenerateBlockSymbol entries; each
    // entry is itself a Scope holding its own procedural blocks and any
    // child module instances. The CDC connectivity tracker needs to walk
    // those blocks too -- otherwise per-bit synchronizers built with a
    // generate-for (the canonical cdc_fifo_gray pattern) are invisible.
    processGenerateBlocks(inst.body, inst, inst_path, output_map,
                          combined_wire_map, edges, parent_port_chain,
                          port_map, cont_assigns);
}

void ConnectivityBuilder::findFFtoFFEdges(const std::unordered_map<std::string, FFNode*>& output_map,
                                          std::vector<CrossingReport>* boundaries, std::vector<OutputRoute>* outputs) {
    std::unordered_map<std::string, FFNode*> empty_wire_map;

    // Instance facts and resolutions for resolveThroughHierarchy, shared by
    // the whole walk.
    InstanceFactsCache instance_facts;
    WalkMemo walk_memo;
    g_instance_facts = &instance_facts;
    g_walk_memo = &walk_memo;
    struct ResetFacts {
        ~ResetFacts() {
            g_instance_facts = nullptr;
            g_walk_memo = nullptr;
        }
    } reset_facts;

    // The elaborated tops only, as in FFClassifier::analyze().
    for (const auto* inst : compilation_.getRoot().topInstances) {
        if (!inst)
            continue;
        if (g_extended)
            registerPorts(*inst);
        processInstanceEdges(*inst, std::string(inst->name), output_map, empty_wire_map, edges_);
        if (g_extended) {
            reportPorts(*inst, output_map, *boundaries, *outputs);
            g_extended->ports.clear();
        }
    }
}

void ConnectivityBuilder::analyzeWithRoutes(std::vector<OutputRoute>& outputs, std::vector<CrossingReport>* boundaries,
                                            std::vector<PortSummary>* ports, const ClockDatabase* clocks) {
    ExtendedWalk context{ports, clocks};
    std::vector<CrossingReport> unused;
    g_extended = &context;
    struct Restore {
        ~Restore() { g_extended = nullptr; }
    } restore;
    findFFtoFFEdges(buildFFOutputMap(), boundaries ? boundaries : &unused, &outputs);
    // A live use on any assignment to the same FF wins. Keep unresolved
    // edges when a loop or resource limit interrupted the bit walk.
    for (const auto index : context.masked) {
        auto& edge = edges_[index];
        if (edge.bit_routes.empty() && !context.unmapped.contains(index) &&
            !context.incomplete.contains(edge.dest->hier_path))
            edge.source = nullptr;
    }
    std::erase_if(edges_, [](const FFEdge& edge) { return !edge.source; });
    for (auto& edge : edges_)
        edge.bit_mapping_missing = edge.bit_routes.empty();
    if (!ports || !boundaries)
        return;
    std::sort(ports->begin(), ports->end(), [](const auto& left, const auto& right) { return left.port < right.port; });
    if (!context.incomplete.empty()) {
        CrossingReport r;
        r.rule = "Setup_trace";
        r.id = "INFO-TRACE-0";
        r.category = ViolationCategory::Info;
        r.severity = Severity::Info;
        r.relationship = "not_applicable";
        r.source_signal = "bit routes";
        r.dest_signal = "FF inputs and outputs";
        r.path.assign(context.incomplete.begin(), context.incomplete.end());
        r.rationale =
            std::to_string(r.path.size()) + " FFs or outputs have incomplete bit evidence (loop or traversal limit).";
        r.recommendation = "[Setup_trace] Check the affected logic in a smaller scope.";
        boundaries->push_back(std::move(r));
    }
}

void ConnectivityBuilder::analyze() {
    auto output_map = buildFFOutputMap();
    findFFtoFFEdges(output_map);
}

const std::vector<FFEdge>& ConnectivityBuilder::getEdges() const {
    return edges_;
}

} // namespace sv_cdccheck
