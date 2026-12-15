#pragma once

#include <string>
#include <vector>
#include <unordered_map>
#include <optional>
#include <memory>
#include <map>
#include <cstdint>
#include <slang/text/SourceLocation.h>

namespace slang {
class SourceManager;
}

namespace sv_cdccheck {

// ─── Clock edge ───
enum class Edge { Posedge, Negedge };

// ─── Clock Source: the physical origin of a clock ───
struct ClockSource {
    std::string id;              // unique id, e.g., "pll0_sys"
    std::string name;            // SDC name or auto-detected name, e.g., "sys_clk"
    enum class Type {
        Primary,       // SDC create_clock or auto-detected top port
        Generated,     // SDC create_generated_clock (divided, gated)
        Virtual,       // SDC create_clock with no physical port
        AutoDetected   // inferred from port name pattern
    } type = Type::AutoDetected;

    std::optional<double> period_ns;
    std::string origin_signal;   // SDC [get_ports ...] or auto-detected port path

    // For Generated clocks: link to master source
    ClockSource* master = nullptr;
    int divide_by = 1;
    int multiply_by = 1;
    bool invert = false;

    // True when the clock signal is driven by a combinational expression
    // inside the design (e.g. `assign clk_mux = sel ? clk_a : clk_b;`)
    // and that expression is NOT the output of a known glitch-free clock
    // mux primitive. Populated by ClockTreeAnalyzer::detectUnsafeCombClocks
    // and consumed by the Ac_cdc05 emitter in CdcRunnerUtils.
    bool is_unsafe_comb_clock = false;
    enum class Declaration { Inferred, Sdc, Yaml, Sgdc };
    Declaration declaration = Declaration::Inferred;
    // Keep the YAML group name when SDC names the same physical target.
    std::string yaml_signal;
    std::string sgdc_domain;                             // explicit logical group, separate from the physical source
    std::optional<std::pair<double, double>> sgdc_edges; // rising, falling (ns)
};

// ─── Clock Net: a hierarchical net carrying a clock ───
// Same physical clock may have different names at each hierarchy level.
// All ClockNets from the same source share the same ClockSource*.
struct ClockNet {
    std::string hier_path;       // e.g., "top.u_subsys.sys_clk"
    ClockSource* source;         // ultimate source (pointer equality = same domain)
    Edge edge = Edge::Posedge;
    bool is_gated = false;
    std::string gate_enable;     // if gated, the enable signal path
};

// ─── Domain Relationship: explicit relationship between two sources ───
struct DomainRelationship {
    ClockSource* a;
    ClockSource* b;
    enum class Type {
        Asynchronous,        // set_clock_groups -asynchronous
        SameSource,          // same PLL, same division
        Divided,             // integer-divided (harmonic)
        PhysicallyExclusive, // set_clock_groups -physically_exclusive timing assumption
        LogicallyExclusive   // set_clock_groups -logically_exclusive timing assumption
    } relationship;
    bool sdc_declared = false; // true for SDC set_clock_groups
    bool inferred = false;     // false for explicit SDC and YAML relationships
};

// ─── Clock Domain: a logical grouping of nets from the same physical clock ───
struct ClockDomain {
    std::string canonical_name;  // representative name (SDC name or top port name)
    ClockSource* source;
    Edge edge = Edge::Posedge;
    std::vector<ClockNet*> nets; // all hierarchical nets in this domain

