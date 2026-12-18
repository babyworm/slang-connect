#include "sv-cdccheck/ast_utils.h"
#include "slice_writers.h"

#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/types/Type.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace sv_cdccheck {

std::string extractSignalName(const slang::ast::Expression& expr) {
    if (expr.kind == slang::ast::ExpressionKind::NamedValue) {
        auto& named = expr.as<slang::ast::NamedValueExpression>();
        return std::string(named.symbol.name);
    }
    if (expr.kind == slang::ast::ExpressionKind::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = extractSignalName(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == slang::ast::ExpressionKind::ElementSelect) {
        const auto& value = expr.as<slang::ast::ElementSelectExpression>().value();
        if (auto index = selectedIndices(expr, value)) {
            auto base = extractSignalName(value);
            if (!base.empty())
                return base + "[" + std::to_string(index->left) + "]";
        }
    }
    return "";
}

std::string generateBlockName(const slang::ast::GenerateBlockSymbol& block) {
    // A loop entry's own external name is genblk<slot>, which every loop
    // reuses, so two loops' entries would share one path.
    if (!block.arrayIndex)
        return block.getExternalName();
    const auto& array = block.getParentScope()->asSymbol().as<slang::ast::GenerateBlockArraySymbol>();
    return array.getExternalName() + "[" + block.arrayIndex->toString(slang::LiteralBase::Decimal, false) + "]";
}

// Keep a fixed row when the target is its member or a dynamically
// selected part. Different rows may belong to different clock domains.
static std::string extractLHSBaseName(const slang::ast::Expression& expr, bool keepRow = false) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
        return std::string(expr.as<slang::ast::NamedValueExpression>().symbol.name);
    case EK::MemberAccess: {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = extractLHSBaseName(member.value(), true);
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    case EK::ElementSelect: {
        const auto& select = expr.as<slang::ast::ElementSelectExpression>();
        auto base = extractLHSBaseName(select.value(), !select.selector().getConstant());
        if (keepRow && !base.empty())
            if (const auto index = selectedIndices(select, select.value()))
                base += "[" + std::to_string(index->left) + "]";
        return base;
    }
    case EK::RangeSelect: {
        const auto& select = expr.as<slang::ast::RangeSelectExpression>();
        return extractLHSBaseName(select.value(), !select.left().getConstant());
    }
    default:
        return "";
    }
}

static std::string extractMemberReferenceName(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::NamedValue || expr.kind == EK::HierarchicalValue) {
        const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::TypeParameter ||
            symbol.kind == slang::ast::SymbolKind::EnumValue)
            return {};
        return expr.kind == EK::HierarchicalValue ? symbol.getHierarchicalPath() : std::string(symbol.name);
    }
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = extractMemberReferenceName(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    return {};
}

std::span<const slang::ast::Expression* const> callReads(const slang::ast::CallExpression& call) {
    // A function's result depends on its arguments: `mix(a, b)` reads a and
    // b, and so do $signed(a) and $countones(a). A query about an argument's
    // type or shape does not read its value.
    if (call.isSystemCall()) {
        static constexpr std::string_view kQueries[] = {"$bits",      "$size",       "$left",
                                                        "$right",     "$low",        "$high",
                                                        "$increment", "$dimensions", "$unpacked_dimensions",
                                                        "$typename",  "$isunbounded"};
        if (std::find(std::begin(kQueries), std::end(kQueries), call.getSubroutineName()) != std::end(kQueries))
            return {};
    }
    return call.arguments();
}

std::vector<const slang::ast::Expression*> inoutReads(const slang::ast::CallExpression& call) {
    std::vector<const slang::ast::Expression*> reads;
    const auto* sub = call.isSystemCall() ? nullptr : std::get<0>(call.subroutine);
    if (!sub)
        return reads;
    const auto formals = sub->getArguments();
    const auto actuals = call.arguments();
    for (size_t i = 0; i < formals.size() && i < actuals.size(); ++i)
        if (formals[i]->direction == slang::ast::ArgumentDirection::InOut && actuals[i])
            if (const auto* arg = actuals[i]->as_if<slang::ast::AssignmentExpression>(); arg && arg->isLValueArg())
                reads.push_back(&arg->left());
    return reads;
}

namespace {

// A net or variable of an instance: declared in its body or in a generate
// block there, not in a subroutine, a block, a class or a package.
bool instanceSignal(const slang::ast::Symbol& symbol) {
    using SK = slang::ast::SymbolKind;
    for (const auto* scope = symbol.getParentScope(); scope; scope = scope->asSymbol().getParentScope()) {
        const auto kind = scope->asSymbol().kind;
        if (kind == SK::InstanceBody)
            return true;
        if (kind != SK::GenerateBlock && kind != SK::GenerateBlockArray)
            return false;
    }
    return false;
}

// Declared in a module, where its body names the signals the module's
// always blocks name. A package, class or interface subroutine sees none
// of the caller's signals by those names, so its body is not read.
bool moduleSubroutine(const slang::ast::SubroutineSymbol& sub) {
    using SK = slang::ast::SymbolKind;
    for (const auto* scope = sub.getParentScope(); scope; scope = scope->asSymbol().getParentScope()) {
        const auto& symbol = scope->asSymbol();
        if (symbol.kind == SK::InstanceBody)
            return symbol.as<slang::ast::InstanceBodySymbol>().getDefinition().definitionKind ==
                   slang::ast::DefinitionKind::Module;
        if (symbol.kind != SK::GenerateBlock && symbol.kind != SK::GenerateBlockArray)
            return false;
    }
    return false;
}

const slang::ast::SubroutineSymbol* moduleCallee(const slang::ast::CallExpression& call) {
    if (call.isSystemCall())
        return nullptr;
    const auto* sub = std::get<0>(call.subroutine);
    return sub && moduleSubroutine(*sub) ? sub : nullptr;
}

// What one subroutine body reads by itself, whatever the call's arguments:
// its reads of module signals and the module subroutines it calls.
struct BodySummary {
    struct Read {
        const slang::ast::Expression* expr;                 // with its selects
        const slang::ast::Expression* base;                 // what it selects from
        std::vector<const slang::ast::Expression*> indices; // its dynamic indices
    };
    std::vector<Read> reads;
    std::vector<const slang::ast::CallExpression*> calls;
    std::vector<const slang::ast::ValueSymbol*> written; // variables and formals the body writes
    std::vector<const slang::ast::ValueSymbol*> tested;  // formals an if condition reads
};

class BodySummarizer : public slang::ast::ASTVisitor<BodySummarizer, true, true> {
public:
    BodySummary summary;

    void handle(const slang::ast::CallExpression& call) {
        for (const auto* arg : callReads(call))
            if (arg)
                arg->visit(*this);
        const auto* sub = call.isSystemCall() ? nullptr : std::get<0>(call.subroutine);
        if (sub) {
            const auto formals = sub->getArguments();
            for (size_t i = 0; i < formals.size() && i < call.arguments().size(); ++i)
                if (formals[i]->direction != slang::ast::ArgumentDirection::In && call.arguments()[i])
                    written(*call.arguments()[i]);
        }
        if (moduleCallee(call))
            summary.calls.push_back(&call);
    }
    void handle(const slang::ast::UnaryExpression& expr) {
        using UO = slang::ast::UnaryOperator;
        if (expr.op == UO::Preincrement || expr.op == UO::Predecrement || expr.op == UO::Postincrement ||
            expr.op == UO::Postdecrement)
            written(expr.operand());
        visitDefault(expr);
    }
    void handle(const slang::ast::ConditionalStatement& stmt) {
        for (const auto& condition : stmt.conditions)
            condition.expr->visit(slang::ast::makeVisitor([&](auto&, const slang::ast::NamedValueExpression& ref) {
                if (ref.symbol.kind == slang::ast::SymbolKind::FormalArgument)
                    summary.tested.push_back(&ref.symbol);
            }));
        visitDefault(stmt);
    }
    void handle(const slang::ast::VariableDeclStatement& decl) {
        if (const auto* init = decl.symbol.getInitializer())
            init->visit(*this);
    }
    void handle(const slang::ast::AssignmentExpression& assign) {
        // A written target is no read, but its dynamic index is, and
        // `x += y` reads x.
        written(assign.left());
        if (assign.isCompound())
            assign.left().visit(*this);
        else
            writeIndices(assign.left());
        assign.right().visit(*this);
    }
    void handle(const slang::ast::NamedValueExpression& expr) { read(expr); }
    void handle(const slang::ast::HierarchicalValueExpression& expr) { read(expr); }
    void handle(const slang::ast::MemberAccessExpression& expr) { read(expr); }
    void handle(const slang::ast::ElementSelectExpression& expr) { read(expr); }
    void handle(const slang::ast::RangeSelectExpression& expr) { read(expr); }

