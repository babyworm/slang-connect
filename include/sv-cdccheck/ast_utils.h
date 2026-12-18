#pragma once

#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"
#include "slang/ast/expressions/AssignmentExpressions.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace slang::ast {
class CallExpression;
class Symbol;
class SubroutineSymbol;
class ValueSymbol;
class EvalContext;
class GenerateBlockSymbol;
} // namespace slang::ast

namespace sv_cdccheck {

/// Extract signal name from a NamedValueExpression
std::string extractSignalName(const slang::ast::Expression& expr);

/// The path segment of an instantiated generate block, spelled as slang's
/// getHierarchicalPath() spells it: the label (`g_a`), a loop entry's label
/// and index (`g_a[0]`), or the LRM's `genblk<n>` for an unlabeled block.
std::string generateBlockName(const slang::ast::GenerateBlockSymbol& block);

/// The arguments whose values a function call reads: all of them, or none
/// for a system function that only asks about its argument's type or shape
/// ($bits, $size, $left, ...).
std::span<const slang::ast::Expression* const> callReads(const slang::ast::CallExpression& call);

/// The variables a call's inout arguments pass in. slang wraps each such
/// actual in an lvalue argument assignment, which reads nothing itself.
std::vector<const slang::ast::Expression*> inoutReads(const slang::ast::CallExpression& call);

/// A dynamic index (a select's selector or bound) and the constant a call's
/// arguments give it.
using FixedIndex = std::pair<const slang::ast::Expression*, int32_t>;

/// One read in a called subroutine's body: the expression, and the dynamic
/// indices in it that the call's constant arguments fix.
struct BodyRead {
    const slang::ast::Expression* expr = nullptr;
    std::vector<FixedIndex> fixed;
};

/// The reads of module signals in the body of the user function or task a
/// call runs, and in the bodies of those it calls in turn: a function's
/// result can depend on them as on its arguments. Its arguments and locals
/// are not module signals. A read behind a dynamic index reads the whole
/// signal, unless the index is fixed by constant arguments (`rd(3)` with
/// `return q[k];` reads q[3]: see FixedIndices). Only a subroutine declared
/// in a module is read; one of a package, class or interface gives none.
std::vector<BodyRead> subroutineReads(const slang::ast::CallExpression& call);

/// While alive, the selects in selectedIndices() (and so the bits a read
/// names) take these indices as the given constants.
class FixedIndices {
public:
    explicit FixedIndices(std::span<const FixedIndex> fixed);
    ~FixedIndices();
    FixedIndices(const FixedIndices&) = delete;
    FixedIndices& operator=(const FixedIndices&) = delete;

private:
    std::span<const FixedIndex> saved_;
};

struct SubroutineReadsCacheData;

/// While alive, subroutineReads() keeps what it finds per subroutine and per
/// call. Install one around the analysis of one compilation; without one,
/// every call walks its subroutine bodies again.
class SubroutineReadsCache {
public:
    SubroutineReadsCache();
    ~SubroutineReadsCache();
    SubroutineReadsCache(const SubroutineReadsCache&) = delete;
    SubroutineReadsCache& operator=(const SubroutineReadsCache&) = delete;

private:
    std::unique_ptr<SubroutineReadsCacheData> data_;
    SubroutineReadsCacheData* saved_;
};

/// Elaboration puts named pattern elements in declaration order.
std::span<const slang::ast::Expression* const> positionalOperands(const slang::ast::Expression& expr);

/// Collect all referenced signal names from an expression (RHS of assignment).
/// Handles NamedValue, HierarchicalValue, UnaryOp, BinaryOp, ConditionalOp,
/// Concatenation, ElementSelect, RangeSelect, Conversion, the arguments a
/// function call reads (callReads) and the module signals its body reads
/// (subroutineReads).
void collectReferencedSignals(const slang::ast::Expression& expr,
                              std::vector<std::string>& signals);

/// Per-variable assignment info: LHS variable name + all RHS signal names
struct AssignInfo {
    std::string lhs_name;
    std::vector<std::string> rhs_signals;
    /// The LHS expression naming the target (the variable, member, bit or
    /// slice written) and the value written to it: the RHS, or its slice
    /// when an LHS concatenation pairs with an RHS concatenation.
    const slang::ast::Expression* target = nullptr;
    const slang::ast::Expression* value = nullptr;
    const slang::ast::AssignmentExpression* assignment = nullptr;
    std::vector<const slang::ast::Expression*> guards;
    // Only a true if-arm proves its predicate at the point of a write.
    std::vector<const slang::ast::Expression*> required;
    const slang::ast::Statement* outer_choice = nullptr;
    const slang::ast::Statement* outer_arm = nullptr;
    bool in_loop = false;
};

/// Collect assignments from a statement tree. For each assignment LHS = RHS,
/// records which signals the RHS references. Follows blocks, if/else, case
/// items (and default) and for/foreach loop bodies.
void collectAssignments(const slang::ast::Statement& stmt,
                        std::vector<AssignInfo>& assignments);

/// Block-local variables written before use on every invocation.
std::vector<const slang::ast::ValueSymbol*> blockTemporaries(std::span<const AssignInfo> writes);

/// Split an Assignment expression into one (lhs_name, rhs_signals) pair per
/// LHS sub-target and invoke `emit` for each. Handles three LHS kinds:
///   - NamedValue: emits one pair with the full RHS fanin.
///   - Concatenation paired with a same-arity / width-matching RHS
///     concatenation: emits per-position pairs (each LHS slice gets only
///     its matching RHS slice's fanin -- avoids the false direct edge
///     that a full-fanin broadcast would introduce in the ZipCPU
///     `{wq2,wq1} <= {wq1,rgray}` 2-FF idiom).
///   - Concatenation in any other shape (RHS not a concat, or arity /
///     widths mismatch): broadcasts the full RHS fanin to each LHS
///     operand.
/// Other LHS kinds (ElementSelect, RangeSelect, ...) are silently skipped.
void splitAssignmentByLHS(
    const slang::ast::AssignmentExpression& assign,
    const std::function<void(std::string, std::vector<std::string>)>& emit);

/// splitAssignmentByLHS that also passes, for each target, the LHS
/// expression naming it (the variable, member, bit or slice written) and the
/// RHS expression feeding it alone: the RHS or its positional slice, and
/// nullptr when one RHS is broadcast over several targets.
void splitAssignmentTargets(
    const slang::ast::AssignmentExpression& assign,
    const std::function<void(std::string, std::vector<std::string>, const slang::ast::Expression& target,
                             const slang::ast::Expression* rhs)>& emit);

/// The value a subroutine body leaves in @p target (its return value
/// variable or an output argument) when that is one value whatever path
/// the body takes, a local holding a plain copy of another value standing
/// for that value. The body may declare and assign its locals, arguments
/// and return value, branch on if and case, and return at its end. A
/// variable written any other way (in a loop, partly, as a nested call's
/// output) has no known value; a return inside a branch or a loop leaves
/// every variable unknown. nullptr for an unknown target, one never
/// assigned, or one assigned under a condition.
const slang::ast::Expression* subroutineResult(const slang::ast::SubroutineSymbol& sub,
                                               const slang::ast::ValueSymbol& target);

/// What a task or void function call reads where it stands for the value
/// of output arguments splitCallOutputs could not follow: the arguments and
/// module signals that reach those outputs.
struct TaskOutputReads {
    std::vector<const slang::ast::Expression*> arguments;
    /// The module signals whose body reads are kept; nullopt keeps them all.
    std::optional<std::vector<const slang::ast::Symbol*>> signals;
    /// Whether @p read, one of subroutineReads(call), is kept.
    bool keeps(const slang::ast::Expression& read) const;
};

/// For a task or void function call, what it reads as the value of the
/// output CallOutputScope names, or else of every output it stands for;
/// nullopt for any other call, or when those outputs can read everything
/// (callReads and subroutineReads apply).
std::optional<TaskOutputReads> taskOutputReads(const slang::ast::CallExpression& call);

/// While alive, taskOutputReads gives what reaches @p output, an output
/// argument (lvalue argument) of the call read, alone.
class CallOutputScope {
public:
    explicit CallOutputScope(const slang::ast::AssignmentExpression* output);
    ~CallOutputScope();
    CallOutputScope(const CallOutputScope&) = delete;
    CallOutputScope& operator=(const CallOutputScope&) = delete;

private:
    const slang::ast::AssignmentExpression* saved_;
};

/// splitAssignmentTargets for the output arguments of a task or function
/// called as a statement. Each output is written once per value its body
/// can leave in it (an if or case gives several, each with the conditions
/// it depends on as `guards`), in the caller's terms: a constant, the
/// actual of an input argument, or a read of module signals the body does
/// not write. An unknown value (see subroutineResult), or one computed from
/// the body's arguments or locals, writes the output with the whole call:
/// what taskOutputReads gives for it.
void splitCallOutputs(
    const slang::ast::CallExpression& call,
    const std::function<void(const slang::ast::AssignmentExpression& output, std::string lhs_name,
                             std::vector<std::string> rhs_signals, const slang::ast::Expression& target,
                             const slang::ast::Expression& value,
                             std::span<const slang::ast::Expression* const> guards)>& emit);

/// True when @p expr copies one signal unchanged: a variable, net or struct
/// member reference, or one constant-index bit of it, through
/// width-preserving conversions only. Any operator, slice or dynamic index
/// is logic and gives false. With @p eval, an index is constant when it
/// evaluates there (a loop variable the caller has bound counts).
bool isPlainCopy(const slang::ast::Expression& expr, slang::ast::EvalContext* eval = nullptr);

/// Bits [lsb, lsb + width) of a `total`-bit packed value, counted from its
/// least significant bit.
struct BitSpan {
    int64_t lsb = 0;
    int64_t width = 0;
    int64_t total = 0;
    bool operator==(const BitSpan&) const = default;
};

/// The bits @p expr names in its variable: all of a packed variable, net or
/// struct member reference, or the part a constant-index bit, element or
/// simple constant slice of one selects (selects may nest). nullopt for a
/// dynamic index, an indexed part-select, an operator or an unpacked type.
/// @p eval as for isPlainCopy.
std::optional<BitSpan> constantBitSpan(const slang::ast::Expression& expr, slang::ast::EvalContext* eval = nullptr);

/// True when writing @p rhs to @p target copies one signal unchanged: a
/// whole variable or member fed by a plain copy (isPlainCopy), or bits of a
/// variable fed by the bits at the same positions of an equally wide value
/// (`q[1] <= d[1]`, `q[3:2] <= d[3:2]`). A bit swap, a shift or a resize is
/// not a copy. @p eval as for isPlainCopy.
bool copiesUnchanged(const slang::ast::Expression& target, const slang::ast::Expression& rhs,
                     slang::ast::EvalContext* eval = nullptr);

} // namespace sv_cdccheck
