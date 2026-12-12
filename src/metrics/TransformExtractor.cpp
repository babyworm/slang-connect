#include "TransformExtractor.h"

#include "ConeAnalyzer.h"
#include "CommonCli.h"

#include <algorithm>
#include <charconv>
#include <memory>
#include <system_error>
#include <unordered_set>

#include <slang/ast/ASTContext.h>
#include <slang/ast/ASTVisitor.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/Expression.h>
#include <slang/ast/Statement.h>
#include <slang/ast/TimingControl.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/CallExpression.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/expressions/SelectExpressions.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/LoopStatements.h>
#include <slang/ast/statements/MiscStatements.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/symbols/SubroutineSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <slang/ast/types/AllTypes.h>
#include <slang/ast/types/Type.h>
#include <slang/syntax/SyntaxNode.h>

namespace metrics {

namespace ast = slang::ast;

namespace {

ValueRef constRef(std::string literal) {
    ValueRef ref;
    ref.hier_path = "__const";
    ref.base_name = "__const";
    ref.kind = ValueRef::Const;
    ref.literal = std::move(literal);
    return ref;
}

std::string normalizeBinaryOp(ast::BinaryOperator op) {
    using BO = ast::BinaryOperator;
    switch (op) {
    case BO::Add:
        return "add";
    case BO::Subtract:
        return "sub";
    case BO::Multiply:
        return "mul";
    case BO::Divide:
        return "div";
    case BO::Mod:
        return "mod";
    case BO::Power:
        return "power";
    case BO::BinaryAnd:
        return "and";
    case BO::BinaryOr:
        return "or";
    case BO::BinaryXor:
        return "xor";
    case BO::BinaryXnor:
        return "xnor";
    case BO::LogicalAnd:
        return "logical_and";
    case BO::LogicalOr:
        return "logical_or";
    case BO::LogicalShiftLeft:
        return "shift_left";
    case BO::LogicalShiftRight:
        return "shift_right";
    case BO::ArithmeticShiftLeft:
        return "arith_shift_left";
    case BO::ArithmeticShiftRight:
        return "arith_shift_right";
    case BO::Equality:
        return "eq";
    case BO::Inequality:
        return "neq";
    case BO::CaseEquality:
        return "case_eq";
    case BO::CaseInequality:
        return "case_neq";
    case BO::WildcardEquality:
        return "wildcard_eq";
    case BO::WildcardInequality:
        return "wildcard_neq";
    case BO::GreaterThan:
        return "gt";
    case BO::GreaterThanEqual:
        return "gte";
    case BO::LessThan:
        return "lt";
    case BO::LessThanEqual:
        return "lte";
    default:
        return std::string(toString(op));
    }
}

std::string normalizeUnaryOp(ast::UnaryOperator op) {
    using UO = ast::UnaryOperator;
    switch (op) {
    case UO::BitwiseNot:
        return "not";
    case UO::Minus:
        return "negate";
    case UO::Plus:
        return "plus";
    case UO::LogicalNot:
        return "logical_not";
    case UO::BitwiseAnd:
        return "reduce_and";
    case UO::BitwiseOr:
        return "reduce_or";
    case UO::BitwiseXor:
        return "reduce_xor";
    case UO::BitwiseNand:
        return "reduce_nand";
    case UO::BitwiseNor:
        return "reduce_nor";
    case UO::BitwiseXnor:
        return "reduce_xnor";
    default:
        return std::string(toString(op));
    }
}

// System functions whose result is fixed at elaboration time even when an
// argument names a signal ($bits(x) is the width of x, not its value).
bool isElaborationQuery(std::string_view name) {
    return name == "$bits" || name == "$clog2" || name == "$size" || name == "$high" || name == "$low" ||
           name == "$left" || name == "$right" || name == "$increment" || name == "$dimensions" ||
           name == "$unpacked_dimensions";
}

// Signals named by an edge (posedge/negedge) in an event control.
void collectEdgeSignals(const ast::TimingControl& timing, std::vector<const ast::Symbol*>& out) {
    if (timing.kind == ast::TimingControlKind::SignalEvent) {
        auto& ev = timing.as<ast::SignalEventControl>();
        if (ev.edge != ast::EdgeKind::None) {
            const ast::Expression* e = &ev.expr;
            while (e->kind == ast::ExpressionKind::Conversion)
                e = &e->as<ast::ConversionExpression>().operand();
            if (e->kind == ast::ExpressionKind::NamedValue)
                out.push_back(&e->as<ast::NamedValueExpression>().symbol);
            else
                out.push_back(nullptr); // an edge on something other than a plain signal
        }
    } else if (timing.kind == ast::TimingControlKind::EventList) {
        for (auto* ev : timing.as<ast::EventListControl>().events)
            if (ev)
                collectEdgeSignals(*ev, out);
    }
}

// Index range [lo, hi] of the first dimension of a selector ("[7:0]",
// "[3]", "[3][2]" -> [3, 3]); nullopt when it is not constant ("[?]").
std::optional<std::pair<int64_t, int64_t>> firstDimRange(const std::string& sel) {
    const size_t close = sel.find(']');
    if (sel.empty() || sel.front() != '[' || close == std::string::npos)
        return std::nullopt;
    const std::string body = sel.substr(1, close - 1);
    const size_t colon = body.find(':');
    auto parse = [](std::string_view text) -> std::optional<int64_t> {
        int64_t v = 0;
        auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
        if (ec != std::errc() || ptr != text.data() + text.size() || text.empty())
            return std::nullopt;
        return v;
    };
    const auto a = parse(std::string_view(body).substr(0, colon));
    const auto b = colon == std::string::npos ? a : parse(std::string_view(body).substr(colon + 1));
    if (!a || !b)
        return std::nullopt;
    return std::make_pair(std::min(*a, *b), std::max(*a, *b));
}

void selectPacked(ValueRef& ref, const ast::Type& base, const std::string& sel) {
    if (!ref.selector.empty() && !ref.bit_width)
        return; // A packed part of an unpacked or dynamically selected value.
    // An unknown offset within a field can touch any bit in that field,
    // but cannot affect an adjacent field.
    if (ref.dynamicSelect() || sel.find('?') != std::string::npos)
        return;
    ref.bit_width = 0;
    if (!base.isIntegral() || !base.hasFixedRange())
        return;
    const auto bits = firstDimRange(sel);
    const auto range = base.getFixedRange();
    if (!bits || bits->first < range.lower() || bits->second > range.upper())
        return;
    const auto stride = base.getBitWidth() / range.fullWidth();
    ref.bit_offset += stride * std::min(range.translateIndex(bits->first), range.translateIndex(bits->second));
    ref.bit_width = stride * (bits->second - bits->first + 1);
}

// Whether two part selectors of one signal may share bits.
bool mayOverlap(const std::string& x, const std::string& y) {
    const auto rx = firstDimRange(x);
    const auto ry = firstDimRange(y);
    if (!rx || !ry)
        return true;
    return rx->first <= ry->second && ry->first <= rx->second;
}

// The index range of a one-dimension constant selector ("[7:0]", "[3]");
// nullopt for "[?]" or a nested select ("[3][2]" covers part of [3] only).
std::optional<std::pair<int64_t, int64_t>> wholeDimRange(const std::string& sel) {
    if (sel.find(']') + 1 != sel.size())
        return std::nullopt;
    return firstDimRange(sel);
}

// Whether the selectors together cover every index of [lo, hi].
bool partsCover(const std::vector<std::string>& selectors, int64_t lo, int64_t hi) {
    std::vector<std::pair<int64_t, int64_t>> ranges;
    for (auto& sel : selectors)
        if (auto r = wholeDimRange(sel))
            ranges.push_back(*r);
    std::sort(ranges.begin(), ranges.end());
    int64_t next = lo; // first index not covered yet
    for (auto& [first, last] : ranges) {
        if (first > next)
            break;
        next = std::max(next, last + 1);
        if (next > hi)
            return true;
    }
    return false;
}

// Whether parts of a `width`-bit signal, each a (selector, bit width) pair,
// cover all of its bits. Its declared range is not at hand, so the indices
// the one-dimension selectors name must run without a gap from the lowest
// one written and hold `width` bits: [3:0] and [7:4] cover logic [7:0], as
// [4:1] and [8:5] cover logic [8:1].
bool partsCoverWidth(const std::vector<std::pair<std::string, uint32_t>>& parts, uint32_t width) {
    std::vector<std::string> selectors;
    int64_t lowest = 0;
    uint64_t perIndex = 0; // bits of one index of the first dimension
    for (const auto& [sel, bits] : parts) {
        const auto range = wholeDimRange(sel);
        if (!range)
            continue;
        const uint64_t indices = static_cast<uint64_t>(range->second - range->first) + 1;
        if (bits == 0 || bits % indices != 0 || (perIndex && perIndex != bits / indices))
            return false;
        lowest = selectors.empty() ? range->first : std::min(lowest, range->first);
        perIndex = bits / indices;
        selectors.push_back(sel);
    }
    if (!perIndex || width % perIndex != 0)
        return false;
    return partsCover(selectors, lowest, lowest + static_cast<int64_t>(width / perIndex) - 1);
}

bool referencesAny(const ast::Expression& expr, const std::vector<const ast::Symbol*>& symbols) {
    switch (expr.kind) {
    case ast::ExpressionKind::NamedValue: {
        auto* sym = &expr.as<ast::NamedValueExpression>().symbol;
        return std::find(symbols.begin(), symbols.end(), sym) != symbols.end();
    }
    case ast::ExpressionKind::Conversion:
        return referencesAny(expr.as<ast::ConversionExpression>().operand(), symbols);
    case ast::ExpressionKind::UnaryOp:
        return referencesAny(expr.as<ast::UnaryExpression>().operand(), symbols);
    case ast::ExpressionKind::BinaryOp: {
        auto& bin = expr.as<ast::BinaryExpression>();
        return referencesAny(bin.left(), symbols) || referencesAny(bin.right(), symbols);
    }
    default:
        return false;
    }
}

// Calls fn(instance, path) for each instance of an instance array. The
// elements are stored from the lower index of the declared range up; each
// is named like a generate-array entry: u[0], u[1][2].
template <typename Fn>
void forEachArrayInstance(const ast::InstanceArraySymbol& array, const std::string& arrayPath, Fn&& fn) {
    int32_t index = array.range.lower();
    for (auto* elem : array.elements) {
        const std::string elemPath = arrayPath + "[" + std::to_string(index++) + "]";
        if (!elem)
            continue;
        if (elem->kind == ast::SymbolKind::Instance)
            fn(elem->as<ast::InstanceSymbol>(), elemPath);
        else if (elem->kind == ast::SymbolKind::InstanceArray)
            forEachArrayInstance(elem->as<ast::InstanceArraySymbol>(), elemPath, fn);
    }
}

// Visits what an assignment target reads: the indices that select the part
// it writes (mem[addr] = d reads addr), not the signal it writes.
template <typename Visitor> void visitTargetIndices(const ast::Expression& lhs, Visitor& visitor) {
    switch (lhs.kind) {
    case ast::ExpressionKind::ElementSelect: {
        auto& sel = lhs.as<ast::ElementSelectExpression>();
        sel.selector().visit(visitor);
        visitTargetIndices(sel.value(), visitor);
        return;
    }
    case ast::ExpressionKind::RangeSelect: {
        auto& sel = lhs.as<ast::RangeSelectExpression>();
        sel.left().visit(visitor);
        sel.right().visit(visitor);
        visitTargetIndices(sel.value(), visitor);
        return;
    }
    case ast::ExpressionKind::MemberAccess:
        visitTargetIndices(lhs.as<ast::MemberAccessExpression>().value(), visitor);
        return;
    case ast::ExpressionKind::Conversion:
        visitTargetIndices(lhs.as<ast::ConversionExpression>().operand(), visitor);
        return;
    case ast::ExpressionKind::Concatenation:
        for (auto* operand : lhs.as<ast::ConcatenationExpression>().operands())
            visitTargetIndices(*operand, visitor);
        return;
    default:
        return; // the written signal itself
    }
}

// Whether `sym` is declared inside `sub`: an argument, the return value, or
// a variable of its body or of a block in it.
bool declaredIn(const ast::Symbol& sym, const ast::SubroutineSymbol& sub) {
    for (const ast::Scope* s = sym.getParentScope(); s; s = s->asSymbol().getParentScope()) {
        const ast::Symbol& scope = s->asSymbol();
        if (&scope == &sub)
            return true;
        if (scope.kind == ast::SymbolKind::InstanceBody || scope.kind == ast::SymbolKind::Package ||
            scope.kind == ast::SymbolKind::CompilationUnit || scope.kind == ast::SymbolKind::Root)
            return false;
    }
    return false;
}

// Whether `sub` is a method of a class: its body reads class properties,
// not signals of the design.
bool isClassMethod(const ast::SubroutineSymbol& sub) {
    for (const ast::Scope* s = sub.getParentScope(); s; s = s->asSymbol().getParentScope()) {
        switch (s->asSymbol().kind) {
        case ast::SymbolKind::ClassType:
        case ast::SymbolKind::GenericClassDef:
            return true;
        case ast::SymbolKind::InstanceBody:
        case ast::SymbolKind::Package:
        case ast::SymbolKind::CompilationUnit:
        case ast::SymbolKind::Root:
            return false;
        default:
            break;
        }
    }
    return false;
}

} // anonymous namespace

TransformExtractor::TransformExtractor(slang::ast::Compilation& compilation,
                                       const std::string& topModule,
                                       int maxForUnroll)
    : compilation_(compilation), topModule_(topModule), maxForUnroll_(maxForUnroll) {}

TransformGraph TransformExtractor::extract() {
    graph_ = TransformGraph{};
    tempCounter_ = 0;
    ffQ_.clear();
    ffNext_.clear();
    seqBlocking_.clear();
    unknownConstCounter_ = 0;
    unnamedBlockNames_.clear();
    pendingLoopVars_.clear();
    inlineStack_.clear();
    inlineFrame_ = nullptr;
    inlineFirstNode_ = 0;
    inlineCalls_ = 0;
    inlineRunUsed_ = 0;
    subroutineWrites_.clear();
    subroutineReads_.clear();
    inoutSlices_.clear();

    const ast::InstanceSymbol* topInst = nullptr;
    for (auto* inst : compilation_.getRoot().topInstances) {
        if (inst->name == topModule_) {
            topInst = inst;
            break;
        }
    }
    if (!topInst)
        return graph_;

    // Output-port roots: root_id is the port name; the cone starts at the
    // signal the port is bound to inside the top module.
    for (auto& member : topInst->body.members()) {
        if (member.kind != ast::SymbolKind::Port)
            continue;
        auto& port = member.as<ast::PortSymbol>();
        if (port.direction != ast::ArgumentDirection::Out && port.direction != ast::ArgumentDirection::InOut)
            continue;
        ValueRef ref;
        ref.hier_path = port.internalSymbol ? symbolPath(*port.internalSymbol, "") : std::string(port.name);
        ref.base_name = std::string(port.name);
        ref.kind = ValueRef::Port;
        graph_.roots.push_back(ref);
    }

    instancePaths_.clear();
    instancePaths_[&topInst->body] = "";
    mapInstances(topInst->body, "");
    visitScope(topInst->body, "");
    resolveBlockingRegisters();
    finalizeFlipFlops();
    keyReadsAtWriteGranularity();
    annotateUnsupportedRoots(graph_);
    return graph_;
}

// ---------------------------------------------------------------------------
// Hierarchy
// ---------------------------------------------------------------------------

void TransformExtractor::visitScope(const ast::Scope& scope, const std::string& instPath) {
    const ast::Scope* savedScope = evalScope_;
    evalScope_ = &scope;
    for (auto& member : scope.members()) {
        switch (member.kind) {
        case ast::SymbolKind::ContinuousAssign: {
            const auto& expr = member.as<ast::ContinuousAssignSymbol>().getAssignment();
            if (auto* assignment = expr.as_if<ast::AssignmentExpression>())
                processContinuousAssign(assignment->left(), assignment->right(), instPath);
            break;
        }
        case ast::SymbolKind::Net: {
            // A net declaration assignment drives continuously. A variable initializer runs once.
            const auto& net = member.as<ast::ValueSymbol>();
            if (auto* init = net.getInitializer()) {
                const ast::NamedValueExpression target(net, {net.location, net.location});
                processContinuousAssign(target, *init, instPath);
            }
            break;
        }
        case ast::SymbolKind::ProceduralBlock:
            processProceduralBlock(member.as<ast::ProceduralBlockSymbol>(), instPath);
            break;
        case ast::SymbolKind::Instance:
            visitInstance(member.as<ast::InstanceSymbol>(), instPath, symbolPath(member, instPath));
            break;
        case ast::SymbolKind::InstanceArray:
            visitInstanceArray(member.as<ast::InstanceArraySymbol>(), instPath, symbolPath(member, instPath));
            break;
        case ast::SymbolKind::GenerateBlock: {
            auto& block = member.as<ast::GenerateBlockSymbol>();
            if (!block.isUninstantiated)
                visitScope(block, instPath);
            break;
        }
        case ast::SymbolKind::GenerateBlockArray:
            for (auto& elem : member.as<ast::GenerateBlockArraySymbol>().members()) {
                if (elem.kind != ast::SymbolKind::GenerateBlock)
                    continue;
                auto& block = elem.as<ast::GenerateBlockSymbol>();
                if (!block.isUninstantiated)
                    visitScope(block, instPath);
            }
            break;
        default:
            break;
        }
    }
    evalScope_ = savedScope;
}

void TransformExtractor::visitInstanceArray(const ast::InstanceArraySymbol& array, const std::string& parentPath,
                                            const std::string& arrayPath) {
    forEachArrayInstance(array, arrayPath, [&](const ast::InstanceSymbol& inst, const std::string& path) {
        visitInstance(inst, parentPath, path);
    });
}

void TransformExtractor::mapInstances(const ast::Scope& scope, const std::string& instPath) {
    // The same walk and names as visitScope, before any logic is visited:
    // a reference may name an instance declared further down.
    auto mapOne = [&](const ast::InstanceSymbol& inst, const std::string& path) {
        instancePaths_[&inst.body] = path;
        mapInstances(inst.body, path);
    };
    for (auto& member : scope.members()) {
        switch (member.kind) {
        case ast::SymbolKind::Instance:
            mapOne(member.as<ast::InstanceSymbol>(), symbolPath(member, instPath));
            break;
        case ast::SymbolKind::InstanceArray:
            forEachArrayInstance(member.as<ast::InstanceArraySymbol>(), symbolPath(member, instPath), mapOne);
            break;
        case ast::SymbolKind::GenerateBlock: {
            auto& block = member.as<ast::GenerateBlockSymbol>();
            if (!block.isUninstantiated)
                mapInstances(block, instPath);
            break;
        }
        case ast::SymbolKind::GenerateBlockArray:
            for (auto& elem : member.as<ast::GenerateBlockArraySymbol>().members())
                if (elem.kind == ast::SymbolKind::GenerateBlock &&
                    !elem.as<ast::GenerateBlockSymbol>().isUninstantiated)
                    mapInstances(elem.as<ast::GenerateBlockSymbol>(), instPath);
            break;
        default:
            break;
        }
    }
}

std::optional<std::string> TransformExtractor::declaringInstancePath(const ast::Symbol& sym,
                                                                     const std::string& outsideInstances) const {
    for (const ast::Scope* s = sym.getParentScope(); s; s = s->asSymbol().getParentScope()) {
        const ast::Symbol& scope = s->asSymbol();
        if (scope.kind == ast::SymbolKind::InstanceBody) {
            auto it = instancePaths_.find(&scope);
            if (it == instancePaths_.end())
                return std::nullopt;
            return it->second;
        }
        if (scope.kind == ast::SymbolKind::Package || scope.kind == ast::SymbolKind::CompilationUnit ||
            scope.kind == ast::SymbolKind::Root)
            break;
    }
    return outsideInstances;
}

std::optional<ValueRef> TransformExtractor::hierarchicalRef(const ast::Expression& expr) const {
    if (expr.kind != ast::ExpressionKind::HierarchicalValue)
        return std::nullopt;
    const ast::Symbol* sym = &expr.as<ast::HierarchicalValueExpression>().symbol;
    // An interface member reached through a modport names the member
    // itself; a modport expression port (.p(expr)) has no single signal.
    if (sym->kind == ast::SymbolKind::ModportPort)
        sym = sym->as<ast::ModportPortSymbol>().internalSymbol;
    if (!sym || (sym->kind != ast::SymbolKind::Variable && sym->kind != ast::SymbolKind::Net))
        return std::nullopt;
    const auto instPath = declaringInstancePath(*sym, "");
    if (!instPath)
        return std::nullopt;
    ValueRef ref;
    ref.hier_path = symbolPath(*sym, *instPath);
    ref.base_name = std::string(sym->name);
    ref.kind = ValueRef::Net;
    return ref;
}

void TransformExtractor::visitInstance(const ast::InstanceSymbol& inst, const std::string& parentPath,
                                       const std::string& childPath) {
    // Port connections join the parent's cones to the child's: an input
    // port is driven by its actual expression, an output port drives its
    // actual signal, and an inout port is linked both ways (see
    // linkInoutBySlices). Interface ports are not linked.
    for (auto* conn : inst.getPortConnections()) {
        if (!conn)
            continue;
        auto* port = conn->port.as_if<ast::PortSymbol>();
        if (!port || !port->internalSymbol)
            continue;
        const ast::Expression* actual = conn->getExpression();
        if (!actual || actual->bad())
            continue;
        const auto dir = port->direction;
        if (dir != ast::ArgumentDirection::In && dir != ast::ArgumentDirection::Out &&
            dir != ast::ArgumentDirection::InOut)
            continue;
        const bool inout = dir == ast::ArgumentDirection::InOut;

        ValueRef inner;
        inner.hier_path = symbolPath(*port->internalSymbol, childPath);
        inner.base_name = std::string(port->internalSymbol->name);
        const uint32_t width = port->getType().getBitWidth();
        const std::string loc = sourceLoc(*actual);

        const ast::Expression* lhs = actual;
        if (lhs->kind == ast::ExpressionKind::Assignment)
            lhs = &lhs->as<ast::AssignmentExpression>().left();

        if (inout && linkInoutBySlices(*lhs, inner, port->getType(), parentPath, loc))
            continue;

        // An inout actual that touches a net linked per slice, but cannot be
        // linked per slice itself, is linked to that net as a whole (so every
        // reader of one of its slices sees the link): approximate.
        const int32_t savedEvent = currentEvent_;
        auto outTarget = [&](const ast::Expression& e) {
            ValueRef ref = makeNamedRef(e, parentPath);
            if (currentEvent_ != savedEvent && inoutSlices_.count(ref.hier_path))
                ref.selector.clear();
            return ref;
        };
        if (inout) {
            std::vector<const ast::Expression*> operands{lhs};
            if (lhs->kind == ast::ExpressionKind::Concatenation) {
                auto ops = lhs->as<ast::ConcatenationExpression>().operands();
                operands.assign(ops.begin(), ops.end());
            }
            std::string sliced;
            for (auto* op : operands)
                if (auto ref = simpleNamedRef(*op, parentPath); ref && inoutSlices_.count(ref->hier_path))
                    sliced = ref->hier_path;
            if (operands.size() > 1 || !sliced.empty())
                currentEvent_ = static_cast<int32_t>(recordUnsupported(
                    "inout_concat",
                    "inout port " + inner.hier_path + " is connected to " +
                        (sliced.empty() ? std::string("a concatenation")
                                        : "part of inout net " + sliced + ", which is joined from a concatenation,") +
                        " that cannot be linked slice by slice; linked as a whole signal",
                    loc));
        }

        if (dir != ast::ArgumentDirection::Out) {
            TransformNode node;
            node.op_kind = TransformNode::Alias;
            node.op_detail = inout ? "port_inout_in" : "port_in";
            node.inputs.push_back(decomposeExpr(*lhs, parentPath));
            node.output = inner;
            node.bit_width = width;
            node.source_loc = loc;
            emit(std::move(node));
            if (!inout)
                continue;
        }

        const std::string outDetail = inout ? "port_inout_out" : "port_out";
        if (lhs->kind == ast::ExpressionKind::Concatenation) {
            uint32_t offset = lhs->type->getBitWidth();
            for (auto* operand : lhs->as<ast::ConcatenationExpression>().operands()) {
                const uint32_t w = operand->type->getBitWidth();
                offset -= w;
                TransformNode node;
                node.op_kind = TransformNode::Alias;
                node.op_detail =
                    outDetail + "_slice[" + std::to_string(offset + w - 1) + ":" + std::to_string(offset) + "]";
                node.inputs.push_back(inner);
                node.output = outTarget(*operand);
                node.bit_width = w;
                node.source_loc = loc;
                emit(std::move(node));
            }
            currentEvent_ = savedEvent;
            continue;
        }
        TransformNode node;
        node.op_kind = TransformNode::Alias;
        node.op_detail = outDetail;
        node.inputs.push_back(inner);
        node.output = outTarget(*lhs);
        node.bit_width = width;
        node.source_loc = loc;
        emit(std::move(node));
        currentEvent_ = savedEvent;
    }

    visitScope(inst.body, childPath);
}

std::optional<ValueRef> TransformExtractor::simpleNamedRef(const ast::Expression& expr, const std::string& instPath) {
    const ast::Expression* e = &expr;
    while (e->kind == ast::ExpressionKind::Conversion)
        e = &e->as<ast::ConversionExpression>().operand();
    if (e->kind == ast::ExpressionKind::RangeSelect || e->kind == ast::ExpressionKind::ElementSelect) {
        const ast::Expression& base = e->kind == ast::ExpressionKind::RangeSelect
                                          ? e->as<ast::RangeSelectExpression>().value()
                                          : e->as<ast::ElementSelectExpression>().value();
        if (base.kind != ast::ExpressionKind::NamedValue)
            return std::nullopt;
    } else if (e->kind != ast::ExpressionKind::NamedValue) {
        return std::nullopt;
    }
    ValueRef ref = makeNamedRef(*e, instPath);
    if (ref.selector.find('?') != std::string::npos)
        return std::nullopt;
    return ref;
}

bool TransformExtractor::linkInoutBySlices(const ast::Expression& actual, const ValueRef& inner,
                                           const ast::Type& innerType, const std::string& parentPath,
                                           const std::string& loc) {
    // An inout port and its actual are one net. When the actual is a
    // concatenation ({pa, pb}), linking the port as a whole both ways would
    // join pa's and pb's cones; each operand is linked to its own slice of
    // the port instead. The port remembers its slices, so a submodule
    // inout it is passed to whole is linked slice by slice too. Slices are
    // keyed by bit index, so the port must be declared [W-1:0].
    const uint32_t width = innerType.getBitWidth();
    if (!innerType.isIntegral() || !innerType.hasFixedRange())
        return false;
    const auto range = innerType.getFixedRange();
    if (range.right != 0 || range.left != static_cast<int32_t>(width) - 1)
        return false;
    std::vector<std::pair<ValueRef, std::string>> links; // outer ref, inner selector
    if (actual.kind == ast::ExpressionKind::Concatenation) {
        auto operands = actual.as<ast::ConcatenationExpression>().operands();
        if (operands.size() < 2)
            return false;
        uint32_t offset = actual.type->getBitWidth();
        if (offset != width)
            return false;
        for (auto* op : operands) {
            const uint32_t w = op->type->getBitWidth();
            offset -= w;
            auto ref = simpleNamedRef(*op, parentPath);
            if (!ref || w == 0)
                return false;
            // A sliced net may only be named whole-slice by slice.
            if (auto it = inoutSlices_.find(ref->hier_path);
                it != inoutSlices_.end() &&
                std::find(it->second.begin(), it->second.end(), ref->selector) == it->second.end())
                return false;
            links.emplace_back(*ref, "[" + std::to_string(offset + w - 1) + ":" + std::to_string(offset) + "]");
        }
    } else {
        auto ref = simpleNamedRef(actual, parentPath);
        if (!ref || !ref->selector.empty() || actual.type->getBitWidth() != width)
            return false;
        auto it = inoutSlices_.find(ref->hier_path);
        if (it == inoutSlices_.end())
            return false;
        for (const auto& sel : it->second) {
            ValueRef outer = *ref;
            outer.selector = sel;
            links.emplace_back(std::move(outer), sel);
        }
    }

    std::vector<std::string>& slices = inoutSlices_[inner.hier_path];
    slices.clear();
    for (auto& [outer, sel] : links) {
        ValueRef part = inner;
        part.selector = sel;
        const auto bits = firstDimRange(sel);
        const uint32_t w = bits ? static_cast<uint32_t>(bits->second - bits->first + 1) : 0;

        TransformNode in;
        in.op_kind = TransformNode::Alias;
        in.op_detail = "port_inout_in_slice" + sel;
        in.inputs.push_back(outer);
        in.output = part;
        in.bit_width = w;
        in.source_loc = loc;
        emit(std::move(in));

        TransformNode out;
        out.op_kind = TransformNode::Alias;
        out.op_detail = "port_inout_out_slice" + sel;
        out.inputs.push_back(part);
        out.output = outer;
        out.bit_width = w;
        out.source_loc = loc;
        emit(std::move(out));
        slices.push_back(sel);
    }
    return true;
}

std::string TransformExtractor::unnamedBlockSegment(const ast::Symbol& block) const {
    // Variables declared in an unnamed begin/end (or fork/join) block are
    // distinct from same-named ones elsewhere; the block is named like
    // Verilator does: "unnamedblk<N>", N counting those blocks of its scope.
    // Loop scopes get no segment: their variables are unrolled constants.
    auto isBeginEnd = [](const ast::Symbol& s) {
        using slang::syntax::SyntaxKind;
        return s.kind == ast::SymbolKind::StatementBlock && s.name.empty() && s.getSyntax() &&
               (s.getSyntax()->kind == SyntaxKind::SequentialBlockStatement ||
                s.getSyntax()->kind == SyntaxKind::ParallelBlockStatement);
    };
    if (!isBeginEnd(block))
        return {};
    auto it = unnamedBlockNames_.find(&block);
    if (it != unnamedBlockNames_.end())
        return it->second;
    const ast::Scope* parent = block.getParentScope();
    if (!parent)
        return {};
    uint32_t n = 0;
    for (auto& member : parent->members())
        if (isBeginEnd(member))
            unnamedBlockNames_[&member] = "unnamedblk" + std::to_string(++n);
    it = unnamedBlockNames_.find(&block);
    return it == unnamedBlockNames_.end() ? std::string() : it->second;
}

std::string TransformExtractor::symbolPath(const ast::Symbol& sym, const std::string& instPath) const {
    // Walk from the symbol up to the instance body that declares it. Named
    // generate blocks, generate-array entries, statement blocks (named or
    // not) and subroutines each contribute one segment.
    std::vector<std::string> parts{std::string(sym.name)};
    bool inInstance = false;
    std::string package;
    const ast::Scope* scope = sym.getParentScope();
    while (scope) {
        const ast::Symbol& s = scope->asSymbol();
        if (s.kind == ast::SymbolKind::InstanceBody) {
            inInstance = true;
            break;
        }
        if (s.kind == ast::SymbolKind::Package) {
            package = std::string(s.name);
            break;
        }
        if (s.kind == ast::SymbolKind::CompilationUnit || s.kind == ast::SymbolKind::Root)
            break;
        if (s.kind == ast::SymbolKind::GenerateBlock) {
            auto& block = s.as<ast::GenerateBlockSymbol>();
            const ast::Scope* parent = block.getParentScope();
            if (block.arrayIndex && parent && parent->asSymbol().kind == ast::SymbolKind::GenerateBlockArray) {
                parts.push_back(std::string(parent->asSymbol().name) + "[" + block.arrayIndex->toString() + "]");
                scope = parent->asSymbol().getParentScope();
                continue;
            }
            parts.push_back(block.getExternalName());
        } else if (!s.name.empty()) {
            parts.push_back(std::string(s.name));
        } else if (s.kind == ast::SymbolKind::StatementBlock) {
            if (std::string seg = unnamedBlockSegment(s); !seg.empty())
                parts.push_back(std::move(seg));
        }
        scope = s.getParentScope();
    }

    std::string local;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        if (!local.empty())
            local += ".";
        local += *it;
    }
    if (!package.empty())
        return package + "::" + local;
    if (!inInstance || instPath.empty())
        return local;
    return instPath + "." + local;
}

