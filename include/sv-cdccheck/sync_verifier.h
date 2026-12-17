#pragma once

#include "sv-cdccheck/types.h"
#include <unordered_set>

namespace sv_cdccheck {

/// Pass 5: Synchronizer verification — pattern matching on crossing paths
///
/// For each crossing, examines the destination-domain FFs to detect
/// synchronizer patterns (2-FF, 3-FF, etc.).
/// Updates crossing reports with sync_type and adjusts category accordingly.
/// Also detects: reconvergence, combinational-before-sync, reset sync issues.
class SyncVerifier {
public:
    SyncVerifier(std::vector<CrossingReport>& crossings,
                 const std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                 const std::vector<FFEdge>& edges,
                 const ClockDatabase* clock_db = nullptr);

    void analyze();

    /// Set minimum required synchronizer stages (default: 2).
    /// Every recognized flop-chain synchronizer (two_ff/three_ff/n_ff, and the
    /// gray-code, async-FIFO pointer, handshake, pulse and Johnson
    /// classifications built on such a chain) whose counted stages fall short
    /// is a VIOLATION (it counts toward the exit code). It keeps a rule a
    /// phase already gave it (Ac_cdc02, Ac_cdc03, Ac_cdc04, ...); the shortfall
    /// is stated in its recommendation. Sync cells and mux-sync data paths
    /// have no counted chain and are not checked.
    void setRequiredStages(int n) { required_stages_ = n; }

    /// Check actual synchronizer fan-in and bit paths instead of domain pairs.
    void setExtendedChecks(bool enabled) { extended_checks_ = enabled; }

    /// Same-domain paths can also meet at an unregistered output. The
    /// caller keeps these routes alive through analyze().
    void setOutputRoutes(const std::vector<OutputRoute>& routes) {
        outputs_.clear();
        for (const auto& route : routes)
            outputs_[route.source].push_back(&route);
    }

    /// Hierarchical paths of instances of registered synchronizer cells
    /// (--sync-cell, cdc-config sync_cells, built-in defaults). A crossing
    /// whose destination FF lies inside one of them, and that no structural
    /// pattern already explains, is treated as synchronized (SyncType::SyncCell).
    void setSyncCellInstances(std::vector<std::string> paths) { sync_cell_instances_ = std::move(paths); }

private:
    std::vector<CrossingReport>& crossings_;
    const std::vector<std::unique_ptr<FFNode>>& ff_nodes_;
    const std::vector<FFEdge>& edges_;
    const ClockDatabase* clock_db_ = nullptr;

    /// Flop stages of the chain that starts at `first`: its shift_stages when
    /// it is a shift-register synchronizer (`q <= {q[N-2:0], d}`, read only
    /// at its last element), else 1, plus the same-domain single-source flops
    /// that follow it. After the second stage the chain ends where a stage
    /// also drives another flop or the next flop is not a plain capture of
    /// the stage's width (an enable, logic, a resize); after a shift-register
    /// synchronizer that width is one element. Any other self-shift register
    /// (a deserializer or enabled shift) counts 2 and ends the chain.
    int countSyncStages(const FFNode* first, const FFEdge* incoming) const;

    /// True when the crossing has a counted chain shorter than required_stages_.
    bool missesRequiredStages(const CrossingReport& crossing) const;

    bool sameCaptureDomain(const ClockDomain* a, const ClockDomain* b) const;
    bool isSyncCopy(const FFEdge& edge, const ClockDomain* launch) const;

    /// Follow only bits that the incoming edge actually delivers to the first FF.
    const FFNode* findNextFF(const FFNode* ff, const FFEdge* incoming = nullptr) const;

    /// True when `ff` qualifies as a single-source sync stage:
    /// either it has exactly one fanin signal, or its body wasn't
    /// walked (library-cell stub) so the empty fanin is meaningless
    /// rather than meaningful. Used by both findNextFF and the
    /// pulse-sync chain forward extension.
    static bool isSingleSourceFF(const FFNode* ff);

    /// Find the FFEdge that connects source to dest (for comb logic check)
    const FFEdge* findEdge(const std::string& source_signal,
                           const std::string& dest_signal) const;

