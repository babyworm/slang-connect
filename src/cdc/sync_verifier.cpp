#include "sv-cdccheck/sync_verifier.h"

#include <algorithm>
#include <array>
#include <unordered_map>
#include <unordered_set>
#include <cstdint>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>

namespace sv_cdccheck {

namespace {

using AliasPredecessors = std::unordered_map<std::string, std::vector<std::pair<std::string, bool>>>;

struct ResolvedFFDriver {
    const FFNode* ff;
    bool inverted;
};

AliasPredecessors buildAliasPredecessors(const ClockDatabase& clock_db, bool includeResetInversions = false) {
    AliasPredecessors predecessors;
    for (const auto& [source, destinations] : clock_db.directed_aliases) {
        for (const auto& dest : destinations)
            predecessors[dest].emplace_back(source, false);
    }
    if (includeResetInversions) {
        for (const auto& [source, destinations] : clock_db.reset_inversions) {
            for (const auto& dest : destinations)
                predecessors[dest].emplace_back(source, true);
        }
        for (const auto& [source, destinations] : clock_db.reset_selected_aliases) {
            for (const auto& dest : destinations)
                predecessors[dest].emplace_back(source, false);
        }
    }
    return predecessors;
}

// Resolve the asserted level only across unique reset aliases. A mux or
// ambiguous bit selection cannot establish that two reset pins are tied.
SignalLevel resetRoot(const ResetSignal& reset, const AliasPredecessors& predecessors) {
    SignalLevel pin{reset.declared_path, reset.polarity == ResetSignal::Polarity::ActiveHigh};
    std::unordered_set<std::string> seen;
    while (seen.insert(pin.path).second) {
        const auto it = predecessors.find(pin.path);
        if (it == predecessors.end() || it->second.size() != 1)
            break;
        const auto& [parent, inverted] = it->second.front();
        pin = {parent, pin.high != inverted};
    }
    return pin;
}

std::optional<ResolvedFFDriver>
findUniqueFFDriver(const std::string& path, const std::unordered_map<std::string, const FFNode*>& ff_by_path,
                   const AliasPredecessors& predecessors, const std::unordered_set<std::string>& ambiguous_ff_paths,
                   const std::unordered_map<std::string, ResetMuxInputs>* reset_muxes = nullptr,
                   const AliasPredecessors* indexed_field_predecessors = nullptr,
                   std::unordered_set<std::string>* active_muxes = nullptr) {
    std::unordered_set<std::string> localActiveMuxes;
    if (!active_muxes)
        active_muxes = &localActiveMuxes;
    const FFNode* driver = nullptr;
    std::optional<bool> driverInverted;
    std::array<std::unordered_set<std::string>, 2> visited;
    std::vector<std::pair<std::string, bool>> pending{{path, false}};
    while (!pending.empty()) {
        auto [current, inverted] = std::move(pending.back());
        pending.pop_back();
        if (!visited[static_cast<size_t>(inverted)].insert(current).second)
            continue;
        if (reset_muxes) {
            if (auto aliases = predecessors.find(current); aliases != predecessors.end()) {
                std::unordered_set<std::string> sources;
                bool hasMuxSource = false;
                for (const auto& [source, _] : aliases->second) {
                    sources.insert(source);
                    hasMuxSource |= reset_muxes->contains(source);
                }
                if (hasMuxSource && sources.size() > 1)
                    return std::nullopt;
            }
        }
        if (reset_muxes) {
            if (auto mux = reset_muxes->find(current); mux != reset_muxes->end()) {
                if (!mux->second.selected_input)
                    return std::nullopt;
                if (!active_muxes->insert(current).second)
                    return std::nullopt;
                const auto branch = findUniqueFFDriver(
                    *mux->second.selected_input ? mux->second.input1 : mux->second.input0, ff_by_path, predecessors,
                    ambiguous_ff_paths, reset_muxes, indexed_field_predecessors, active_muxes);
                active_muxes->erase(current);
                if (!branch)
                    return std::nullopt;
                const bool branchInverted = inverted != branch->inverted;
                if (driver && (driver != branch->ff || driverInverted != branchInverted))
                    return std::nullopt;
                driver = branch->ff;
                driverInverted = branchInverted;
            }
        }
        if (ambiguous_ff_paths.contains(current))
            return std::nullopt;
        if (auto ff = ff_by_path.find(current); ff != ff_by_path.end()) {
            if (driver && (driver != ff->second || driverInverted != inverted))
                return std::nullopt;
            driver = ff->second;
            driverInverted = inverted;
        }
        if (auto aliases = predecessors.find(current); aliases != predecessors.end()) {
            for (const auto& [source, edgeInverted] : aliases->second)
                pending.emplace_back(source, inverted != edgeInverted);
        }
        if (indexed_field_predecessors && current.ends_with(']')) {
            const auto bracket = current.rfind('[');
            if (bracket != std::string::npos) {
                const auto base = current.substr(0, bracket);
                if (auto fields = indexed_field_predecessors->find(base); fields != indexed_field_predecessors->end()) {
                    const auto suffix = current.substr(bracket);
                    for (const auto& [source, edgeInverted] : fields->second)
                        pending.emplace_back(source + suffix, inverted != edgeInverted);
                }
            }
        }
    }
    if (!driver)
        return std::nullopt;
    return ResolvedFFDriver{driver, *driverInverted};
}

} // namespace

SyncVerifier::SyncVerifier(std::vector<CrossingReport>& crossings,
                           const std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                           const std::vector<FFEdge>& edges,
                           const ClockDatabase* clock_db)
    : crossings_(crossings), ff_nodes_(ff_nodes), edges_(edges), clock_db_(clock_db) {}

bool SyncVerifier::isSingleSourceFF(const FFNode* ff) {
    if (!ff) return false;
    const auto& fanin = ff->fanin_signals;
    // The semantics is "exactly one runtime input known to be
    // tracked." `fanin.size() == 1` is meaningful ONLY when the
    // body was actually walked (`fanin_populated == true`),
    // otherwise a library-cell stub that happens to have one
    // recorded port connection would falsely qualify. The
    // empty-fanin case is the inverse: it's acceptable only when
    // the body was NOT walked (stub), since a walked-but-empty
    // body means no runtime input. (Code-reviewer Round 12 #3.)
    return (fanin.size() == 1 && ff->fanin_populated) ||
           (fanin.empty() && !ff->fanin_populated);
}

// Older graph producers and opaque cells have no bit evidence. A known
// disjoint lane, however, cannot be another stage of this crossing.
static bool usesCapturedBit(const FFEdge* incoming, const BitRoute& use) {
    return !incoming || incoming->bit_routes.empty() ||
           std::ranges::any_of(incoming->bit_routes, [&](const BitRoute& input) {
               return !input.control && input.dst_lo < use.src_hi && use.src_lo < input.dst_hi;
           });
}

bool SyncVerifier::sameCaptureDomain(const ClockDomain* a, const ClockDomain* b) const {
    return a == b || (a && b && clock_db_ && clock_db_->sameCaptureDomain(*a, *b));
}

bool SyncVerifier::isSyncCopy(const FFEdge& edge, const ClockDomain* launch) const {
    // A third SGDC clock can match both endpoints of an asynchronous pair.
    // Returning to the launch domain cannot add a receiving stage.
    // The first sample cannot gate its own transfer. A settled request,
    // however, can gate a later acknowledgement copy.
    return edge.dest && sameCaptureDomain(edge.dest->domain, edge.source->domain) &&
           (!launch || (!sameCaptureDomain(launch, edge.dest->domain) &&
                        std::ranges::none_of(edge.bit_routes, &BitRoute::control))) &&
           !edge.control_only && !edge.has_comb_logic && !edge.indexed_write && isSingleSourceFF(edge.dest);
}

const FFNode* SyncVerifier::findNextFF(const FFNode* ff, const FFEdge* incoming) const {
    // Find an FF in the same domain that is directly fed by this FF
    // with no combinational logic in between (sync chain characteristic).
    auto it = edges_from_.find(ff);
    if (it == edges_from_.end()) return nullptr;

    const auto* launch = incoming ? incoming->source->domain : nullptr;
    for (auto* edge : it->second) {
        if (!isSyncCopy(*edge, launch))
            continue;
        if (ff->self_shift || !incoming || edge->bit_routes.empty() ||
            std::ranges::any_of(edge->bit_routes,
                                [&](const BitRoute& use) { return !use.control && usesCapturedBit(incoming, use); })) {
            return edge->dest;
        }
    }
    return nullptr;
}

int SyncVerifier::countSyncStages(const FFNode* first, const FFEdge* incoming) const {
    if (!first)
        return 0;

    // Past the initial pair, a flop is one more stage
    // only while the chain stays a pure pass-through: the stage before it
    // drives no other flop, and it copies that stage unchanged on every
    // clock (FFNode::plain_capture: no enable, no logic; findNextFF already
    // requires the same clock and no logic between the flops) at the
    // stage's width. After a shift-register synchronizer the next stage
    // takes the one element it shifts out. A bit of the synchronized value
    // read by an observer flop, an enabled or computing register, or a
    // delay flop next to an edge detector is functional logic after the
    // synchronizer.
    auto extendsPlainChain = [this](const FFNode* stage, const FFNode* next) {
        const int stageWidth = stage->shift_stages > 0 ? stage->width / stage->shift_stages : stage->width;
        if (!next->plain_capture || next->width != stageWidth || outputs_.contains(stage))
            return false;
        const auto it = edges_from_.find(stage);
        return it == edges_from_.end() || std::all_of(it->second.begin(), it->second.end(), [&](const FFEdge* edge) {
                   return !edge->dest || edge->dest == stage || edge->dest == next;
               });
    };
    // A self-shift register holds its stages itself when it is a
    // synchronizer (FFNode::shift_stages). Any other one (a deserializer read
    // in parallel or an enabled shift) keeps the two stages
    // historically credited to it and extends no further.
    if (first->self_shift && first->shift_stages == 0)
        return 2;
    int stages = first->self_shift ? first->shift_stages : 1;
    const FFNode* next = findNextFF(first, incoming);
    if (!next)
        return stages;
    std::unordered_set<const FFNode*> seen{first};
    const FFNode* stage = first;
    for (; next && seen.insert(next).second; next = findNextFF(stage)) {
        if (stages >= 2 && !extendsPlainChain(stage, next))
            break;
        // A shared SGDC domain cannot bridge a pair explicitly declared asynchronous.
        if (stage->domain != next->domain && ((incoming && sameCaptureDomain(incoming->source->domain, next->domain)) ||
                                              std::ranges::any_of(seen, [&](const FFNode* prior) {
                                                  return !sameCaptureDomain(prior->domain, next->domain);
                                              })))
            break;
        ++stages;
        stage = next;
    }
    return stages;
}

bool SyncVerifier::missesRequiredStages(const CrossingReport& crossing) const {
    return crossing.sync_type != SyncType::None && crossing.sync_stages && *crossing.sync_stages < required_stages_;
}

const FFEdge* SyncVerifier::findEdge(const std::string& source_signal,
                                      const std::string& dest_signal) const {
    // Use ff_by_path_ to find the source FFNode, then edge_to_ for the edge
    auto ff_it = ff_by_path_.find(source_signal);
    if (ff_it == ff_by_path_.end()) return nullptr;

    auto edge_it = edge_to_.find(ff_it->second);
    if (edge_it == edge_to_.end())
        return nullptr;
    const auto dest_it = edge_it->second.find(dest_signal);
    return dest_it == edge_it->second.end() ? nullptr : dest_it->second;
}

void SyncVerifier::detectReconvergence() {
    // Group crossings by (source_domain, dest_domain) pair
    // Key: source_domain_name + "|" + dest_domain_name
    std::unordered_map<std::string, std::vector<size_t>> domain_pair_crossings;

    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!c.source_domain || !c.dest_domain) continue;
        // Data captured under a synchronized enable does not cross
        // independently of that enable (detectSyncedEnableCapture).
        if (c.sync_type == SyncType::MuxSync || c.relationship == "gated")
            continue;