    // What a select or member chain selects from; its dynamic indices,
    // which may read locals, go to `indices`.
    static const slang::ast::Expression& chainBase(const slang::ast::Expression& expr,
                                                   std::vector<const slang::ast::Expression*>& indices) {
        using EK = slang::ast::ExpressionKind;
        const auto* part = &expr;
        while (true) {
            if (part->kind == EK::MemberAccess) {
                part = &part->as<slang::ast::MemberAccessExpression>().value();
            } else if (part->kind == EK::ElementSelect) {
                const auto& select = part->as<slang::ast::ElementSelectExpression>();
                if (!select.selector().getConstant())
                    indices.push_back(&select.selector());
                part = &select.value();
            } else if (part->kind == EK::RangeSelect) {
                const auto& select = part->as<slang::ast::RangeSelectExpression>();
                for (const auto* bound : {&select.left(), &select.right()})
                    if (!bound->getConstant())
                        indices.push_back(bound);
                part = &select.value();
            } else {
                return *part;
            }
        }
    }

private:
    void written(const slang::ast::Expression& target) {
        using EK = slang::ast::ExpressionKind;
        if (const auto* assign = target.as_if<slang::ast::AssignmentExpression>())
            return written(assign->left());
        if (target.kind == EK::Concatenation) {
            for (const auto* operand : target.as<slang::ast::ConcatenationExpression>().operands())
                if (operand)
                    written(*operand);
            return;
        }
        std::vector<const slang::ast::Expression*> indices;
        if (const auto* ref = chainBase(target, indices).as_if<slang::ast::NamedValueExpression>())
            summary.written.push_back(&ref->symbol);
    }

    void writeIndices(const slang::ast::Expression& target) {
        if (target.kind == slang::ast::ExpressionKind::Concatenation) {
            for (const auto* operand : target.as<slang::ast::ConcatenationExpression>().operands())
                if (operand)
                    writeIndices(*operand);
            return;
        }
        std::vector<const slang::ast::Expression*> indices;
        chainBase(target, indices);
        for (const auto* index : indices)
            index->visit(*this);
    }

    // A read of a module signal is kept with its selects; its dynamic
    // indices are read on their own too, as they may read module signals.
    void read(const slang::ast::Expression& expr) {
        using EK = slang::ast::ExpressionKind;
        std::vector<const slang::ast::Expression*> indices;
        const auto& base = chainBase(expr, indices);
        if (base.kind == EK::HierarchicalValue ||
            (base.kind == EK::NamedValue && instanceSignal(base.as<slang::ast::NamedValueExpression>().symbol))) {
            // The same bits read again add nothing.
            if (!indices.empty() || seen_.insert(readKey(expr)).second)
                summary.reads.push_back({&expr, &base, indices});
        } else if (base.kind != EK::NamedValue)
            base.visit(*this);
        for (const auto* index : indices)
            index->visit(*this);
    }

    // The signal a read with constant selects names, and the selects.
    static std::string readKey(const slang::ast::Expression& expr) {
        using EK = slang::ast::ExpressionKind;
        std::string key;
        const auto* part = &expr;
        for (;;) {
            if (const auto* member = part->as_if<slang::ast::MemberAccessExpression>()) {
                key += "." + std::string(member->member.name);
                part = &member->value();
            } else if (const auto* element = part->as_if<slang::ast::ElementSelectExpression>()) {
                key += "[" + element->selector().getConstant()->toString() + "]";
                part = &element->value();
            } else if (const auto* range = part->as_if<slang::ast::RangeSelectExpression>()) {
                key += "[" + range->left().getConstant()->toString() + ":" + range->right().getConstant()->toString() +
                       std::to_string(int(range->getSelectionKind())) + "]";
                part = &range->value();
            } else {
                break;
            }
        }
        const auto& symbol = part->as<slang::ast::ValueExpressionBase>().symbol;
        return std::to_string(reinterpret_cast<uintptr_t>(&symbol)) + (part->kind == EK::HierarchicalValue ? "h" : "") +
               key;
    }

    std::unordered_set<std::string> seen_;
};

// One value a body can leave in a variable, and the conditions it depends
// on. No value: the body writes it in a way the replay does not follow.
struct BodyWrite {
    const slang::ast::Expression* value;
    std::vector<const slang::ast::Expression*> guards;
    bool operator==(const BodyWrite&) const = default;
};
using BodyState = std::unordered_map<const slang::ast::ValueSymbol*, std::vector<BodyWrite>>;

bool declaredIn(const slang::ast::Symbol& symbol, const slang::ast::SubroutineSymbol& sub) {
    for (const auto* scope = symbol.getParentScope(); scope; scope = scope->asSymbol().getParentScope())
        if (&scope->asSymbol() == &sub)
            return true;
    return false;
}

} // namespace

struct SubroutineReadsCacheData {
    std::unordered_map<const slang::ast::SubroutineSymbol*, BodySummary> summaries;
    std::unordered_map<const slang::ast::CallExpression*, std::vector<BodyRead>> calls;
    std::unordered_map<const slang::ast::SubroutineSymbol*, std::optional<BodyState>> results;
    std::unordered_map<std::string, std::optional<BodyState>> replays;          // by subroutine and fixed arguments
    std::unordered_map<const void*, std::optional<TaskOutputReads>> task_reads; // by call, or by one output
};

namespace {

thread_local SubroutineReadsCacheData* g_subroutine_cache = nullptr;
thread_local const slang::ast::AssignmentExpression* g_call_output = nullptr;
thread_local std::span<const FixedIndex> g_fixed_indices;

const BodySummary& summaryOf(const slang::ast::SubroutineSymbol& sub, BodySummary& uncached) {
    auto summarize = [&](BodySummary& into) {
        BodySummarizer summarizer;
        sub.getBody().visit(summarizer);
        into = std::move(summarizer.summary);
    };
    if (!g_subroutine_cache) {
        summarize(uncached);
        return uncached;
    }
    auto [it, fresh] = g_subroutine_cache->summaries.try_emplace(&sub);
    if (fresh)
        summarize(it->second);
    return it->second;
}

// The input arguments of a call whose values are constant there.
using Bindings = std::vector<std::pair<const slang::ast::ValueSymbol*, slang::ConstantValue>>;

// The value of `expr` with `bindings` holding the arguments it may read;
// nullopt when it is not constant.
std::optional<slang::ConstantValue> constantValue(const slang::ast::Expression& expr, const Bindings& bindings,
                                                  const slang::ast::Scope& scope) {
    if (const auto* value = expr.getConstant())
        return *value;
    slang::ast::EvalContext context(slang::ast::ASTContext(scope, slang::ast::LookupLocation::max));
    context.pushEmptyFrame();
    for (const auto& [formal, value] : bindings)
        context.createLocal(formal, value);
    auto value = expr.eval(context);
    if (!value)
        return std::nullopt;
    return value;
}

Bindings bindArguments(const slang::ast::CallExpression& call, const slang::ast::SubroutineSymbol& callee,
                       const Bindings& outer, const slang::ast::Scope& scope) {
    Bindings bindings;
    const auto formals = callee.getArguments();
    const auto actuals = call.arguments();
    for (size_t i = 0; i < formals.size() && i < actuals.size(); ++i)
        if (formals[i]->direction == slang::ast::ArgumentDirection::In && actuals[i])
            if (auto value = constantValue(*actuals[i], outer, scope))
                bindings.emplace_back(formals[i], std::move(*value));
    return bindings;
}

struct Expansion {
    std::vector<const slang::ast::SubroutineSymbol*> active; // being expanded, to see recursion
    std::unordered_set<std::string> done;                    // (subroutine, bindings) expanded
};

// Whether every select of `expr` names bits in range with `fixed` indices.
bool selectsResolve(const slang::ast::Expression& expr, std::span<const FixedIndex> fixed) {
    using EK = slang::ast::ExpressionKind;
    const FixedIndices scope(fixed);
    for (const auto* part = &expr;;) {
        if (part->kind == EK::MemberAccess) {
            part = &part->as<slang::ast::MemberAccessExpression>().value();
            continue;
        }
        if (part->kind != EK::ElementSelect && part->kind != EK::RangeSelect)
            return true;
        const auto& value = part->kind == EK::ElementSelect ? part->as<slang::ast::ElementSelectExpression>().value()
                                                            : part->as<slang::ast::RangeSelectExpression>().value();
        if (!selectedIndices(*part, value))
            return false;
        part = &value;
    }
}

// The body reads of `sub` called with `bindings`, and of the subroutines it
// calls. An index the bindings fix keeps the bits it selects.
void expand(const slang::ast::SubroutineSymbol& sub, Bindings bindings, std::vector<BodyRead>& out, Expansion& state) {
    // Past this many distinct expansions, arguments no longer make one.
    constexpr size_t kMaxExpansions = 4096;
    BodySummary uncached;
    const auto& summary = summaryOf(sub, uncached);
    // A formal the body writes does not keep the call's value at its reads.
    std::erase_if(bindings, [&](const auto& binding) {
        return std::find(summary.written.begin(), summary.written.end(), binding.first) != summary.written.end();
    });
    // A recursive call is expanded once, with no argument fixed.
    const bool recursive = std::find(state.active.begin(), state.active.end(), &sub) != state.active.end();
    const bool bound = !recursive && !bindings.empty() && state.done.size() < kMaxExpansions;
    std::string key = std::to_string(reinterpret_cast<uintptr_t>(&sub));
    if (bound)
        for (const auto& [formal, value] : bindings)
            key += '|' + std::to_string(reinterpret_cast<uintptr_t>(formal)) + '=' + value.toString();
    if (!state.done.insert(std::move(key)).second)
        return;
    for (const auto& read : summary.reads) {
        std::vector<FixedIndex> fixed;
        for (const auto* index : bound ? read.indices : std::vector<const slang::ast::Expression*>{}) {
            const auto value = constantValue(*index, bindings, sub);
            const auto number = value && value->isInteger() && !value->integer().hasUnknown()
                                    ? value->integer().as<int32_t>()
                                    : std::nullopt;
            if (!number)
                break;
            fixed.emplace_back(index, *number);
        }
        if (fixed.size() == read.indices.size() && selectsResolve(*read.expr, fixed))
            out.push_back({read.expr, std::move(fixed)});
        else
            out.push_back({read.base, {}});
    }
    state.active.push_back(&sub);
    for (const auto* call : summary.calls) {
        const auto& callee = *std::get<0>(call->subroutine);
        expand(callee, bound ? bindArguments(*call, callee, bindings, sub) : Bindings{}, out, state);
    }
    state.active.pop_back();
}

} // namespace