    bool isSameDomain(const ClockDomain& other) const {
        return source == other.source && edge == other.edge;
    }
};

// ─── Reset Signal tracking ───
struct ResetSignal {
    std::string hier_path;
    std::string source_domain;           // unique FF driver's clock domain, when traced
    std::string driver_ff_path;          // unique FF driver through direct aliases, if known
    std::optional<bool> driver_inverted; // odd one-bit inversions from driver to this reset pin
    std::string declared_path;           // AST symbol path; may differ from generated analysis scope
    bool is_async = false;       // appears in sensitivity list (not just if-condition)
    enum class Polarity { ActiveLow, ActiveHigh } polarity = Polarity::ActiveLow;
};

struct ResetMuxInputs {
    std::string input0;
    std::string input1;
    std::string select;
    std::optional<bool> selected_input; // elaboration-time 0/1; absent for runtime or unknown selection
    std::string input0_source;          // direct connected net, when structurally resolved
    std::string input1_source;
    std::string select_source;
    std::vector<std::string> input0_dependencies; // possible inputs of a computed expression
    std::vector<std::string> input1_dependencies;
    std::vector<std::string> select_dependencies;
};

// ─── A 1-bit signal at one level ───
struct SignalLevel {
    std::string path; // declaring-scope path, as FFNode::clock_path
    bool high = true; // the level: 1 when true, 0 when false
    bool operator==(const SignalLevel&) const = default;
};

// ─── Flip-flop node in connectivity graph ───
// A term that is true whenever a flop loads (FFNode::load_gates): the
// signal `signal` is non-zero, or, with `partner`, `signal != partner` (or
// `signal ^ partner`). Both by declared path.
struct LoadGate {
    std::string signal;
    std::string partner;
};

struct FFNode {
    std::string hier_path;       // e.g., "top.u_a.q_data"
    ClockDomain* domain;
    ResetSignal* reset = nullptr;
    std::vector<std::string> fanin_signals;
    std::string primitive_name;
    // Bit width of the underlying variable. Populated by ff_classifier
    // when the slang VariableSymbol is available; left at 1 as a safe
    // default. Used by sync_verifier to flag wide-bus crossings without
    // gray code or handshake (Ac_cdc04).
    int width = 1;
    // True when ff_classifier walked the always_ff body and the
    // collected `fanin_signals` reflect the FULL set of runtime
    // input names. False when the FF was created via a fallback
    // path (library-cell stub, opaque always_ff body) where the
    // empty fanin_signals does NOT mean "no inputs".
    // sync_verifier::findNextFF uses this to decide whether an
    // empty fanin is "definitively single source" (populated) or
    // "data is missing" (not populated). Optional fields stay after
    // the legacy positional fields used by test fixtures.
    bool fanin_populated = false;
    slang::SourceLocation location;
    // Owning module instance, excluding generate scopes. Needed to keep
    // leaf-name clock checks from resolving into an unrelated parent module.
    std::string module_path;
    // Signals used in conditions guarding assignments to this FF. These are
    // review clues, not proof that the capture enable is synchronized.
    std::vector<std::string> capture_conditions;
    // The loads of this FF: its writes that read a signal other than the FF
    // itself (a constant write or a plain hold is not a load).
    // load_condition_reads: declared paths of every signal read by the
    // if/case conditions around a load, or by the select of a `c ? a : q`
    // hold on its right-hand side.
    // load_gates: per load, the terms that are true whenever it happens: the
    // condition of each if whose true branch holds the load, and the select
    // of a `c ? a : q` hold, split at `&&` / `&` (LoadGate). An else branch,
    // a case item, `||` or `!` gives none. Empty when the FF has no load.
    std::vector<std::string> load_condition_reads;
    std::vector<std::vector<LoadGate>> load_gates;
    // Declaring-scope path of the sequential timing event clock, when the
    // AST exposes one. SVA generation uses this instead of a bare domain name.
    std::string clock_path;
    std::string declared_path; // AST variable path for emitted signal references
    // True when, on every pass through its always block (outside the branch
    // its asynchronous reset runs), every bit of the flop is written and the
    // last write to each bit either copies it unchanged (a whole value or one
    // fixed bit of one, or bits from the same positions of an equally wide
    // value, as in `q[1] <= d[1]`) or sets a constant, and every bit is
    // copied on some pass. The last write wins: `q <= d; q[0] <= 1'b0;`
    // ties bit 0 off. if/else, case items with a default, and for/foreach
    // loops with constant bounds are followed. A reset or clear to a
    // constant is allowed, and so is a flop left out of the branch of its
    // block's asynchronous reset: it holds only while that reset is
    // asserted. An enable (a pass that holds a bit, including a flop left
    // out of a synchronous reset branch), logic on the data (~q, q + 1, a
    // ternary), moved bits, a dynamic index or a bit tied to a constant
    // leave it false. Library flip-flop cells are plain. Only such a flop
    // can extend a synchronizer chain past its first two stages.
    bool plain_capture = false;
    // For a plain_capture flop: when a clock edge copies every bit at once,
    // as alternatives (any one suffices) of 1-bit signal levels sampled at
    // that edge, all of which must hold: {{srst low}} for a flop that a
    // synchronous reset or clear `srst` sets to a constant. One empty
    // alternative (the default): every edge outside the asynchronous reset.
    // No alternative: svlens cannot state when (a case item, a multi-bit or
    // compound condition, a signal the block writes with a blocking
    // assignment, or another event of its sensitivity list, such as an
    // asynchronous reset svlens does not recognize by name, selects the
    // copy), so no stage-transfer assertion covers this flop.
    std::vector<std::vector<SignalLevel>> copy_conditions{{}};
    // Stages of a self-shift register synchronizer (`q <= {q[N-2:0], d}`,
    // per-element `q[i] <= q[i-1]`, or the reverse direction): N when it
    // shifts on every clock and its module reads only the element shifted
    // out last, as in pulp's sync.sv. 0 for any other flop, including a
    // deserializer read in parallel, an enabled shift, or feedback through
    // logic (q <= q ^ d). Each stage is width / N bits wide.
    int shift_stages = 0;
    // A Johnson (twisted-ring) counter: outside its block's asynchronous reset
    // branch, every write to the flop shifts the whole flop one place and
    // feeds the bit shifted out back in inverted (`q <= {q[N-2:0], ~q[N-1]}`
    // or `{~q[0], q[N-1:1]}`, possibly under an enable), and that reset loads
    // a Johnson state (0..01..1 or 1..10..0). Each clock then changes at most
    // one bit. A binary counter, a ring without such a reset, a synchronous
    // load or clear, a ring built from separate flops or bit writes, and any
    // other write leave it false.
    bool twisted_ring = false;
    // A unit-step counter: outside its block's asynchronous reset branch
    // (which loads a constant), every write loads `q + step`, step 1 or a
    // 0/1 value (a 1-bit signal, zero-extended or `{'0, en}`), directly or
    // through a net or variable one continuous assignment drives with it.
    bool unit_counter = false;
    // A structural self-shift can have taps or an enable. Only a full
    // chain qualifies for the extended stage count in shift_stages.
    bool self_shift = false;
    // The declared path of the counter whose gray code this flop holds:
    // outside its asynchronous reset branch (which loads a constant), every
    // write loads `b ^ (b >> 1)`, directly or through a net or variable one
    // continuous assignment drives with it, where b is that counter or a net
    // or variable driven with `counter + step`. Empty otherwise. The flop is
    // gray-coded only when that counter is a unit_counter flop of its own
    // domain (SyncVerifier checks). A function call (`bin2gray(b)`) or an
    // always_comb driver is not followed.
    std::string gray_counter;
    // For a unit_counter: the next-value net or variable it loads
    // (`q <= q_next`), by declared path; empty when it loads `q + step`
    // itself. For a gray_counter flop: b when b is such a next-value net
    // rather than the counter. A gray register of a next-value net matches
    // its counter only when the counter loads that same net, so both take
    // the same step.
    std::string counter_next;
    std::string gray_next;
    // For a unit_counter or a gray_counter flop: the if/case branches every
    // write outside its asynchronous reset sits in, as a key that is equal
    // only for the same branches of the same statements ("" when the writes
    // are unconditional); nullopt when the writes sit in different branches.
    // A gray register matches its counter only with the same key, so it
    // updates in step with the counter instead of sampling it now and then.
    std::optional<std::string> update_guard;
    // For a unit_counter or a gray_counter flop: the one constant its
    // asynchronous reset loads (at most 64 bits). A gray register matches its
    // counter only when it resets to the gray code of the counter's reset.
    std::optional<uint64_t> reset_value;
    // Unpacked memory reads use flattened offsets. Keep the storage span
    // separate from the width of a single sampled value.
    int storage_bits = 0;
    // The sampled value depends on a top input without an intervening FF.
    bool samples_input = false;
    int bitSpan() const { return storage_bits ? storage_bits : width; }
};

/// Synchronizer type
enum class SyncType {
    None,
    TwoFF,   // plain flop chain of exactly 2 counted stages
    ThreeFF, // plain flop chain of exactly 3 counted stages
    GrayCode,
    Handshake,
    AsyncFIFO,
    MuxSync,
    PulseSync,
    JohnsonCounter,
    SyncCell, // capture inside a registered (--sync-cell) synchronizer instance
    NFF       // plain flop chain of 4 or more stages; CrossingReport::sync_stages holds N
};

/// A plain flop-chain synchronizer (two_ff, three_ff or n_ff), as opposed to
/// the gray-code, handshake, ... classifications built on such a chain.
[[nodiscard]] inline bool isFlopChainSync(SyncType type) {
    return type == SyncType::TwoFF || type == SyncType::ThreeFF || type == SyncType::NFF;
}

/// The flop-chain SyncType for a chain of @p stages counted stages.
[[nodiscard]] inline SyncType flopChainSyncType(int stages) {
    return stages <= 2 ? SyncType::TwoFF : stages == 3 ? SyncType::ThreeFF : SyncType::NFF;
}

/// Check if a value is a power of 2 (and non-zero)
[[nodiscard]] inline bool isPowerOf2(uint64_t val) {
    return val != 0 && (val & (val - 1)) == 0;
}

// Packed offsets from the LSB, with exclusive upper bounds. Positional
// slices pair corresponding bits. Other routes describe a dependency
// of the destination range on the source range.
struct BitRoute {
    int src_lo, src_hi, dst_lo, dst_hi;
    bool control;
    bool positional;
    bool operator==(const BitRoute&) const = default;
};

// A final combinational fan-in of a top-level output, without a
// fictitious sampling clock or capture register.
struct OutputRoute {
    const FFNode* source;
    std::string port;
    BitRoute bits;
    std::string operation;
};

/// Edge between two FFs in the connectivity graph
struct FFEdge {
    const FFNode* source = nullptr;
    const FFNode* dest = nullptr;
    std::vector<std::string> comb_path;
    SyncType sync_type = SyncType::None;
    bool has_comb_logic = false; // combinational logic between source and dest FF
    bool control_only = false;   // address or condition, never a stage transfer
    std::vector<BitRoute> bit_routes;
    bool mux_select = false;
    bool reconvergent = false;
    std::string operation;
    bool bit_mapping_missing = false; // bit tracing ran but could not identify a captured lane
    // A runtime address selects the receiving storage.
    bool indexed_write = false;
};

/// Crossing severity
enum class Severity {
    None,       // same domain
    Info,       // properly synchronized
    Low,        // gated clock crossing
    Medium,     // harmonic crossing
    High        // async crossing, no sync
};

/// Violation category
enum class ViolationCategory {
    Violation,    // no synchronizer on async crossing
    Caution,      // synchronizer with quality issue
    Convention,   // naming issue
    Info,         // properly synchronized
    Waived        // user-waived
};

/// A single CDC crossing report entry
struct ReqAckDataContract {
    std::string instance_path;
    bool src_to_dst = true;
    uint32_t width = 0;
};

struct FifoTransferContract {
    std::string instance_path;
    bool write_pointer = true;
};

/// Waiver that suppressed a crossing (or, in AnalysisResult::unused_waivers,
/// a file waiver that matched nothing in this run).
struct WaiverRecord {
    std::string id;       // waiver id from the YAML file; empty for inline waivers
    std::string crossing; // "src -> dst" glob pair, when the waiver names a crossing
    std::string pattern;  // glob matched against either endpoint
    std::string reason;
    std::string owner;
    std::string date;
    bool inline_comment = false; // `// svlens: waive ...` source comment
    std::string original_id;     // crossing id before it was waived
    ViolationCategory original_category = ViolationCategory::Violation;
};

struct CrossingReport {
    std::string id;             // e.g., "VIOLATION-001"
    ViolationCategory category = ViolationCategory::Info;
    Severity severity = Severity::None;
    std::string source_signal;
    std::string dest_signal;
    ClockDomain* source_domain = nullptr;
    ClockDomain* dest_domain = nullptr;
    std::vector<std::string> path;
    SyncType sync_type = SyncType::None;
    // Flop stages counted on the recognized synchronizer chain (a self-shift
    // register counts its width). Empty when no chain was counted: sync
    // cells, mux-sync data paths, unsynchronized crossings.
    std::optional<int> sync_stages;
    std::string recommendation;
    std::string rule;  // SpyGlass-compatible rule ID, e.g. "Ac_cdc01"
    std::string relationship;   // asynchronous, divided, same_source, logically_exclusive, etc.
    std::string rationale;      // human-readable explanation for the classification
    std::optional<double> timing_basis_ns; // relevant timing period used for reasoning, if available
    bool sdc_false_path = false;           // matching timing exception; never evidence of CDC safety
    std::optional<double> sdc_max_delay_constraint_ns; // declared bound, never measured path delay
    bool sdc_max_delay_datapath_only = false;
    bool sdc_max_delay_ambiguous = false;
    std::optional<WaiverRecord> waiver;                         // set only when category == Waived
    std::vector<std::string> capture_conditions;                // destination FF control signals, if collected
    std::optional<ReqAckDataContract> reqack_data_contract;     // checked primitive port/parameter signature
    std::optional<FifoTransferContract> fifo_transfer_contract; // checked ready/valid port signature
};

// ─── Clock Database: owns all clock-related objects ───
struct ClockDatabase {
    std::vector<std::unique_ptr<ClockSource>> sources;
    std::vector<std::unique_ptr<ClockNet>> nets;
    std::vector<std::unique_ptr<ClockDomain>> domains;
    std::vector<DomainRelationship> relationships;
    std::vector<std::unique_ptr<ResetSignal>> resets;