        std::string key = c.source_domain->canonical_name + "|" +
                          c.dest_domain->canonical_name;
        domain_pair_crossings[key].push_back(i);
    }

    // For any pair with 2+ crossings, flag reconvergence
    for (auto& [key, indices] : domain_pair_crossings) {
        if (indices.size() < 2) {
            const auto& c = crossings_[indices.front()];
            auto declared = [](const ClockDomain* d) { return d->source && !d->source->sgdc_domain.empty(); };
            if (!declared(c.source_domain) && !declared(c.dest_domain))
                continue;
            if (std::ranges::none_of(domain_pair_crossings, [&](const auto& other) {
                    const auto& peer = crossings_[other.second.front()];
                    return &peer != &c && sameCaptureDomain(c.source_domain, peer.source_domain) &&
                           sameCaptureDomain(c.dest_domain, peer.dest_domain);
                }))
                continue;
        }

        for (auto idx : indices) {
            auto& c = crossings_[idx];
            // Only downgrade synced crossings to CAUTION, don't touch VIOLATIONs
            if (c.sync_type != SyncType::None) {
                // Preserve a more specific rule already set by an earlier
                // pass (e.g. detectCombBeforeSync's Ac_cdc02). Reconvergence
                // is the catch-all for "two synced bits land in the same
                // dest domain" -- if a crossing already has a precise
                // diagnosis, the user should see that, not a generic
                // reconvergence label.
                if (!c.rule.empty() && c.rule != "Ac_cdc01" &&
                    c.rule != "Ac_cdc03") {
                    continue;
                }
                c.category = ViolationCategory::Caution;
                c.severity = Severity::Medium;
                c.id = "CAUTION-" + std::to_string(++caution_counter_);
                c.rule = "Ac_cdc03";
                c.recommendation = "[Ac_cdc03] Reconvergence risk: multiple signals from same "
                    "source domain cross independently. Consider gray code or handshake.";
            }
        }
    }
}

void SyncVerifier::detectCombBeforeSync() {
    for (auto& crossing : crossings_) {
        if (crossing.relationship == "gated")
            continue;
        // Find the edge for this crossing
        const FFEdge* edge = findEdge(crossing.source_signal, crossing.dest_signal);
        if (!edge)
            continue;
        if (extended_checks_) {
            if (edge->mux_select)
                crossing.rationale += " Capture mux-select=" + crossing.source_signal + ".";
            if (edge->reconvergent)
                crossing.rationale += " Multiple paths from reconvergent-source=" + crossing.source_signal + ".";
            if (edge->has_comb_logic && !edge->operation.empty())
                crossing.rationale += " Pre-capture op=" + edge->operation + ".";
        }
        if (!edge->has_comb_logic)
            continue;

        // Logic in front of a crossing with no synchronizer at all adds a
        // glitch hazard to the missing synchronizer: the crossing stays an
        // Ac_cdc01 VIOLATION and the recommendation names both.
        if (crossing.sync_type == SyncType::None && crossing.category == ViolationCategory::Violation) {
            crossing.recommendation += "; [Ac_cdc02, Ac_glitch01] combinational logic also feeds this crossing: "
                                       "register the value in the source domain before synchronizing it";
            continue;
        }

        // Otherwise the logic is the finding: a synchronizer (or a crossing
        // the detector did not call a VIOLATION) fed through logic.
        crossing.category = ViolationCategory::Caution;
        crossing.severity = Severity::Medium;
        if (crossing.id.find("CAUTION") == std::string::npos)
            crossing.id = "CAUTION-" + std::to_string(++caution_counter_);
        crossing.rule = "Ac_cdc02";
        crossing.recommendation = "[Ac_cdc02, Ac_glitch01] Combinational logic before sync FF introduces "
                                  "glitch risk. Drive synchronizer input directly from a source-domain FF.";
    }
}

