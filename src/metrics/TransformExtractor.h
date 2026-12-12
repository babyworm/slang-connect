#pragma once

#include "TransformGraph.h"

#include <slang/ast/Compilation.h>
#include <slang/ast/Statement.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/LoopStatements.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/text/SourceManager.h>

#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace slang::ast {
class AssignmentExpression;
class CallExpression;
class EvalContext;
class SubroutineSymbol;
} // namespace slang::ast

namespace metrics {

// Builds the transform graph for one top module.
//
// Signals are named by their hierarchical path below the top module
// ("u0.nxt", "gen_lane[2].tmp", "unnamedblk1.r"), taken from where each
// symbol is declared, so cones follow parent signals into generate blocks
// and follow submodule port connections (input, output, inout) across
// instance boundaries.
//
// Procedural blocks are executed symbolically: if/else becomes a mux, a
// case of distinct constant items one N-input mux on the selector (other
// cases a priority chain), bounded for loops are unrolled, and a read sees
// the writes made earlier in the block. always_ff (or always @(posedge ...))
// registers get their next-state expression as the ff_d cone, rooted at
// the register name. A level-sensitive list that misses a signal the block
// reads makes the block approximate.
//
// A call of a function with only input arguments, no early return and no
// writes outside itself (directly or through the subroutines it calls),
// declared in the calling instance, a package or the compilation unit, is
// inlined: its body runs like procedural code on the argument values, so
// the cone holds the function's logic. Inlining stops once one outermost
// call has produced kInlineBudget nodes and calls, or the whole design
// kInlineRunBudget. Other calls (and task calls) become approximate nodes
// linked to an unsupported event, and so do the signals they write, named
// in the instance that declares the subroutine; they depend on the call's
// arguments and on the signals the subroutine's body reads. Every
// approximate node or reference is linked to an unsupported event.
class TransformExtractor {
public:
    TransformExtractor(slang::ast::Compilation& compilation,
                       const std::string& topModule,
                       int maxForUnroll = 1024);

    TransformGraph extract();

    // Nodes emitted plus calls inlined for one outermost inlined call; a
    // nested call past it is not inlined (function_call event).
    static constexpr size_t kInlineBudget = 65536;
    // The same count summed over every outermost call of the design; once
    // it is reached no call is inlined (inline_budget event). Each node
    // costs about 1 KB, so this caps inlining near 600 MB.
    static constexpr size_t kInlineRunBudget = 8 * kInlineBudget;

private:
    // The value a procedural block has computed so far for one target.
    struct ProcTarget {
        ValueRef target; // the assigned signal (with selector, if any)
        ValueRef value;  // where its current value lives
        uint32_t width = 0;
        std::string loc;
        bool blocking = true; // '=' (visible to later reads) vs '<='
    };
    // Fixed targets use their canonical name, dynamic writes use a distinct key per write.
    using ProcState = std::map<std::string, ProcTarget>;

    struct ProcContext {
        bool sequential = false; // always_ff: '<=' targets are registers
        ProcState state;
        // Signals whose value from before the block is read (hier paths).
        std::set<std::string> externalReads;
    };

    void visitScope(const slang::ast::Scope& scope, const std::string& instPath);
    void visitInstance(const slang::ast::InstanceSymbol& inst, const std::string& parentPath,
                       const std::string& childPath);
    void visitInstanceArray(const slang::ast::InstanceArraySymbol& array, const std::string& parentPath,
                            const std::string& arrayPath);
    // Records the path of every instance body below `scope` (instancePaths_).
    void mapInstances(const slang::ast::Scope& scope, const std::string& instPath);
    // The path of the instance whose body declares `sym`, as visitScope
    // names it; `outsideInstances` when it is declared in a package or
    // $unit; nullopt when its instance is not part of the design under --top.
    std::optional<std::string> declaringInstancePath(const slang::ast::Symbol& sym,
                                                     const std::string& outsideInstances) const;
    // The signal a hierarchical reference names (an interface member reached
    // through a port, a path into another instance), keyed like the
    // instance that declares it names it; nullopt when that instance is
    // outside the design or the reference is a modport expression port.
    std::optional<ValueRef> hierarchicalRef(const slang::ast::Expression& expr) const;
    // Instance bodies of the design -> their paths ("" for the top).
    std::unordered_map<const slang::ast::Symbol*, std::string> instancePaths_;