// ---------------------------------------------------------------------------
// Continuous assignments
// ---------------------------------------------------------------------------

void TransformExtractor::processContinuousAssign(const ast::Expression& lhs, const ast::Expression& rhs,
                                                 const std::string& instPath) {
    // LHS concatenation: one alias per element, carrying its bit range of
    // the RHS (parity with the equivalent split assigns).
    if (lhs.kind == ast::ExpressionKind::Concatenation) {
        ValueRef rhsRef = decomposeExpr(rhs, instPath);
        uint32_t bitOffset = lhs.type->getBitWidth(); // concat is MSB-first
        for (auto* operand : lhs.as<ast::ConcatenationExpression>().operands()) {
            const uint32_t elemWidth = operand->type->getBitWidth();
            bitOffset -= elemWidth;
            TransformNode aliasNode;
            aliasNode.op_kind = TransformNode::Alias;
            aliasNode.op_detail =
                "lhs_concat_slice[" + std::to_string(bitOffset + elemWidth - 1) + ":" + std::to_string(bitOffset) + "]";
            aliasNode.output = makeNamedRef(*operand, instPath);
            aliasNode.inputs.push_back(rhsRef);
            aliasNode.bit_width = elemWidth;
            aliasNode.source_loc = sourceLoc(lhs);
            emit(std::move(aliasNode));
        }
        return;
    }

    TransformNode node;
    node.op_kind = TransformNode::Alias;
    node.op_detail = "assign";
    node.output = makeNamedRef(lhs, instPath);
    node.inputs.push_back(decomposeExpr(rhs, instPath));
    node.bit_width = lhs.type->getBitWidth();
    node.source_loc = sourceLoc(lhs);
    emit(std::move(node));
}