void SyncVerifier::detectResetSyncIssues() {
    // A synchronized data path does not synchronize a separate async reset
    // pin. Trace that reset backwards through direct aliases and simple
    // one-bit inversions; require one FF driver and unambiguous polarity.
    // Matching only a signal's leaf name is unsound.
    AliasPredecessors indexedFieldPredecessors;
    if (clock_db_) {
        for (const auto& [source, destinations] : clock_db_->reset_indexed_field_aliases) {
            for (const auto& dest : destinations)
                indexedFieldPredecessors[dest].emplace_back(source, false);
        }
    }
    std::unordered_map<std::string, std::optional<ResolvedFFDriver>> reset_driver_cache;
    auto findResetDriver = [&](const std::string& resetPath) -> std::optional<ResolvedFFDriver> {
        if (auto cached = reset_driver_cache.find(resetPath); cached != reset_driver_cache.end())
            return cached->second;
        auto resolved =
            findUniqueFFDriver(resetPath, ff_by_path_, reset_predecessors_, ambiguous_ff_paths_,
                               clock_db_ ? &clock_db_->reset_mux_inputs : nullptr, &indexedFieldPredecessors);
        reset_driver_cache.emplace(resetPath, resolved);
        return resolved;
    };

    // Build index for existing crossings: "source|dest" -> index
    std::unordered_map<std::string, size_t> crossing_index;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        crossing_index[crossings_[i].source_signal + "|" + crossings_[i].dest_signal] = i;
    }

    for (auto& ff : ff_nodes_) {
        if (!ff->reset)
            continue;
        ff->reset->driver_ff_path.clear();
        ff->reset->source_domain.clear();
        ff->reset->driver_inverted.reset();
        const auto resolution = findResetDriver(ff->reset->hier_path);
        const FFNode* reset_source_ff = resolution ? resolution->ff : nullptr;
        if (reset_source_ff && reset_source_ff->domain) {
            ff->reset->driver_ff_path = reset_source_ff->hier_path;
            ff->reset->source_domain = reset_source_ff->domain->canonical_name;
            ff->reset->driver_inverted = resolution->inverted;
        }
        if (!ff->reset->is_async || !ff->domain || !reset_source_ff || !reset_source_ff->domain ||
            sameCaptureDomain(reset_source_ff->domain, ff->domain))
            continue;

        const std::string pair_key = reset_source_ff->hier_path + "|" + ff->hier_path;
        const std::string recommendation =
            "[Ac_cdc06] FF-generated async reset crosses clock domains; verify whether a destination-domain "
            "reset synchronizer protects deassertion and review timing. Use async-assert, sync-deassert where required.";
        const std::string rationale =
            "A unique FF driver reaches this asynchronous reset through a structurally resolved route "
            "(possibly an indexed bit, fixed mux choice, or one-bit inversion); a separate data synchronizer "
            "does not validate reset deassertion.";
        auto cx_it = crossing_index.find(pair_key);
        if (cx_it != crossing_index.end()) {
            auto& c = crossings_[cx_it->second];
            c.category = ViolationCategory::Caution;
            c.severity = Severity::High;
            c.id = "CAUTION-" + std::to_string(++caution_counter_);
            c.sync_type = SyncType::None;
            c.sync_stages.reset();
            c.rule = "Ac_cdc06";
            c.recommendation = recommendation;
            c.rationale = rationale;
        } else {
            CrossingReport report;
            report.source_domain = reset_source_ff->domain;
            report.dest_domain = ff->domain;
            report.source_signal = reset_source_ff->hier_path;
            report.dest_signal = ff->hier_path;
            report.sync_type = SyncType::None;
            report.category = ViolationCategory::Caution;
            report.severity = Severity::High;
            report.id = "CAUTION-" + std::to_string(++caution_counter_);
            report.rule = "Ac_cdc06";
            report.recommendation = recommendation;
            report.rationale = rationale;
            crossing_index[pair_key] = crossings_.size();
            crossings_.push_back(std::move(report));
        }
    }
}

void SyncVerifier::analyze() {
    // Build hash indexes for O(1) lookups
    ff_by_path_.clear();
    ambiguous_ff_paths_.clear();
    for (auto& ff : ff_nodes_) {
        if (ff_by_path_.contains(ff->hier_path))
            ambiguous_ff_paths_.insert(ff->hier_path);
        ff_by_path_[ff->hier_path] = ff.get();
    }
    ff_by_declared_path_.clear();
    for (auto& ff : ff_nodes_) {
        if (ff->declared_path.empty())
            continue;
        const auto [it, inserted] = ff_by_declared_path_.emplace(ff->declared_path, ff.get());
        if (!inserted)
            it->second = nullptr;
    }
    edges_from_.clear();
    edge_to_.clear();
    // An intermediate wire can hide multiple inputs from the first
    // flop's syntactic fan-in. Use the bit graph for scalar logic.
    std::unordered_map<const FFNode*, std::vector<const FFEdge*>> logicInputs;
    for (auto& edge : edges_) {
        if (edge.source) {
            edges_from_[edge.source].push_back(&edge);
            if (edge.dest)
                edge_to_[edge.source].try_emplace(edge.dest->hier_path, &edge);
            if (edge.dest && edge.dest->width == 1 && !edge.control_only)
                logicInputs[edge.dest].push_back(&edge);
        }
    }

    // IDs assigned here continue after the detector's VIOLATION-N numbering.
    violation_counter_ = 0;
    detector_ids_.clear();
    for (const auto& crossing : crossings_) {
        detector_ids_.push_back(crossing.id);
        constexpr std::string_view prefix = "VIOLATION-";
        if (!crossing.id.starts_with(prefix))
            continue;
        const std::string digits = crossing.id.substr(prefix.size());
        if (!digits.empty() &&
            std::all_of(digits.begin(), digits.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; }))
            violation_counter_ = std::max(violation_counter_, std::stoi(digits));
    }

    // Phase 1: Detect sync patterns (existing)
    for (auto& crossing : crossings_) {
        // Ac_cdc05 records describe a flop's clock, not a data transfer; a
        // downstream flop chain must not turn them into a "synchronized" INFO.
        // A pipeline on a gated branch has no asynchronous stage requirement.
        if (crossing.rule == "Ac_cdc05" || crossing.relationship == "gated")
            continue;

        // Copying a captured value never copies its address or enable.
        const auto* edge = findEdge(crossing.source_signal, crossing.dest_signal);
        if (edge && edge->control_only)
            continue;

        // Find the dest FF node for this crossing via hash index
        const FFNode* dest_ff = nullptr;
        auto it = ff_by_path_.find(crossing.dest_signal);
        if (it != ff_by_path_.end()) {
            dest_ff = it->second;
        }

        crossing.sync_type = SyncType::None;
        crossing.sync_stages.reset();
        // One source can supply both write data and the enable. A copy
        // of the data does not establish a synchronizer for that enable.
        if (edge && edge->indexed_write) {
            crossing.rationale += " A runtime write address selects the receiving storage.";
            continue;
        }
        const bool control = edge && std::ranges::any_of(edge->bit_routes, &BitRoute::control);
        // A combinational dependency with no mapped bits can be a guard
        // rather than data. A copy downstream cannot resolve that ambiguity.
        const bool unresolved = edge && edge->has_comb_logic && edge->bit_mapping_missing;
        bool multiple = dest_ff && !dest_ff->self_shift && dest_ff->fanin_signals.size() > 1;
        if (const auto it = logicInputs.find(dest_ff);
            it != logicInputs.end() && it->second.size() == 2 && dest_ff->fanin_signals.size() <= 2 && edge &&
            (edge->operation == "^" || edge->operation == "|" || edge->operation == "&") &&
            std::ranges::all_of(it->second, [&](const FFEdge* input) {
                return input->has_comb_logic && input->operation == edge->operation && input->bit_routes.size() == 1 &&
                       !input->bit_routes.front().control;
            })) {
            // Combining launch bits still warrants Ac_cdc02. Mixing a
            // second domain into the first stage is not a clean capture.
            multiple = !sameCaptureDomain(it->second.front()->source->domain, it->second.back()->source->domain);
        }
        const int stages = control || unresolved || multiple ? 0 : countSyncStages(dest_ff, edge);
        if (stages >= 2) {
            crossing.sync_stages = stages;
            crossing.sync_type = flopChainSyncType(stages);
        } else if (unresolved) {
            crossing.rationale +=
                " Cannot establish a capture through combinational logic with unresolved bit mapping.";
        } else if (control) {
            crossing.rationale +=
                " The traced input controls capture. Copying the result does not synchronize the control.";
        } else if (const auto* next = stages == 1 ? findNextFF(dest_ff) : nullptr) {
            if (sameCaptureDomain(crossing.source_domain, next->domain))
                crossing.rationale += " The next flop returns to the launch domain.";
            else
                crossing.rationale += " The next flop samples a different bit of the first stage.";
        }

        // A registered synchronizer cell is trusted as an opaque synchronizer
        // when no structural pattern already explains the capture.
        if (crossing.sync_type == SyncType::None && dest_ff &&
            (crossing.category == ViolationCategory::Violation || crossing.category == ViolationCategory::Caution)) {
            if (const auto* cell = enclosingSyncCell(crossing.dest_signal)) {
                crossing.sync_type = SyncType::SyncCell;
                crossing.rationale = "Destination is captured inside registered synchronizer cell instance " + *cell +
                                     "; the cell is trusted as an opaque synchronizer.";
            }
        }

        // A recognized synchronizer is INFO. A chain short of --sync-stages
        // keeps its current id for now: later phases may re-label it (gray
        // code, handshake, mux sync, ...), and enforceRequiredStages()
        // decides its final category once they have run.
        if (crossing.sync_type != SyncType::None) {
            crossing.category = ViolationCategory::Info;
            crossing.severity = Severity::Info;
            crossing.recommendation.clear();
            if (!missesRequiredStages(crossing))
                crossing.id = "INFO-" + std::to_string(++info_counter_);
        }
    }

    // Phase 2: Detect combinational logic before sync FF
    detectCombBeforeSync();

    // Phase 2b: Data captured under a synchronized enable (before
    // reconvergence, which does not count it as an independent crossing).
    detectSyncedEnableCapture();

    // Gray encoding and async reset checks use the same reset aliases.
    reset_predecessors_ = clock_db_ ? buildAliasPredecessors(*clock_db_, true) : AliasPredecessors{};

    // Phase 3: Detect reconvergence
    if (extended_checks_)
        detectBitReconvergence();
    else {
        detectReconvergence();
        detectLegacyBusCrossings();
    }

    // Phase 4: Detect reset synchronizer issues
    detectResetSyncIssues();

    // Phase 5: Detect advanced synchronizer patterns (upgrade TwoFF/ThreeFF)
    detectGrayCodePattern();
    reset_predecessors_.clear();
    detectHandshakePattern();
    detectPulseSyncPattern();

    // Phase 6: Detect fan-out before sync completion
    detectFanoutBeforeSync();

    // Phase 7: Detect Johnson counter pattern (before non-pow2 check,
    // since Johnson counters are valid for non-pow2 depths)
    detectJohnsonCounter();

    // Phase 8: Detect non-power-of-2 FIFO depth
    detectNonPow2FIFO();

    // Phase 9: Detect clock used as data [Ac_cdc09]
    detectClockAsData();

    // Phase 10: Detect registered data used as an undeclared clock [Ac_cdc10]
    detectDataAsClock();

    // Phase 11: Detect same signal crossing to multiple domains [Ac_cdc11]
    detectMultiDomainCrossing();

    // Phase 12: Detect quasi-static signals [Ac_cdc12]
    detectQuasiStaticSignals();

    // Phase 13: --sync-stages is a requirement, so a short chain stays a
    // VIOLATION whatever review hint a later phase attached to it.
    enforceRequiredStages();
}