    void processContinuousAssign(const slang::ast::Expression& lhs, const slang::ast::Expression& rhs,
                                 const std::string& instPath);
    void processProceduralBlock(const slang::ast::ProceduralBlockSymbol& block, const std::string& instPath);

    // Procedural execution. Returns the signals whose value from before the
    // block is read (ProcContext::externalReads).
    std::set<std::string> runProcedure(const slang::ast::Statement& body, const std::string& instPath, bool sequential);
    // Marks every node emitted since `firstNode` approximate, linked to `event`.
    void markApproximateSince(size_t firstNode, uint32_t event);
    void execStatement(const slang::ast::Statement& stmt, const std::string& instPath);
    void execAssignment(const slang::ast::AssignmentExpression& assign, const std::string& instPath);
    void execConditional(const slang::ast::ConditionalStatement& stmt, const std::string& instPath);
    void execCase(const slang::ast::CaseStatement& stmt, const std::string& instPath);
    void execForLoop(const slang::ast::ForLoopStatement& loop, const std::string& instPath);
    void execUnsupported(const slang::ast::Statement& stmt, const std::string& instPath, const std::string& kind,
                         const std::string& detail);
    // A task (or function) called as a statement: the signals it writes
    // (see collectCallWrites) get an unknown value of their old value, the
    // input arguments and what its body reads (callReads). A call that
    // writes nothing records no event.
    void execSubroutineCall(const slang::ast::CallExpression& call, const slang::ast::Statement& stmt,
                            const std::string& instPath);

    // Why a call of `sub` cannot be inlined, or empty when it can.
    std::string inlineBlocker(const slang::ast::CallExpression& call, const slang::ast::SubroutineSymbol& sub,
                              const std::string& instPath) const;
    // Why `sub`'s body cannot be run with the caller's instance path: it is
    // declared in another instance (an interface, say) or is a class
    // method. Empty when it is declared in the instance being visited (or
    // a generate block of it), a package or the compilation unit.
    std::string foreignDeclaration(const slang::ast::SubroutineSymbol& sub) const;
    // The value of an inlined function call; nullopt (with `why` and the
    // event `kind`: function_call, or inline_budget once kInlineRunBudget is
    // used up) when the function is not inlined, before anything is emitted.
    std::optional<ValueRef> inlineFunction(const slang::ast::CallExpression& call, const std::string& instPath,
                                           std::string& why, std::string& kind);
    void assignOperand(const slang::ast::Expression& lhs, ValueRef value, const std::string& instPath,
                       const std::string& loc, bool blocking);
    void assignTarget(const ValueRef& target, const ValueRef& value, uint32_t width, const std::string& loc,
                      bool blocking);
    // The value `entry`'s target keeps on a path that does not assign it,
    // `branch` being the state that path leaves.
    ValueRef holdValue(const ProcTarget& entry, const ProcState& branch, const std::string& loc);
    // What `state` holds in the bits of `entry`'s target when it has no
    // entry for exactly that target: the whole value, the part values that
    // may share bits with it, or a part_merge of both; nullopt when some of
    // those bits are assigned nowhere in `state`.
    std::optional<ValueRef> assignedValue(const ProcState& state, const ProcTarget& entry, const std::string& loc);
    // Sets proc_->state to the merge of `arms`: per target, a mux selected
    // by `select` over the value each arm leaves (in order), or that value
    // when every arm leaves the same one.
    void mergeBranches(const ValueRef& select, const ProcState& before, const std::vector<const ProcState*>& arms,
                       const std::string& muxDetail, const std::string& loc);
    void commitProcedure(const ProcContext& ctx);
    void resolveBlockingRegisters();
    void finalizeFlipFlops();
    void keyReadsAtWriteGranularity();