    // Lookup: hierarchical signal path → ClockNet
    std::unordered_map<std::string, ClockNet*> net_by_path;
    // Structural root provenance, including known gates/dividers. This is
    // metadata only: matching roots do not imply a safe CDC relationship.
    std::unordered_map<std::string, ClockSource*> root_by_path;
    // A physical event path reached through direct aliases and zero or
    // more low-latched AND gates. The origin stops at a clock divider.
    struct GateBranch {
        std::string origin;
        bool gated;
    };
    std::unordered_map<std::string, GateBranch> gate_branches;
    // Directed direct-assignment and port aliases. The reset checker uses
    // these to find a unique FF driver without a global same-leaf guess.
    // This is not a complete reset tree.
    std::unordered_map<std::string, std::vector<std::string>> directed_aliases;
    // Reset-only one-bit inversion edges. These must not merge clock domains
    // or propagate clock roots as transparent aliases.
    std::unordered_map<std::string, std::vector<std::string>> reset_inversions;
    // A scalar reset input fed by one constant-selected bit of an integral
    // vector. Used only for reset-driver provenance, never clock lineage.
    std::unordered_map<std::string, std::vector<std::string>> reset_selected_aliases;
    // A reset-named integral struct field crosses a same-shaped module port.
    // Project only an observed constant index during reset reporting; never
    // merge these paths into the clock alias graph.
    std::unordered_map<std::string, std::vector<std::string>> reset_indexed_field_aliases;
    // Recognized two-input mux ports are conditional reset-route candidates,
    // not transparent aliases or evidence of a synchronized reset.
    std::unordered_map<std::string, ResetMuxInputs> reset_mux_inputs;
    // Lookup: canonical domain name → ClockDomain
    std::unordered_map<std::string, ClockDomain*> domain_by_name;