FixedIndices::FixedIndices(std::span<const FixedIndex> fixed) : saved_(g_fixed_indices) {
    g_fixed_indices = fixed;
}
FixedIndices::~FixedIndices() {
    g_fixed_indices = saved_;
}

SubroutineReadsCache::SubroutineReadsCache()
    : data_(std::make_unique<SubroutineReadsCacheData>()), saved_(g_subroutine_cache) {
    g_subroutine_cache = data_.get();
}
SubroutineReadsCache::~SubroutineReadsCache() {
    g_subroutine_cache = saved_;
}

std::vector<BodyRead> subroutineReads(const slang::ast::CallExpression& call) {
    if (g_subroutine_cache)
        if (const auto it = g_subroutine_cache->calls.find(&call); it != g_subroutine_cache->calls.end())
            return it->second;
    std::vector<BodyRead> reads;
    if (const auto* sub = moduleCallee(call)) {
        BodySummary uncached;
        const auto& summary = summaryOf(*sub, uncached);
        // Arguments matter only to fix an index here or in a callee.
        const bool indexed =
            !summary.calls.empty() || std::any_of(summary.reads.begin(), summary.reads.end(),
                                                  [](const auto& read) { return !read.indices.empty(); });
        Expansion state;
        expand(*sub, indexed ? bindArguments(call, *sub, {}, *sub) : Bindings{}, reads, state);
    }
    if (g_subroutine_cache)
        g_subroutine_cache->calls.emplace(&call, reads);
    return reads;
}

std::span<const slang::ast::Expression* const> positionalOperands(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    switch (expr.kind) {
    case ExpressionKind::Concatenation:
        return expr.as<ConcatenationExpression>().operands();
    case ExpressionKind::SimpleAssignmentPattern:
        return expr.as<SimpleAssignmentPatternExpression>().elements();
    case ExpressionKind::StructuredAssignmentPattern:
        return expr.as<StructuredAssignmentPatternExpression>().elements();
    case ExpressionKind::ReplicatedAssignmentPattern:
        return expr.as<ReplicatedAssignmentPatternExpression>().elements();
    default:
        return {};
    }
}

void collectReferencedSignals(const slang::ast::Expression& expr,
                              std::vector<std::string>& signals) {
    switch (expr.kind) {
        case slang::ast::ExpressionKind::NamedValue:
        case slang::ast::ExpressionKind::HierarchicalValue: {
            auto& named = expr.as<slang::ast::ValueExpressionBase>();
            // Filter out compile-time constants (parameters, enum
            // values, type parameters). They are NOT runtime fanin
            // signals and counting them inflates fanin.size(), which
            // breaks the relaxed sync_verifier::findNextFF check
            // (`fanin.size() <= 1`) for any FF that resets to a
            // parameter -- the OpenTitan prim_flop pattern
            // `q_o <= ResetValue` in particular.
            switch (named.symbol.kind) {
                case slang::ast::SymbolKind::Parameter:
                case slang::ast::SymbolKind::TypeParameter:
                case slang::ast::SymbolKind::EnumValue:
                    return;
                default:
                    break;
            }
            // For hierarchical references (`u_sync.q` from parent),
            // push the FULL hierarchical path so the connectivity
            // tracker can resolve the FFNode directly via
            // output_map. The leaf name "q" alone is ambiguous when
            // multiple submodules share the same internal signal
            // name. NamedValue stays at the leaf.
            std::string name;
            if (expr.kind == slang::ast::ExpressionKind::HierarchicalValue) {
                name = named.symbol.getHierarchicalPath();
            } else {
                name = std::string(named.symbol.name);
            }
            if (std::find(signals.begin(), signals.end(), name) == signals.end())
                signals.push_back(std::move(name));
            return;
        }
        case slang::ast::ExpressionKind::UnaryOp: {
            auto& unary = expr.as<slang::ast::UnaryExpression>();
            collectReferencedSignals(unary.operand(), signals);
            return;
        }
        case slang::ast::ExpressionKind::BinaryOp: {
            auto& binary = expr.as<slang::ast::BinaryExpression>();
            collectReferencedSignals(binary.left(), signals);
            collectReferencedSignals(binary.right(), signals);
            return;
        }
        case slang::ast::ExpressionKind::ConditionalOp: {
            auto& cond = expr.as<slang::ast::ConditionalExpression>();
            for (auto& condition : cond.conditions)
                collectReferencedSignals(*condition.expr, signals);
            collectReferencedSignals(cond.left(), signals);
            collectReferencedSignals(cond.right(), signals);
            return;
        }
        case slang::ast::ExpressionKind::Inside: {
            const auto& inside = expr.as<slang::ast::InsideExpression>();
            collectReferencedSignals(inside.left(), signals);
            for (const auto* range : inside.rangeList())
                collectReferencedSignals(*range, signals);
            return;
        }
        case slang::ast::ExpressionKind::ValueRange: {
            const auto& range = expr.as<slang::ast::ValueRangeExpression>();
            collectReferencedSignals(range.left(), signals);
            collectReferencedSignals(range.right(), signals);
            return;
        }
        case slang::ast::ExpressionKind::SimpleAssignmentPattern:
        case slang::ast::ExpressionKind::StructuredAssignmentPattern:
        case slang::ast::ExpressionKind::ReplicatedAssignmentPattern:
        case slang::ast::ExpressionKind::Concatenation:
            for (const auto* op : positionalOperands(expr))
                if (op)
                    collectReferencedSignals(*op, signals);
            return;
        case slang::ast::ExpressionKind::Replication: {
            // `{N{expr}}` -- the count is a constant in synthesizable
            // RTL, so the only signals come from the replicated body.
            auto& rep = expr.as<slang::ast::ReplicationExpression>();
            collectReferencedSignals(rep.concat(), signals);
            return;
        }
        case slang::ast::ExpressionKind::ElementSelect: {
            auto& sel = expr.as<slang::ast::ElementSelectExpression>();
            collectReferencedSignals(sel.value(), signals);
            return;
        }
        case slang::ast::ExpressionKind::RangeSelect: {
            auto& sel = expr.as<slang::ast::RangeSelectExpression>();
            collectReferencedSignals(sel.value(), signals);
            return;
        }
        case slang::ast::ExpressionKind::MemberAccess: {
            auto name = extractMemberReferenceName(expr);
            if (!name.empty() && std::find(signals.begin(), signals.end(), name) == signals.end())
                signals.push_back(std::move(name));
            return;
        }
        case slang::ast::ExpressionKind::Conversion: {
            auto& conv = expr.as<slang::ast::ConversionExpression>();
            collectReferencedSignals(conv.operand(), signals);
            return;
        }
        case slang::ast::ExpressionKind::Call: {
            const auto& call = expr.as<slang::ast::CallExpression>();
            const auto task = taskOutputReads(call);
            for (const auto* arg :
                 task ? std::span<const slang::ast::Expression* const>(task->arguments) : callReads(call))
                if (arg)
                    collectReferencedSignals(*arg, signals);
            // No output taskOutputReads follows reads an inout's incoming value.
            if (!task)
                for (const auto* arg : inoutReads(call))
                    collectReferencedSignals(*arg, signals);
            for (const auto& read : subroutineReads(call))
                if (!task || task->keeps(*read.expr))
                    collectReferencedSignals(*read.expr, signals);
            return;
        }
        default:
            return;
    }
}

// Recursive helper: paired LHS/RHS expressions are split positional
// when both are same-arity, width-matching concatenations; otherwise
// the RHS is broadcast to every leaf in the LHS subtree. Recursion
// handles arbitrary nesting depth (`{{{a,b},{c,d}},{e,f}}`).
// Round 13: replaces the previous 2-level hand-inlined version that
// would silently fall through to broadcast on 3+ levels.
//
// Depth guard: synthesizable RTL never nests concats more than a
// handful of levels (3-4 in the wildest cases). At MAX_DEPTH the
// helper falls through to broadcast rather than recursing further,
// preventing stack exhaustion on adversarial input.
static constexpr int kMaxConcatDepth = 64;