    // Assignment targets inside a statement (whole signals), for constructs
    // that are not executed. `writer` names the subroutine whose body
    // assigns the target (collectSubroutineWrites), empty otherwise.
    struct TargetInfo {
        ValueRef ref;
        uint32_t width = 0;
        std::string writer;
    };
    void collectTargets(const slang::ast::Statement& stmt, const std::string& instPath,
                        std::vector<TargetInfo>& out) const;
    void collectLhsTargets(const slang::ast::Expression& lhs, const std::string& instPath,
                           std::vector<TargetInfo>& out) const;
    // The signals a call writes: the actuals of its output and inout
    // arguments, and what its subroutine writes (collectSubroutineWrites).
    void collectCallWrites(const slang::ast::CallExpression& call, const std::string& instPath,
                           std::vector<TargetInfo>& out) const;
    // The signals `sub`'s body assigns that are not its own variables,
    // including those the subroutines it calls write, transitively, named
    // in the instance that declares each subroutine (`instPath` is the
    // caller's, used for a package or $unit subroutine); none when that
    // instance is outside the design. Cached per subroutine and instance:
    // every call site asks again.
    const std::vector<TargetInfo>& subroutineWrites(const slang::ast::SubroutineSymbol& sub,
                                                    const std::string& instPath) const;
    void collectSubroutineWrites(const slang::ast::SubroutineSymbol& sub, const std::string& instPath,
                                 std::vector<TargetInfo>& out,
                                 std::vector<const slang::ast::SubroutineSymbol*>& seen) const;
    mutable std::map<std::pair<const slang::ast::SubroutineSymbol*, std::string>, std::vector<TargetInfo>>
        subroutineWrites_;
    // A signal a subroutine body reads: the whole signal, the constant part
    // read ("" for all of it) and an expression that reads the whole signal
    // (for its type).
    struct SubroutineRead {
        ValueRef ref;
        std::string partSel;
        const slang::ast::Expression* read = nullptr;
    };
    // The signals of the design that `sub`'s body reads and that are not
    // its own variables, including what the subroutines it calls read,
    // transitively. Each is named in the instance that declares it, so an
    // interface function reads the interface instance's signals. None for a
    // class method or a DPI import. Cached per subroutine.
    const std::vector<SubroutineRead>& subroutineReads(const slang::ast::SubroutineSymbol& sub);
    void collectSubroutineReads(const slang::ast::SubroutineSymbol& sub, std::vector<SubroutineRead>& out,
                                std::vector<const slang::ast::SubroutineSymbol*>& seen);
    std::map<const slang::ast::SubroutineSymbol*, std::vector<SubroutineRead>> subroutineReads_;
    // The current values of what a call of `sub` that is not inlined reads
    // besides its arguments (subroutineReads): its result and the signals it
    // writes depend on them.
    std::vector<ValueRef> callReads(const slang::ast::SubroutineSymbol& sub);
    // Gives each target an unknown value of what it held before and
    // `inputs`, linked to `event`; outside a procedural block, an unknown
    // driver of the target.
    void writeUnknown(const std::vector<TargetInfo>& targets, uint32_t event, const std::string& loc,
                      const std::vector<ValueRef>& inputs);

    // Inout ports connected to a concatenation are linked per slice; a net
    // joined that way remembers its slices so a submodule inout it is passed
    // to whole is linked per slice as well. Returns false when the
    // connection is not of that kind.
    bool linkInoutBySlices(const slang::ast::Expression& actual, const ValueRef& inner,
                           const slang::ast::Type& innerType, const std::string& parentPath, const std::string& loc);
    // The signal (and constant selector) a port actual names, when it is a
    // plain name or a select of one.
    std::optional<ValueRef> simpleNamedRef(const slang::ast::Expression& expr, const std::string& instPath);

    // Expressions
    ValueRef decomposeExpr(const slang::ast::Expression& expr, const std::string& instPath);
    // An expression kind that is not modeled: an approximate unknown value
    // linked to an expression event. A hierarchical reference (an interface
    // member through a port, a path into another instance) is fed by the
    // signal it names, so its cone goes on there; with `partSel`, a
    // constant select of it, by that part only, as for a named signal.
    ValueRef unsupportedExpression(const slang::ast::Expression& expr, const std::string& partSel = {});
    ValueRef makeNamedRef(const slang::ast::Expression& expr, const std::string& instPath);
    std::string symbolPath(const slang::ast::Symbol& sym, const std::string& instPath) const;
    std::string unnamedBlockSegment(const slang::ast::Symbol& block) const;
    std::string selectorText(const slang::ast::Expression& selectExpr);
    bool isConstantExpr(const slang::ast::Expression& expr) const;
    slang::ConstantValue evalConstant(const slang::ast::Expression& expr);
    std::optional<int64_t> evalInt(const slang::ast::Expression& expr);
    ValueRef constantRef(const slang::ast::Expression& expr);
    const ProcTarget* readState(const ValueRef& ref) const;
    // The current value of the signal `read` names (whole-signal `ref`).
    // With `partSel`, only that part is about to be selected: part writes
    // that cannot overlap it are left out. Part writes that cover the whole
    // signal (or all of `partSel`) hide its value from before the block.
    ValueRef readSignal(const ValueRef& ref, const slang::ast::Expression& read, const std::string& partSel = {});
    // The value from before the block of a signal read by `read`: the
    // signal itself (an external read), or, for a variable of the function
    // being inlined, an unknown value (InlineFrame::staleValues).
    ValueRef oldValue(const ValueRef& ref, const slang::ast::Expression& read);
    // Whether `ref` names a variable of the innermost function being inlined.
    bool isInlinedLocal(const ValueRef& ref) const;
    // The unknown value a variable of the innermost inlined function (or the
    // part `ref`'s selector names) holds before this call writes it: one
    // node per variable part, `width` bits wide.
    ValueRef staleValue(const ValueRef& ref, uint32_t width);