void SyncVerifier::detectLegacyBusCrossings() {
    // Phase 3b: Detect wide-bus crossings without gray code or handshake.
    // A multi-bit register crossing through a plain TwoFF/ThreeFF chain
    // suffers per-bit metastability skew at the sync output -- some bits
    // resolve a cycle before others, so the receiver can momentarily see
    // intermediate values. Cummings' canonical fix is gray coding (only
    // one bit changes at a time) or single-bit handshake. Flag this as
    // Ac_cdc04 so users see the hazard. Skip when the crossing already
    // has a more specific rule (e.g., Ac_cdc02 / Ac_cdc06) and skip
    // names containing "gray" or "gry" only for compatibility. Extended
    // checks require structural evidence of the encoding.
    // Look at the leaf signal name only (chars after the last `.`); the
    // enclosing module path can legitimately contain words like "gray"
    // (e.g. fixture 15 `bus_cdc_no_gray.data_a`) and we don't want to
    // suppress the bus-CDC rule on those.
    auto looks_like_gray = [](const std::string& path) {
        std::string leaf = path.substr(path.rfind('.') + 1);
        std::transform(leaf.begin(), leaf.end(), leaf.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return leaf.find("gray") != std::string::npos || leaf.find("gry") != std::string::npos;
    };
    for (auto& c : crossings_) {
        if (!isFlopChainSync(c.sync_type))
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01" && c.rule != "Ac_cdc03")
            continue;
        auto src_it = ff_by_path_.find(c.source_signal);
        if (src_it == ff_by_path_.end()) continue;
        if (src_it->second->width < 2) continue;
        // A Johnson counter or a gray-coded register changes one bit per
        // clock (detectJohnsonCounter, detectGrayCodePattern).
        if (src_it->second->twisted_ring || isGrayCounter(*src_it->second))
            continue;
        // Legacy naming is only a fallback. It cannot override a known
        // binary counter or an encoder that failed the structural checks.
        if (!src_it->second->unit_counter && src_it->second->gray_counter.empty() && looks_like_gray(c.source_signal))
            continue;
        c.category = ViolationCategory::Caution;
        c.severity = Severity::Medium;
        c.id = "CAUTION-" + std::to_string(++caution_counter_);
        c.rule = "Ac_cdc04";
        c.recommendation = "[Ac_cdc04] Wide-bus crossing without gray code or "
            "handshake. Per-bit skew at the sync output may produce "
            "intermediate values. Consider gray coding the bus or gating "
            "with a single-bit handshake.";
    }
}

void SyncVerifier::enforceRequiredStages() {
    std::unordered_set<std::string> ids_in_use;
    for (const auto& crossing : crossings_)
        ids_in_use.insert(crossing.id);
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& crossing = crossings_[i];
        // An Ac_cdc12 record repeats a crossing as a review hint; the
        // crossing's own record carries the requirement.
        if (crossing.category == ViolationCategory::Waived || crossing.rule == "Ac_cdc12")
            continue;
        if (!missesRequiredStages(crossing)) {
            // Phase 1 deferred this id; a later phase (mux sync) dropped the
            // chain count, so it is an ordinary recognized synchronizer.
            if (crossing.category == ViolationCategory::Info && crossing.sync_type != SyncType::None &&
                !crossing.id.starts_with("INFO-"))
                crossing.id = "INFO-" + std::to_string(++info_counter_);
            continue;
        }
        crossing.category = ViolationCategory::Violation;
        crossing.severity = Severity::High;
        if (!crossing.id.starts_with("VIOLATION-")) {
            // Give back the detector's VIOLATION-n when a later phase
            // renumbered the crossing, so the report has no numbering gaps.
            const bool reuse = i < detector_ids_.size() && detector_ids_[i].starts_with("VIOLATION-") &&
                               !ids_in_use.contains(detector_ids_[i]);
            crossing.id = reuse ? detector_ids_[i] : "VIOLATION-" + std::to_string(++violation_counter_);
            ids_in_use.insert(crossing.id);
        }
        // A crossing that a phase already tagged with a more specific rule
        // (Ac_cdc02 comb-before-sync, Ac_cdc03 reconvergence, Ac_cdc04 wide
        // bus, ...) keeps it, so rule-keyed waivers and report consumers see
        // the same rule with or without --sync-stages; the shortfall is an
        // Ac_cdc01 finding stated in the recommendation. Later phases also
        // overwrite the recommendation with their own text ("Handshake
        // synchronizer detected."), so the reason for the VIOLATION goes
        // first and that hint follows it.
        if (crossing.rule.empty())
            crossing.rule = "Ac_cdc01";
        const std::string shortfall = "[Ac_cdc01] Synchronizer has " + std::to_string(*crossing.sync_stages) +
                                      " stages but " + std::to_string(required_stages_) +
                                      " are required (--sync-stages " + std::to_string(required_stages_) +
                                      "); add stages or relax the requirement.";
        if (crossing.recommendation.find(shortfall) == std::string::npos)
            crossing.recommendation =
                crossing.recommendation.empty() ? shortfall : shortfall + " " + crossing.recommendation;
    }
}

bool SyncVerifier::isGrayCounter(const FFNode& ff) const {
    if (ff.gray_counter.empty() || !ff.domain)
        return false;
    const auto it = ff_by_declared_path_.find(ff.gray_counter);
    const FFNode* counter = it == ff_by_declared_path_.end() ? nullptr : it->second;
    // Matching reset constants alone cannot prevent the encoder from
    // skipping counts when one flop remains in reset longer than the other.
    return counter && counter->unit_counter && counter->domain && sameCaptureDomain(counter->domain, ff.domain) &&
           ff.reset && counter->reset && !ff.reset->declared_path.empty() &&
           resetRoot(*ff.reset, reset_predecessors_) == resetRoot(*counter->reset, reset_predecessors_) &&
           ff.update_guard && ff.update_guard == counter->update_guard &&
           (ff.gray_next.empty() || ff.gray_next == counter->counter_next) && ff.reset_value && counter->reset_value &&
           *ff.reset_value == (*counter->reset_value ^ (*counter->reset_value >> 1));
}

const std::string* SyncVerifier::enclosingSyncCell(const std::string& signal) const {
    for (const auto& path : sync_cell_instances_) {
        if (signal == path || (signal.size() > path.size() && signal.starts_with(path) && signal[path.size()] == '.'))
            return &path;
    }
    return nullptr;
}