using TargetEmit = std::function<void(std::string, std::vector<std::string>, const slang::ast::Expression&,
                                      const slang::ast::Expression*)>;

static void splitConcatPair(const slang::ast::Expression& lhs, const slang::ast::Expression& rhs,
                            const TargetEmit& emit, int depth = 0) {
    if (depth >= kMaxConcatDepth) {
        // Adversarial input: stop recursing. Broadcast the full RHS
        // fanin to every leaf reachable in the LHS via the same
        // local broadcast lambda used by the normal fallback.
        std::vector<std::string> rhs_signals;
        collectReferencedSignals(rhs, rhs_signals);
        std::function<void(const slang::ast::Expression&)> broadcast =
            [&](const slang::ast::Expression& sub) {
                if (std::string base = extractLHSBaseName(sub); !base.empty()) {
                    emit(std::move(base), rhs_signals, sub, nullptr);
                    return;
                }
                if (sub.kind == slang::ast::ExpressionKind::Concatenation) {
                    auto& inner = sub.as<slang::ast::ConcatenationExpression>();
                    for (auto* op : inner.operands())
                        if (op) broadcast(*op);
                }
            };
        broadcast(lhs);
        return;
    }
    // Single-target LHS path: NamedValue / ElementSelect /
    // RangeSelect drilled to its base register name.
    if (std::string base = extractLHSBaseName(lhs); !base.empty()) {
        std::vector<std::string> rhs_signals;
        collectReferencedSignals(rhs, rhs_signals);
        emit(std::move(base), std::move(rhs_signals), lhs, &rhs);
        return;
    }

    if (lhs.kind != slang::ast::ExpressionKind::Concatenation) return;
    auto& lhs_cat = lhs.as<slang::ast::ConcatenationExpression>();
    auto lhs_ops = lhs_cat.operands();

    // Positional matching only when RHS is also a same-arity,
    // width-matching concatenation. Defensive null guard on the
    // type pointers covers slang error-recovery cases.
    bool positional = false;
    const slang::ast::ConcatenationExpression* rhs_cat = nullptr;
    if (rhs.kind == slang::ast::ExpressionKind::Concatenation) {
        rhs_cat = &rhs.as<slang::ast::ConcatenationExpression>();
        if (rhs_cat->operands().size() == lhs_ops.size()) {
            positional = true;
            auto rhs_ops = rhs_cat->operands();
            for (size_t i = 0; i < lhs_ops.size(); ++i) {
                if (!lhs_ops[i] || !rhs_ops[i] ||
                    !lhs_ops[i]->type || !rhs_ops[i]->type ||
                    lhs_ops[i]->type->getBitWidth() !=
                    rhs_ops[i]->type->getBitWidth()) {
                    positional = false;
                    break;
                }
            }
        }
    }

    if (positional) {
        auto rhs_ops = rhs_cat->operands();
        for (size_t i = 0; i < lhs_ops.size(); ++i)
            splitConcatPair(*lhs_ops[i], *rhs_ops[i], emit, depth + 1);
        return;
    }

    // Fallback: broadcast the full RHS fanin to every leaf name in
    // the LHS subtree (recursing into nested concats so a 3-level
    // LHS still sees all its leaves named).
    std::vector<std::string> rhs_signals;
    collectReferencedSignals(rhs, rhs_signals);
    std::function<void(const slang::ast::Expression&)> broadcast_lhs =
        [&](const slang::ast::Expression& sub) {
            if (std::string base = extractLHSBaseName(sub); !base.empty()) {
                emit(std::move(base), rhs_signals, sub, nullptr);
                return;
            }
            if (sub.kind == slang::ast::ExpressionKind::Concatenation) {
                auto& inner = sub.as<slang::ast::ConcatenationExpression>();
                for (auto* op : inner.operands()) {
                    if (op) broadcast_lhs(*op);
                }
            }
        };
    for (auto* op : lhs_ops) {
        if (op) broadcast_lhs(*op);
    }
}

void splitAssignmentTargets(const slang::ast::AssignmentExpression& assign, const TargetEmit& emit) {
    splitConcatPair(assign.left(), assign.right(), emit);
}

namespace {

// Replays a subroutine body to find the values it can leave in its own
// variables (locals, arguments, return value). It follows declarations,
// assignments to whole variables, if and case (a condition the call's
// constant arguments fix takes one branch), and a final return. A local
// holding a plain copy stands for what it copies. A variable written any
// other way (in a loop, partly, as a call's output) holds an unknown value.
class BodyReplay {
public:
    BodyReplay(const slang::ast::SubroutineSymbol& sub, Bindings bindings)
        : sub_(sub), bindings_(std::move(bindings)) {}

    // The call's constant input arguments an if condition reads and the
    // body does not write.
    static Bindings fixed(const slang::ast::SubroutineSymbol& sub, const slang::ast::CallExpression& call) {
        BodySummary uncached;
        const auto& summary = summaryOf(sub, uncached);
        if (summary.tested.empty())
            return {};
        auto bindings = bindArguments(call, sub, {}, sub);
        std::erase_if(bindings, [&](const auto& binding) {
            return std::ranges::find(summary.written, binding.first) != summary.written.end() ||
                   std::ranges::find(summary.tested, binding.first) == summary.tested.end();
        });
        return bindings;
    }

    // nullopt for a body it cannot follow: a return inside a branch or a
    // loop, more than kMaxWrites values for one variable.
    std::optional<BodyState> run() {
        if (follow(sub_.getBody()) == Flow::Fail || failed_)
            return std::nullopt;
        return std::move(state_);
    }

private:
    enum class Flow { Next, Returned, Fail };
    static constexpr size_t kMaxWrites = 64;

    void assign(const slang::ast::ValueSymbol& symbol, const slang::ast::Expression& value) {
        const auto* ref = value.unwrapImplicitConversions().as_if<slang::ast::NamedValueExpression>();
        const auto held = ref ? state_.find(&ref->symbol) : state_.end();
        std::vector<BodyWrite> writes = held != state_.end() ? held->second : std::vector<BodyWrite>{{&value, {}}};
        state_[&symbol] = std::move(writes);
    }

    // After branches that each started from `prior`, a variable any of them
    // changed can hold any of their values, each also depending on `guards`.
    void merge(const BodyState& prior, const std::vector<BodyState>& branches,
               const std::vector<const slang::ast::Expression*>& guards) {
        state_ = prior;
        std::unordered_set<const slang::ast::ValueSymbol*> symbols;
        for (const auto& branch : branches)
            for (const auto& [symbol, writes] : branch)
                symbols.insert(symbol);
        for (const auto* symbol : symbols) {
            const auto before = prior.find(symbol);
            const bool changed = std::ranges::any_of(branches, [&](const BodyState& branch) {
                const auto after = branch.find(symbol);
                return (after == branch.end()) != (before == prior.end()) ||
                       (after != branch.end() && after->second != before->second);
            });
            if (!changed)
                continue;
            std::vector<BodyWrite> merged;
            const auto* formal = symbol->as_if<slang::ast::FormalArgumentSymbol>();
            for (const auto& branch : branches) {
                const auto after = branch.find(symbol);
                // A branch that leaves an argument alone keeps the call's value: not followed.
                if (after == branch.end() && formal && formal->direction != slang::ast::ArgumentDirection::Out)
                    merged.push_back({nullptr, guards});
                if (after == branch.end())
                    continue;
                for (auto write : after->second) {
                    write.guards.insert(write.guards.end(), guards.begin(), guards.end());
                    if (std::find(merged.begin(), merged.end(), write) == merged.end())
                        merged.push_back(std::move(write));
                }
            }
            failed_ |= merged.size() > kMaxWrites;
            state_[symbol] = std::move(merged);
        }
    }

    // The body's own variables `stmt` writes hold unknown values after it.
    Flow unknown(const slang::ast::Statement& stmt) {
        bool returns = false;
        stmt.visit(slang::ast::makeVisitor([&](auto&, const slang::ast::ReturnStatement&) { returns = true; }));
        if (returns)
            return Flow::Fail;
        BodySummarizer writes;
        stmt.visit(writes);
        for (const auto* symbol : writes.summary.written)
            if (declaredIn(*symbol, sub_))
                state_[symbol] = {{nullptr, {}}};
        return Flow::Next;
    }

    Flow branches(const std::vector<const slang::ast::Statement*>& arms,
                  const std::vector<const slang::ast::Expression*>& guards) {
        const auto prior = state_;
        std::vector<BodyState> results;
        for (const auto* arm : arms) {
            state_ = prior;
            if (arm && follow(*arm) != Flow::Next)
                return Flow::Fail;
            results.push_back(std::move(state_));
        }
        merge(prior, results, guards);
        return Flow::Next;
    }