// ---------------------------------------------------------------------------
// Procedural blocks
// ---------------------------------------------------------------------------

void TransformExtractor::processProceduralBlock(const ast::ProceduralBlockSymbol& block, const std::string& instPath) {
    using PBK = ast::ProceduralBlockKind;
    const ast::Statement& body = block.getBody();
    switch (block.procedureKind) {
    case PBK::AlwaysComb:
        runProcedure(body, instPath, false);
        return;
    case PBK::AlwaysFF:
        runProcedure(body, instPath, true);
        return;
    case PBK::Always: {
        // always @(posedge clk ...) is a register block, always @* a
        // combinational one. A level-sensitive list is analyzed as
        // always @*; it is approximate only when it misses a signal the
        // block reads (simulation would then differ from synthesis).
        const ast::TimingControl* timing =
            body.kind == ast::StatementKind::Timed ? &body.as<ast::TimedStatement>().timing : nullptr;
        if (timing) {
            std::vector<const ast::Symbol*> edges;
            collectEdgeSignals(*timing, edges);
            if (!edges.empty()) {
                runProcedure(body, instPath, true);
                return;
            }
        }
        const size_t firstNode = graph_.nodes.size();
        const std::set<std::string> reads = runProcedure(body, instPath, false);
        if (timing && timing->kind == ast::TimingControlKind::ImplicitEvent)
            return;
        std::set<std::string> listed;
        std::vector<const ast::TimingControl*> pending{timing};
        bool levelList = timing != nullptr;
        while (!pending.empty() && levelList) {
            const ast::TimingControl* t = pending.back();
            pending.pop_back();
            if (t->kind == ast::TimingControlKind::EventList) {
                for (auto* ev : t->as<ast::EventListControl>().events)
                    if (ev)
                        pending.push_back(ev);
            } else if (t->kind == ast::TimingControlKind::SignalEvent) {
                const ast::Expression* e = &t->as<ast::SignalEventControl>().expr;
                while (e->kind == ast::ExpressionKind::Conversion)
                    e = &e->as<ast::ConversionExpression>().operand();
                if (e->kind == ast::ExpressionKind::NamedValue)
                    listed.insert(symbolPath(e->as<ast::NamedValueExpression>().symbol, instPath));
                else if (auto hier = hierarchicalRef(*e))
                    listed.insert(hier->hier_path); // @(b.data)
            } else {
                levelList = false; // a delay or another kind of event control
            }
        }
        const std::string loc = sourceLoc(block.location);
        if (!levelList) {
            markApproximateSince(firstNode, recordUnsupported("procedural_block",
                                                              "always block without an @* or edge event "
                                                              "control, analyzed as always @*",
                                                              loc));
            return;
        }
        constexpr size_t kMaxNamed = 5;
        std::string missing;
        size_t missed = 0;
        for (auto& r : reads) {
            if (listed.count(r) || ++missed > kMaxNamed)
                continue;
            missing += missing.empty() ? r : ", " + r;
        }
        if (missed > kMaxNamed)
            missing += ", ... (" + std::to_string(missed - kMaxNamed) + " more)";
        if (missed)
            markApproximateSince(
                firstNode, recordUnsupported("sensitivity_list",
                                             "sensitivity list misses " + missing + ", analyzed as always @*", loc));
        return;
    }
    default:
        break;
    }

    // always_latch / initial / final are not decomposed. A latch still
    // drives its targets: give each one an unknown driver so every cone
    // reading it is approximate and the event can name those roots.
    const char* pk = "other";
    switch (block.procedureKind) {
    case PBK::AlwaysLatch:
        pk = "always_latch";
        break;
    case PBK::Initial:
        pk = "initial";
        break;
    case PBK::Final:
        pk = "final";
        break;
    default:
        break;
    }
    const std::string loc = sourceLoc(block.location);
    const uint32_t evt =
        recordUnsupported("procedural_block", std::string("unsupported procedural block kind: ") + pk, loc);
    if (block.procedureKind != PBK::AlwaysLatch)
        return;
    std::vector<TargetInfo> targets;
    collectTargets(body, instPath, targets);
    for (auto& t : targets) {
        TransformNode node;
        node.op_kind = TransformNode::UnknownOp;
        node.op_detail = "unsupported:always_latch";
        node.output = t.ref;
        node.bit_width = t.width;
        node.source_loc = loc;
        node.approximate = true;
        node.unsupported_event = static_cast<int32_t>(evt);
        emit(std::move(node));
    }
}

void TransformExtractor::markApproximateSince(size_t firstNode, uint32_t event) {
    for (size_t i = firstNode; i < graph_.nodes.size(); ++i) {
        auto& node = graph_.nodes[i];
        node.approximate = true;
        if (node.unsupported_event < 0)
            node.unsupported_event = static_cast<int32_t>(event);
    }
}

std::set<std::string> TransformExtractor::runProcedure(const ast::Statement& body, const std::string& instPath,
                                                       bool sequential) {
    ProcContext ctx;
    ctx.sequential = sequential;
    ProcContext* saved = proc_;
    proc_ = &ctx;

    const ast::Statement* stmt = &body;
    std::vector<const ast::Symbol*> edges;
    if (stmt->kind == ast::StatementKind::Timed) {
        auto& timed = stmt->as<ast::TimedStatement>();
        collectEdgeSignals(timed.timing, edges);
        stmt = &timed.stmt;
    }

    // An asynchronous reset is not D-side logic. When a register block
    // with more than one edge starts with `if (<edge signal>) ... else ...`,
    // the first branch only loads reset values: its targets are registers,
    // and the next-state logic is the else branch.
    if (sequential && edges.size() > 1) {
        const ast::Statement* first = stmt;
        while (first->kind == ast::StatementKind::Block)
            first = &first->as<ast::BlockStatement>().body;
        if (first->kind == ast::StatementKind::Conditional) {
            auto& cond = first->as<ast::ConditionalStatement>();
            if (cond.conditions.size() == 1 && !cond.conditions[0].pattern &&
                referencesAny(*cond.conditions[0].expr, edges)) {
                std::vector<TargetInfo> resetTargets;
                collectTargets(cond.ifTrue, instPath, resetTargets);
                for (auto& t : resetTargets) {
                    ValueRef q = t.ref;
                    q.kind = ValueRef::FfQ;
                    ffQ_.try_emplace(q.hier_path, q);
                }
                stmt = cond.ifFalse;
            }
        }
    }

    if (stmt)
        execStatement(*stmt, instPath);
    proc_ = saved;
    commitProcedure(ctx);
    return std::move(ctx.externalReads);
}

void TransformExtractor::execStatement(const ast::Statement& stmt, const std::string& instPath) {
    using SK = ast::StatementKind;
    switch (stmt.kind) {
    case SK::Empty:
    case SK::ImmediateAssertion:
    case SK::ConcurrentAssertion:
        return;
    case SK::List: {
        auto& list = stmt.as<ast::StatementList>();
        // slang declares for-loop variables in a statement just before
        // the loop; they are unrolled, not signals.
        for (auto* child : list.list) {
            if (child && child->kind == SK::ForLoop)
                for (auto* var : child->as<ast::ForLoopStatement>().loopVars)
                    pendingLoopVars_.insert(var);
        }
        for (auto* child : list.list)
            if (child)
                execStatement(*child, instPath);
        return;
    }
    case SK::Block: {
        auto& block = stmt.as<ast::BlockStatement>();
        if (block.blockKind != ast::StatementBlockKind::Sequential) {
            execUnsupported(stmt, instPath, "procedural_statement", "fork/join block in a procedural block");
            return;
        }
        execStatement(block.body, instPath);
        return;
    }
    case SK::ExpressionStatement: {
        auto& expr = stmt.as<ast::ExpressionStatement>().expr;
        if (expr.kind == ast::ExpressionKind::Assignment) {
            execAssignment(expr.as<ast::AssignmentExpression>(), instPath);
            return;
        }
        if (expr.kind == ast::ExpressionKind::Call) {
            auto& call = expr.as<ast::CallExpression>();
            if (!call.isSystemCall())
                execSubroutineCall(call, stmt, instPath);
            return; // $display and friends carry no data flow
        }
        execUnsupported(stmt, instPath, "procedural_statement",
                        "unsupported expression statement in a procedural block");
        return;
    }
    case SK::Return: {
        auto& ret = stmt.as<ast::ReturnStatement>();
        if (inlineFrame_ && inlineFrame_->ret && ret.expr) {
            assignTarget(*inlineFrame_->ret, decomposeExpr(*ret.expr, instPath), ret.expr->type->getBitWidth(),
                         sourceLoc(*ret.expr), true);
            return;
        }
        execUnsupported(stmt, instPath, "procedural_statement", "return statement in a procedural block");
        return;
    }
    case SK::VariableDeclaration: {
        auto& decl = stmt.as<ast::VariableDeclStatement>();
        if (pendingLoopVars_.count(&decl.symbol))
            return;
        if (auto* init = decl.symbol.getInitializer()) {
            ValueRef target;
            target.hier_path = symbolPath(decl.symbol, instPath);
            target.base_name = std::string(decl.symbol.name);
            assignTarget(target, decomposeExpr(*init, instPath), decl.symbol.getType().getBitWidth(), sourceLoc(*init),
                         true);
        }
        return;
    }
    case SK::Conditional:
        execConditional(stmt.as<ast::ConditionalStatement>(), instPath);
        return;
    case SK::Case:
        execCase(stmt.as<ast::CaseStatement>(), instPath);
        return;
    case SK::ForLoop:
        execForLoop(stmt.as<ast::ForLoopStatement>(), instPath);
        return;
    case SK::Timed:
        execStatement(stmt.as<ast::TimedStatement>().stmt, instPath);
        return;
    default:
        execUnsupported(stmt, instPath, "procedural_statement",
                        std::string("unsupported ") + std::string(toString(stmt.kind)) +
                            " statement in a procedural block");
        return;
    }
}

void TransformExtractor::execAssignment(const ast::AssignmentExpression& assign, const std::string& instPath) {
    const ast::Expression& lhs = assign.left();
    const bool blocking = !assign.isNonBlocking();
    const std::string loc = sourceLoc(lhs);

    const ast::Expression* savedCompound = compoundLhs_;
    compoundLhs_ = assign.isCompound() ? &lhs : nullptr;
    ValueRef value = decomposeExpr(assign.right(), instPath);
    compoundLhs_ = savedCompound;

    if (lhs.kind == ast::ExpressionKind::Concatenation) {
        uint32_t offset = lhs.type->getBitWidth();
        for (auto* operand : lhs.as<ast::ConcatenationExpression>().operands()) {
            const uint32_t w = operand->type->getBitWidth();
            offset -= w;
            TransformNode slice;
            slice.op_kind = TransformNode::Slice;
            slice.op_detail = "range[" + std::to_string(offset + w - 1) + ":" + std::to_string(offset) + "]";
            slice.inputs.push_back(value);
            slice.bit_width = w;
            slice.source_loc = loc;
            assignOperand(*operand, emitTemp(std::move(slice)), instPath, loc, blocking);
        }
        return;
    }

    assignOperand(lhs, std::move(value), instPath, loc, blocking);
}