// ─── Advanced synchronizer pattern detection ───

/// Extract common prefix from a signal name, stripping numeric suffix/index.
/// e.g. "top.gray_ptr[2]" → "top.gray_ptr"
///      "top.gray_ptr_2"  → "top.gray_ptr_"
static std::string extractPrefix(const std::string& sig) {
    // Strip trailing [N]
    auto bracket = sig.rfind('[');
    if (bracket != std::string::npos && sig.back() == ']')
        return sig.substr(0, bracket);

    // Strip trailing digits
    auto pos = sig.size();
    while (pos > 0 && std::isdigit(static_cast<unsigned char>(sig[pos - 1])))
        --pos;
    if (pos < sig.size() && pos > 0)
        return sig.substr(0, pos);

    return sig;
}

void SyncVerifier::detectGrayCodePattern() {
    // The encoding, not a name, makes a gray code: the source flop loads the
    // binary-to-gray conversion of a unit-step counter (isGrayCounter). Its
    // bits change one at a time, so they may cross on separate synchronizers
    // without a reconvergence finding. A finding the encoding does not answer stands.
    // Group those synced crossings by (source_domain, dest_domain) pair
    // Key: source_domain_name + "|" + dest_domain_name
    std::unordered_map<std::string, std::vector<size_t>> domain_pair_crossings;

    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!c.source_domain || !c.dest_domain) continue;
        if (!isFlopChainSync(c.sync_type))
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01" && (extended_checks_ || c.rule != "Ac_cdc03"))
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal) || !isGrayCounter(*src->second))
            continue;

        std::string key = c.source_domain->canonical_name + "|" +
                          c.dest_domain->canonical_name;
        domain_pair_crossings[key].push_back(i);
    }

    for (auto& [key, indices] : domain_pair_crossings) {
        if (indices.size() < 3) continue;

        // Check if source signals share a common prefix with numeric suffix
        std::unordered_map<std::string, std::vector<size_t>> prefix_groups;
        for (auto idx : indices) {
            std::string prefix = extractPrefix(crossings_[idx].source_signal);
            prefix_groups[prefix].push_back(idx);
        }

        for (auto& [prefix, group_indices] : prefix_groups) {
            if (group_indices.size() < 3) continue;

            // Check if the leaf signal name matches FIFO pointer naming.
            // Use only the leaf portion (after last '.') to avoid false matches
            // from module names.
            bool is_fifo = false;
            std::string leaf_prefix = prefix;
            auto last_dot = leaf_prefix.rfind('.');
            if (last_dot != std::string::npos)
                leaf_prefix = leaf_prefix.substr(last_dot + 1);
            std::string lower_leaf = leaf_prefix;
            std::transform(lower_leaf.begin(), lower_leaf.end(),
                           lower_leaf.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            for (auto& pat : {"ptr", "addr", "wr_ptr", "rd_ptr",
                              "wptr", "rptr", "fifo"}) {
                if (lower_leaf.find(pat) != std::string::npos) {
                    is_fifo = true;
                    break;
                }
            }

            SyncType type = is_fifo ? SyncType::AsyncFIFO : SyncType::GrayCode;
            std::string rec = is_fifo
                ? "Async FIFO gray-coded pointer synchronizer detected."
                : "Gray code synchronizer detected.";

            for (auto idx : group_indices) {
                auto& c = crossings_[idx];
                c.sync_type = type;
                c.category = ViolationCategory::Info;
                c.severity = Severity::Info;
                c.rule = "Ac_cdc01";
                // As in Phase 1, a chain short of --sync-stages keeps its id for enforceRequiredStages.
                if (!missesRequiredStages(c) && !c.id.starts_with("INFO-"))
                    c.id = "INFO-" + std::to_string(++info_counter_);
                c.recommendation = rec;
            }
        }
    }
}

void SyncVerifier::detectHandshakePattern() {
    // Pair individual signals: an acknowledgement must depend on a
    // synchronized request and cross back to its original clock.
    std::unordered_map<const FFNode*, std::vector<CrossingReport*>> replies;
    std::vector<CrossingReport*> requests;
    for (auto& c : crossings_) {
        if (!isFlopChainSync(c.sync_type) || !c.source_domain || !c.dest_domain)
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || src->second->width != 1)
            continue;
        std::string leaf = "_" + c.source_signal.substr(c.source_signal.rfind('.') + 1) + "_";
        std::transform(leaf.begin(), leaf.end(), leaf.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (leaf.find("_ack_") != std::string::npos || leaf.find("_acknowledge_") != std::string::npos)
            replies[src->second].push_back(&c);
        if (leaf.find("_req_") != std::string::npos || leaf.find("_request_") != std::string::npos)
            requests.push_back(&c);
    }
    for (auto* req : requests) {
        auto pairWith = [&](const FFNode* response) {
            const auto acks = replies.find(response);
            if (acks == replies.end())
                return;
            for (auto* ack : acks->second) {
                if (ack->dest_domain != req->source_domain || ack->source_domain != req->dest_domain)
                    continue;
                for (auto* crossing : {req, ack}) {
                    crossing->sync_type = SyncType::Handshake;
                    crossing->recommendation = "Handshake synchronizer detected.";
                }
            }
        };
        // This primitive exposes the response logic to the caller. Pair
        // only its own registered endpoints, preserving its SVA contract.
        const auto* source = ff_by_path_.at(req->source_signal);
        if (source->primitive_name == "prim_sync_reqack" && source->hier_path.ends_with(".src_req_q")) {
            const auto prefix = source->hier_path.substr(0, source->hier_path.rfind('.'));
            if (const auto ack = ff_by_path_.find(prefix + ".dst_ack_q"); ack != ff_by_path_.end())
                pairWith(ack->second);
        }
        auto* stage = ff_by_path_.at(req->dest_signal);
        for (int depth = 2; depth <= req->sync_stages.value_or(0); ++depth) {
            stage = findNextFF(stage, depth == 2 ? findEdge(req->source_signal, req->dest_signal) : nullptr);
            const auto fanout = edges_from_.find(stage);
            if (fanout == edges_from_.end())
                break;
            for (const auto* edge : fanout->second)
                pairWith(edge->dest);
        }
    }
}