    Flow follow(const slang::ast::Statement& stmt) {
        using namespace slang::ast;
        switch (stmt.kind) {
        case StatementKind::Empty:
            return Flow::Next;
        case StatementKind::Block:
            return follow(stmt.as<BlockStatement>().body);
        case StatementKind::List:
            for (const auto* item : stmt.as<StatementList>().list)
                if (const auto flow = item ? follow(*item) : Flow::Next; flow != Flow::Next)
                    return flow;
            return Flow::Next;
        case StatementKind::VariableDeclaration: {
            const auto& symbol = stmt.as<VariableDeclStatement>().symbol;
            if (const auto* init = symbol.getInitializer())
                assign(symbol, *init);
            return Flow::Next;
        }
        case StatementKind::Return: {
            const auto& ret = stmt.as<ReturnStatement>();
            if (ret.expr && sub_.returnValVar)
                assign(*sub_.returnValVar, *ret.expr);
            return Flow::Returned;
        }
        case StatementKind::ExpressionStatement: {
            const auto& expr = stmt.as<ExpressionStatement>().expr;
            if (const auto* write = expr.as_if<AssignmentExpression>()) {
                std::vector<const Expression*> indices;
                const auto* to = BodySummarizer::chainBase(write->left(), indices).as_if<NamedValueExpression>();
                // A write to a module signal leaves the body's own variables alone.
                if (write->left().kind != ExpressionKind::Concatenation && (!to || !declaredIn(to->symbol, sub_)))
                    return Flow::Next;
                if (write->isCompound() || write->timingControl || !to || &write->left() != to)
                    return unknown(stmt);
                assign(to->symbol, write->right());
                return Flow::Next;
            }
            if (const auto* call = expr.as_if<CallExpression>()) {
                const auto* callee = call->isSystemCall() ? nullptr : std::get<0>(call->subroutine);
                if (callee)
                    for (const auto* formal : callee->getArguments())
                        if (formal->direction != ArgumentDirection::In)
                            return unknown(stmt);
                return Flow::Next;
            }
            return unknown(stmt);
        }
        case StatementKind::Conditional: {
            const auto& cond = stmt.as<ConditionalStatement>();
            if (cond.conditions.size() != 1 || cond.conditions.front().pattern)
                return unknown(stmt);
            const auto& condition = *cond.conditions.front().expr;
            if (const auto value = constantValue(condition, bindings_, sub_);
                value && (value->isTrue() || value->isFalse())) {
                if (value->isTrue())
                    return follow(cond.ifTrue);
                return cond.ifFalse ? follow(*cond.ifFalse) : Flow::Next;
            }
            return branches({&cond.ifTrue, cond.ifFalse}, {&condition});
        }
        case StatementKind::Case: {
            const auto& cs = stmt.as<CaseStatement>();
            std::vector<const Expression*> guards{&cs.expr};
            std::vector<const Statement*> arms;
            for (const auto& item : cs.items) {
                for (const auto* value : item.expressions)
                    if (value && !value->getConstant())
                        guards.push_back(value);
                arms.push_back(item.stmt);
            }
            // With no default, no item may match and the old values stay.
            arms.push_back(cs.defaultCase);
            return branches(arms, guards);
        }
        default:
            return unknown(stmt);
        }
    }

    const slang::ast::SubroutineSymbol& sub_;
    Bindings bindings_;
    BodyState state_;
    bool failed_ = false;
};

// The replay of `sub` for `call` (or on its own), kept per call (per
// subroutine) while a SubroutineReadsCache is alive.
const std::optional<BodyState>& replayed(const slang::ast::SubroutineSymbol& sub,
                                         const slang::ast::CallExpression* call, std::optional<BodyState>& uncached) {
    auto bindings = call ? BodyReplay::fixed(sub, *call) : Bindings{};
    if (!g_subroutine_cache) {
        uncached = BodyReplay(sub, std::move(bindings)).run();
        return uncached;
    }
    // Calls fixing the same conditions replay alike; with none fixed, as the
    // subroutine on its own.
    auto fill = [&](auto& map, auto key) -> const std::optional<BodyState>& {
        auto [it, fresh] = map.try_emplace(std::move(key));
        if (fresh)
            it->second = BodyReplay(sub, std::move(bindings)).run();
        return it->second;
    };
    if (bindings.empty())
        return fill(g_subroutine_cache->results, &sub);
    std::string key = std::to_string(reinterpret_cast<uintptr_t>(&sub));
    for (const auto& [formal, value] : bindings)
        key += '|' + std::to_string(reinterpret_cast<uintptr_t>(formal)) + '=' + value.toString();
    return fill(g_subroutine_cache->replays, std::move(key));
}

// The values a call's body leaves in its outputs, in the caller's terms.
class CallOutputs {
public:
    explicit CallOutputs(const slang::ast::CallExpression& call)
        : call_(call), sub_(call.isSystemCall() ? nullptr : std::get<0>(call.subroutine)) {
        if (!sub_)
            return;
        state_ = &replayed(*sub_, &call, uncached_);
        written_ = &summaryOf(*sub_, summary_).written;
    }

    struct Value {
        const slang::ast::Expression* value;
        std::vector<const slang::ast::Expression*> guards;
    };

    // Each value the body can leave in argument `i`, with the conditions it
    // depends on; nullopt when the output takes the whole call.
    std::optional<std::vector<Value>> values(size_t i) const {
        const auto* writes = writesOf(i);
        if (!writes)
            return std::nullopt;
        std::vector<Value> values;
        for (const auto& write : *writes) {
            const auto* value = write.value ? caller(*write.value, formal(i)) : nullptr;
            if (!value)
                return std::nullopt;
            std::vector<const slang::ast::Expression*> guards;
            for (const auto* guard : write.guards) {
                const auto* mapped = caller(*guard, nullptr);
                if (!mapped)
                    return std::nullopt;
                if (!mapped->getConstant())
                    guards.push_back(mapped);
            }
            // Branches copying the same argument give one value.
            if (std::ranges::none_of(values,
                                     [&](const Value& seen) { return seen.value == value && seen.guards == guards; }))
                values.push_back({value, std::move(guards)});
        }
        return values;
    }

    // The input arguments an output taking the whole call can read: those
    // its values and conditions name; nullopt for all of them.
    std::optional<std::vector<const slang::ast::FormalArgumentSymbol*>> inputs(size_t i) const {
        const auto* writes = writesOf(i);
        if (!writes)
            return std::nullopt;
        std::vector<const slang::ast::FormalArgumentSymbol*> inputs;
        bool other = false;
        auto visit = [&](const slang::ast::Expression& expr) {
            expr.visit(slang::ast::makeVisitor([&](auto&, const slang::ast::NamedValueExpression& ref) {
                const auto* input = this->input(ref.symbol);
                if (input && std::find(inputs.begin(), inputs.end(), input) == inputs.end())
                    inputs.push_back(input);
                other |= !input && own(ref.symbol);
            }));
        };
        for (const auto& write : *writes) {
            if (!write.value)
                return std::nullopt;
            visit(*write.value);
            for (const auto* guard : write.guards)
                visit(*guard);
        }
        if (other)
            return std::nullopt;
        return inputs;
    }

    // The module signals an output taking the whole call can read: those its
    // values and conditions name; nullopt for all the body reads, when they
    // call a subroutine.
    std::optional<std::vector<const slang::ast::Symbol*>> signals(size_t i) const {
        const auto* writes = writesOf(i);
        if (!writes)
            return std::nullopt;
        std::vector<const slang::ast::Symbol*> signals;
        bool calls = false;
        auto add = [&](const slang::ast::Symbol& symbol) {
            if (!input(symbol) && std::find(signals.begin(), signals.end(), &symbol) == signals.end())
                signals.push_back(&symbol);
        };
        auto visit = [&](const slang::ast::Expression& expr) {
            expr.visit(slang::ast::makeVisitor(
                [&](auto&, const slang::ast::NamedValueExpression& ref) { add(ref.symbol); },
                [&](auto&, const slang::ast::HierarchicalValueExpression& ref) { add(ref.symbol); },
                [&](auto& visitor, const slang::ast::CallExpression& call) {
                    calls |= !call.isSystemCall();
                    visitor.visitDefault(call);
                }));
        };
        for (const auto& write : *writes) {
            if (!write.value)
                return std::nullopt;
            visit(*write.value);
            for (const auto* guard : write.guards)
                visit(*guard);
        }
        if (calls)
            return std::nullopt;
        return signals;
    }

    const slang::ast::FormalArgumentSymbol* formal(size_t i) const {
        const auto formals = sub_ ? sub_->getArguments() : slang::ast::SubroutineSymbol::ArgList{};
        return i < formals.size() ? formals[i] : nullptr;
    }

private:
    const std::vector<BodyWrite>* writesOf(size_t i) const {
        if (!state_ || !*state_ || !formal(i))
            return nullptr;
        const auto it = (*state_)->find(formal(i));
        return it == (*state_)->end() || it->second.empty() ? nullptr : &it->second;
    }