    // Graph bookkeeping
    uint32_t emit(TransformNode node);
    ValueRef emitTemp(TransformNode node);
    uint32_t recordUnsupported(const std::string& kind, const std::string& detail, const std::string& loc);
    ValueRef unknownValue(uint32_t eventIndex, uint32_t width, const std::string& loc,
                          std::vector<ValueRef> inputs = {});

    std::string sourceLoc(const slang::ast::Expression& expr) const;
    std::string sourceLoc(slang::SourceLocation loc) const;

    slang::ast::Compilation& compilation_;
    std::string topModule_;
    TransformGraph graph_;
    uint32_t tempCounter_ = 0;
    int maxForUnroll_ = 1024;

    ProcContext* proc_ = nullptr;                         // active procedural block
    slang::ast::EvalContext* loopEval_ = nullptr;         // values of active loop variables
    const slang::ast::Expression* compoundLhs_ = nullptr; // LHS of 'x op= y' being built
    const slang::ast::Scope* evalScope_ = nullptr;        // scope for constant evaluation
    int32_t currentEvent_ = -1;                           // nodes emitted now are approximate
    std::set<const slang::ast::Symbol*> pendingLoopVars_;
    // The function call being inlined (innermost).
    struct InlineFrame {
        const ValueRef* ret = nullptr; // where 'return' stores its value
        std::string localPrefix;       // "<function path>.": its own variables
        std::string name;
        std::string loc; // of the call
        // A variable of its own read before it is written, or kept on a
        // branch that does not assign it, holds a value from an earlier
        // call (or none): an unknown value, one node per variable part
        // (node index -> variable, with selector), linked to a
        // function_call event once the call is known to return it
        // (linkStaleReads).
        std::map<uint32_t, ValueRef> staleValues;
    };
    // Links the unknown values of stale variables that `result` (an inlined
    // call's value) depends on to one function_call event; nodes from
    // `firstNode` on are the call's.
    void linkStaleReads(const InlineFrame& frame, const ValueRef& result, size_t firstNode);
    // Functions being inlined (innermost last), the innermost call's frame,
    // and where the outermost inlined call started (see kInlineBudget).
    std::vector<const slang::ast::SubroutineSymbol*> inlineStack_;
    InlineFrame* inlineFrame_ = nullptr;
    size_t inlineFirstNode_ = 0;
    size_t inlineCalls_ = 0;
    // Nodes and calls of the outermost calls finished so far (see
    // kInlineRunBudget).
    size_t inlineRunUsed_ = 0;
    // Inout nets linked per slice: hier path -> "[hi:lo]" selectors.
    std::map<std::string, std::vector<std::string>> inoutSlices_;

    // Source file name -> path relative to the working directory.
    mutable std::map<std::string, std::string> relativeFileNames_;

    // Registers: hierarchical name -> Q reference / next-state assignments.
    std::map<std::string, ValueRef> ffQ_;
    std::map<std::string, std::vector<ProcTarget>> ffNext_;
    // Blocking ('=') targets of register blocks, by hierarchical name. Each
    // is a register when its old value is read (see resolveBlockingRegisters),
    // otherwise a wire.
    std::map<std::string, std::vector<ProcTarget>> seqBlocking_;

    uint32_t unknownConstCounter_ = 0;
    // Unnamed statement blocks that declare variables -> "unnamedblk<N>".
    mutable std::map<const slang::ast::Symbol*, std::string> unnamedBlockNames_;

    std::string nextTemp() { return "__t" + std::to_string(tempCounter_++); }
};

} // namespace metrics