void TransformExtractor::assignOperand(const ast::Expression& lhs, ValueRef value, const std::string& instPath,
                                       const std::string& loc, bool blocking) {
    // A write through a run-time index (mem[addr] = d) depends on the index.
    std::vector<ValueRef> indexInputs;
    for (const ast::Expression* e = &lhs;;) {
        if (e->kind == ast::ExpressionKind::ElementSelect) {
            auto& sel = e->as<ast::ElementSelectExpression>();
            if (!isConstantExpr(sel.selector()))
                indexInputs.push_back(decomposeExpr(sel.selector(), instPath));
            e = &sel.value();
        } else if (e->kind == ast::ExpressionKind::RangeSelect) {
            auto& sel = e->as<ast::RangeSelectExpression>();
            if (!isConstantExpr(sel.left()))
                indexInputs.push_back(decomposeExpr(sel.left(), instPath));
            e = &sel.value();
        } else if (e->kind == ast::ExpressionKind::MemberAccess) {
            e = &e->as<ast::MemberAccessExpression>().value();
        } else {
            break;
        }
    }
    if (!indexInputs.empty()) {
        TransformNode write;
        write.op_kind = TransformNode::Mux;
        write.op_detail = "indexed_write";
        write.inputs = std::move(indexInputs);
        write.inputs.push_back(value);
        write.bit_width = lhs.type->getBitWidth();
        write.source_loc = loc;
        value = emitTemp(std::move(write));
    }

    assignTarget(makeNamedRef(lhs, instPath), value, lhs.type->getBitWidth(), loc, blocking);
}

void TransformExtractor::assignTarget(const ValueRef& target, const ValueRef& value, uint32_t width,
                                      const std::string& loc, bool blocking) {
    if (!proc_)
        return;
    ProcTarget entry;
    entry.target = target;
    entry.target.kind = ValueRef::Net;
    entry.value = value;
    entry.width = width;
    entry.loc = loc;
    // In combinational blocks every assignment is visible to later reads.
    entry.blocking = blocking || !proc_->sequential;
    // A whole-signal write replaces what earlier part writes left, so the
    // part entries that remain always postdate the whole value.
    if (target.selector.empty()) {
        const std::string prefix = target.hier_path + "[";
        auto it = proc_->state.lower_bound(prefix);
        while (it != proc_->state.end() && it->first.compare(0, prefix.size(), prefix) == 0)
            it = proc_->state.erase(it);
    }
    // Two runtime indices both print as "[?]" but can address different
    // elements. Keep each indexed write, and never forward one as an
    // exact match for a subsequent dynamic read.
    std::string key = target.dynamicSelect() ? target.hier_path + "[?]@" + value.hier_path : target.canonical();
    proc_->state.insert_or_assign(std::move(key), std::move(entry));
}

const TransformExtractor::ProcTarget* TransformExtractor::readState(const ValueRef& ref) const {
    if (!proc_)
        return nullptr;
    auto it = proc_->state.find(ref.canonical());
    if (it == proc_->state.end() || !it->second.blocking)
        return nullptr; // '<=' targets keep their old value until the block ends
    if (!ref.selector.empty()) {
        const auto prefix = ref.hier_path + "[?]@";
        for (auto part = proc_->state.lower_bound(prefix);
             part != proc_->state.end() && part->first.starts_with(prefix); ++part)
            if (part->second.blocking && mayOverlap(ref.selector, part->second.target.selector))
                return nullptr; // readSignal must merge the indexed writes too
    }
    return &it->second;
}

ValueRef TransformExtractor::readSignal(const ValueRef& ref, const ast::Expression& read, const std::string& partSel) {
    if (!proc_)
        return ref;
    const ProcTarget* whole = readState(ref);
    std::vector<ValueRef> parts;
    std::vector<std::string> partSelectors;
    const std::string prefix = ref.hier_path + "[";
    for (auto it = proc_->state.lower_bound(prefix);
         it != proc_->state.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it)
        if (it->second.blocking && (partSel.empty() || mayOverlap(partSel, it->second.target.selector))) {
            parts.push_back(it->second.value);
            partSelectors.push_back(it->second.target.selector);
        }
    if (whole && parts.empty())
        return whole->value;

    // Part writes that cover every bit read (rev[i] = x[7-i] for each i)
    // leave nothing of the value from before the block to read.
    bool covered = false;
    if (!whole && !parts.empty()) {
        std::optional<std::pair<int64_t, int64_t>> span;
        if (!partSel.empty()) {
            span = wholeDimRange(partSel);
        } else if (read.type->hasFixedRange()) {
            const auto range = read.type->getFixedRange();
            span = std::make_pair(int64_t(range.lower()), int64_t(range.upper()));
        }
        covered = span && partsCover(partSelectors, span->first, span->second);
    }
    if (covered && parts.size() == 1)
        return parts.front();
    if (parts.empty())
        return oldValue(ref, read);

    // Parts written after the last whole write (m = '0; m[i] = ...; y = m)
    // override bits of the whole value: the read sees all of them.
    TransformNode merge;
    merge.op_kind = TransformNode::Concat;
    merge.op_detail = "part_merge";
    if (whole)
        merge.inputs.push_back(whole->value);
    else if (!covered)
        merge.inputs.push_back(oldValue(ref, read));
    merge.inputs.insert(merge.inputs.end(), parts.begin(), parts.end());
    merge.bit_width = read.type->getBitWidth();
    merge.source_loc = sourceLoc(read);
    return emitTemp(std::move(merge));
}

ValueRef TransformExtractor::oldValue(const ValueRef& ref, const ast::Expression& read) {
    if (!isInlinedLocal(ref)) {
        proc_->externalReads.insert(ref.hier_path); // reads the value from before the block
        return ref;
    }
    return staleValue(ref, read.type->getBitWidth());
}

bool TransformExtractor::isInlinedLocal(const ValueRef& ref) const {
    return inlineFrame_ && ref.hier_path.compare(0, inlineFrame_->localPrefix.size(), inlineFrame_->localPrefix) == 0;
}

ValueRef TransformExtractor::staleValue(const ValueRef& ref, uint32_t width) {
    // A variable of the function being inlined that this call has not
    // written yet: what it holds is not a signal of the design. Its event
    // is recorded only if the call's value depends on it (linkStaleReads).
    InlineFrame* frame = inlineFrame_;
    for (auto& [id, var] : frame->staleValues)
        if (var == ref)
            return graph_.nodes[id].output;
    TransformNode node;
    node.op_kind = TransformNode::UnknownOp;
    node.op_detail = "unsupported:function_call";
    node.bit_width = width;
    node.source_loc = frame->loc;
    node.approximate = true;
    ValueRef value = emitTemp(std::move(node));
    frame->staleValues.emplace(static_cast<uint32_t>(graph_.nodes.size() - 1), ref);
    return value;
}

void TransformExtractor::linkStaleReads(const InlineFrame& frame, const ValueRef& result, size_t firstNode) {
    if (frame.staleValues.empty())
        return;
    // The call's nodes all drive temporaries: walk back from its value.
    std::unordered_map<std::string, uint32_t> byOutput;
    for (size_t i = firstNode; i < graph_.nodes.size(); ++i)
        byOutput.emplace(graph_.nodes[i].output.hier_path, static_cast<uint32_t>(i));
    std::unordered_set<std::string> seen;
    std::vector<std::string> work{result.hier_path};
    std::set<uint32_t> reached; // stale nodes, in read order
    while (!work.empty()) {
        const std::string sig = std::move(work.back());
        work.pop_back();
        auto it = byOutput.find(sig);
        if (it == byOutput.end() || !seen.insert(sig).second)
            continue;
        const auto& node = graph_.nodes[it->second];
        if (frame.staleValues.count(it->second) && node.unsupported_event < 0)
            reached.insert(it->second);
        for (const auto& input : node.inputs)
            work.push_back(input.hier_path);
    }
    if (reached.empty())
        return; // stale values the call does not return: nothing is approximate
    const int32_t evt = static_cast<int32_t>(
        recordUnsupported("function_call",
                          "function " + frame.name + " inlined approximately: it reads " +
                              frame.staleValues.at(*reached.begin()).hier_path + " before writing it",
                          frame.loc));
    for (uint32_t id : reached)
        graph_.nodes[id].unsupported_event = evt;
}

ValueRef TransformExtractor::holdValue(const ProcTarget& entry, const ProcState& branch, const std::string& loc) {
    // A path that does not assign the target keeps its current value: the
    // register output in a register block, the signal itself (a latch) in
    // a combinational one. A variable of the function being inlined holds
    // no signal of the design: what the path assigned to those bits through
    // the whole variable or other parts of it (f = x; if (en) f[0] = 0;),
    // or, for bits this call never assigned, an unknown value (staleValue);
    // never a primary input named after the variable.
    if (!isInlinedLocal(entry.target))
        return entry.target;
    if (auto value = assignedValue(branch, entry, loc))
        return *value;
    return staleValue(entry.target, entry.width);
}

std::optional<ValueRef> TransformExtractor::assignedValue(const ProcState& state, const ProcTarget& entry,
                                                          const std::string& loc) {
    const ValueRef& target = entry.target;
    const ProcTarget* whole = nullptr;
    if (!target.selector.empty())
        if (auto it = state.find(target.hier_path); it != state.end())
            whole = &it->second;
    // Part entries postdate the whole entry (assignTarget): those that may
    // share bits with the target override the whole value there.
    std::vector<ValueRef> parts;
    std::vector<std::string> selectors;
    std::vector<std::pair<std::string, uint32_t>> sized;
    const std::string prefix = target.hier_path + "[";
    for (auto it = state.lower_bound(prefix); it != state.end() && it->first.compare(0, prefix.size(), prefix) == 0;
         ++it) {
        const ProcTarget& part = it->second;
        if (!target.selector.empty() && !mayOverlap(target.selector, part.target.selector))
            continue;
        parts.push_back(part.value);
        selectors.push_back(part.target.selector);
        sized.emplace_back(part.target.selector, part.width);
    }
    bool covered = false;
    if (!parts.empty()) {
        if (target.selector.empty())
            covered = partsCoverWidth(sized, entry.width);
        else if (const auto span = wholeDimRange(target.selector))
            covered = partsCover(selectors, span->first, span->second);
    }
    if (covered && parts.size() == 1)
        return parts.front();
    if (!covered && !whole)
        return std::nullopt; // some bits hold what an earlier call left
    if (!covered && parts.empty())
        return whole->value;
    TransformNode merge;
    merge.op_kind = TransformNode::Concat;
    merge.op_detail = "part_merge";
    if (!covered)
        merge.inputs.push_back(whole->value);
    merge.inputs.insert(merge.inputs.end(), parts.begin(), parts.end());
    merge.bit_width = entry.width;
    merge.source_loc = loc;
    return emitTemp(std::move(merge));
}

void TransformExtractor::mergeBranches(const ValueRef& select, const ProcState& before,
                                       const std::vector<const ProcState*>& arms, const std::string& muxDetail,
                                       const std::string& loc) {
    std::set<std::string> keys;
    for (const ProcState* arm : arms)
        for (auto& [k, _] : *arm)
            keys.insert(k);

    for (auto& key : keys) {
        const ProcTarget* any = nullptr;
        for (const ProcState* arm : arms) {
            if (auto it = arm->find(key); it != arm->end()) {
                any = &it->second;
                break;
            }
        }
        auto valueIn = [&](const ProcState& branch) -> ValueRef {
            if (auto it = branch.find(key); it != branch.end())
                return it->second.value;
            if (auto it = before.find(key); it != before.end())
                return it->second.value;
            return holdValue(*any, branch, loc);
        };
        ProcTarget merged = *any;
        std::vector<ValueRef> values;
        for (const ProcState* arm : arms)
            values.push_back(valueIn(*arm));
        // Equal only when both are the same signal or the same constant
        // value: arms assigning 1'b1 and 1'b0 still need the mux.
        const bool same =
            std::all_of(values.begin(), values.end(), [&](const ValueRef& v) { return v == values.front(); });
        if (same) {
            merged.value = values.front();
        } else {
            TransformNode mux;
            mux.op_kind = TransformNode::Mux;
            mux.op_detail = muxDetail;
            mux.inputs.push_back(select);
            mux.inputs.insert(mux.inputs.end(), values.begin(), values.end());
            mux.bit_width = any->width;
            mux.source_loc = loc;
            merged.value = emitTemp(std::move(mux));
        }
        proc_->state.insert_or_assign(key, std::move(merged));
    }
}

void TransformExtractor::execConditional(const ast::ConditionalStatement& stmt, const std::string& instPath) {
    const std::string loc = sourceLoc(stmt.sourceRange.start());

    // A condition fixed at elaboration time selects one branch.
    bool allConstant = true;
    bool taken = true;
    for (auto& c : stmt.conditions) {
        std::optional<int64_t> v;
        if (!c.pattern && isConstantExpr(*c.expr))
            v = evalInt(*c.expr);
        if (!v) {
            allConstant = false;
            break;
        }
        taken = taken && *v != 0;
    }
    if (allConstant && !stmt.conditions.empty()) {
        if (taken)
            execStatement(stmt.ifTrue, instPath);
        else if (stmt.ifFalse)
            execStatement(*stmt.ifFalse, instPath);
        return;
    }

    ValueRef cond;
    bool first = true;
    for (auto& c : stmt.conditions) {
        ValueRef part = decomposeExpr(*c.expr, instPath);
        if (first) {
            cond = part;
            first = false;
            continue;
        }
        TransformNode conj;
        conj.op_kind = TransformNode::Binary;
        conj.op_detail = "logical_and";
        conj.inputs = {cond, part};
        conj.bit_width = 1;
        conj.source_loc = loc;
        cond = emitTemp(std::move(conj));
    }

    const ProcState before = proc_->state;
    execStatement(stmt.ifTrue, instPath);
    ProcState tState = std::move(proc_->state);
    proc_->state = before;
    if (stmt.ifFalse)
        execStatement(*stmt.ifFalse, instPath);
    ProcState fState = std::move(proc_->state);
    proc_->state = before;
    mergeBranches(cond, before, {&tState, &fState}, "if_mux", loc);
}