    // An input argument that holds the call's value throughout the body.
    const slang::ast::FormalArgumentSymbol* input(const slang::ast::Symbol& symbol) const {
        const auto* formal = symbol.as_if<slang::ast::FormalArgumentSymbol>();
        const auto formals = sub_->getArguments();
        if (!formal || formal->direction != slang::ast::ArgumentDirection::In || (*state_)->contains(formal) ||
            std::find(formals.begin(), formals.end(), formal) == formals.end())
            return nullptr;
        return formal;
    }

    // The body's own variables, and module variables the body writes: their
    // value at a read is not the caller's.
    bool own(const slang::ast::Symbol& symbol) const {
        return declaredIn(symbol, *sub_) || std::find(written_->begin(), written_->end(), &symbol) != written_->end();
    }

    // A body value in the caller's terms: a constant, the actual of an input
    // argument, or a value that reads only module signals the body does not
    // write. nullptr otherwise.
    const slang::ast::Expression* caller(const slang::ast::Expression& expr,
                                         const slang::ast::FormalArgumentSymbol* output) const {
        if (expr.getConstant())
            return &expr;
        if (const auto* ref = expr.unwrapImplicitConversions().as_if<slang::ast::NamedValueExpression>();
            ref && ref->symbol.as_if<slang::ast::FormalArgumentSymbol>()) {
            const auto* input = this->input(ref->symbol);
            const auto formals = sub_->getArguments();
            const auto j = size_t(std::find(formals.begin(), formals.end(), input) - formals.begin());
            const bool fits = !output || (input && input->getType().getBitWidth() <= output->getType().getBitWidth());
            return input && fits && j < call_.arguments().size() ? call_.arguments()[j] : nullptr;
        }
        bool reads = false;
        expr.visit(slang::ast::makeVisitor(
            [&](auto&, const slang::ast::NamedValueExpression& ref) { reads |= own(ref.symbol); }));
        return reads ? nullptr : &expr;
    }

    const slang::ast::CallExpression& call_;
    const slang::ast::SubroutineSymbol* sub_;
    std::optional<BodyState> uncached_;
    const std::optional<BodyState>* state_ = nullptr;
    BodySummary summary_;
    const std::vector<const slang::ast::ValueSymbol*>* written_ = nullptr;
};

} // namespace

const slang::ast::Expression* subroutineResult(const slang::ast::SubroutineSymbol& sub,
                                               const slang::ast::ValueSymbol& target) {
    std::optional<BodyState> uncached;
    const auto& state = replayed(sub, nullptr, uncached);
    const auto writes = state ? state->find(&target) : BodyState::const_iterator{};
    if (!state || writes == state->end() || writes->second.size() != 1 || !writes->second.front().guards.empty())
        return nullptr;
    return writes->second.front().value; // nullptr when unknown
}

bool TaskOutputReads::keeps(const slang::ast::Expression& read) const {
    if (!signals)
        return true;
    std::vector<const slang::ast::Expression*> indices;
    const auto& base = BodySummarizer::chainBase(read, indices);
    const auto* symbol = base.kind == slang::ast::ExpressionKind::NamedValue
                             ? &base.as<slang::ast::NamedValueExpression>().symbol
                         : base.kind == slang::ast::ExpressionKind::HierarchicalValue
                             ? &base.as<slang::ast::HierarchicalValueExpression>().symbol
                             : nullptr;
    return !symbol || std::find(signals->begin(), signals->end(), symbol) != signals->end();
}

CallOutputScope::CallOutputScope(const slang::ast::AssignmentExpression* output) : saved_(g_call_output) {
    g_call_output = output;
}
CallOutputScope::~CallOutputScope() {
    g_call_output = saved_;
}

std::optional<TaskOutputReads> taskOutputReads(const slang::ast::CallExpression& call) {
    using namespace slang::ast;
    const auto* sub = call.isSystemCall() ? nullptr : std::get<0>(call.subroutine);
    if (!sub || !sub->getReturnType().isVoid())
        return std::nullopt;
    const auto actuals = call.arguments();
    const auto scoped = g_call_output ? std::find(actuals.begin(), actuals.end(), g_call_output) : actuals.end();
    const void* key = scoped != actuals.end() ? static_cast<const void*>(g_call_output) : &call;
    if (g_subroutine_cache)
        if (const auto it = g_subroutine_cache->task_reads.find(key); it != g_subroutine_cache->task_reads.end())
            return it->second;
    const CallOutputs outputs(call);
    const auto formals = sub->getArguments();
    std::optional<TaskOutputReads> reads;
    bool allSignals = false;
    for (size_t i = 0; i < actuals.size(); ++i) {
        const auto* output = actuals[i] ? actuals[i]->as_if<AssignmentExpression>() : nullptr;
        if (!output || !output->isLValueArg() || (scoped != actuals.end() && output != g_call_output) ||
            outputs.values(i))
            continue;
        const auto inputs = outputs.inputs(i);
        if (!inputs) {
            reads.reset();
            break;
        }
        if (!reads)
            reads.emplace().signals.emplace();
        for (const auto* input : *inputs) {
            const auto j = size_t(std::find(formals.begin(), formals.end(), input) - formals.begin());
            if (j < actuals.size() && std::ranges::find(reads->arguments, actuals[j]) == reads->arguments.end())
                reads->arguments.push_back(actuals[j]);
        }
        const auto signals = outputs.signals(i);
        allSignals |= !signals;
        for (const auto* signal : signals ? *signals : std::vector<const Symbol*>{})
            if (std::ranges::find(*reads->signals, signal) == reads->signals->end())
                reads->signals->push_back(signal);
    }
    if (reads && allSignals)
        reads->signals.reset();
    if (g_subroutine_cache)
        g_subroutine_cache->task_reads.emplace(key, reads);
    return reads;
}

void splitCallOutputs(
    const slang::ast::CallExpression& call,
    const std::function<void(const slang::ast::AssignmentExpression& output, std::string, std::vector<std::string>,
                             const slang::ast::Expression& target, const slang::ast::Expression& value,
                             std::span<const slang::ast::Expression* const> guards)>& emit) {
    using namespace slang::ast;
    const CallOutputs outputs(call);
    const auto actuals = call.arguments();
    for (size_t i = 0; i < actuals.size(); ++i) {
        const auto* output = actuals[i] ? actuals[i]->as_if<AssignmentExpression>() : nullptr;
        if (!output || !output->isLValueArg())
            continue;
        // Each value the body can leave in this output, with what decides
        // it; the whole call when the body's values cannot be followed.
        auto values = outputs.values(i);
        if (!values)
            values.emplace(1, CallOutputs::Value{&call, {}});
        const CallOutputScope scope(output);
        for (const auto& [value, guards] : *values)
            splitConcatPair(output->left(), *value,
                            [&](std::string lhs_name, std::vector<std::string> rhs_signals, const Expression& target,
                                const Expression*) {
                                emit(*output, std::move(lhs_name), std::move(rhs_signals), target, *value, guards);
                            });
    }
}

void splitAssignmentByLHS(
    const slang::ast::AssignmentExpression& assign,
    const std::function<void(std::string, std::vector<std::string>)>& emit)
{
    splitConcatPair(assign.left(), assign.right(),
                    [&emit](std::string lhs_name, std::vector<std::string> rhs_signals, const slang::ast::Expression&,
                            const slang::ast::Expression*) { emit(std::move(lhs_name), std::move(rhs_signals)); });
}

// The value of an index expression: its folded constant, or with `eval`
// its value there (a bound loop variable counts).
static slang::ConstantValue indexValue(const slang::ast::Expression& index, slang::ast::EvalContext* eval) {
    if (eval)
        return index.eval(*eval);
    const auto* value = index.getConstant();
    return value ? *value : slang::ConstantValue();
}

bool isPlainCopy(const slang::ast::Expression& expr, slang::ast::EvalContext* eval) {
    using EK = slang::ast::ExpressionKind;
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
        return true;
    case EK::MemberAccess:
        return isPlainCopy(expr.as<slang::ast::MemberAccessExpression>().value(), eval);
    case EK::ElementSelect: {
        const auto& select = expr.as<slang::ast::ElementSelectExpression>();
        return indexValue(select.selector(), eval) && isPlainCopy(select.value(), eval);
    }
    case EK::Conversion: {
        const auto& conversion = expr.as<slang::ast::ConversionExpression>();
        return expr.type && conversion.operand().type &&
               expr.type->getBitWidth() == conversion.operand().type->getBitWidth() &&
               isPlainCopy(conversion.operand(), eval);
    }
    default:
        return false;
    }
}

