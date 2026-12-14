#pragma once

#include "sv-cdccheck/types.h"
#include "sv-cdccheck/sdc_parser.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/Statement.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"

#include <cstddef>
#include <optional>
#include <string>
#include <unordered_set>

namespace sv_cdccheck {

/// Pass 1: Clock tree analysis
///
/// Builds the ClockDatabase by:
/// 1. Importing SDC constraints (if provided) → primary/generated ClockSources
/// 2. Auto-detecting clock ports from naming patterns
/// 3. Propagating direct aliases, transparent port connections, and clock nets
///    through the elaborated hierarchy
/// 4. Registering domain relationships (async, divided, exclusive)
///
/// Unresolved generated scopes, gated paths, and mux outputs retain distinct
/// or unknown sources; a ClockNet is not guaranteed for every physical clock.
class ClockTreeAnalyzer {
public:
    ClockTreeAnalyzer(slang::ast::Compilation& compilation,
                      ClockDatabase& clock_db);

    /// Optionally load SDC constraints before analysis
    void loadSdc(const SdcConstraints& sdc);

    /// Configure the glitch-free clock mux registry used by the Ac_cdc05
    /// detector. Each name is matched against the slang Definition.name of
    /// the instance driving a clock signal; an empty set causes every
    /// comb-driven clock (local assign or child-instance output) to be
    /// flagged. Synchronizer cells (--sync-cell) are handled by SyncVerifier.
    void setSafeMuxCells(const std::unordered_set<std::string>& names) {
        safe_mux_cells_ = names;
    }

    /// Run full clock tree analysis
    void analyze();
    size_t skippedSdcRelationshipGroups() const { return skipped_sdc_relationship_groups_; }

    /// Line-tagged warnings for SDC create_clock / create_generated_clock
    /// source objects that name no port, pin, or net of the elaborated design
    /// (typically a typo that leaves the declared clock without members).
    std::vector<SdcDiagnostic> checkSdcTargets() const;

    /// Walk continuous assigns in every instance and mark any clock
    /// source whose origin signal is driven by a combinational mux /
    /// conditional / boolean expression as `is_unsafe_comb_clock`,
    /// unless the LHS is driven by an instance whose definition name
    /// is in safe_mux_cells_.
    void detectUnsafeCombClocks();

    // ── Helpers (public for testability) ──

    /// Check if a port name looks like a clock
    static bool isClockName(const std::string& name);

    /// Check if a port name looks like a reset
    static bool isResetName(const std::string& name);

private:
    slang::ast::Compilation& compilation_;
    ClockDatabase& clock_db_;
    std::optional<SdcConstraints> sdc_;
    std::unordered_set<std::string> safe_mux_cells_;
    size_t skipped_sdc_relationship_groups_ = 0;

    // ── Phase 1a: Source identification ──

    /// Import create_clock / create_generated_clock from SDC
    void importSdcClocks();
    std::vector<ClockSource*> generated_; // indexed by sdc_->generated_clocks
    void resolveSdcMasters();
    void propagateGeneratedPeriods();

    /// Auto-detect clock ports by name pattern (*clk*, *clock*, *ck*)
    void autoDetectClockPorts();

    // ── Phase 1b: Hierarchical propagation ──

    /// DFS walk from root: propagate known clock nets through port connections
    void propagateFromRoot();
    void propagateTransparentAliases();

    /// Recursive: propagate clock nets into an instance via its port connections
    void propagateInstance(
        const slang::ast::InstanceSymbol& inst,
        const std::unordered_map<std::string, ClockNet*>& parent_nets,
        const std::string& hier_prefix = "");

    /// Walk a Scope (InstanceBody, GenerateBlockSymbol, ...) and recurse
    /// into module instances + nested generate blocks, sharing the
    /// surrounding instance's local clock-net map. Without this, clock
    /// signals do not inherit through `for (genvar i = 0; i < N; i++)
    /// begin : g sync u_sync (.clk_i(parent_clk)) end` -- which is the
    /// canonical CDC FIFO synchronizer pattern.
    void propagateChildren(
        const slang::ast::Scope& scope,
        const std::unordered_map<std::string, ClockNet*>& local_nets,
        const std::string& inst_path);

    /// Extract clock signal from always_ff sensitivity list
    void collectSensitivityClocks(
        const slang::ast::InstanceSymbol& inst,
        std::unordered_map<std::string, ClockNet*>& local_nets,
        const std::string& inst_path);

    /// Returns true if `port_name` is used as a clock (appears in
    /// any always_ff sensitivity list inside `inst.body`). Used by
    /// propagateInstance to decide whether to lazily auto-register
    /// the parent's expression as a ClockSource when its name does
    /// not match the isClockName heuristic.
    static bool isPortUsedAsClock(const slang::ast::InstanceSymbol& inst,
                                  const std::string& port_name);

    // ── Phase 1b+: Clock divider detection ──

    /// Detect fixed-ratio clock dividers: unconditional or reset-only q <= ~q
    void detectClockDividers();

    /// Recursive helper for clock divider detection: an instance body or a
    /// generate block, at `inst_path`
    void detectClockDividersInInstance(const slang::ast::Scope& scope, const std::string& inst_path);

    /// Check a statement for toggle pattern (q <= ~q)
    void checkTogglePattern(const slang::ast::Statement& stmt, const std::string& clock_name,
                            const std::string& inst_path, const std::string& reset_name, bool reset_active_low,
                            const std::string& expected_lhs = {});

    /// Collect every signal name that appears on the clock side of an
    /// always_ff sensitivity list, across the full elaborated design.
    /// Used as the structural-evidence filter before promoting toggle
    /// registers to generated clocks (Finding 1 guard).
    void collectUsedClockNames();

    /// Recursive helper for collectUsedClockNames: an instance body or a
    /// generate block.
    void collectUsedClockNamesInInstance(const slang::ast::Scope& scope);

    /// Populated by collectUsedClockNames(); consumed by checkTogglePattern.
    std::unordered_set<std::string> used_clock_names_;

    /// Detect PLL/MMCM module outputs as primary clock sources
    void detectPLLOutputs();

    /// Recursive helper for PLL/MMCM detection
    void detectPLLOutputsInInstance(const slang::ast::InstanceSymbol& inst,
                                    const std::string& inst_path);

    /// Detect ICG (integrated clock gating) cells by module name pattern
    void detectClockGates();

    /// Recursive helper for clock gate detection
    void detectClockGatesInInstance(const slang::ast::InstanceSymbol& inst,
                                    const std::string& inst_path);

    // ── Phase 1c: Relationship registration ──

    /// Import set_clock_groups from SDC
    void importSdcRelationships();

    /// Infer relationships for auto-detected clocks (conservative: assume async)
    void inferRelationships();

};

} // namespace sv_cdccheck