void TransformExtractor::execCase(const ast::CaseStatement& stmt, const std::string& instPath) {
    using CSC = ast::CaseStatementCondition;
    std::string muxDetail = "case_mux";
    std::string cmpDetail = "eq";
    if (stmt.condition == CSC::WildcardJustZ) {
        muxDetail = "casez_mux";
        cmpDetail = "casez_eq";
    } else if (stmt.condition == CSC::WildcardXOrZ) {
        muxDetail = "casex_mux";
        cmpDetail = "casex_eq";
    } else if (stmt.condition == CSC::Inside) {
        muxDetail = "inside_mux";
        cmpDetail = "inside_eq";
    }
    const std::string loc = sourceLoc(stmt.sourceRange.start());

    // A selector fixed at elaboration time selects one item.
    if (stmt.condition == CSC::Normal && isConstantExpr(stmt.expr)) {
        if (auto sel = evalInt(stmt.expr)) {
            const ast::Statement* chosen = nullptr;
            bool resolved = true;
            for (auto& item : stmt.items) {
                for (auto* e : item.expressions) {
                    auto v = isConstantExpr(*e) ? evalInt(*e) : std::nullopt;
                    if (!v) {
                        resolved = false;
                        break;
                    }
                    if (!chosen && *v == *sel)
                        chosen = item.stmt;
                }
                if (!resolved)
                    break;
            }
            if (resolved) {
                if (!chosen)
                    chosen = stmt.defaultCase;
                if (chosen)
                    execStatement(*chosen, instPath);
                return;
            }
        }
    }

    // Items that are distinct constants of a plain case are mutually
    // exclusive: the case is one N-input mux on the selector, as deep as a
    // balanced tree of 2:1 muxes. Otherwise (casez/casex/inside, run-time
    // or repeated items) items take priority in order:
    // mux(item0, body0, mux(item1, body1, ... default)).
    bool parallel = stmt.condition == CSC::Normal;
    {
        std::set<int64_t> seen;
        for (auto& item : stmt.items) {
            for (auto* e : item.expressions) {
                const auto v = parallel && isConstantExpr(*e) ? evalInt(*e) : std::nullopt;
                parallel = v && seen.insert(*v).second;
            }
        }
    }
    const ValueRef selector = decomposeExpr(stmt.expr, instPath);
    struct Arm {
        ValueRef cond;
        ProcState state;
    };
    const ProcState before = proc_->state;
    std::vector<Arm> arms;
    size_t constantItems = 0;
    for (auto& item : stmt.items) {
        ValueRef cond;
        bool first = true;
        for (auto* e : item.expressions) {
            if (isConstantExpr(*e))
                ++constantItems;
            if (parallel)
                continue; // the N-input mux decodes the selector itself
            TransformNode cmp;
            cmp.op_kind = TransformNode::Compare;
            cmp.op_detail = cmpDetail;
            cmp.inputs = {selector, decomposeExpr(*e, instPath)};
            cmp.bit_width = 1;
            cmp.source_loc = sourceLoc(*e);
            ValueRef c = emitTemp(std::move(cmp));
            if (first) {
                cond = c;
                first = false;
                continue;
            }
            TransformNode disj;
            disj.op_kind = TransformNode::Binary;
            disj.op_detail = "logical_or";
            disj.inputs = {cond, c};
            disj.bit_width = 1;
            disj.source_loc = sourceLoc(*e);
            cond = emitTemp(std::move(disj));
        }
        proc_->state = before;
        execStatement(*item.stmt, instPath);
        arms.push_back({cond, std::move(proc_->state)});
    }

    // Without a default, a case that covers every selector value, or one
    // marked unique/priority, falls through to its last item; otherwise an
    // unmatched selector keeps the current value.
    const uint32_t selWidth = stmt.expr.type->getBitWidth();
    const bool full = stmt.check == ast::UniquePriorityCheck::Unique ||
                      stmt.check == ast::UniquePriorityCheck::Priority ||
                      (stmt.condition == CSC::Normal && selWidth < 16 && constantItems >= (size_t{1} << selWidth));
    if (parallel) {
        std::vector<const ProcState*> states;
        for (auto& arm : arms)
            states.push_back(&arm.state);
        ProcState otherwise;
        if (stmt.defaultCase) {
            proc_->state = before;
            execStatement(*stmt.defaultCase, instPath);
            otherwise = std::move(proc_->state);
            states.push_back(&otherwise);
        } else if (!full) {
            states.push_back(&before);
        }
        proc_->state = before;
        if (states.size() == 1)
            proc_->state = *states.front();
        else if (states.size() > 1)
            mergeBranches(selector, before, states, muxDetail, loc);
        return;
    }
    ProcState acc;
    if (stmt.defaultCase) {
        proc_->state = before;
        execStatement(*stmt.defaultCase, instPath);
        acc = std::move(proc_->state);
    } else if (full && !arms.empty()) {
        acc = std::move(arms.back().state);
        arms.pop_back();
    } else {
        acc = before;
    }
    for (auto it = arms.rbegin(); it != arms.rend(); ++it) {
        proc_->state = before;
        mergeBranches(it->cond, before, {&it->state, &acc}, muxDetail, loc);
        acc = std::move(proc_->state);
    }
    proc_->state = std::move(acc);
}

void TransformExtractor::execForLoop(const ast::ForLoopStatement& loop, const std::string& instPath) {
    const std::string loc = sourceLoc(loop.sourceRange.start());

    // Loop variables live in an evaluation frame shared with enclosing
    // loops, so bounds, steps and selects can use every active variable.
    std::unique_ptr<ast::EvalContext> owned;
    ast::EvalContext* ctx = loopEval_;
    if (!ctx) {
        owned = std::make_unique<ast::EvalContext>(ast::ASTContext(*evalScope_, ast::LookupLocation::max));
        owned->pushEmptyFrame();
        ctx = owned.get();
    }
    ast::EvalContext* savedEval = loopEval_;
    loopEval_ = ctx;

    std::vector<const ast::ValueSymbol*> vars;
    bool ok = loop.stopExpr != nullptr;
    for (auto* var : loop.loopVars) {
        const ast::Expression* init = var->getInitializer();
        slang::ConstantValue value = init ? init->eval(*ctx) : slang::ConstantValue();
        if (!value)
            ok = false;
        ctx->createLocal(var, std::move(value));
        vars.push_back(var);
    }
    for (auto* init : loop.initializers) {
        if (init->kind != ast::ExpressionKind::Assignment ||
            init->as<ast::AssignmentExpression>().left().kind != ast::ExpressionKind::NamedValue) {
            ok = false;
            continue;
        }
        auto& sym = init->as<ast::AssignmentExpression>().left().as<ast::NamedValueExpression>().symbol;
        if (!ctx->findLocal(&sym)) {
            ctx->createLocal(&sym);
            vars.push_back(&sym);
        }
        if (!init->eval(*ctx))
            ok = false;
    }

    // Count iterations from the header alone, stopping past the limit.
    std::vector<slang::ConstantValue> start;
    for (auto* var : vars)
        start.push_back(*ctx->findLocal(var));
    int64_t count = 0;
    while (ok && count <= maxForUnroll_) {
        slang::ConstantValue c = loop.stopExpr->eval(*ctx);
        if (!c) {
            ok = false;
            break;
        }
        if (!c.isTrue())
            break;
        ++count;
        for (auto* step : loop.steps) {
            if (!step->eval(*ctx)) {
                ok = false;
                break;
            }
        }
    }
    for (size_t i = 0; i < vars.size(); ++i)
        *ctx->findLocal(vars[i]) = start[i];

    if (ok && count <= maxForUnroll_) {
        for (int64_t i = 0; i < count; ++i) {
            execStatement(loop.body, instPath);
            for (auto* step : loop.steps)
                step->eval(*ctx);
        }
    } else {
        // Not unrolled: analyze the body once with unknown loop-variable
        // values; everything it produces is approximate.
        const uint32_t evt =
            ok ? recordUnsupported("for_loop_too_large",
                                   "for loop runs more than " + std::to_string(maxForUnroll_) +
                                       (maxForUnroll_ == 1 ? " iteration" : " iterations") + " (--max-for-unroll " +
                                       std::to_string(maxForUnroll_) + "); body analyzed once",
                                   loc)
               : recordUnsupported("for_loop_dynamic_bounds",
                                   "for loop bounds or steps are not elaboration-time "
                                   "constants; body analyzed once",
                                   loc);
        for (auto* var : vars)
            *ctx->findLocal(var) = slang::ConstantValue();
        const int32_t savedEvent = currentEvent_;
        currentEvent_ = static_cast<int32_t>(evt);
        execStatement(loop.body, instPath);
        currentEvent_ = savedEvent;
    }

    for (auto* var : vars)
        ctx->deleteLocal(var);
    loopEval_ = savedEval;
}

void TransformExtractor::execUnsupported(const ast::Statement& stmt, const std::string& instPath,
                                         const std::string& kind, const std::string& detail) {
    const std::string loc = sourceLoc(stmt.sourceRange.start());
    const uint32_t evt = recordUnsupported(kind, detail, loc);
    std::vector<TargetInfo> targets;
    collectTargets(stmt, instPath, targets);
    // The construct may or may not change a target: its value becomes an
    // unknown function of what it held before.
    writeUnknown(targets, evt, loc, {});
}

void TransformExtractor::writeUnknown(const std::vector<TargetInfo>& targets, uint32_t event, const std::string& loc,
                                      const std::vector<ValueRef>& inputs) {
    for (auto& t : targets) {
        if (!proc_) {
            TransformNode node;
            node.op_kind = TransformNode::UnknownOp;
            node.op_detail = "unsupported:" + graph_.unsupported_events[event].kind;
            node.output = t.ref;
            node.inputs = inputs;
            node.bit_width = t.width;
            node.source_loc = loc;
            node.approximate = true;
            node.unsupported_event = static_cast<int32_t>(event);
            emit(std::move(node));
            continue;
        }
        ValueRef prev = t.ref;
        bool blocking = !proc_->sequential;
        if (auto it = proc_->state.find(t.ref.canonical()); it != proc_->state.end()) {
            prev = it->second.value;
            blocking = it->second.blocking;
        }
        std::vector<ValueRef> in{prev};
        in.insert(in.end(), inputs.begin(), inputs.end());
        assignTarget(t.ref, unknownValue(event, t.width, loc, std::move(in)), t.width, loc, blocking);
    }
}

void TransformExtractor::execSubroutineCall(const ast::CallExpression& call, const ast::Statement& stmt,
                                            const std::string& instPath) {
    const bool task = call.getSubroutineKind() == ast::SubroutineKind::Task;
    const std::string name(call.getSubroutineName());
    const std::string loc = sourceLoc(stmt.sourceRange.start());

    // Output and inout arguments are bound as assignments to the actual.
    // Input arguments are evaluated even when the call writes nothing: a
    // call inside one may write signals itself.
    std::vector<ValueRef> inputs;
    for (auto* arg : call.arguments())
        if (arg->kind != ast::ExpressionKind::Assignment)
            inputs.push_back(decomposeExpr(*arg, instPath));
    std::vector<TargetInfo> targets;
    collectCallWrites(call, instPath, targets);
    if (targets.empty())
        return; // $display-only and other calls without data side effects
    // What the body reads feeds what it writes (q = data in an interface
    // task reads the interface instance's data).
    const std::vector<ValueRef> reads = callReads(*std::get<0>(call.subroutine));
    inputs.insert(inputs.end(), reads.begin(), reads.end());

    const uint32_t evt =
        recordUnsupported(task ? "task_call" : "function_call",
                          std::string(task ? "task " : "function ") + name +
                              " called as a statement is not inlined; the signals it writes are approximate",
                          loc);
    writeUnknown(targets, evt, loc, inputs);
}

namespace {

// Return statements of a subroutine body, in source order.
void collectReturns(const ast::Statement& stmt, std::vector<const ast::Statement*>& out) {
    using SK = ast::StatementKind;
    switch (stmt.kind) {
    case SK::Return:
        out.push_back(&stmt);
        return;
    case SK::List:
        for (auto* child : stmt.as<ast::StatementList>().list)
            if (child)
                collectReturns(*child, out);
        return;
    case SK::Block:
        collectReturns(stmt.as<ast::BlockStatement>().body, out);
        return;
    case SK::Conditional: {
        auto& cond = stmt.as<ast::ConditionalStatement>();
        collectReturns(cond.ifTrue, out);
        if (cond.ifFalse)
            collectReturns(*cond.ifFalse, out);
        return;
    }
    case SK::Case: {
        auto& cs = stmt.as<ast::CaseStatement>();
        for (auto& item : cs.items)
            collectReturns(*item.stmt, out);
        if (cs.defaultCase)
            collectReturns(*cs.defaultCase, out);
        return;
    }
    case SK::ForLoop:
        collectReturns(stmt.as<ast::ForLoopStatement>().body, out);
        return;
    case SK::RepeatLoop:
        collectReturns(stmt.as<ast::RepeatLoopStatement>().body, out);
        return;
    case SK::ForeachLoop:
        collectReturns(stmt.as<ast::ForeachLoopStatement>().body, out);
        return;
    case SK::WhileLoop:
        collectReturns(stmt.as<ast::WhileLoopStatement>().body, out);
        return;
    case SK::DoWhileLoop:
        collectReturns(stmt.as<ast::DoWhileLoopStatement>().body, out);
        return;
    case SK::ForeverLoop:
        collectReturns(stmt.as<ast::ForeverLoopStatement>().body, out);
        return;
    case SK::Timed:
        collectReturns(stmt.as<ast::TimedStatement>().stmt, out);
        return;
    default:
        return;
    }
}

// The statement a body ends with, looking through blocks and lists.
const ast::Statement* lastStatement(const ast::Statement& body) {
    const ast::Statement* s = &body;
    while (true) {
        if (s->kind == ast::StatementKind::Block) {
            s = &s->as<ast::BlockStatement>().body;
            continue;
        }
        if (s->kind == ast::StatementKind::List) {
            const ast::Statement* last = nullptr;
            for (auto* child : s->as<ast::StatementList>().list)
                if (child)
                    last = child;
            if (!last)
                return s;
            s = last;
            continue;
        }
        return s;
    }
}

} // namespace

std::string TransformExtractor::inlineBlocker(const ast::CallExpression& call, const ast::SubroutineSymbol& sub,
                                              const std::string& instPath) const {
    if (sub.subroutineKind != ast::SubroutineKind::Function)
        return "it is a task";
    if (sub.flags.has(ast::MethodFlags::DPIImport))
        return "it is a DPI import";
    if (call.thisClass())
        return "it is a class method";
    if (std::string where = foreignDeclaration(sub); !where.empty())
        return where;
    if (std::find(inlineStack_.begin(), inlineStack_.end(), &sub) != inlineStack_.end())
        return "it is recursive";
    if (inlineStack_.size() >= 64)
        return "calls are nested more than 64 deep";
    if (!inlineStack_.empty() && graph_.nodes.size() - inlineFirstNode_ + inlineCalls_ >= kInlineBudget)
        return "inlining budget exceeded (" + std::to_string(kInlineBudget) +
               " nodes and calls for one outermost call)";
    const ast::Statement& body = sub.getBody();
    if (body.bad())
        return "its body has errors";
    auto formals = sub.getArguments();
    if (formals.size() != call.arguments().size())
        return "its arguments could not be matched";
    for (auto* formal : formals)
        if (formal->direction != ast::ArgumentDirection::In)
            return "it has output, inout or ref arguments";
    std::vector<const ast::Statement*> returns;
    collectReturns(body, returns);
    if (returns.size() > 1 || (returns.size() == 1 && returns.front() != lastStatement(body)))
        return "it returns before its last statement";
    if (const auto& writes = subroutineWrites(sub, instPath); !writes.empty()) {
        const TargetInfo& w = writes.front();
        if (w.writer == sub.name)
            return "it assigns " + w.ref.hier_path + ", which is declared outside it";
        return "its call of " + w.writer + " assigns " + w.ref.hier_path + ", which is declared outside it";
    }
    return {};
}