std::optional<BitSpan> constantBitSpan(const slang::ast::Expression& expr, slang::ast::EvalContext* eval) {
    using EK = slang::ast::ExpressionKind;
    auto constantIndex = [eval](const slang::ast::Expression& index) -> std::optional<int32_t> {
        const auto value = indexValue(index, eval);
        if (!value.isInteger())
            return std::nullopt;
        return value.integer().as<int32_t>();
    };
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess: {
        if (!isPlainCopy(expr, eval) || !expr.type || !expr.type->isIntegral())
            return std::nullopt;
        const int64_t width = expr.type->getBitWidth();
        return BitSpan{0, width, width};
    }
    case EK::ElementSelect:
    case EK::RangeSelect: {
        const auto& value = expr.kind == EK::ElementSelect ? expr.as<slang::ast::ElementSelectExpression>().value()
                                                           : expr.as<slang::ast::RangeSelectExpression>().value();
        const auto outer = constantBitSpan(value, eval);
        if (!outer || !value.type || !value.type->hasFixedRange())
            return std::nullopt;
        const auto range = value.type->getFixedRange();
        const int64_t elementWidth = outer->width / static_cast<int64_t>(range.width());
        if (elementWidth <= 0)
            return std::nullopt;
        std::optional<int32_t> left;
        std::optional<int32_t> right;
        if (expr.kind == EK::ElementSelect) {
            left = right = constantIndex(expr.as<slang::ast::ElementSelectExpression>().selector());
        } else {
            const auto& select = expr.as<slang::ast::RangeSelectExpression>();
            if (select.getSelectionKind() != slang::ast::RangeSelectionKind::Simple)
                return std::nullopt;
            left = constantIndex(select.left());
            right = constantIndex(select.right());
        }
        if (!left || !right || !range.containsPoint(*left) || !range.containsPoint(*right))
            return std::nullopt;
        const int64_t low = std::min(range.translateIndex(*left), range.translateIndex(*right));
        const int64_t count = std::abs(static_cast<int64_t>(*left) - *right) + 1;
        return BitSpan{outer->lsb + low * elementWidth, count * elementWidth, outer->total};
    }
    default:
        return std::nullopt;
    }
}

bool copiesUnchanged(const slang::ast::Expression& target, const slang::ast::Expression& rhs,
                     slang::ast::EvalContext* eval) {
    using EK = slang::ast::ExpressionKind;
    if (target.kind == EK::NamedValue || target.kind == EK::MemberAccess)
        return isPlainCopy(rhs, eval);
    const slang::ast::Expression* source = &rhs;
    while (source->kind == EK::Conversion) {
        const auto& operand = source->as<slang::ast::ConversionExpression>().operand();
        if (!source->type || !operand.type || source->type->getBitWidth() != operand.type->getBitWidth())
            return false;
        source = &operand;
    }
    const auto written = constantBitSpan(target, eval);
    const auto read = constantBitSpan(*source, eval);
    return written && read && *written == *read;
}

// Only adjacent statements in the same list can replace one another
// here. A later write inside a branch or loop may never execute.
static bool replacesWrite(const AssignInfo& first, const AssignInfo& next) {
    using namespace slang::ast;
    const auto* lhs = first.target->as_if<NamedValueExpression>();
    const auto* rhs = next.target->as_if<NamedValueExpression>();
    if (!lhs || !rhs || &lhs->symbol != &rhs->symbol || next.assignment->isCompound() ||
        first.target != &first.assignment->left() || next.target != &next.assignment->left() ||
        first.assignment->isNonBlocking() != next.assignment->isNonBlocking())
        return false;
    if (next.assignment->isNonBlocking())
        return true;
    bool readsPrior = false;
    next.value->visit(
        makeVisitor([&](auto&, const NamedValueExpression& ref) { readsPrior |= &ref.symbol == &lhs->symbol; }));
    return !readsPrior;
}

void collectAssignments(const slang::ast::Statement& stmt,
                        std::vector<AssignInfo>& assignments) {
    switch (stmt.kind) {
        case slang::ast::StatementKind::ExpressionStatement: {
            auto& exprStmt = stmt.as<slang::ast::ExpressionStatement>();
            auto& expr = exprStmt.expr;
            if (expr.kind == slang::ast::ExpressionKind::Assignment) {
                const auto& assignment = expr.as<slang::ast::AssignmentExpression>();
                splitAssignmentTargets(assignment, [&assignments, &assignment](std::string lhs_name,
                                                                               std::vector<std::string> rhs_signals,
                                                                               const slang::ast::Expression& target,
                                                                               const slang::ast::Expression* rhs) {
                    AssignInfo info;
                    info.lhs_name = std::move(lhs_name);
                    info.rhs_signals = std::move(rhs_signals);
                    info.target = &target;
                    info.assignment = &assignment;
                    info.value = rhs ? rhs : &assignment.right();
                    assignments.push_back(std::move(info));
                });
            } else if (expr.kind == slang::ast::ExpressionKind::Call) {
                splitCallOutputs(expr.as<slang::ast::CallExpression>(),
                                 [&](const slang::ast::AssignmentExpression& output, std::string lhs_name,
                                     std::vector<std::string> rhs_signals, const slang::ast::Expression& target,
                                     const slang::ast::Expression& value,
                                     std::span<const slang::ast::Expression* const> guards) {
                                     AssignInfo info;
                                     info.lhs_name = std::move(lhs_name);
                                     info.rhs_signals = std::move(rhs_signals);
                                     info.target = &target;
                                     info.assignment = &output;
                                     info.value = &value;
                                     info.guards.assign(guards.begin(), guards.end());
                                     assignments.push_back(std::move(info));
                                 });
            }
            break;
        }
        case slang::ast::StatementKind::Timed: {
            auto& timed = stmt.as<slang::ast::TimedStatement>();
            collectAssignments(timed.stmt, assignments);
            break;
        }
        case slang::ast::StatementKind::Block: {
            auto& block = stmt.as<slang::ast::BlockStatement>();
            collectAssignments(block.body, assignments);
            break;
        }
        case slang::ast::StatementKind::List: {
            auto& list = stmt.as<slang::ast::StatementList>();
            bool adjacent = false;
            for (auto* child : list.list) {
                const size_t before = assignments.size();
                if (child)
                    collectAssignments(*child, assignments);
                const bool single = child && child->kind == slang::ast::StatementKind::ExpressionStatement &&
                                    assignments.size() == before + 1;
                if (adjacent && single && replacesWrite(assignments[before - 1], assignments.back()))
                    assignments.erase(assignments.end() - 2);
                adjacent = single;
            }
            break;
        }
        case slang::ast::StatementKind::Conditional: {
            const auto& cond = stmt.as<slang::ast::ConditionalStatement>();
            if (cond.conditions.size() == 1 && !cond.conditions.front().pattern) {
                const auto* value = cond.conditions.front().expr->getConstant();
                if (value && (value->isTrue() || value->isFalse())) {
                    if (value->isTrue())
                        collectAssignments(cond.ifTrue, assignments);
                    else if (cond.ifFalse)
                        collectAssignments(*cond.ifFalse, assignments);
                    break;
                }
            }
            const auto start = assignments.size();
            collectAssignments(cond.ifTrue, assignments);
            const auto middle = assignments.size();
            if (cond.ifFalse)
                collectAssignments(*cond.ifFalse, assignments);
            for (size_t i = start; i < assignments.size(); ++i) {
                auto& write = assignments[i];
                write.outer_choice = &stmt;
                write.outer_arm = i < middle ? &cond.ifTrue : cond.ifFalse;
                for (const auto& condition : cond.conditions) {
                    write.guards.push_back(condition.expr);
                    if (i < middle && !condition.pattern)
                        write.required.push_back(condition.expr);
                }
            }
            break;
        }
        case slang::ast::StatementKind::Case: {
            const auto& cs = stmt.as<slang::ast::CaseStatement>();
            // Matching depends on the selector and preceding item expressions.
            std::vector<const slang::ast::Expression*> guards{&cs.expr};
            auto collect = [&](const slang::ast::Statement& branch) {
                const auto start = assignments.size();
                collectAssignments(branch, assignments);
                for (size_t i = start; i < assignments.size(); ++i) {
                    assignments[i].guards.insert(assignments[i].guards.end(), guards.begin(), guards.end());
                    assignments[i].outer_choice = &stmt;
                    assignments[i].outer_arm = &branch;
                }
            };
            for (const auto& item : cs.items) {
                for (const auto* value : item.expressions)
                    if (value && !value->getConstant())
                        guards.push_back(value);
                collect(*item.stmt);
            }
            if (cs.defaultCase)
                collect(*cs.defaultCase);
            break;
        }
        case slang::ast::StatementKind::ForLoop:
        case slang::ast::StatementKind::ForeachLoop: {
            const auto start = assignments.size();
            collectAssignments(stmt.kind == slang::ast::StatementKind::ForLoop
                                   ? stmt.as<slang::ast::ForLoopStatement>().body
                                   : stmt.as<slang::ast::ForeachLoopStatement>().body,
                               assignments);
            for (size_t i = start; i < assignments.size(); ++i)
                assignments[i].in_loop = true;
            break;
        }
        default: break;
    }
}