    /// Post-processing: flag reconvergence when multiple signals from the
    /// same source domain cross to the same dest domain independently
    void detectReconvergence();

    /// Report the first observed same-bit join of independent sync chains.
    void detectBitReconvergence();
    void detectLegacyBusCrossings();

    /// Post-processing: flag combinational logic before first sync FF
    void detectCombBeforeSync();

    /// Post-processing: check async resets crossing domains without reset sync
    void detectResetSyncIssues();

    /// Post-processing: crossings of three or more bits of a gray-coded register
    /// (isGrayCounter) are INFO gray_code, or async_fifo for a pointer name
    void detectGrayCodePattern();

    /// Post-processing: detect handshake (req/ack) synchronizer pattern
    void detectHandshakePattern();

    /// Post-processing: detect pulse synchronizer pattern
    void detectPulseSyncPattern();

    /// Post-processing: unsynchronized data captured under a synchronized
    /// enable from its own source domain is INFO mux_sync
    void detectSyncedEnableCapture();

    /// Post-processing: detect fan-out before sync completion
    void detectFanoutBeforeSync();

    /// Post-processing: detect non-power-of-2 FIFO depth and flag caution
    /// Looks for DEPTH/SIZE/ENTRIES parameters in module scope and checks
    /// if the value is a power of 2. Also uses heuristic wrap-around detection.
    /// Limitation: parameters in parent modules are not detected.
    void detectNonPow2FIFO();

    /// Post-processing: a synchronized crossing whose source flop is a Johnson
    /// (twisted-ring) counter (FFNode::twisted_ring) is INFO johnson_counter,
    /// whether its bits cross one by one or as a bus.
    void detectJohnsonCounter();

    /// Post-processing: detect clock signal used as data input [Ac_cdc09]
    void detectClockAsData();

    /// Post-processing: detect an FF output used as an undeclared clock [Ac_cdc10]
    void detectDataAsClock();

    /// Post-processing: detect same signal crossing to multiple domains [Ac_cdc11]
    void detectMultiDomainCrossing();

    /// Post-processing: detect quasi-static signals [Ac_cdc12]
    void detectQuasiStaticSignals();

    /// Final pass: a counted chain shorter than required_stages_ is a
    /// VIOLATION whatever a later phase re-labelled it as, and its
    /// recommendation states the shortfall. Its rule stays as a phase set it
    /// (Ac_cdc01 only when none did).
    void enforceRequiredStages();

    /// Registered sync-cell instance containing `signal`, or nullptr.
    const std::string* enclosingSyncCell(const std::string& signal) const;

    /// True when `ff` holds the gray code of a unit-step counter flop of its
    /// own domain (FFNode::gray_counter, FFNode::unit_counter) and updates in
    /// the same branches as that counter (FFNode::update_guard) and, for the
    /// gray code of a next-value net, from the net the counter loads
    /// (FFNode::gray_next, FFNode::counter_next), and shares the counter's
    /// reset signal and polarity with a matching encoded reset value.
    bool isGrayCounter(const FFNode& ff) const;

    int info_counter_ = 0;
    int caution_counter_ = 0;
    int violation_counter_ = 0;
    std::vector<std::string> detector_ids_; // crossing ids as analyze() received them, by index
    int required_stages_ = 2;
    bool extended_checks_ = false;
    std::unordered_map<const FFNode*, std::vector<const OutputRoute*>> outputs_;
    std::vector<std::string> sync_cell_instances_;

    /// Precomputed indexes built at the start of analyze()
    std::unordered_map<std::string, const FFNode*> ff_by_path_;
    std::unordered_set<std::string> ambiguous_ff_paths_;
    /// The flop a declared path (FFNode::declared_path) names, or nullptr
    /// when no flop or several flops have it.
    std::unordered_map<std::string, const FFNode*> ff_by_declared_path_;
    std::unordered_map<const FFNode*, std::vector<const FFEdge*>> edges_from_;
    /// The first edge from a flop to each destination path (findEdge).
    std::unordered_map<const FFNode*, std::unordered_map<std::string, const FFEdge*>> edge_to_;
    std::unordered_map<std::string, std::vector<std::pair<std::string, bool>>> reset_predecessors_;
};

} // namespace sv_cdccheck