std::string TransformExtractor::foreignDeclaration(const ast::SubroutineSymbol& sub) const {
    const ast::Symbol* callerBody = nullptr;
    for (const ast::Scope* s = evalScope_; s; s = s->asSymbol().getParentScope()) {
        if (s->asSymbol().kind == ast::SymbolKind::InstanceBody) {
            callerBody = &s->asSymbol();
            break;
        }
    }
    for (const ast::Scope* s = sub.getParentScope(); s; s = s->asSymbol().getParentScope()) {
        const ast::Symbol& scope = s->asSymbol();
        switch (scope.kind) {
        case ast::SymbolKind::InstanceBody: {
            if (&scope == callerBody)
                return {};
            // Its names would resolve against the caller's instance path.
            const auto& def = scope.as<ast::InstanceBodySymbol>().getDefinition();
            const char* kind = def.definitionKind == ast::DefinitionKind::Interface ? "interface"
                               : def.definitionKind == ast::DefinitionKind::Program ? "program"
                                                                                    : "module";
            return std::string("it is declared in ") + kind + " " + std::string(def.name) +
                   ", outside the calling instance";
        }
        case ast::SymbolKind::Package:
        case ast::SymbolKind::CompilationUnit:
        case ast::SymbolKind::Root:
            return {};
        case ast::SymbolKind::ClassType:
        case ast::SymbolKind::GenericClassDef:
            return "it is a class method";
        default:
            break;
        }
    }
    return {};
}

std::optional<ValueRef> TransformExtractor::inlineFunction(const ast::CallExpression& call, const std::string& instPath,
                                                           std::string& why, std::string& kind) {
    const auto& sub = *std::get<0>(call.subroutine);
    kind = "function_call";
    why = inlineBlocker(call, sub, instPath);
    if (!why.empty())
        return std::nullopt;
    // The whole design shares one budget too: an exponential function
    // called from many places would otherwise cost kInlineBudget per call
    // site (about 80 MB each).
    const size_t used = inlineStack_.empty() ? 0 : graph_.nodes.size() - inlineFirstNode_ + inlineCalls_;
    if (inlineRunUsed_ + used >= kInlineRunBudget) {
        kind = "inline_budget";
        why =
            "inlining budget exceeded (" + std::to_string(kInlineRunBudget) + " nodes and calls for the whole design)";
        return std::nullopt;
    }

    const std::string name(call.getSubroutineName());
    const std::string loc = sourceLoc(call);
    const uint32_t width = call.type->getBitWidth();
    std::vector<ValueRef> actuals;
    for (auto* arg : call.arguments())
        actuals.push_back(decomposeExpr(*arg, instPath));

    // The body runs like a combinational block on the argument values. It
    // starts from the caller's state, so a signal the caller assigned with
    // '=' reads as that value inside the function too. A calling function's
    // own variables are out of its reach: they are not copied.
    ProcContext ctx;
    if (proc_) {
        for (auto& [key, entry] : proc_->state)
            if (!inlineFrame_ || key.compare(0, inlineFrame_->localPrefix.size(), inlineFrame_->localPrefix) != 0)
                ctx.state.emplace_hint(ctx.state.end(), key, entry);
    }
    ProcContext* const caller = proc_;
    proc_ = &ctx;
    const ast::Expression* savedCompound = compoundLhs_;
    compoundLhs_ = nullptr;
    if (inlineStack_.empty()) { // an outermost call: a fresh budget
        inlineFirstNode_ = graph_.nodes.size();
        inlineCalls_ = 0;
    }
    ++inlineCalls_;
    inlineStack_.push_back(&sub);

    ValueRef ret;
    if (sub.returnValVar) {
        ret.hier_path = symbolPath(*sub.returnValVar, instPath);
        ret.base_name = std::string(sub.returnValVar->name);
    }
    InlineFrame frame;
    frame.ret = sub.returnValVar ? &ret : nullptr;
    frame.localPrefix = symbolPath(sub, instPath) + ".";
    frame.name = name;
    frame.loc = loc;
    InlineFrame* const savedFrame = inlineFrame_;
    inlineFrame_ = &frame;
    const size_t firstNode = graph_.nodes.size();

    auto formals = sub.getArguments();
    for (size_t i = 0; i < formals.size(); ++i) {
        ValueRef formal;
        formal.hier_path = symbolPath(*formals[i], instPath);
        formal.base_name = std::string(formals[i]->name);
        assignTarget(formal, actuals[i], formals[i]->getType().getBitWidth(), loc, true);
    }
    execStatement(sub.getBody(), instPath);

    bool assigned = false;
    if (sub.returnValVar) {
        const std::string prefix = ret.hier_path + "[";
        for (auto& [key, _] : ctx.state)
            assigned = assigned || key == ret.hier_path || key.compare(0, prefix.size(), prefix) == 0;
    }
    // A return value built in parts that do not cover it reads the rest
    // before writing it: an unknown value (oldValue).
    ValueRef result = assigned ? readSignal(ret, call) : ValueRef{};
    if (assigned)
        linkStaleReads(frame, result, firstNode);

    inlineFrame_ = savedFrame;
    inlineStack_.pop_back();
    if (inlineStack_.empty()) // the outermost call is done: charge the design
        inlineRunUsed_ += graph_.nodes.size() - inlineFirstNode_ + inlineCalls_;
    compoundLhs_ = savedCompound;
    proc_ = caller;

    // Reads of the caller's signals are the caller's reads. The function's
    // own variables never reach ctx.externalReads (see oldValue).
    if (proc_)
        proc_->externalReads.insert(ctx.externalReads.begin(), ctx.externalReads.end());
    if (assigned)
        return result;
    const uint32_t evt = recordUnsupported(
        "function_call", "function " + name + " inlined approximately: no return value is assigned", loc);
    return unknownValue(evt, width, loc, actuals);
}

void TransformExtractor::commitProcedure(const ProcContext& ctx) {
    for (auto& [key, entry] : ctx.state) {
        if (ctx.sequential) {
            // '<=' targets are registers. An '=' target of a register block
            // is one too when its old value is read; that is known only
            // once every block has been seen.
            if (entry.blocking)
                seqBlocking_[entry.target.hier_path].push_back(entry);
            else
                ffNext_[entry.target.hier_path].push_back(entry);
            if (!entry.blocking) {
                ValueRef q = entry.target;
                q.selector.clear();
                q.kind = ValueRef::FfQ;
                ffQ_.try_emplace(q.hier_path, q);
            }
            continue;
        }
        if (entry.value == entry.target)
            continue; // only ever held its own value
        TransformNode node;
        node.op_kind = TransformNode::Alias;
        node.op_detail = "proc_assign";
        node.output = entry.target;
        node.inputs.push_back(entry.value);
        node.bit_width = entry.width;
        node.source_loc = entry.loc;
        emit(std::move(node));
    }
}

void TransformExtractor::resolveBlockingRegisters() {
    // A variable assigned with '=' in a register block holds its value
    // between clock edges, so it is a register when anything reads that
    // held value: logic outside the block, a top-level port, or the block
    // itself before writing it (reads after the write see the new value
    // and never name the signal). Otherwise it is a temporary: a wire.
    if (seqBlocking_.empty())
        return;
    std::unordered_set<std::string> read;
    for (const auto& node : graph_.nodes)
        for (const auto& input : node.inputs)
            read.insert(input.hier_path);
    for (const auto& root : graph_.roots)
        read.insert(root.hier_path);
    for (const auto* writes : {&ffNext_, &seqBlocking_})
        for (const auto& [_, entries] : *writes)
            for (const auto& entry : entries)
                read.insert(entry.value.hier_path);

    for (auto& [name, entries] : seqBlocking_) {
        if (ffQ_.count(name) || read.count(name)) {
            ValueRef q = entries.front().target;
            q.selector.clear();
            q.kind = ValueRef::FfQ;
            ffQ_.try_emplace(name, q);
            auto& next = ffNext_[name];
            next.insert(next.end(), entries.begin(), entries.end());
            continue;
        }
        for (const auto& entry : entries) {
            if (entry.value == entry.target)
                continue;
            TransformNode node;
            node.op_kind = TransformNode::Alias;
            node.op_detail = "proc_assign";
            node.output = entry.target;
            node.inputs.push_back(entry.value);
            node.bit_width = entry.width;
            node.source_loc = entry.loc;
            emit(std::move(node));
        }
    }
}

void TransformExtractor::keyReadsAtWriteGranularity() {
    // Constant selects read only their part ("x[7:0]") so per-part writes
    // stay apart in a cone. A signal that no node writes by part has the
    // same drivers for every part, so its reads go back to the whole-signal
    // key: that is the key register outputs, ports and other whole-signal
    // consumers of the graph use.
    std::unordered_set<std::string> writtenByPart;
    for (const auto& node : graph_.nodes)
        if (!node.output.selector.empty())
            writtenByPart.insert(node.output.hier_path);
    for (auto& node : graph_.nodes)
        for (auto& input : node.inputs)
            if (input.kind == ValueRef::Net && !input.selector.empty() && !writtenByPart.count(input.hier_path))
                input.selector.clear();
}

void TransformExtractor::finalizeFlipFlops() {
    // One register per variable. Its ff_d root starts at the next-state
    // value; a register written in slices (q[i] <= ...) gets a D-side net
    // "<name>@d" whose slices are driven by those values.
    for (auto& [name, q] : ffQ_) {
        const auto& next = ffNext_[name];
        FFInfo ff;
        ff.name = name;
        ff.q_ref = q;
        if (next.empty()) {
            ff.d_ref = q; // only ever loaded with its reset value
        } else if (next.size() == 1 && next.front().target.selector.empty()) {
            ff.d_ref = next.front().value;
        } else {
            ValueRef dNet;
            dNet.hier_path = name + "@d";
            dNet.base_name = q.base_name;
            for (auto& entry : next) {
                TransformNode node;
                node.op_kind = TransformNode::Alias;
                node.op_detail = "ff_d";
                node.output = dNet;
                node.output.selector = entry.target.selector;
                node.inputs.push_back(entry.value);
                node.bit_width = entry.width;
                node.source_loc = entry.loc;
                emit(std::move(node));
            }
            ff.d_ref = dNet;
        }
        ValueRef root = ff.d_ref;
        root.kind = ValueRef::FfDSink;
        root.base_name = name;
        graph_.roots.push_back(root);
        graph_.flip_flops.push_back(std::move(ff));
    }
}

void TransformExtractor::collectTargets(const ast::Statement& stmt, const std::string& instPath,
                                        std::vector<TargetInfo>& out) const {
    using SK = ast::StatementKind;
    switch (stmt.kind) {
    case SK::ExpressionStatement: {
        auto& expr = stmt.as<ast::ExpressionStatement>().expr;
        if (expr.kind == ast::ExpressionKind::Assignment)
            collectLhsTargets(expr.as<ast::AssignmentExpression>().left(), instPath, out);
        break;
    }
    case SK::List:
        for (auto* child : stmt.as<ast::StatementList>().list)
            if (child)
                collectTargets(*child, instPath, out);
        break;
    case SK::Block:
        collectTargets(stmt.as<ast::BlockStatement>().body, instPath, out);
        break;
    case SK::Conditional: {
        auto& cond = stmt.as<ast::ConditionalStatement>();
        collectTargets(cond.ifTrue, instPath, out);
        if (cond.ifFalse)
            collectTargets(*cond.ifFalse, instPath, out);
        break;
    }
    case SK::Case: {
        auto& cs = stmt.as<ast::CaseStatement>();
        for (auto& item : cs.items)
            collectTargets(*item.stmt, instPath, out);
        if (cs.defaultCase)
            collectTargets(*cs.defaultCase, instPath, out);
        break;
    }
    case SK::ForLoop:
        collectTargets(stmt.as<ast::ForLoopStatement>().body, instPath, out);
        break;
    case SK::RepeatLoop:
        collectTargets(stmt.as<ast::RepeatLoopStatement>().body, instPath, out);
        break;
    case SK::ForeachLoop:
        collectTargets(stmt.as<ast::ForeachLoopStatement>().body, instPath, out);
        break;
    case SK::WhileLoop:
        collectTargets(stmt.as<ast::WhileLoopStatement>().body, instPath, out);
        break;
    case SK::DoWhileLoop:
        collectTargets(stmt.as<ast::DoWhileLoopStatement>().body, instPath, out);
        break;
    case SK::ForeverLoop:
        collectTargets(stmt.as<ast::ForeverLoopStatement>().body, instPath, out);
        break;
    case SK::Timed:
        collectTargets(stmt.as<ast::TimedStatement>().stmt, instPath, out);
        break;
    default:
        break;
    }
}

void TransformExtractor::collectLhsTargets(const ast::Expression& lhs, const std::string& instPath,
                                           std::vector<TargetInfo>& out) const {
    switch (lhs.kind) {
    case ast::ExpressionKind::Concatenation:
        for (auto* operand : lhs.as<ast::ConcatenationExpression>().operands())
            collectLhsTargets(*operand, instPath, out);
        return;
    case ast::ExpressionKind::Conversion:
        collectLhsTargets(lhs.as<ast::ConversionExpression>().operand(), instPath, out);
        return;
    case ast::ExpressionKind::RangeSelect:
        collectLhsTargets(lhs.as<ast::RangeSelectExpression>().value(), instPath, out);
        return;
    case ast::ExpressionKind::ElementSelect:
        collectLhsTargets(lhs.as<ast::ElementSelectExpression>().value(), instPath, out);
        return;
    case ast::ExpressionKind::MemberAccess:
        collectLhsTargets(lhs.as<ast::MemberAccessExpression>().value(), instPath, out);
        return;
    case ast::ExpressionKind::NamedValue:
    case ast::ExpressionKind::HierarchicalValue: {
        auto& sym = lhs.as<ast::ValueExpressionBase>().symbol;
        TargetInfo info;
        if (lhs.kind == ast::ExpressionKind::NamedValue) {
            info.ref.hier_path = symbolPath(sym, instPath);
            info.ref.base_name = std::string(sym.name);
        } else if (auto hier = hierarchicalRef(lhs)) {
            info.ref = std::move(*hier); // b.data through an interface port
        } else {
            return; // a modport expression or outside the design
        }
        info.width = sym.getType().getBitWidth();
        for (auto& existing : out)
            if (existing.ref.hier_path == info.ref.hier_path)
                return;
        out.push_back(std::move(info));
        return;
    }
    default:
        return;
    }
}

void TransformExtractor::collectCallWrites(const ast::CallExpression& call, const std::string& instPath,
                                           std::vector<TargetInfo>& out) const {
    // Output and inout arguments are bound as assignments to the actual.
    for (auto* arg : call.arguments())
        if (arg->kind == ast::ExpressionKind::Assignment)
            collectLhsTargets(arg->as<ast::AssignmentExpression>().left(), instPath, out);
    if (call.isSystemCall())
        return;
    for (auto& t : subroutineWrites(*std::get<0>(call.subroutine), instPath))
        if (std::none_of(out.begin(), out.end(),
                         [&](const TargetInfo& x) { return x.ref.hier_path == t.ref.hier_path; }))
            out.push_back(t);
}

const std::vector<TransformExtractor::TargetInfo>&
TransformExtractor::subroutineWrites(const ast::SubroutineSymbol& sub, const std::string& instPath) const {
    // The body names the signals of the instance that declares it: an
    // interface task called through a port writes the interface's signals.
    static const std::vector<TargetInfo> outsideDesign;
    const auto declPath = declaringInstancePath(sub, instPath);
    if (!declPath)
        return outsideDesign; // no signal of the design under --top
    auto [it, fresh] = subroutineWrites_.try_emplace({&sub, *declPath});
    if (fresh) {
        std::vector<const ast::SubroutineSymbol*> seen;
        collectSubroutineWrites(sub, *declPath, it->second, seen);
    }
    return it->second;
}