void SyncVerifier::detectPulseSyncPattern() {
    // For each crossing with 2-FF sync, check if the sync chain output
    // feeds into a XOR/XNOR with a delayed version (detected via fanin_signals).
    for (auto& crossing : crossings_) {
        if (!isFlopChainSync(crossing.sync_type))
            continue;

        // Find the dest FF (first sync stage) via hash index
        auto ff_it = ff_by_path_.find(crossing.dest_signal);
        if (ff_it == ff_by_path_.end()) continue;
        const FFNode* dest_ff = ff_it->second;

        // Walk the sync chain to find the last stage
        const FFNode* second = findNextFF(dest_ff, findEdge(crossing.source_signal, crossing.dest_signal));
        if (!second) continue;

        const FFNode* last_sync = second;
        const FFNode* third = findNextFF(second);
        if (third) last_sync = third;

        auto edge_it = edges_from_.find(last_sync);
        if (edge_it == edges_from_.end()) continue;

        // Build the set of chain FFs (the synced source plus its
        // delay copies). A true pulse-sync XOR edge detector reads
        // BOTH the last sync output AND a delayed copy in the same
        // always_ff body, so the candidate dest FF must have edges
        // incoming from at least TWO distinct chain FFs.
        //
        // Why not just `fanin.size() >= 2` like the earlier
        // relaxation? Because a downstream FF may have two fanin
        // signals where only ONE comes from the sync chain (e.g.,
        // `q <= synced & local_en`); that's a data merge, not a
        // pulse synchronizer, and would be silently false-classified
        // as PulseSync if we only counted dest-side fanin.
        // (Code-reviewer Round 8 Finding #1.)
        //
        // Limitation: the forward extension below walks ONE hop
        // from last_sync. Designs that tap the XOR pair through a
        // multi-hop delay register (rare, e.g. `s3 -> s4 -> XOR
        // with s4_d`) will not have the deeper delay register in
        // chain_ffs. The canonical Cummings 2008 / pulp_sync_wedge
        // pattern is one-hop and fully covered.
        std::unordered_set<const FFNode*> chain_ffs;
        chain_ffs.insert(dest_ff);
        chain_ffs.insert(second);
        if (third) chain_ffs.insert(third);
        // Bounded BFS forward extension: any same-domain FF
        // reachable from a chain FF via a no-comb single-source
        // edge is part of the delay path. Walks up to MAX_DEPTH
        // hops (covers `s1->s2->s3->s4->s4_d` plus extra delay taps
        // that real designs add for deeper XOR debouncing).
        //
        // MAX_DEPTH=6 is chosen because Cummings (SNUG 2008,
        // "Clock Domain Crossing (CDC) Design & Verification
        // Techniques Using SystemVerilog") describes pulse
        // synchronizers using at most 3-stage sync chains with
        // 1-2 additional delay taps for the XOR edge detector --
        // 6 hops covers the deepest practical configuration. The
        // bound also prevents pathological explosion on dense
        // graphs. (Round 10 US-803.)
        constexpr size_t MAX_DEPTH = 6;
        std::vector<const FFNode*> frontier{last_sync};
        for (size_t depth = 0; depth < MAX_DEPTH && !frontier.empty(); ++depth) {
            std::vector<const FFNode*> next_frontier;
            for (auto* node : frontier) {
                auto fe_it = edges_from_.find(node);
                if (fe_it == edges_from_.end()) continue;
                for (auto* fwd_edge : fe_it->second) {
                    if (!fwd_edge->dest) continue;
                    if (fwd_edge->dest->domain != last_sync->domain) continue;
                    if (fwd_edge->control_only || fwd_edge->has_comb_logic)
                        continue;
                    if (!isSingleSourceFF(fwd_edge->dest)) continue;
                    if (chain_ffs.insert(fwd_edge->dest).second)
                        next_frontier.push_back(fwd_edge->dest);
                }
            }
            frontier = std::move(next_frontier);
        }

        // Collect candidate XOR-consumer FFs: any same-domain FF
        // with fanin.size() >= 2 reachable from ANY chain FF (not
        // just last_sync). For deep chains where the XOR taps live
        // multiple hops downstream, the consumer's incoming edge
        // comes from `s4`/`s4_d` -- not from the original last_sync.
        std::unordered_set<const FFNode*> candidates;
        for (auto* chain_ff : chain_ffs) {
            auto ce_it = edges_from_.find(chain_ff);
            if (ce_it == edges_from_.end()) continue;
            for (auto* ce : ce_it->second) {
                if (!ce->dest || ce->control_only)
                    continue;
                if (ce->dest->domain != last_sync->domain) continue;
                if (ce->dest->fanin_signals.size() < 2) continue;
                candidates.insert(ce->dest);
            }
        }
        for (auto* candidate : candidates) {
            // Count distinct chain FFs that have a direct edge to
            // this candidate. Require >= 2 for the XOR pair
            // signature.
            size_t chain_inputs = 0;
            for (auto* chain_ff : chain_ffs) {
                auto ce_it = edges_from_.find(chain_ff);
                if (ce_it == edges_from_.end()) continue;
                for (auto* ce : ce_it->second) {
                    if (!ce->control_only && ce->dest == candidate) {
                        ++chain_inputs;
                        break;
                    }
                }
            }
            if (chain_inputs < 2) continue;
            crossing.sync_type = SyncType::PulseSync;
            crossing.recommendation = "Pulse synchronizer detected.";
            break;
        }
    }
}

void SyncVerifier::detectSyncedEnableCapture() {
    // An unsynchronized data crossing whose destination loads only while a
    // stage of a recognized synchronizer chain at least --sync-stages deep
    // (never the first), carrying a signal from the data's own source domain
    // into the destination domain, is true (FFNode::load_gates), or on an
    // edge of it (`s != t`, t the stage after s), is a MUX synchronizer: the
    // protocol holds the data while the enable crosses, and the enable's own
    // crossing carries the stage requirement. Every other signal the load
    // conditions read must be a settled flop of the destination domain (the
    // destination's own asynchronous reset aside): one from another domain,
    // a crossing's capture flop or a stage before --sync-stages (which may
    // be metastable), or a net or port svlens cannot place, may load some
    // bits and not others. Anything else leaves the VIOLATION.

    // Keep the receiving clocks as well as the launch clock. A pairwise
    // exception may separate the data receiver from an earlier enable stage.
    struct EnableChain {
        const ClockDomain* source;
        std::vector<const ClockDomain*> receivers;
    };
    std::unordered_map<const FFNode*, EnableChain> synced_stage_source;
    std::unordered_set<const FFNode*> unsettled;
    // A top-level input has no launching FF or crossing record. Fewer
    // data drivers than inputs is evidence of an untraced sample, even
    // when a local signal also feeds the expression. FF edges omit self.
    std::unordered_map<const FFNode*, size_t> driven;
    for (const auto& edge : edges_) {
        if (edge.source && edge.dest && !edge.control_only)
            ++driven[edge.dest];
    }
    for (const auto& ff : ff_nodes_) {
        if (ff->samples_input)
            unsettled.insert(ff.get());
        if (!ff->fanin_populated || ff->fanin_signals.empty())
            continue;
        const auto self = std::string_view(ff->hier_path).substr(ff->hier_path.rfind('.') + 1);
        const auto inputs = ff->fanin_signals.size() - std::ranges::count(ff->fanin_signals, self);
        if (inputs && driven[ff.get()] < inputs)
            unsettled.insert(ff.get());
    }
    std::vector<const FFNode*> level(unsettled.begin(), unsettled.end());
    for (int depth = 2; depth < required_stages_ && !level.empty(); ++depth) {
        std::vector<const FFNode*> next;
        for (const auto* stage : level) {
            if (auto out = edges_from_.find(stage); out != edges_from_.end()) {
                for (const auto* edge : out->second)
                    if (isSyncCopy(*edge, nullptr) && unsettled.insert(edge->dest).second)
                        next.push_back(edge->dest);
            }
        }
        level.swap(next);
    }
    for (const auto& c : crossings_) {
        const auto first = ff_by_path_.find(c.dest_signal);
        if (first == ff_by_path_.end())
            continue;
        unsettled.insert(first->second);
        if (c.sync_type == SyncType::None || c.sync_type == SyncType::MuxSync || !c.source_domain)
            continue;
        std::unordered_set<const FFNode*> seen{first->second};
        EnableChain chain{c.source_domain, {c.dest_domain}};
        int depth = 2;
        for (const FFNode* stage = findNextFF(first->second, findEdge(c.source_signal, c.dest_signal));
             stage && seen.insert(stage).second; stage = findNextFF(stage), ++depth) {
            if (std::ranges::find(chain.receivers, stage->domain) == chain.receivers.end()) {
                if (sameCaptureDomain(c.source_domain, stage->domain) ||
                    std::ranges::any_of(chain.receivers, [&](auto* d) { return !sameCaptureDomain(d, stage->domain); }))
                    break;
                chain.receivers.push_back(stage->domain);
            }
            if (depth < required_stages_ || missesRequiredStages(c)) {
                unsettled.insert(stage);
                continue;
            }
            const auto [it, inserted] = synced_stage_source.try_emplace(stage, chain);
            if (!inserted && (it->second.source != chain.source || it->second.receivers != chain.receivers))
                it->second.source = nullptr;
        }
    }
    auto flopAt = [this](const std::string& path) -> const FFNode* {
        const auto it = ff_by_declared_path_.find(path);
        return it == ff_by_declared_path_.end() ? nullptr : it->second;
    };

    for (auto& c : crossings_) {
        if (c.sync_type != SyncType::None || c.category != ViolationCategory::Violation || !c.source_domain ||
            !c.dest_domain)
            continue;
        const auto dest = ff_by_path_.find(c.dest_signal);
        if (dest == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.dest_signal))
            continue;
        const FFNode& ff = *dest->second;
        if (ff.load_gates.empty())
            continue;
        if (const auto* edge = findEdge(c.source_signal, c.dest_signal); edge && edge->control_only)
            continue;
        const bool local =
            std::all_of(ff.load_condition_reads.begin(), ff.load_condition_reads.end(), [&](const std::string& path) {
                if (ff.reset && ff.reset->is_async && ff.reset->declared_path == path)
                    return true;
                const FFNode* signal = flopAt(path);
                return signal && !unsettled.contains(signal) && signal->domain &&
                       sameCaptureDomain(signal->domain, c.dest_domain);
            });
        if (!local)
            continue;
        auto synced = [&](const FFNode* stage) {
            const auto it = stage ? synced_stage_source.find(stage) : synced_stage_source.end();
            return it != synced_stage_source.end() && sameCaptureDomain(it->second.source, c.source_domain) &&
                   std::ranges::all_of(it->second.receivers,
                                       [&](auto* d) { return sameCaptureDomain(d, c.dest_domain); });
        };
        const FFNode* enable = nullptr;
        const bool gated = std::all_of(ff.load_gates.begin(), ff.load_gates.end(), [&](const auto& gates) {
            return std::any_of(gates.begin(), gates.end(), [&](const LoadGate& gate) {
                const FFNode* stage = flopAt(gate.signal);
                if (!gate.partner.empty()) {
                    const FFNode* other = flopAt(gate.partner);
                    if (other && stage && findNextFF(other) == stage)
                        std::swap(stage, other);
                    if (!other || !stage || findNextFF(stage) != other)
                        return false;
                }
                if (!synced(stage))
                    return false;
                if (!enable)
                    enable = stage;
                return true;
            });
        });
        if (!gated)
            continue;
        c.sync_type = SyncType::MuxSync;
        c.sync_stages.reset();
        c.category = ViolationCategory::Info;
        c.severity = Severity::Info;
        c.id = "INFO-" + std::to_string(++info_counter_);
        c.rule = "Ac_cdc01";
        c.recommendation =
            "MUX synchronizer detected: data captured under synchronized enable " + enable->hier_path + ".";
        c.rationale = "The destination loads only under an enable synchronized from the source domain; the "
                      "protocol must hold the data stable until that enable is seen.";
    }
}