    ClockSource* addSource(std::unique_ptr<ClockSource> src);
    ClockNet* addNet(std::unique_ptr<ClockNet> net);
    ClockDomain* findOrCreateDomain(ClockSource* source, Edge edge);
    ClockDomain* domainForSignal(const std::string& hier_path) const;
    // A null entry is ambiguous even after preferring SDC/SGDC declarations.
    std::unordered_map<std::string, ClockSource*> constraintSources() const;
    bool sameCaptureDomain(const ClockDomain& a, const ClockDomain& b) const;
    bool isAsynchronous(const ClockDomain* a, const ClockDomain* b) const;
    std::optional<DomainRelationship::Type> relationshipBetween(const ClockDomain* a,
                                                                const ClockDomain* b) const;
    /// Check if the relationship between two domains was declared via SDC constraint
    bool isSdcDeclaredRelationship(const ClockDomain* a, const ClockDomain* b) const;
};

struct PortSummary {
    std::string port;
    bool input;
    std::vector<std::string> domains;
};

struct StructuralSummary {
    std::vector<PortSummary> ports;
    // Effective reset roots and polarities, before applying waivers.
    std::map<std::pair<std::string, std::string>, size_t> rdc_edges;
};

/// Overall analysis result
struct AnalysisResult {
    ClockDatabase clock_db;
    std::vector<std::unique_ptr<FFNode>> ff_nodes;
    std::vector<FFEdge> edges;
    std::vector<CrossingReport> crossings;
    std::vector<WaiverRecord> unused_waivers; // file waivers that matched no crossing
    const slang::SourceManager* sourceManager = nullptr;
    // Populated only by extended CDC runs, including designs with no ports.
    std::optional<StructuralSummary> structural;

    [[nodiscard]] int violation_count() const;
    [[nodiscard]] int caution_count() const;
    [[nodiscard]] int info_count() const;
    [[nodiscard]] int waived_count() const;
    [[nodiscard]] int convention_count() const;
};

} // namespace sv_cdccheck