void TransformExtractor::collectSubroutineWrites(const ast::SubroutineSymbol& sub, const std::string& instPath,
                                                 std::vector<TargetInfo>& out,
                                                 std::vector<const ast::SubroutineSymbol*>& seen) const {
    if (std::find(seen.begin(), seen.end(), &sub) != seen.end())
        return;
    seen.push_back(&sub);

    // Every assignment in the body, including the output-argument bindings
    // of the calls it makes. A for loop's header assigns its loop variables,
    // which are unrolled, not written (execForLoop).
    std::vector<TargetInfo> found;
    std::vector<const ast::SubroutineSymbol*> callees;
    auto visitor = ast::makeVisitor(
        [&](auto& self, const ast::AssignmentExpression& assign) {
            collectLhsTargets(assign.left(), instPath, found);
            self.visitDefault(assign);
        },
        [&](auto& self, const ast::CallExpression& call) {
            if (!call.isSystemCall())
                callees.push_back(std::get<0>(call.subroutine));
            self.visitDefault(call);
        },
        [&](auto& self, const ast::ForLoopStatement& loop) { loop.body.visit(self); });
    sub.getBody().visit(visitor);

    const std::string localPrefix = symbolPath(sub, instPath) + ".";
    for (auto& t : found) {
        if (t.ref.hier_path.compare(0, localPrefix.size(), localPrefix) == 0)
            continue;
        if (std::any_of(out.begin(), out.end(),
                        [&](const TargetInfo& x) { return x.ref.hier_path == t.ref.hier_path; }))
            continue;
        t.writer = std::string(sub.name);
        out.push_back(std::move(t));
    }
    for (auto* callee : callees)
        if (const auto calleePath = declaringInstancePath(*callee, instPath))
            collectSubroutineWrites(*callee, *calleePath, out, seen);
}

const std::vector<TransformExtractor::SubroutineRead>&
TransformExtractor::subroutineReads(const ast::SubroutineSymbol& sub) {
    auto [it, fresh] = subroutineReads_.try_emplace(&sub);
    if (fresh) {
        std::vector<const ast::SubroutineSymbol*> seen;
        collectSubroutineReads(sub, it->second, seen);
    }
    return it->second;
}

void TransformExtractor::collectSubroutineReads(const ast::SubroutineSymbol& sub, std::vector<SubroutineRead>& out,
                                                std::vector<const ast::SubroutineSymbol*>& seen) {
    if (std::find(seen.begin(), seen.end(), &sub) != seen.end())
        return;
    seen.push_back(&sub);
    if (sub.flags.has(ast::MethodFlags::DPIImport) || isClassMethod(sub) || sub.getBody().bad())
        return;

    // A read of a signal declared outside the subroutine, named in the
    // instance that declares it; with `partSel`, of that constant part only.
    auto add = [&](const ast::Expression& read, const std::string& partSel) {
        std::optional<ValueRef> ref;
        if (read.kind == ast::ExpressionKind::HierarchicalValue) {
            ref = hierarchicalRef(read);
        } else if (read.kind == ast::ExpressionKind::NamedValue) {
            const auto& sym = read.as<ast::NamedValueExpression>().symbol;
            if ((sym.kind == ast::SymbolKind::Variable || sym.kind == ast::SymbolKind::Net) && !declaredIn(sym, sub)) {
                if (const auto instPath = declaringInstancePath(sym, "")) {
                    ref.emplace();
                    ref->hier_path = symbolPath(sym, *instPath);
                    ref->base_name = std::string(sym.name);
                }
            }
        }
        if (!ref)
            return;
        for (const auto& known : out)
            if (known.ref == *ref && known.partSel == partSel)
                return;
        out.push_back({std::move(*ref), partSel, &read});
    };
    auto isSignal = [](const ast::Expression& e) {
        return e.kind == ast::ExpressionKind::NamedValue || e.kind == ast::ExpressionKind::HierarchicalValue;
    };
    // A constant select of a signal reads that part, as decomposeExpr keys it.
    auto constantPart = [&](const ast::Expression& select, const ast::Expression& base, const ast::Expression& index) {
        if (!isSignal(base) || isConstantExpr(base) || !isConstantExpr(index))
            return std::string();
        std::string sel = selectorText(select);
        return sel.find('?') == std::string::npos ? sel : std::string();
    };

    std::vector<const ast::SubroutineSymbol*> callees;
    auto visitor = ast::makeVisitor(
        [&](auto&, const ast::NamedValueExpression& e) { add(e, {}); },
        [&](auto&, const ast::HierarchicalValueExpression& e) { add(e, {}); },
        [&](auto& self, const ast::ElementSelectExpression& e) {
            if (const std::string sel = constantPart(e, e.value(), e.selector()); !sel.empty())
                add(e.value(), sel);
            else
                self.visitDefault(e);
        },
        [&](auto& self, const ast::RangeSelectExpression& e) {
            if (const std::string sel = constantPart(e, e.value(), e.left()); !sel.empty())
                add(e.value(), sel);
            else
                self.visitDefault(e);
        },
        [&](auto& self, const ast::MemberAccessExpression& e) {
            auto* field = e.member.as_if<ast::FieldSymbol>();
            if (field && isSignal(e.value()) && !isConstantExpr(e.value()) &&
                e.value().type->getCanonicalType().kind == ast::SymbolKind::PackedStructType) {
                const uint64_t offset = field->bitOffset;
                const uint64_t width = field->getType().getBitWidth();
                add(e.value(), "[" + std::to_string(offset + width - 1) + ":" + std::to_string(offset) + "]");
            } else {
                self.visitDefault(e);
            }
        },
        [&](auto& self, const ast::AssignmentExpression& assign) {
            // A target is written, not read, except by a compound assignment
            // (x += y) and through the indices that select its part.
            if (assign.isCompound())
                assign.left().visit(self);
            else
                visitTargetIndices(assign.left(), self);
            assign.right().visit(self);
        },
        [&](auto& self, const ast::CallExpression& call) {
            if (!call.isSystemCall())
                callees.push_back(std::get<0>(call.subroutine));
            self.visitDefault(call);
        },
        [&](auto& self, const ast::VariableDeclStatement& decl) {
            if (const ast::Expression* init = decl.symbol.getInitializer())
                init->visit(self);
        },
        // An event control (@(posedge clk) in a task) is not data.
        [&](auto& self, const ast::TimedStatement& timed) { timed.stmt.visit(self); });
    sub.getBody().visit(visitor);

    for (auto* callee : callees)
        collectSubroutineReads(*callee, out, seen);
}

std::vector<ValueRef> TransformExtractor::callReads(const ast::SubroutineSymbol& sub) {
    std::vector<ValueRef> values;
    for (const SubroutineRead& read : subroutineReads(sub)) {
        ValueRef value = readSignal(read.ref, *read.read, read.partSel);
        if (!read.partSel.empty() && value == read.ref)
            value.selector = read.partSel;
        values.push_back(std::move(value));
    }
    return values;
}

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------

bool TransformExtractor::isConstantExpr(const ast::Expression& expr) const {
    if (auto* c = expr.getConstant(); c && *c)
        return true;
    switch (expr.kind) {
    case ast::ExpressionKind::IntegerLiteral:
    case ast::ExpressionKind::RealLiteral:
    case ast::ExpressionKind::UnbasedUnsizedIntegerLiteral:
    case ast::ExpressionKind::StringLiteral:
    case ast::ExpressionKind::TimeLiteral:
    case ast::ExpressionKind::DataType:
        return true;
    case ast::ExpressionKind::NamedValue: {
        auto& sym = expr.as<ast::NamedValueExpression>().symbol;
        if (sym.kind == ast::SymbolKind::Parameter || sym.kind == ast::SymbolKind::EnumValue ||
            sym.kind == ast::SymbolKind::Specparam)
            return true;
        return loopEval_ && loopEval_->findLocal(&sym) != nullptr;
    }
    case ast::ExpressionKind::Conversion:
        return isConstantExpr(expr.as<ast::ConversionExpression>().operand());
    case ast::ExpressionKind::UnaryOp: {
        auto& un = expr.as<ast::UnaryExpression>();
        using UO = ast::UnaryOperator;
        if (un.op == UO::Preincrement || un.op == UO::Predecrement || un.op == UO::Postincrement ||
            un.op == UO::Postdecrement)
            return false;
        return isConstantExpr(un.operand());
    }
    case ast::ExpressionKind::BinaryOp: {
        auto& bin = expr.as<ast::BinaryExpression>();
        return isConstantExpr(bin.left()) && isConstantExpr(bin.right());
    }
    case ast::ExpressionKind::ConditionalOp: {
        auto& cond = expr.as<ast::ConditionalExpression>();
        for (auto& c : cond.conditions)
            if (c.pattern || !isConstantExpr(*c.expr))
                return false;
        return isConstantExpr(cond.left()) && isConstantExpr(cond.right());
    }
    case ast::ExpressionKind::Concatenation: {
        auto operands = expr.as<ast::ConcatenationExpression>().operands();
        if (operands.empty())
            return false;
        for (auto* op : operands)
            if (!isConstantExpr(*op))
                return false;
        return true;
    }
    case ast::ExpressionKind::Replication:
        return isConstantExpr(expr.as<ast::ReplicationExpression>().concat());
    case ast::ExpressionKind::Call: {
        auto& call = expr.as<ast::CallExpression>();
        if (!call.isSystemCall())
            return false;
        if (isElaborationQuery(call.getSubroutineName()))
            return true;
        auto args = call.arguments();
        if (args.empty())
            return false; // $random, $time, ...
        for (auto* arg : args)
            if (!isConstantExpr(*arg))
                return false;
        return true;
    }
    default:
        return false;
    }
}

slang::ConstantValue TransformExtractor::evalConstant(const ast::Expression& expr) {
    if (auto* c = expr.getConstant(); c && *c)
        return *c;
    if (!isConstantExpr(expr))
        return {};
    if (loopEval_)
        return expr.eval(*loopEval_);
    if (evalScope_) {
        ast::EvalContext ctx(ast::ASTContext(*evalScope_, ast::LookupLocation::max));
        ctx.pushEmptyFrame();
        return expr.eval(ctx);
    }
    return {};
}

ValueRef TransformExtractor::constantRef(const ast::Expression& expr) {
    // The folded value tells constants apart. One that cannot be evaluated
    // gets a unique literal: it is never taken for another constant.
    // Wide or aggregate values are keyed by hash to keep the key short.
    const slang::ConstantValue value = evalConstant(expr);
    if (!value)
        return constRef("?" + std::to_string(unknownConstCounter_++));
    if (value.isInteger() && value.integer().getBitWidth() <= 256)
        return constRef(value.toString(slang::SVInt::MAX_BITS, true));
    return constRef("#" + std::to_string(value.hash()));
}

std::optional<int64_t> TransformExtractor::evalInt(const ast::Expression& expr) {
    const slang::ConstantValue value = evalConstant(expr);
    if (!value.isInteger())
        return std::nullopt;
    const auto& sv = value.integer();
    if (sv.hasUnknown())
        return std::nullopt;
    return sv.as<int64_t>();
}

std::string TransformExtractor::selectorText(const ast::Expression& expr) {
    auto num = [](std::optional<int64_t> v) { return v ? std::to_string(*v) : std::string("?"); };
    if (expr.kind == ast::ExpressionKind::ElementSelect)
        return "[" + num(evalInt(expr.as<ast::ElementSelectExpression>().selector())) + "]";

    auto& sel = expr.as<ast::RangeSelectExpression>();
    const auto left = evalInt(sel.left());
    const auto right = evalInt(sel.right());
    switch (sel.getSelectionKind()) {
    case ast::RangeSelectionKind::IndexedUp: // [base +: width] covers base+width-1 .. base
        if (left && right)
            return "[" + std::to_string(*left + *right - 1) + ":" + std::to_string(*left) + "]";
        return "[" + num(left) + "+:" + num(right) + "]";
    case ast::RangeSelectionKind::IndexedDown: // [base -: width] covers base .. base-width+1
        if (left && right)
            return "[" + std::to_string(*left) + ":" + std::to_string(*left - *right + 1) + "]";
        return "[" + num(left) + "-:" + num(right) + "]";
    default:
        return "[" + num(left) + ":" + num(right) + "]";
    }
}

ValueRef TransformExtractor::makeNamedRef(const ast::Expression& expr, const std::string& instPath) {
    ValueRef ref;
    ref.kind = ValueRef::Net;

    switch (expr.kind) {
    case ast::ExpressionKind::NamedValue: {
        auto& sym = expr.as<ast::NamedValueExpression>().symbol;
        ref.base_name = std::string(sym.name);
        ref.hier_path = symbolPath(sym, instPath);
        break;
    }
    case ast::ExpressionKind::RangeSelect:
    case ast::ExpressionKind::ElementSelect: {
        const auto& base = expr.kind == ast::ExpressionKind::RangeSelect
                               ? expr.as<ast::RangeSelectExpression>().value()
                               : expr.as<ast::ElementSelectExpression>().value();
        ref = makeNamedRef(base, instPath);
        const auto sel = selectorText(expr);
        selectPacked(ref, *base.type, sel);
        ref.selector += sel;
        break;
    }
    case ast::ExpressionKind::Conversion:
        return makeNamedRef(expr.as<ast::ConversionExpression>().operand(), instPath);
    case ast::ExpressionKind::MemberAccess: {
        auto& access = expr.as<ast::MemberAccessExpression>();
        ref = makeNamedRef(access.value(), instPath);
        auto* field = access.member.as_if<ast::FieldSymbol>();
        if (field && access.value().type->getCanonicalType().kind == ast::SymbolKind::PackedStructType) {
            const uint64_t offset = field->bitOffset;
            const uint64_t width = field->getType().getBitWidth();
            if (ref.selector.empty() || (ref.bit_width && !ref.dynamicSelect())) {
                ref.bit_offset += offset;
                ref.bit_width = width;
            }
            ref.selector += "[" + std::to_string(offset + width - 1) + ":" + std::to_string(offset) + "]";
        } else {
            ref.hier_path += "." + std::string(access.member.name);
            ref.approximate = true;
            ref.unsupported_event = static_cast<int32_t>(
                recordUnsupported("unpacked_member",
                                  "member " + ref.hier_path +
                                      " of an unpacked struct or union is a separate signal, not linked to "
                                      "whole-variable reads and writes",
                                  sourceLoc(expr)));
        }
        break;
    }
    case ast::ExpressionKind::Concatenation:
        ref.hier_path = "__lhs_concat";
        ref.base_name = "__lhs_concat";
        ref.approximate = true;
        ref.unsupported_event = static_cast<int32_t>(recordUnsupported(
            "assignment_target", "nested concatenation as an assignment target; its signals are not linked",
            sourceLoc(expr)));
        break;
    case ast::ExpressionKind::HierarchicalValue:
        // Writing an interface member through a port (b.data = a), or a
        // signal of another instance by its path, writes that signal.
        if (auto hier = hierarchicalRef(expr)) {
            ref = std::move(*hier);
            break;
        }
        [[fallthrough]];
    default:
        ref.hier_path = "__expr";
        ref.base_name = "__expr";
        ref.approximate = true;
        ref.unsupported_event = static_cast<int32_t>(recordUnsupported(
            "assignment_target",
            "unsupported assignment target " + std::string(toString(expr.kind)) + "; its signals are not linked",
            sourceLoc(expr)));
        break;
    }
    return ref;
}