std::vector<const slang::ast::ValueSymbol*> blockTemporaries(std::span<const AssignInfo> writes) {
    using namespace slang::ast;
    std::vector<const ValueSymbol*> locals;
    for (const auto& write : writes) {
        if (!write.assignment || write.assignment->isNonBlocking() || write.target->kind != ExpressionKind::NamedValue)
            continue;
        const auto& symbol = write.target->as<NamedValueExpression>().symbol;
        const auto* scope = symbol.getParentScope();
        if (scope && scope->asSymbol().kind == SymbolKind::StatementBlock &&
            std::find(locals.begin(), locals.end(), &symbol) == locals.end())
            locals.push_back(&symbol);
    }
    // Keep actual storage when the old value can be read before the
    // first whole assignment, or a write might be skipped.
    std::erase_if(locals, [&](const ValueSymbol* symbol) {
        bool assigned = false;
        bool read = false;
        auto visitor = makeVisitor([&](auto&, const NamedValueExpression& ref) { read |= &ref.symbol == symbol; });
        for (const auto& write : writes) {
            if (!assigned) {
                for (auto* guard : write.guards)
                    guard->visit(visitor);
                write.assignment->right().visit(visitor);
                if (read)
                    return true;
            }
            if (write.lhs_name != symbol->name)
                continue;
            if (write.assignment->isNonBlocking() || !write.guards.empty() || write.assignment->isCompound() ||
                write.target->kind != ExpressionKind::NamedValue ||
                &write.target->as<NamedValueExpression>().symbol != symbol)
                return true;
            assigned = true;
        }
        return !assigned;
    });
    return locals;
}

std::optional<slang::ConstantRange> selectedIndices(const slang::ast::Expression& select,
                                                    const slang::ast::Expression& value) {
    using namespace slang::ast;
    if (!value.type || !value.type->hasFixedRange())
        return std::nullopt;
    if (!value.type->isIntegral()) {
        const auto* row = value.type->getArrayElementType();
        if (!row || !row->isIntegral())
            return std::nullopt;
    }
    const auto range = value.type->getFixedRange();
    auto index = [](const Expression& expr) -> std::optional<int32_t> {
        for (const auto& [fixed, number] : g_fixed_indices)
            if (fixed == &expr)
                return number;
        const auto* value = expr.getConstant();
        if (!value || !value->isInteger())
            return std::nullopt;
        return value->integer().as<int32_t>();
    };
    std::optional<slang::ConstantRange> result;
    if (select.kind == ExpressionKind::ElementSelect) {
        if (const auto bit = index(select.as<ElementSelectExpression>().selector()))
            result = slang::ConstantRange(*bit, *bit);
    } else {
        const auto& part = select.as<RangeSelectExpression>();
        const auto first = index(part.left());
        const auto second = index(part.right());
        if (!first || !second)
            return std::nullopt;
        const auto kind = part.getSelectionKind();
        if (kind == RangeSelectionKind::Simple)
            result = slang::ConstantRange(*first, *second);
        else
            result = slang::ConstantRange::getIndexedRange(*first, *second, range.isLittleEndian(),
                                                           kind == RangeSelectionKind::IndexedUp);
    }
    return result && range.contains(*result) ? result : std::nullopt;
}

static const slang::ast::Expression& selectedBase(const slang::ast::Expression& target) {
    return target.kind == slang::ast::ExpressionKind::ElementSelect
               ? target.as<slang::ast::ElementSelectExpression>().value()
               : target.as<slang::ast::RangeSelectExpression>().value();
}

void SliceWriters::record(const slang::ast::Scope& scope, const std::string& name,
                          const slang::ast::Expression& target) {
    using EK = slang::ast::ExpressionKind;
    if (target.kind == EK::ElementSelect || target.kind == EK::RangeSelect) {
        const auto& base = selectedBase(target);
        // Generated flops driving a parent signal already have a distinct
        // scope in their names and are found through their bit drivers.
        if (!scope.find(std::string_view(name).substr(0, name.find_first_of(".[")))) {
            ranges_.erase(name);
            return;
        }
        if (auto range = selectedIndices(target, base)) {
            auto& coverage = ranges_.at(name);
            // Complementary slices in different rows do not cover the array.
            coverage.nested |= base.kind == EK::ElementSelect || base.kind == EK::RangeSelect;
            coverage.full = base.type->getFixedRange();
            coverage.parts.push_back(*range);
            return;
        }
    }
    // A whole write or a dynamic index can cover any bit.
    ranges_.erase(name);
}

void SliceWriters::finish() {
    for (auto it = ranges_.begin(); it != ranges_.end();) {
        auto& [range, parts, nested] = it->second;
        std::sort(parts.begin(), parts.end(), [](auto a, auto b) { return a.lower() < b.lower(); });
        int64_t next = range.lower();
        for (const auto& part : parts) {
            if (part.lower() > next)
                break;
            next = std::max(next, int64_t(part.upper()) + 1);
        }
        if (!nested && next > range.upper())
            it = ranges_.erase(it);
        else
            ++it;
    }
}

bool levelSensitive(const slang::ast::TimingControl& timing) {
    using TK = slang::ast::TimingControlKind;
    switch (timing.kind) {
    case TK::ImplicitEvent:
        return true;
    case TK::SignalEvent:
        return timing.as<slang::ast::SignalEventControl>().edge == slang::ast::EdgeKind::None;
    case TK::EventList:
        for (const auto* event : timing.as<slang::ast::EventListControl>().events)
            if (!event || !levelSensitive(*event))
                return false;
        return true;
    default:
        return false;
    }
}

static const slang::ast::Expression* writeAddress(const slang::ast::Expression& target) {
    using EK = slang::ast::ExpressionKind;
    if (target.kind == EK::MemberAccess)
        return writeAddress(target.as<slang::ast::MemberAccessExpression>().value());
    if (target.kind != EK::ElementSelect && target.kind != EK::RangeSelect)
        return nullptr;
    // In mem[addr][i*4 +: 4] the memory port is selected by addr.
    if (const auto* address = writeAddress(selectedBase(target)))
        return address;
    const auto& index = target.kind == EK::ElementSelect ? target.as<slang::ast::ElementSelectExpression>().selector()
                                                         : target.as<slang::ast::RangeSelectExpression>().left();
    return index.getConstant() ? nullptr : &index;
}

std::string DynamicWriters::suffix(const slang::ast::Expression& target) {
    if (!writeAddress(target))
        return {};
    if (!scanned_)
        scan();
    const auto it = suffixes_.find(&target);
    return it == suffixes_.end() ? std::string{} : it->second;
}

void DynamicWriters::scan() {
    using namespace slang::ast;
    scanned_ = true;
    struct Port {
        const ProceduralBlockSymbol* block;
        const Expression* target;
        std::string address;
    };
    std::unordered_map<std::string, std::vector<Port>> ports;
    for (const auto& member : scope_.members()) {
        if (member.kind != SymbolKind::ProceduralBlock)
            continue;
        const auto& block = member.as<ProceduralBlockSymbol>();
        if (block.procedureKind != ProceduralBlockKind::Always && block.procedureKind != ProceduralBlockKind::AlwaysFF)
            continue;
        const auto& body = block.getBody();
        if (body.kind != StatementKind::Timed || levelSensitive(body.as<TimedStatement>().timing))
            continue;
        std::vector<AssignInfo> writes;
        collectAssignments(body, writes);
        const SliceWriters slices(scope_, writes);
        for (const auto& write : writes) {
            if (const auto* index = write.target ? writeAddress(*write.target) : nullptr) {
                const auto key = write.lhs_name + slices.fixedSuffix(write.lhs_name, *write.target);
                ports[key].push_back({&block, write.target, extractSignalName(*index)});
            }
        }
    }
    for (const auto& [name, writers] : ports) {
        if (writers.front().block == writers.back().block)
            continue;
        // Prefer the actual address signal. Reused or computed addresses
        // need a distinct block identifier to avoid another name collision.
        std::unordered_map<std::string, const ProceduralBlockSymbol*> owners;
        for (const auto& writer : writers) {
            auto [it, inserted] = owners.emplace(writer.address, writer.block);
            if (!inserted && it->second != writer.block)
                it->second = nullptr;
        }
        const ProceduralBlockSymbol* last = nullptr;
        size_t ordinal = 0;
        for (const auto& writer : writers) {
            if (last != writer.block) {
                last = writer.block;
                ++ordinal;
            }
            suffixes_[writer.target] = !writer.address.empty() && owners.at(writer.address)
                                           ? "[" + writer.address + "]"
                                           : "[*]#" + std::to_string(ordinal);
        }
    }
}

std::string SliceWriters::fixedSuffix(const std::string& name, const slang::ast::Expression& target) const {
    if (!ranges_.contains(name))
        return {};
    using EK = slang::ast::ExpressionKind;
    std::string path;
    for (auto* part = &target; part->kind == EK::ElementSelect || part->kind == EK::RangeSelect;
         part = &selectedBase(*part)) {
        const auto selected = selectedIndices(*part, selectedBase(*part));
        if (!selected)
            break;
        const auto suffix =
            part->kind == EK::ElementSelect ? "[" + std::to_string(selected->left) + "]" : selected->toString();
        path.insert(0, suffix);
    }
    return path;
}

} // namespace sv_cdccheck