void SyncVerifier::detectFanoutBeforeSync() {
    for (auto& crossing : crossings_) {
        if (!isFlopChainSync(crossing.sync_type) && crossing.sync_type != SyncType::Handshake)
            continue;

        // Find the first sync FF via hash index
        auto ff_it = ff_by_path_.find(crossing.dest_signal);
        if (ff_it == ff_by_path_.end()) continue;
        const FFNode* first_sync = ff_it->second;

        const auto* incoming = findEdge(crossing.source_signal, crossing.dest_signal);
        // Distinct lanes may have separate second flops. Conversely, two
        // bits of the same second register can sample one first-stage bit.
        std::vector<std::pair<int, int>> uses;
        if (auto out = edges_from_.find(first_sync); out != edges_from_.end()) {
            for (const auto* edge : out->second) {
                if (!edge->dest)
                    continue;
                if (edge->bit_routes.empty() || first_sync->self_shift) {
                    uses.emplace_back(0, first_sync->width);
                    continue;
                }
                for (const auto& route : edge->bit_routes) {
                    if (usesCapturedBit(incoming, route))
                        uses.emplace_back(route.src_lo, route.src_hi);
                }
            }
        }
        std::sort(uses.begin(), uses.end());
        const bool fanout = std::adjacent_find(uses.begin(), uses.end(),
                                               [](auto a, auto b) { return b.first < a.second; }) != uses.end();

        // A packed shift exposes its final stage in the same register.
        // Only a tap overlapping the incoming lane exposes the first stage.
        const auto outputs = outputs_.find(first_sync);
        const OutputRoute* tap = nullptr;
        if (outputs != outputs_.end() && (!first_sync->self_shift || (incoming && !incoming->bit_routes.empty()))) {
            for (const auto* route : outputs->second) {
                if (usesCapturedBit(incoming, route->bits)) {
                    tap = route;
                    break;
                }
            }
        }
        if (tap || fanout) {
            if (tap)
                crossing.rationale += " First stage drives output " + tap->port + " before synchronization completes.";
            crossing.category = ViolationCategory::Caution;
            crossing.severity = Severity::Medium;
            if (crossing.id.find("CAUTION") == std::string::npos)
                crossing.id = "CAUTION-" + std::to_string(++caution_counter_);
            crossing.rule = "Ac_cdc05";
            crossing.recommendation =
                tap ? "[Ac_cdc05] First stage drives an output before synchronization completes."
                    : "[Ac_cdc05] Data used before completing sync chain. First sync FF has multiple fanouts.";
        }
    }
}

void SyncVerifier::detectNonPow2FIFO() {
    // For each crossing classified as AsyncFIFO or GrayCode, check if
    // a non-power-of-2 depth can be inferred. Two approaches:
    //   1. Count how many crossings share the same prefix (= bit width of pointer)
    //      and check if 2^width matches a natural overflow (power-of-2 depth).
    //   2. Heuristic: if the source signal name contains a comparison-based
    //      wrap pattern (ptr == CONST → ptr <= 0), flag non-pow2.
    //
    // Limitation: This does not inspect RTL parameters from parent modules.
    // It relies on the pointer bit width and crossing count.

    // Group AsyncFIFO/GrayCode crossings by source prefix
    std::unordered_map<std::string, std::vector<size_t>> prefix_groups;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (c.sync_type != SyncType::AsyncFIFO &&
            c.sync_type != SyncType::GrayCode)
            continue;

        std::string prefix = extractPrefix(c.source_signal);
        prefix_groups[prefix].push_back(i);
    }

    for (auto& [prefix, indices] : prefix_groups) {
        if (indices.empty()) continue;

        // bit_width = number of signals sharing this prefix
        uint64_t bit_width = indices.size();

        // Check if the source FF has fanin suggesting a wrap-around comparison
        // (i.e., non-natural overflow → non-power-of-2 depth).
        // Heuristic: look for any source FF whose fanin contains a constant
        // or a signal matching "depth", "size", "entries" patterns.
        bool has_wrap_comparison = false;
        for (auto idx : indices) {
            auto ff_it = ff_by_path_.find(crossings_[idx].source_signal);
            if (ff_it == ff_by_path_.end()) continue;
            const FFNode* src_ff = ff_it->second;
            for (auto& fanin : src_ff->fanin_signals) {
                std::string lower_fanin = fanin;
                std::transform(lower_fanin.begin(), lower_fanin.end(),
                               lower_fanin.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lower_fanin.find("depth") != std::string::npos ||
                    lower_fanin.find("size") != std::string::npos ||
                    lower_fanin.find("entries") != std::string::npos) {
                    has_wrap_comparison = true;
                    break;
                }
            }
            if (has_wrap_comparison) break;
        }

        // If bit_width is such that 2^bit_width is NOT the natural depth
        // (i.e., the pointer width could hold more states than needed),
        // and there's evidence of wrap-around, flag it.
        // With pure natural overflow (no wrap), 2^bit_width IS the depth → power of 2.
        // With explicit wrap, the depth is likely non-power-of-2.
        if (has_wrap_comparison) {
            for (auto idx : indices) {
                auto& c = crossings_[idx];
                // Don't downgrade Johnson counters
                if (c.sync_type == SyncType::JohnsonCounter) continue;

                c.category = ViolationCategory::Caution;
                c.severity = Severity::Medium;
                if (c.id.find("CAUTION") == std::string::npos)
                    c.id = "CAUTION-" + std::to_string(++caution_counter_);
                c.rule = "Ac_cdc07";
                c.recommendation = "[Ac_cdc07] Non-power-of-2 FIFO depth suspected (pointer width " +
                    std::to_string(bit_width) + " bits with wrap-around logic). "
                    "Verify Gray code wrap logic or use Johnson counter encoding.";
            }
        }
    }
}

void SyncVerifier::detectJohnsonCounter() {
    // A Johnson counter (FFNode::twisted_ring) changes at most one bit per
    // clock, so its bits may cross on separate synchronizers or as one bus,
    // and those crossings do not reconverge harmfully. Only that structure
    // counts: a binary counter or accumulator also reads its own bits. A
    // finding the encoding does not answer (logic before the synchronizer,
    // fan-out of its first stage, ...) stands.
    for (auto& c : crossings_) {
        if (c.sync_type != SyncType::AsyncFIFO && c.sync_type != SyncType::GrayCode && !isFlopChainSync(c.sync_type))
            continue;
        if (!c.rule.empty() && c.rule != "Ac_cdc01" && (extended_checks_ || c.rule != "Ac_cdc03"))
            continue;
        const auto src = ff_by_path_.find(c.source_signal);
        if (src == ff_by_path_.end() || ambiguous_ff_paths_.contains(c.source_signal) || !src->second->twisted_ring)
            continue;
        const int bits = src->second->width;
        c.sync_type = SyncType::JohnsonCounter;
        c.category = ViolationCategory::Info;
        c.severity = Severity::Info;
        c.rule = "Ac_cdc01";
        // As in Phase 1, a chain short of --sync-stages keeps its id for enforceRequiredStages.
        if (!missesRequiredStages(c) && !c.id.starts_with("INFO-"))
            c.id = "INFO-" + std::to_string(++info_counter_);
        c.recommendation = "Johnson counter synchronizer detected (" + std::to_string(bits) + "-bit, " +
                           std::to_string(2 * bits) + " states): one bit changes per clock.";
    }
}