ValueRef TransformExtractor::decomposeExpr(const ast::Expression& expr, const std::string& instPath) {
    // Constants (literals, parameters, loop variables and anything built
    // only from them) are folded: they are not transforms.
    if (isConstantExpr(expr))
        return constantRef(expr);

    switch (expr.kind) {
    case ast::ExpressionKind::NamedValue:
        return readSignal(makeNamedRef(expr, instPath), expr);

    case ast::ExpressionKind::LValueReference:
        // The `x` read by a compound assignment `x op= y`.
        if (compoundLhs_)
            return decomposeExpr(*compoundLhs_, instPath);
        break;

    case ast::ExpressionKind::ArbitrarySymbol: {
        auto& sym = expr.as<ast::ArbitrarySymbolExpression>();
        ValueRef ref;
        ref.hier_path = symbolPath(*sym.symbol, instPath);
        ref.base_name = std::string(sym.symbol->name);
        ref.kind = ValueRef::Net;
        return ref;
    }

    case ast::ExpressionKind::Conversion: {
        auto& conv = expr.as<ast::ConversionExpression>();
        TransformNode node;
        node.op_kind = TransformNode::Cast;
        node.op_detail = "conversion";
        node.inputs.push_back(decomposeExpr(conv.operand(), instPath));
        node.bit_width = expr.type->getBitWidth();
        node.source_loc = sourceLoc(expr);
        return emitTemp(std::move(node));
    }

    case ast::ExpressionKind::BinaryOp: {
        auto& binOp = expr.as<ast::BinaryExpression>();
        TransformNode node;
        node.op_kind = TransformNode::Binary;
        node.op_detail = normalizeBinaryOp(binOp.op);
        node.inputs.push_back(decomposeExpr(binOp.left(), instPath));
        node.inputs.push_back(decomposeExpr(binOp.right(), instPath));
        node.bit_width = expr.type->getBitWidth();
        node.source_loc = sourceLoc(expr);
        return emitTemp(std::move(node));
    }

    case ast::ExpressionKind::UnaryOp: {
        auto& unOp = expr.as<ast::UnaryExpression>();
        TransformNode node;
        node.op_kind = TransformNode::Unary;
        node.op_detail = normalizeUnaryOp(unOp.op);
        node.inputs.push_back(decomposeExpr(unOp.operand(), instPath));
        node.bit_width = expr.type->getBitWidth();
        node.source_loc = sourceLoc(expr);
        return emitTemp(std::move(node));
    }

    case ast::ExpressionKind::ConditionalOp: {
        auto& cond = expr.as<ast::ConditionalExpression>();
        TransformNode node;
        node.op_kind = TransformNode::Mux;
        node.op_detail = "ternary";
        node.inputs.push_back(decomposeExpr(*cond.conditions[0].expr, instPath));
        node.inputs.push_back(decomposeExpr(cond.left(), instPath));
        node.inputs.push_back(decomposeExpr(cond.right(), instPath));
        node.bit_width = expr.type->getBitWidth();
        node.source_loc = sourceLoc(expr);
        return emitTemp(std::move(node));
    }

    case ast::ExpressionKind::Inside: {
        auto& inside = expr.as<ast::InsideExpression>();
        TransformNode node;
        node.op_kind = TransformNode::Compare;
        node.op_detail = "inside";
        node.inputs.push_back(decomposeExpr(inside.left(), instPath));
        for (auto* item : inside.rangeList())
            if (item->kind != ast::ExpressionKind::ValueRange)
                node.inputs.push_back(decomposeExpr(*item, instPath));
        node.bit_width = expr.type->getBitWidth();
        node.source_loc = sourceLoc(expr);
        return emitTemp(std::move(node));
    }

    case ast::ExpressionKind::Concatenation: {
        TransformNode node;
        node.op_kind = TransformNode::Concat;
        node.op_detail = "concat";
        for (auto* operand : expr.as<ast::ConcatenationExpression>().operands())
            node.inputs.push_back(decomposeExpr(*operand, instPath));
        node.bit_width = expr.type->getBitWidth();
        node.source_loc = sourceLoc(expr);
        return emitTemp(std::move(node));
    }

    case ast::ExpressionKind::Replication: {
        auto& rep = expr.as<ast::ReplicationExpression>();
        TransformNode node;
        node.op_kind = TransformNode::Replicate;
        node.op_detail = "replicate";
        node.inputs.push_back(decomposeExpr(rep.concat(), instPath));
        node.bit_width = expr.type->getBitWidth();
        node.source_loc = sourceLoc(expr);
        return emitTemp(std::move(node));
    }

    case ast::ExpressionKind::RangeSelect:
    case ast::ExpressionKind::ElementSelect: {
        const bool isElement = expr.kind == ast::ExpressionKind::ElementSelect;
        const ast::Expression& base =
            isElement ? expr.as<ast::ElementSelectExpression>().value() : expr.as<ast::RangeSelectExpression>().value();
        const ast::Expression& index = isElement ? expr.as<ast::ElementSelectExpression>().selector()
                                                 : expr.as<ast::RangeSelectExpression>().left();
        const std::string sel = selectorText(expr);
        // Reading back exactly what this block assigned to that part.
        if (proc_ && base.kind == ast::ExpressionKind::NamedValue) {
            ValueRef part = makeNamedRef(base, instPath);
            part.selector = sel;
            if (auto* entry = readState(part))
                return entry->value;
        }
        TransformNode node;
        node.op_kind = TransformNode::Slice;
        node.op_detail = (isElement ? "elem" : "range") + sel;
        const bool constantIndex = isConstantExpr(index);
        ValueRef baseRef;
        if (base.kind == ast::ExpressionKind::NamedValue && !isConstantExpr(base))
            baseRef = readSignal(makeNamedRef(base, instPath), base, sel);
        else if (base.kind == ast::ExpressionKind::HierarchicalValue && constantIndex &&
                 sel.find('?') == std::string::npos && !isConstantExpr(base))
            baseRef = unsupportedExpression(base, sel); // b.data[7:4]: that part only
        else
            baseRef = decomposeExpr(base, instPath);
        // A constant select of a named signal (not of a value this block
        // computed for it) reads only that part, so per-lane and
        // per-element writes stay separate in the cone.
        if (constantIndex && baseRef.kind == ValueRef::Net && sel.find('?') == std::string::npos) {
            selectPacked(baseRef, *base.type, sel);
            if (base.kind == ast::ExpressionKind::NamedValue && baseRef == makeNamedRef(base, instPath))
                baseRef.selector = sel;
        }
        node.inputs.push_back(baseRef);
        if (!constantIndex) // a run-time index selects among the bits
            node.inputs.push_back(decomposeExpr(index, instPath));
        node.bit_width = expr.type->getBitWidth();
        node.source_loc = sourceLoc(expr);
        return emitTemp(std::move(node));
    }

    case ast::ExpressionKind::MemberAccess: {
        auto& access = expr.as<ast::MemberAccessExpression>();
        auto* field = access.member.as_if<ast::FieldSymbol>();
        if (field && access.value().type->getCanonicalType().kind == ast::SymbolKind::PackedStructType) {
            const uint64_t offset = field->bitOffset;
            const uint32_t width = field->getType().getBitWidth();
            const std::string range = "[" + std::to_string(offset + width - 1) + ":" + std::to_string(offset) + "]";
            const bool named =
                access.value().kind == ast::ExpressionKind::NamedValue && !isConstantExpr(access.value());
            if (named && proc_) { // reading back what this block wrote to the field
                ValueRef part = makeNamedRef(access.value(), instPath);
                part.selector = range;
                if (auto* entry = readState(part))
                    return entry->value;
            }
            ValueRef baseRef;
            if (named)
                baseRef = readSignal(makeNamedRef(access.value(), instPath), access.value(), range);
            else if (access.value().kind == ast::ExpressionKind::HierarchicalValue && !isConstantExpr(access.value()))
                baseRef = unsupportedExpression(access.value(), range); // b.req.addr
            else
                baseRef = decomposeExpr(access.value(), instPath);
            if (baseRef.kind == ValueRef::Net)
                selectPacked(baseRef, *access.value().type, range);
            // Same part key a write to this field uses (see makeNamedRef).
            if (named && baseRef.kind == ValueRef::Net && baseRef == makeNamedRef(access.value(), instPath))
                baseRef.selector = range;
            TransformNode node;
            node.op_kind = TransformNode::Slice;
            node.op_detail = "field." + std::string(field->name) + range;
            node.inputs.push_back(baseRef);
            node.bit_width = width;
            node.source_loc = sourceLoc(expr);
            return emitTemp(std::move(node));
        }
        // Unpacked struct or non-field member: approximate reference.
        ValueRef baseRef = decomposeExpr(access.value(), instPath);
        baseRef.hier_path += "." + std::string(access.member.name);
        baseRef.approximate = true;
        baseRef.unsupported_event = static_cast<int32_t>(
            recordUnsupported("unpacked_member",
                              "member " + baseRef.hier_path +
                                  " of an unpacked struct or union is a separate signal, not linked to "
                                  "whole-variable reads and writes",
                              sourceLoc(expr)));
        return baseRef;
    }

    case ast::ExpressionKind::Call: {
        // A function that can be inlined contributes its own logic.
        // Otherwise one approximate node stands for the result, fed by
        // the arguments.
        auto& call = expr.as<ast::CallExpression>();
        const std::string name(call.getSubroutineName());
        std::string why;
        std::string kind = "function_call";
        if (!call.isSystemCall()) {
            if (auto inlined = inlineFunction(call, instPath, why, kind))
                return *inlined;
        }
        TransformNode node;
        for (auto* arg : call.arguments())
            if (arg->kind != ast::ExpressionKind::Assignment)
                node.inputs.push_back(decomposeExpr(*arg, instPath));
        if (!call.isSystemCall()) {
            // Its result depends on what its body reads as well: an
            // interface function reads the interface instance's signals.
            const std::vector<ValueRef> reads = callReads(*std::get<0>(call.subroutine));
            node.inputs.insert(node.inputs.end(), reads.begin(), reads.end());
        }
        node.bit_width = expr.type->getBitWidth();
        node.source_loc = sourceLoc(expr);
        if (call.isSystemCall() && (name == "$signed" || name == "$unsigned")) {
            // A signedness change is exact wiring, like a cast.
            node.op_kind = TransformNode::Cast;
            node.op_detail = name.substr(1);
            return emitTemp(std::move(node));
        }
        const std::string loc = node.source_loc;
        const uint32_t evt = recordUnsupported(kind,
                                               call.isSystemCall() ? "system function " + name + " is not modeled"
                                                                   : "function " + name + " is not inlined: " + why,
                                               loc);
        node.op_kind = TransformNode::Unary;
        node.op_detail = "call:" + name;
        node.approximate = true;
        node.unsupported_event = static_cast<int32_t>(evt);
        const std::vector<ValueRef> argValues = node.inputs;
        ValueRef result = emitTemp(std::move(node));
        // Output arguments, and signals the function (or one it calls)
        // assigns outside itself, are written by the call too.
        std::vector<TargetInfo> writes;
        collectCallWrites(call, instPath, writes);
        writeUnknown(writes, evt, loc, argValues);
        return result;
    }

    default:
        break;
    }
    return unsupportedExpression(expr);
}

ValueRef TransformExtractor::unsupportedExpression(const ast::Expression& expr, const std::string& partSel) {
    const std::string loc = sourceLoc(expr);
    const uint32_t evt = recordUnsupported(
        "expression", std::string("unsupported expression kind: ") + std::string(toString(expr.kind)), loc);
    // A hierarchical reference stays approximate, but its cone goes on at
    // the signal it names, so the roots reading an interface member are
    // linked to what drives it (an interface task's writes included). A
    // constant select reads only its part: the writers of other parts stay
    // out of the cone, which remains a lower bound.
    std::vector<ValueRef> named;
    if (auto hier = hierarchicalRef(expr)) {
        ValueRef value = readSignal(*hier, expr, partSel);
        if (!partSel.empty() && value == *hier)
            value.selector = partSel;
        named.push_back(std::move(value));
    }
    return unknownValue(evt, expr.type ? expr.type->getBitWidth() : 0, loc, std::move(named));
}

// ---------------------------------------------------------------------------
// Graph bookkeeping
// ---------------------------------------------------------------------------

uint32_t TransformExtractor::emit(TransformNode node) {
    if (currentEvent_ >= 0) {
        node.approximate = true;
        if (node.unsupported_event < 0)
            node.unsupported_event = currentEvent_;
    }
    return graph_.addNode(std::move(node));
}

ValueRef TransformExtractor::emitTemp(TransformNode node) {
    const std::string name = nextTemp();
    ValueRef out{name, name, "", ValueRef::Net, false};
    node.output = out;
    emit(std::move(node));
    return out;
}

uint32_t TransformExtractor::recordUnsupported(const std::string& kind, const std::string& detail,
                                               const std::string& loc) {
    UnsupportedEvent evt;
    evt.kind = kind;
    evt.detail = detail;
    evt.source_loc = loc;
    graph_.unsupported_events.push_back(std::move(evt));
    return static_cast<uint32_t>(graph_.unsupported_events.size() - 1);
}

ValueRef TransformExtractor::unknownValue(uint32_t eventIndex, uint32_t width, const std::string& loc,
                                          std::vector<ValueRef> inputs) {
    TransformNode node;
    node.op_kind = TransformNode::UnknownOp;
    node.op_detail = "unsupported:" + graph_.unsupported_events[eventIndex].kind;
    node.inputs = std::move(inputs);
    node.bit_width = width;
    node.source_loc = loc;
    node.approximate = true;
    node.unsupported_event = static_cast<int32_t>(eventIndex);
    return emitTemp(std::move(node));
}

std::string TransformExtractor::sourceLoc(const ast::Expression& expr) const {
    return sourceLoc(expr.sourceRange.start());
}

std::string TransformExtractor::sourceLoc(slang::SourceLocation loc) const {
    const auto* srcMgr = compilation_.getSourceManager();
    if (!srcMgr || !loc.valid())
        return "";

    auto fileName = srcMgr->getFileName(loc);
    auto lineNum = srcMgr->getLineNumber(loc);
    if (fileName.empty())
        return "";

    // Paths relative to the working directory keep reports portable across
    // machines ("tests/sv/metrics/simple_cone.sv:12"); a file outside it is
    // absolute. Resolved once per file: it costs syscalls.
    std::string key(fileName);
    auto it = relativeFileNames_.find(key);
    if (it == relativeFileNames_.end())
        it = relativeFileNames_.emplace(key, commoncli::reportPath(key)).first;
    return it->second + ":" + std::to_string(lineNum);
}

} // namespace metrics