void SyncVerifier::detectClockAsData() {
    if (!clock_db_) return;

    // A leaf name is not a clock identity: `d_i` can be a clock in one
    // primitive and an ordinary data port in thousands of sibling flops.
    // Resolve the nearest scoped clock net instead of matching names across
    // unrelated instances. Unqualified root nets are only used by FFs in the
    // top instance itself, where the net names represent top clock ports.
    for (auto& ff : ff_nodes_) {
        auto last_dot = ff->hier_path.rfind('.');
        if (last_dot == std::string::npos)
            continue;
        const std::string ff_scope = ff->hier_path.substr(0, last_dot);
        const std::string& module_scope = ff->module_path.empty() ? ff_scope : ff->module_path;

        for (auto& fanin : ff->fanin_signals) {
            const ClockNet* clock_net = nullptr;
            std::string scope = ff_scope;
            while (!scope.empty()) {
                auto it = clock_db_->net_by_path.find(scope + "." + fanin);
                if (it != clock_db_->net_by_path.end()) {
                    clock_net = it->second;
                    break;
                }
                if (scope == module_scope)
                    break;
                auto dot = scope.rfind('.');
                if (dot == std::string::npos)
                    break;
                scope.resize(dot);
            }
            if (!clock_net && module_scope.find('.') == std::string::npos) {
                auto it = clock_db_->net_by_path.find(fanin);
                if (it != clock_db_->net_by_path.end())
                    clock_net = it->second;
            }
            // A toggle divider reads its own Q to compute the next Q. Once
            // that Q is promoted to a generated clock, this self-feedback
            // must not masquerade as another FF sampling a clock as data.
            if (clock_net && (clock_net->hier_path == ff->hier_path || clock_net->hier_path == ff->declared_path))
                continue;
            if (clock_net && clock_net->source && (!ff->domain || ff->domain->source != clock_net->source)) {
                // Clock signal used as data input
                CrossingReport report;
                report.source_domain = nullptr;
                report.dest_domain = ff->domain;
                report.source_signal = clock_net->hier_path;
                report.dest_signal = ff->hier_path;
                report.sync_type = SyncType::None;
                report.category = ViolationCategory::Caution;
                report.severity = Severity::Medium;
                report.id = "CAUTION-" + std::to_string(++caution_counter_);
                report.rule = "Ac_cdc09";
                report.recommendation = "[Ac_cdc09] Clock signal used as data input";
                crossings_.push_back(std::move(report));
                break; // one report per FF
            }
        }
    }
}

void SyncVerifier::detectDataAsClock() {
    if (!clock_db_)
        return;

    const auto predecessors = buildAliasPredecessors(*clock_db_);

    for (const auto& clock : clock_db_->sources) {
        // An explicitly modeled generated clock carries timing intent. This
        // rule is for an inferred clock driven by a register's data output.
        if (clock->type != ClockSource::Type::AutoDetected)
            continue;

        const std::string& origin = clock->origin_signal.empty() ? clock->name : clock->origin_signal;
        if (origin.empty())
            continue;

        const auto resolution = findUniqueFFDriver(origin, ff_by_path_, predecessors, ambiguous_ff_paths_);
        const FFNode* driver = resolution ? resolution->ff : nullptr;
        if (!driver || !driver->domain || driver->domain->source == clock.get())
            continue;

        const FFNode* sink = nullptr;
        for (const auto& ff : ff_nodes_) {
            if (ff->domain && ff->domain->source == clock.get()) {
                sink = ff.get();
                break;
            }
        }
        if (!sink)
            continue;

        CrossingReport report;
        report.id = "CAUTION-" + std::to_string(++caution_counter_);
        report.category = ViolationCategory::Caution;
        report.severity = Severity::Medium;
        report.source_signal = driver->hier_path;
        report.dest_signal = sink->hier_path;
        report.source_domain = driver->domain;
        report.dest_domain = sink->domain;
        report.rule = "Ac_cdc10";
        report.recommendation = "[Ac_cdc10] Registered data is used as a clock; "
                                "declare and constrain an intentional generated clock or use a clock enable";
        report.rationale = "An auto-detected clock is driven by an FF output "
                           "from another domain, with no generated-clock declaration.";
        crossings_.push_back(std::move(report));
    }
}

void SyncVerifier::detectMultiDomainCrossing() {
    // Group crossings by source_signal
    std::unordered_map<std::string, std::vector<size_t>> source_groups;
    for (size_t i = 0; i < crossings_.size(); ++i) {
        auto& c = crossings_[i];
        if (!c.dest_domain) continue;
        // Only consider actual domain crossings (not clock-as-data etc.)
        if (!c.source_domain || c.relationship == "gated")
            continue;
        source_groups[c.source_signal].push_back(i);
    }

    for (auto& [signal, indices] : source_groups) {
        std::unordered_set<const ClockDomain*> dest_domains;
        const bool multiple = std::ranges::any_of(indices, [&](auto idx) {
            const auto* dest = crossings_[idx].dest_domain;
            return dest_domains.insert(dest).second && std::ranges::any_of(dest_domains, [&](const auto* prior) {
                       return !sameCaptureDomain(prior, dest);
                   });
        });
        if (!multiple)
            continue;

        // Same source crosses to 2+ different dest domains
        for (auto idx : indices) {
            auto& c = crossings_[idx];
            if (c.category == ViolationCategory::Waived) continue;
            // For INFO crossings, upgrade to CAUTION
            if (c.category == ViolationCategory::Info) {
                c.category = ViolationCategory::Caution;
                c.severity = Severity::Medium;
                c.id = "CAUTION-" + std::to_string(++caution_counter_);
            }
            // Annotate with Ac_cdc11 (supplement, don't replace existing rule)
            if (c.rule.empty()) c.rule = "Ac_cdc11";
            if (c.recommendation.empty())
                c.recommendation = "[Ac_cdc11] Signal crosses to multiple clock domains independently";
            else
                c.recommendation += ". [Ac_cdc11] Signal crosses to multiple clock domains independently";
        }
    }
}

void SyncVerifier::detectQuasiStaticSignals() {
    // For each crossing, check if the source signal might be quasi-static
    // Heuristic: signal name contains cfg_, config_, mode_, static_
    // or the source FF has no dynamic data input (empty fanin)
    size_t n = crossings_.size(); // snapshot size to avoid iterating new entries
    for (size_t ci = 0; ci < n; ++ci) {
        // Use index-based access throughout — auto& would dangle if push_back reallocates
        if (crossings_[ci].relationship == "gated")
            continue;
        std::string src_leaf = crossings_[ci].source_signal;
        auto dot = src_leaf.rfind('.');
        if (dot != std::string::npos) src_leaf = src_leaf.substr(dot + 1);

        std::string lower_leaf = src_leaf;
        std::transform(lower_leaf.begin(), lower_leaf.end(),
                       lower_leaf.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        bool is_quasi_static = false;
        for (auto& pat : {"cfg_", "config_", "mode_", "static_"}) {
            if (lower_leaf.find(pat) != std::string::npos) {
                is_quasi_static = true;
                break;
            }
        }

        if (!is_quasi_static) {
            // Also check if source FF has no dynamic data input
            auto ff_it = ff_by_path_.find(crossings_[ci].source_signal);
            if (ff_it != ff_by_path_.end()) {
                const FFNode* src_ff = ff_it->second;
                if (src_ff->fanin_signals.empty()) {
                    is_quasi_static = true;
                }
            }
        }

        if (is_quasi_static) {
            // Add a separate INFO report for the quasi-static hint
            CrossingReport report;
            report.source_domain = crossings_[ci].source_domain;
            report.dest_domain = crossings_[ci].dest_domain;
            report.source_signal = crossings_[ci].source_signal;
            report.dest_signal = crossings_[ci].dest_signal;
            // A flop-chain label is only complete with its stage count.
            report.sync_type = crossings_[ci].sync_type;
            report.sync_stages = crossings_[ci].sync_stages;
            report.category = ViolationCategory::Info;
            report.severity = Severity::Info;
            report.id = "INFO-" + std::to_string(++info_counter_);
            report.rule = "Ac_cdc12";
            report.recommendation = "[Ac_cdc12] Potentially quasi-static signal "
                "-- verify data stability before use";
            crossings_.push_back(std::move(report));
        }
    }
}

} // namespace sv_cdccheck
