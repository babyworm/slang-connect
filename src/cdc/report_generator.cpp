#include "sv-cdccheck/report_generator.h"
#include "CommonCli.h"
#include "cdc_html_template.h"
#include <slang/text/SourceManager.h>
#include <fstream>
#include <algorithm>
#include <array>
#include <cmath>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

namespace sv_cdccheck {

struct SvaSyncAssertion {
    std::string label; // cdc_<id>_<N>ff, N = the chain's stage count (sync_stages)
    std::string clock;
    std::string disable_condition;
    // When the asserted stages copy their prior stage: the synchronous resets
    // or clears inactive at the sampled edge. Empty for every edge.
    std::string antecedent;
    // first stage sampled on the prior clock, then the receiving stage
    std::vector<std::pair<std::string, std::string>> stage_pairs;
    size_t chain_stages = 0; // N; stage_pairs.size() + 1 stages are asserted
};

struct SvaFifoGrayAssertion {
    std::string label;
    std::string clock;
    std::string reset;
    std::string signal;
};

struct SvaFifoTransferAssertion {
    std::string label;
    std::string clock;
    std::string reset;
    std::string pointer;
    std::string valid;
    std::string ready;
};

struct SvaReqAckAssertion {
    std::string label;
    std::string clock;
    std::string reset;
    std::string request;
    std::string acknowledgment;
};

struct SvaReqAckDataAssertion {
    std::string label;
    std::string clock;
    std::string reset;
    std::string request;
    std::string acknowledgment;
    std::string data;
    bool src_to_dst = true;
};

struct ResetUsageRecord {
    size_t ff_count = 0;
    bool asynchronous = false;
    bool has_polarity = false;
    bool mixed_polarity = false;
    ResetSignal::Polarity polarity = ResetSignal::Polarity::ActiveLow;
    std::set<std::string> dest_domains;
    std::string driver_ff;
    std::string source_domain;
    std::optional<bool> driver_inverted;
    bool driver_polarity_known_for_all = true;
    bool driver_unresolved_or_mixed = false;
    std::set<std::string> conditional_mux_outputs;
    struct BranchFFs {
        std::map<std::pair<std::string, std::string>, std::optional<bool>> candidates;
        bool truncated = false;
    };
    std::map<std::string, std::array<BranchFFs, 2>> mux_branch_ffs;
    bool mux_trace_truncated = false;
};

static std::map<std::string, ResetUsageRecord> collectResetUsage(const AnalysisResult& result) {
    std::map<std::string, ResetUsageRecord> usage;
    for (const auto& ff : result.ff_nodes) {
        if (!ff->reset)
            continue;
        auto& record = usage[ff->reset->hier_path];
        ++record.ff_count;
        record.asynchronous |= ff->reset->is_async;
        if (record.has_polarity && record.polarity != ff->reset->polarity)
            record.mixed_polarity = true;
        record.polarity = ff->reset->polarity;
        record.has_polarity = true;
        if (ff->reset->driver_ff_path.empty() || ff->reset->source_domain.empty()) {
            record.driver_unresolved_or_mixed = true;
        } else if (record.driver_ff.empty()) {
            record.driver_ff = ff->reset->driver_ff_path;
            record.source_domain = ff->reset->source_domain;
        } else if (record.driver_ff != ff->reset->driver_ff_path || record.source_domain != ff->reset->source_domain) {
            record.driver_unresolved_or_mixed = true;
        }
        if (!ff->reset->driver_inverted) {
            record.driver_polarity_known_for_all = false;
        } else if (!record.driver_inverted) {
            record.driver_inverted = ff->reset->driver_inverted;
        } else if (record.driver_inverted != ff->reset->driver_inverted) {
            record.driver_unresolved_or_mixed = true;
        }
        if (ff->domain)
            record.dest_domains.insert(ff->domain->canonical_name);
    }

    if (result.clock_db.reset_mux_inputs.empty())
        return usage;

    std::unordered_map<std::string, std::vector<std::pair<std::string, bool>>> predecessors;
    auto addPredecessors = [&](const auto& edges, bool inverted) {
        for (const auto& [source, destinations] : edges) {
            for (const auto& dest : destinations)
                predecessors[dest].emplace_back(source, inverted);
        }
    };
    addPredecessors(result.clock_db.directed_aliases, false);
    addPredecessors(result.clock_db.reset_inversions, true);
    addPredecessors(result.clock_db.reset_selected_aliases, false);

    std::unordered_map<std::string, std::vector<std::string>> indexedFieldPredecessors;
    for (const auto& [source, destinations] : result.clock_db.reset_indexed_field_aliases) {
        for (const auto& dest : destinations)
            indexedFieldPredecessors[dest].push_back(source);
    }

    constexpr size_t kMaxResetRouteNodes = 4096;
    std::unordered_map<std::string, std::vector<const FFNode*>> ffByPath;
    for (const auto& ff : result.ff_nodes)
        ffByPath[ff->hier_path].push_back(ff.get());
    std::unordered_map<std::string, ResetUsageRecord::BranchFFs> branchCache;
    auto traceBranchFFs = [&](const std::string& start) -> const ResetUsageRecord::BranchFFs& {
        auto [cached, inserted] = branchCache.try_emplace(start);
        if (!inserted)
            return cached->second;
        std::vector<std::pair<std::string, bool>> pending{{start, false}};
        std::array<std::unordered_set<std::string>, 2> visited;
        while (!pending.empty() && visited[0].size() + visited[1].size() < kMaxResetRouteNodes) {
            auto [current, inverted] = std::move(pending.back());
            pending.pop_back();
            if (!visited[static_cast<size_t>(inverted)].insert(current).second)
                continue;
            if (auto drivers = ffByPath.find(current); drivers != ffByPath.end()) {
                for (const auto* ff : drivers->second) {
                    const auto key = std::pair{ff->hier_path, ff->domain ? ff->domain->canonical_name : std::string{}};
                    auto [candidate, firstPath] = cached->second.candidates.emplace(key, inverted);
                    if (!firstPath && candidate->second && *candidate->second != inverted)
                        candidate->second.reset();
                }
                continue;
            }
            if (auto mux = result.clock_db.reset_mux_inputs.find(current);
                mux != result.clock_db.reset_mux_inputs.end()) {
                if (mux->second.selected_input)
                    pending.emplace_back(*mux->second.selected_input ? mux->second.input1 : mux->second.input0,
                                         inverted);
                else {
                    pending.emplace_back(mux->second.input0, inverted);
                    pending.emplace_back(mux->second.input1, inverted);
                }
            }
            if (auto aliases = predecessors.find(current); aliases != predecessors.end()) {
                for (const auto& [source, edgeInverted] : aliases->second)
                    pending.emplace_back(source, inverted != edgeInverted);
            }
            if (current.ends_with(']')) {
                const auto bracket = current.rfind('[');
                if (bracket != std::string::npos) {
                    const auto base = current.substr(0, bracket);
                    if (auto fields = indexedFieldPredecessors.find(base); fields != indexedFieldPredecessors.end()) {
                        const auto suffix = current.substr(bracket);
                        for (const auto& source : fields->second)
                            pending.emplace_back(source + suffix, inverted);
                    }
                }
            }
        }
        cached->second.truncated = !pending.empty();
        return cached->second;
    };
    for (auto& [signal, record] : usage) {
        std::vector<std::string> pending{signal};
        std::unordered_set<std::string> visited;
        while (!pending.empty() && visited.size() < kMaxResetRouteNodes) {
            std::string current = std::move(pending.back());
            pending.pop_back();
            if (!visited.insert(current).second)
                continue;
            if (auto mux = result.clock_db.reset_mux_inputs.find(current);
                mux != result.clock_db.reset_mux_inputs.end()) {
                record.conditional_mux_outputs.insert(current);
                if (mux->second.selected_input)
                    pending.push_back(*mux->second.selected_input ? mux->second.input1 : mux->second.input0);
                else {
                    pending.push_back(mux->second.input0);
                    pending.push_back(mux->second.input1);
                }
            }
            if (auto aliases = predecessors.find(current); aliases != predecessors.end()) {
                for (const auto& [source, _] : aliases->second)
                    pending.push_back(source);
            }
            if (current.ends_with(']')) {
                const auto bracket = current.rfind('[');
                if (bracket != std::string::npos) {
                    const auto base = current.substr(0, bracket);
                    if (auto fields = indexedFieldPredecessors.find(base); fields != indexedFieldPredecessors.end()) {
                        const auto suffix = current.substr(bracket);
                        for (const auto& source : fields->second)
                            pending.push_back(source + suffix);
                    }
                }
            }
        }
        record.mux_trace_truncated = !pending.empty();
        for (const auto& output : record.conditional_mux_outputs) {
            const auto& mux = result.clock_db.reset_mux_inputs.at(output);
            auto& branches = record.mux_branch_ffs[output];
            if (!mux.selected_input || !*mux.selected_input)
                branches[0] = traceBranchFFs(mux.input0);
            if (!mux.selected_input || *mux.selected_input)
                branches[1] = traceBranchFFs(mux.input1);
            record.mux_trace_truncated |= branches[0].truncated || branches[1].truncated;
        }
    }
    return usage;
}

// Rebuild per report so all references stay local to the current analysis.
struct ReportIndex {
    const ClockDatabase& clocks;
    // Locations use the first driver, toggle sources use the last. Chain
    // stages and primitive assertions require a unique driver.
    struct Match {
        const FFNode* first = nullptr;
        const FFNode* last = nullptr;
    };
    std::unordered_map<std::string_view, Match> nodes;
    std::unordered_map<const FFNode*, const FFNode*> next;

    explicit ReportIndex(const AnalysisResult& result, bool includeStages) : clocks(result.clock_db) {
        nodes.reserve(result.ff_nodes.size());
        for (const auto& ff : result.ff_nodes) {
            auto& match = nodes[ff->hier_path];
            if (!match.first)
                match.first = ff.get();
            match.last = ff.get();
        }
        if (!includeStages)
            return;
        for (const auto& edge : result.edges) {
            if (!edge.source || !edge.dest || edge.has_comb_logic || edge.dest->domain != edge.source->domain)
                continue;
            auto [it, inserted] = next.emplace(edge.source, edge.dest);
            if (!inserted && it->second != edge.dest)
                it->second = nullptr; // Distinct successors make a chain ambiguous.
        }
    }

    Match find(std::string_view path) const {
        const auto it = nodes.find(path);
        return it == nodes.end() ? Match{} : it->second;
    }

    const FFNode* unique(std::string_view path) const {
        const auto match = find(path);
        return match.first == match.last ? match.first : nullptr;
    }

    const FFNode* successor(const FFNode* ff) const {
        const auto it = next.find(ff);
        return it == next.end() ? nullptr : it->second;
    }
};

static std::vector<std::string> svaUniqueIds(const std::vector<CrossingReport>& crossings);
static std::optional<SvaSyncAssertion> svaSyncAssertion(const ReportIndex& index, const CrossingReport& crossing,
                                                        const std::string& safe_id);
static std::optional<SvaFifoGrayAssertion>
svaFifoGrayAssertion(const ReportIndex& index, const CrossingReport& crossing, const std::string& safe_id);
static std::optional<SvaFifoTransferAssertion>
svaFifoTransferAssertion(const ReportIndex& index, const CrossingReport& crossing, const std::string& safe_id);
static std::optional<SvaReqAckAssertion> svaReqAckAssertion(const ReportIndex& index, const CrossingReport& crossing,
                                                            const std::string& safe_id);
static std::optional<SvaReqAckDataAssertion> svaReqAckDataAssertion(const CrossingReport& crossing,
                                                                    const std::string& safe_id);

static const char* categoryToString(ViolationCategory cat) {
    switch (cat) {
        case ViolationCategory::Violation:  return "VIOLATION";
        case ViolationCategory::Caution:    return "CAUTION";
        case ViolationCategory::Convention: return "CONVENTION";
        case ViolationCategory::Info:       return "INFO";
        case ViolationCategory::Waived:     return "WAIVED";
    }
    return "UNKNOWN";
}

static const char* severityToString(Severity sev) {
    switch (sev) {
        case Severity::None:   return "none";
        case Severity::Info:   return "info";
        case Severity::Low:    return "low";
        case Severity::Medium: return "medium";
        case Severity::High:   return "high";
    }
    return "unknown";
}

static const char* syncTypeToString(SyncType st) {
    switch (st) {
    case SyncType::None:
        return "none";
    case SyncType::TwoFF:
        return "two_ff";
    case SyncType::ThreeFF:
        return "three_ff";
    case SyncType::GrayCode:
        return "gray_code";
    case SyncType::Handshake:
        return "handshake";
    case SyncType::AsyncFIFO:
        return "async_fifo";
    case SyncType::MuxSync:
        return "mux_sync";
    case SyncType::PulseSync:
        return "pulse_sync";
    case SyncType::JohnsonCounter:
        return "johnson_counter";
    case SyncType::SyncCell:
        return "sync_cell";
    case SyncType::NFF:
        return "n_ff";
    }
    return "unknown";
}

const char* ReportGenerator::syncTypeName(SyncType type) {
    return syncTypeToString(type);
}

static const char* relationshipToString(DomainRelationship::Type rel) {
    switch (rel) {
        case DomainRelationship::Type::Asynchronous: return "asynchronous";
        case DomainRelationship::Type::SameSource: return "same_source";
        case DomainRelationship::Type::Divided: return "divided";
        case DomainRelationship::Type::PhysicallyExclusive: return "physically_exclusive";
        case DomainRelationship::Type::LogicallyExclusive: return "logically_exclusive";
    }
    return "unknown";
}

int AnalysisResult::violation_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Violation) count++;
    return count;
}

int AnalysisResult::caution_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Caution) count++;
    return count;
}

int AnalysisResult::info_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Info) count++;
    return count;
}

int AnalysisResult::waived_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Waived) count++;
    return count;
}

int AnalysisResult::convention_count() const {
    int count = 0;
    for (auto& c : crossings)
        if (c.category == ViolationCategory::Convention) count++;
    return count;
}

ClockSource* ClockDatabase::addSource(std::unique_ptr<ClockSource> src) {
    auto* ptr = src.get();
    sources.push_back(std::move(src));
    return ptr;
}

ClockNet* ClockDatabase::addNet(std::unique_ptr<ClockNet> net) {
    auto* ptr = net.get();
    net_by_path[net->hier_path] = ptr;
    // Link net to its domain if one exists
    if (net->source) {
        auto* dom = findOrCreateDomain(net->source, net->edge);
        dom->nets.push_back(ptr);
    }
    nets.push_back(std::move(net));
    return ptr;
}

ClockDomain* ClockDatabase::findOrCreateDomain(ClockSource* source, Edge edge) {
    for (auto& d : domains) {
        if (d->source == source && d->edge == edge)
            return d.get();
    }
    auto dom = std::make_unique<ClockDomain>();
    dom->source = source;
    dom->edge = edge;

    // Build a unique canonical name: prefer source->id if name collides
    std::string cname = source->name;
    if (domain_by_name.count(cname) > 0) {
        cname = source->id.empty() ? (source->name + "_" + std::to_string(domains.size())) : source->id;
    }
    dom->canonical_name = cname;

    auto* ptr = dom.get();
    domain_by_name[cname] = ptr;
    domains.push_back(std::move(dom));
    return ptr;
}

ClockDomain* ClockDatabase::domainForSignal(const std::string& hier_path) const {
    auto it = net_by_path.find(hier_path);
    if (it == net_by_path.end()) return nullptr;
    auto* net = it->second;
    // Find matching domain
    for (auto& d : domains) {
        if (d->source == net->source && d->edge == net->edge)
            return d.get();
    }
    return nullptr;
}

std::unordered_map<std::string, ClockSource*> ClockDatabase::constraintSources() const {
    // Clock names in constraints occupy a separate namespace from RTL ports.
    // Fall back to a unique design clock only when no declaration owns the name.
    std::unordered_map<std::string, ClockSource*> declared, fallback;
    for (const auto& source : sources) {
        const auto kind = source->declaration;
        auto& names =
            kind == ClockSource::Declaration::Sdc || kind == ClockSource::Declaration::Sgdc ? declared : fallback;
        auto [it, inserted] = names.emplace(source->name, source.get());
        if (!inserted)
            it->second = nullptr;
    }
    declared.merge(fallback);
    return declared;
}

bool ClockDatabase::sameCaptureDomain(const ClockDomain& a, const ClockDomain& b) const {
    if (a.isSameDomain(b))
        return true;
    // SGDC can group physically distinct clocks. Keep crossings visible
    // when sampling edges, waveforms, periods or declared relations differ.
    const auto* from = a.source;
    const auto* to = b.source;
    return from && to && !from->sgdc_domain.empty() && from->sgdc_domain == to->sgdc_domain &&
           from->period_ns == to->period_ns && from->sgdc_edges == to->sgdc_edges && a.edge == b.edge &&
           relationshipBetween(&a, &b) == DomainRelationship::Type::SameSource;
}

bool ClockDatabase::isAsynchronous(const ClockDomain* a, const ClockDomain* b) const {
    if (!a || !b) return true; // unknown -> conservative
    if (a->source == b->source) return false; // same source

    if (auto rel = relationshipBetween(a, b))
        return *rel == DomainRelationship::Type::Asynchronous;
    return true; // no relationship found -> assume async
}

std::optional<DomainRelationship::Type> ClockDatabase::relationshipBetween(const ClockDomain* a,
                                                                           const ClockDomain* b) const {
    if (!a || !b)
        return std::nullopt;
    if (a->source == b->source)
        return DomainRelationship::Type::SameSource;

    // Keep conflicting declarations for Setup_constraint, but never let
    // an exclusive group hide an explicit asynchronous crossing.
    std::optional<DomainRelationship::Type> match;
    for (const auto& rel : relationships) {
        if ((rel.a == a->source && rel.b == b->source) ||
            (rel.a == b->source && rel.b == a->source)) {
            // Explicit YAML relationships precede any inferred fallback.
            if (rel.inferred)
                return match.value_or(rel.relationship);
            if (rel.relationship == DomainRelationship::Type::Asynchronous)
                return rel.relationship;
            if (!match)
                match = rel.relationship;
        }
    }
    return match;
}

bool ClockDatabase::isSdcDeclaredRelationship(const ClockDomain* a, const ClockDomain* b) const {
    if (!a || !b) return false;
    for (auto& rel : relationships) {
        if ((rel.a == a->source && rel.b == b->source) ||
            (rel.a == b->source && rel.b == a->source)) {
            return rel.sdc_declared;
        }
    }
    return false;
}

ReportGenerator::ReportGenerator(const AnalysisResult& result, bool includeSvaIds)
    : result_(result), includeSvaIds_(includeSvaIds) {}

std::string ReportGenerator::relationshipFor(const CrossingReport& crossing) const {
    if (!crossing.relationship.empty())
        return crossing.relationship;
    // Records built outside the pair detector (reset, req/ack, clock-mux rules)
    // still get a value: the domain-pair relationship when both ends are known.
    if (!crossing.source_domain || !crossing.dest_domain)
        return "not_applicable";
    if (auto relationship = result_.clock_db.relationshipBetween(crossing.source_domain, crossing.dest_domain))
        return relationshipToString(*relationship);
    return "asynchronous";
}

std::string ReportGenerator::jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char ch : s) {
        switch (ch) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (ch < 0x20) {
                    // Control character: \uXXXX
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", ch);
                    out += buf;
                } else {
                    out += static_cast<char>(ch);
                }
                break;
        }
    }
    return out;
}

static std::string waiverSummary(const WaiverRecord& waiver) {
    if (waiver.inline_comment)
        return "source comment (// svlens: waive)";
    std::string text = waiver.id;
    if (!waiver.reason.empty())
        text += ": " + waiver.reason;
    std::string extra = waiver.owner;
    if (!waiver.date.empty())
        extra += (extra.empty() ? "" : ", ") + waiver.date;
    if (!extra.empty())
        text += " (" + extra + ")";
    return text;
}

static bool finishWrite(std::ofstream& out) {
    out.flush();
    return out.good();
}

bool ReportGenerator::generateMarkdown(const std::filesystem::path& output_path) const {
    // Escape pipe characters that would break markdown table cells
    auto mdEscape = [](const std::string& s) -> std::string {
        std::string out;
        for (char c : s) {
            if (c == '|') out += "\\|";
            else out += c;
        }
        return out;
    };

    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    out << "# CDC Analysis Report\n\n";
    out << "## Summary\n\n";
    out << "| Category | Count |\n";
    out << "|----------|-------|\n";
    out << "| VIOLATION | " << result_.violation_count() << " |\n";
    out << "| CAUTION | " << result_.caution_count() << " |\n";
    out << "| CONVENTION | " << result_.convention_count() << " |\n";
    out << "| INFO | " << result_.info_count() << " |\n";
    out << "| WAIVED | " << result_.waived_count() << " |\n\n";

    // Count FFs per domain
    std::unordered_map<std::string, int> ff_per_domain;
    for (auto& ff : result_.ff_nodes) {
        if (ff->domain)
            ff_per_domain[ff->domain->canonical_name]++;
    }

    out << "## Clock Domains\n\n";
    out << "| Domain | Source | Type | Edge | FFs |\n";
    out << "|--------|--------|------|------|-----|\n";
    for (auto& d : result_.clock_db.domains) {
        out << "| " << mdEscape(d->canonical_name)
            << " | " << mdEscape(d->source->name)
            << " | ";
        switch (d->source->type) {
            case ClockSource::Type::Primary: out << "primary"; break;
            case ClockSource::Type::Generated: out << "generated"; break;
            case ClockSource::Type::Virtual: out << "virtual"; break;
            case ClockSource::Type::AutoDetected: out << "auto"; break;
        }
        int ff_count = 0;
        auto it = ff_per_domain.find(d->canonical_name);
        if (it != ff_per_domain.end()) ff_count = it->second;
        out << " | " << (d->edge == Edge::Posedge ? "posedge" : "negedge")
            << " | " << ff_count
            << " |\n";
    }

    out << "\n## Crossings\n\n";
    for (auto& c : result_.crossings) {
        out << "### " << c.id << ": ";
        if (c.source_domain && c.dest_domain) {
            out << c.source_domain->canonical_name << " -> " << c.dest_domain->canonical_name;
        } else {
            // Single-clock findings (e.g. Ac_cdc05 clock mux) have no source domain.
            const ClockDomain* domain = c.dest_domain ? c.dest_domain : c.source_domain;
            out << (c.rule.empty() ? std::string() : c.rule + " on ")
                << (domain ? domain->canonical_name : std::string("unknown domain"));
        }
        out << "\n";
        out << "- Category: " << categoryToString(c.category);
        if (!c.rule.empty())
            out << " (" << c.rule << ")";
        out << "\n";
        if (c.waiver) {
            // The former id already starts with its category (VIOLATION-1).
            out << "- Waived by: " << mdEscape(waiverSummary(*c.waiver)) << "; was "
                << (c.waiver->original_id.empty() ? categoryToString(c.waiver->original_category)
                                                  : c.waiver->original_id)
                << "\n";
        }
        out << "- Source: " << mdEscape(c.source_signal) << "\n";
        out << "- Dest: " << mdEscape(c.dest_signal) << "\n";
        if (!c.path.empty()) {
            out << "- Path: ";
            for (size_t i = 0; i < c.path.size(); i++) {
                out << mdEscape(c.path[i]);
                if (i + 1 < c.path.size()) out << " -> ";
            }
            out << "\n";
        }
        out << "- Synchronizer: ";
        if (c.sync_type == SyncType::None)
            out << "none recognized";
        else if (c.sync_stages)
            out << syncTypeToString(c.sync_type) << " (recognized, " << *c.sync_stages << " stages)";
        else
            out << syncTypeToString(c.sync_type) << " (recognized)";
        out << "\n";
        if (!c.recommendation.empty())
            out << "- Fix: " << mdEscape(c.recommendation) << "\n";
        out << "- Relationship: " << mdEscape(relationshipFor(c)) << "\n";
        if (!c.rationale.empty())
            out << "- Rationale: " << mdEscape(c.rationale) << "\n";
        if (c.timing_basis_ns.has_value())
            out << "- Timing Basis: " << c.timing_basis_ns.value() << " ns\n";
        if (c.sdc_false_path)
            out << "- SDC False Path: timing excluded; CDC classification unchanged\n";
        if (c.sdc_max_delay_constraint_ns)
            out << "- Declared SDC Max Delay: " << *c.sdc_max_delay_constraint_ns << " ns"
                << (c.sdc_max_delay_datapath_only ? " (datapath only)" : "") << "; not measured path delay\n";
        if (c.sdc_max_delay_ambiguous)
            out << "- SDC Max Delay: multiple matching constraints; resolve in STA\n";
        out << "\n";
    }

    if (!result_.unused_waivers.empty()) {
        out << "## Unused Waivers\n\n";
        out << "These waiver entries matched no crossing in this run; delete them or update their patterns.\n\n";
        for (const auto& waiver : result_.unused_waivers) {
            out << "- " << mdEscape(waiver.id);
            if (!waiver.crossing.empty())
                out << " crossing `" << mdEscape(waiver.crossing) << "`";
            if (!waiver.pattern.empty())
                out << " pattern `" << mdEscape(waiver.pattern) << "`";
            out << "\n";
        }
        out << "\n";
    }
    return finishWrite(out);
}

bool ReportGenerator::generateJSON(const std::filesystem::path& output_path) const {
    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    writeJSON(out);
    return finishWrite(out);
}

// These are physical edges before filtering and waivers. Include pairs
// within the same clock domain so the reset matrix is useful on its own.
static void writeStructuralSummary(std::ostream& out, const AnalysisResult& result) {
    using Pair = std::pair<std::string, std::string>;
    std::map<Pair, size_t> clocks, resets;
    std::map<std::tuple<std::string, std::string, bool>, size_t> pins;
    std::unordered_map<const ClockSource*, size_t> users;
    auto clock = [](const FFNode& ff) { return ff.domain ? ff.domain->canonical_name : std::string(); };
    auto reset = [](const FFNode& ff) { return ff.reset ? ff.reset->hier_path : std::string(); };
    for (const auto& node : result.ff_nodes) {
        if (!node)
            continue;
        if (node->domain)
            ++users[node->domain->source];
        if (node->reset)
            ++pins[{reset(*node), clock(*node), node->reset->is_async}];
    }
    for (const auto& e : result.edges) {
        if (!e.source || !e.dest)
            continue;
        ++clocks[{clock(*e.source), clock(*e.dest)}];
        ++resets[{reset(*e.source), reset(*e.dest)}];
    }
    auto quote = [](const std::string& text) { return "\"" + ReportGenerator::jsonEscape(text) + "\""; };
    out << "  \"structural\": {\n    \"flops\": " << result.ff_nodes.size() << ",\n    \"clocks\": [";
    bool comma = false;
    for (const auto& c : result.clock_db.sources) {
        if (c->type == ClockSource::Type::AutoDetected && !users.contains(c.get()))
            continue;
        const auto origin = c->declaration == ClockSource::Declaration::Sgdc   ? "sgdc"
                            : c->declaration == ClockSource::Declaration::Sdc  ? "sdc"
                            : c->declaration == ClockSource::Declaration::Yaml ? "yaml"
                            : c->type == ClockSource::Type::AutoDetected       ? "inferred"
                                                                               : "derived";
        out << (comma ? "," : "") << "\n      {\"source\": " << quote(c->name) << ", \"origin\": " << quote(origin)
            << ", \"signal\": " << quote(c->origin_signal)
            << ", \"master\": " << quote(c->master ? c->master->name : "") << ", \"flops\": " << users[c.get()]
            << ", \"period_ns\": ";
        if (c->period_ns)
            out << *c->period_ns;
        else
            out << "null";
        if (c->sgdc_edges)
            out << ", \"edges_ns\": [" << c->sgdc_edges->first << ", " << c->sgdc_edges->second << "]";
        if (!c->sgdc_domain.empty())
            out << ", \"domain\": " << quote(c->sgdc_domain);
        out << "}";
        comma = true;
    }
    auto matrix = [&](const char* key, const auto& pairs) {
        out << "\n    ],\n    " << quote(key) << ": [";
        bool first = true;
        for (const auto& [pair, count] : pairs) {
            out << (first ? "" : ",") << "\n      {\"from\": " << quote(pair.first)
                << ", \"to\": " << quote(pair.second) << ", \"edges\": " << count << "}";
            first = false;
        }
    };
    matrix("clock_matrix", clocks);
    matrix("reset_matrix", resets);
    matrix("rdc_matrix", result.structural->rdc_edges);
    out << "\n    ],\n    \"reset_clocks\": [";
    comma = false;
    for (const auto& [key, count] : pins) {
        const auto& [pin, domain, async] = key;
        out << (comma ? "," : "") << "\n      {\"reset\": " << quote(pin) << ", \"clock\": " << quote(domain)
            << ", \"async\": " << (async ? "true" : "false") << ", \"flops\": " << count << "}";
        comma = true;
    }
    out << "\n    ],\n    \"ports\": [";
    comma = false;
    for (const auto& port : result.structural->ports) {
        out << (comma ? "," : "") << "\n      {\"port\": " << quote(port.port)
            << ", \"direction\": " << quote(port.input ? "input" : "output") << ", \"domains\": [";
        for (size_t i = 0; i < port.domains.size(); ++i)
            out << (i ? ", " : "") << quote(port.domains[i]);
        out << "]}";
        comma = true;
    }
    out << "\n    ]\n  },\n";
}

void ReportGenerator::writeJSON(std::ostream& out) const {
    std::unordered_set<const ClockSource*> knownRoots;
    for (const auto& [path, root] : result_.clock_db.root_by_path)
        knownRoots.insert(root);
    auto rootName = [&](const ClockDomain* domain) -> std::string {
        if (!domain || !domain->source)
            return {};
        auto* source = domain->source;
        const ClockSource* root = nullptr;
        auto it = result_.clock_db.root_by_path.find(source->origin_signal);
        if (it != result_.clock_db.root_by_path.end())
            root = it->second;
        for (const auto* net : domain->nets) {
            auto netRoot = result_.clock_db.root_by_path.find(net->hier_path);
            if (netRoot == result_.clock_db.root_by_path.end())
                continue;
            if (root && root != netRoot->second)
                return {};
            root = netRoot->second;
        }
        if (root)
            return root->name;
        if (knownRoots.contains(source))
            return source->name;
        return {};
    };
    // A domain may have thousands of aliases shared by many crossings.
    // Cache ambiguous roots too, and keep opposite sampling edges distinct.
    std::unordered_map<const ClockDomain*, std::string> roots;
    auto escapedRoot = [&](const ClockDomain* domain) -> const std::string& {
        auto [it, inserted] = roots.try_emplace(domain);
        if (inserted)
            it->second = jsonEscape(rootName(domain));
        return it->second;
    };
    out << "{\n";
    out << "  \"version\": \"" << kCdcReportVersion << "\",\n";
    out << "  \"tool_version\": \"" << SVLENS_VERSION << "\",\n";
    out << "  \"summary\": {\n";
    out << "    \"violations\": " << result_.violation_count() << ",\n";
    out << "    \"cautions\": " << result_.caution_count() << ",\n";
    out << "    \"conventions\": " << result_.convention_count() << ",\n";
    out << "    \"info\": " << result_.info_count() << ",\n";
    out << "    \"waived\": " << result_.waived_count() << "\n";
    out << "  },\n";

    if (result_.structural)
        writeStructuralSummary(out, result_);
    out << "  \"domains\": [\n";
    for (size_t i = 0; i < result_.clock_db.domains.size(); i++) {
        auto& d = result_.clock_db.domains[i];
        out << "    {\"name\": \"" << jsonEscape(d->canonical_name) << "\", \"source\": \""
            << jsonEscape(d->source->name) << "\", \"root_source\": \"" << escapedRoot(d.get())
            << "\", \"period_ns\": ";
        if (d->source->period_ns && std::isfinite(*d->source->period_ns) && *d->source->period_ns > 0)
            out << *d->source->period_ns;
        else
            out << "null";
        out << "}";
        if (i + 1 < result_.clock_db.domains.size()) out << ",";
        out << "\n";
    }
    out << "  ],\n";

    // Reset usage is a sink-side inventory, not a proven RDC tree.
    const auto resetUsage = collectResetUsage(result_);
    out << "  \"reset_usage\": [\n";
    size_t resetIndex = 0;
    for (const auto& [signal, usage] : resetUsage) {
        const char* polarity = usage.mixed_polarity                                 ? "mixed"
                               : usage.polarity == ResetSignal::Polarity::ActiveLow ? "active_low"
                                                                                    : "active_high";
        out << "    {\"signal\": \"" << jsonEscape(signal)
            << "\", \"asynchronous\": " << (usage.asynchronous ? "true" : "false") << ", \"polarity\": \"" << polarity
            << "\", \"ff_count\": " << usage.ff_count;
        if (!usage.driver_unresolved_or_mixed && !usage.driver_ff.empty()) {
            out << ", \"driver_ff\": \"" << jsonEscape(usage.driver_ff) << "\", \"source_domain\": \""
                << jsonEscape(usage.source_domain) << "\"";
            if (usage.driver_polarity_known_for_all && usage.driver_inverted)
                out << ", \"driver_inverted\": " << (*usage.driver_inverted ? "true" : "false");
        }
        out << ", \"dest_domains\": [";
        size_t domainIndex = 0;
        for (const auto& domain : usage.dest_domains) {
            if (domainIndex++)
                out << ", ";
            out << "\"" << jsonEscape(domain) << "\"";
        }
        out << "]";
        if (!usage.conditional_mux_outputs.empty()) {
            out << ", \"conditional_muxes\": [";
            size_t muxIndex = 0;
            for (const auto& output : usage.conditional_mux_outputs) {
                const auto& mux = result_.clock_db.reset_mux_inputs.at(output);
                if (muxIndex++)
                    out << ", ";
                out << "{\"output\": \"" << jsonEscape(output) << "\", \"input0\": \"" << jsonEscape(mux.input0)
                    << "\", \"input1\": \"" << jsonEscape(mux.input1) << "\", \"select\": \"" << jsonEscape(mux.select)
                    << "\"";
                if (mux.selected_input)
                    out << ", \"selected_input\": " << (*mux.selected_input ? 1 : 0);
                if (!mux.input0_source.empty())
                    out << ", \"input0_source\": \"" << jsonEscape(mux.input0_source) << "\"";
                if (!mux.input1_source.empty())
                    out << ", \"input1_source\": \"" << jsonEscape(mux.input1_source) << "\"";
                if (!mux.select_source.empty())
                    out << ", \"select_source\": \"" << jsonEscape(mux.select_source) << "\"";
                auto writeDependencies = [&](const char* name, const std::vector<std::string>& dependencies) {
                    if (dependencies.empty())
                        return;
                    out << ", \"" << name << "\": [";
                    for (size_t i = 0; i < dependencies.size(); ++i) {
                        if (i)
                            out << ", ";
                        out << "\"" << jsonEscape(dependencies[i]) << "\"";
                    }
                    out << "]";
                };
                writeDependencies("input0_dependencies", mux.input0_dependencies);
                writeDependencies("input1_dependencies", mux.input1_dependencies);
                writeDependencies("select_dependencies", mux.select_dependencies);
                auto writeCandidateFFs = [&](const char* name, const ResetUsageRecord::BranchFFs& branch) {
                    if (branch.candidates.empty())
                        return;
                    out << ", \"" << name << "\": [";
                    size_t candidateIndex = 0;
                    for (const auto& [candidate, inverted] : branch.candidates) {
                        const auto& [path, domain] = candidate;
                        if (candidateIndex++)
                            out << ", ";
                        out << "{\"path\": \"" << jsonEscape(path) << "\"";
                        if (!domain.empty())
                            out << ", \"domain\": \"" << jsonEscape(domain) << "\"";
                        if (inverted)
                            out << ", \"inverted\": " << (*inverted ? "true" : "false");
                        else
                            out << ", \"inversion_ambiguous\": true";
                        out << "}";
                    }
                    out << "]";
                };
                if (auto candidates = usage.mux_branch_ffs.find(output); candidates != usage.mux_branch_ffs.end()) {
                    writeCandidateFFs("input0_candidate_ffs", candidates->second[0]);
                    writeCandidateFFs("input1_candidate_ffs", candidates->second[1]);
                }
                out << "}";
            }
            out << "]";
        }
        if (usage.mux_trace_truncated)
            out << ", \"conditional_mux_trace_truncated\": true";
        out << "}";
        if (++resetIndex < resetUsage.size())
            out << ",";
        out << "\n";
    }
    out << "  ],\n";

    const auto svaIds = includeSvaIds_ ? svaUniqueIds(result_.crossings) : std::vector<std::string>{};
    const ReportIndex index(result_, includeSvaIds_);
    std::unordered_map<std::string, std::string> escapedPaths;
    auto writeSourceLocation = [&](const char* prefix, const std::string& signal) {
        if (!result_.sourceManager)
            return;
        const auto* ff = index.find(signal).first;
        if (!ff || !ff->location.valid())
            return;
        const auto location = ff->location;
        const std::string filename(result_.sourceManager->getFileName(location));
        if (filename.empty())
            return;
        auto [file, inserted] = escapedPaths.try_emplace(filename);
        if (inserted)
            file->second = jsonEscape(commoncli::reportPath(filename));
        out << ", \"" << prefix << "_file\": \"" << file->second << "\"";
        out << ", \"" << prefix << "_line\": " << result_.sourceManager->getLineNumber(location);
        out << ", \"" << prefix << "_column\": " << result_.sourceManager->getColumnNumber(location);
    };
    out << "  \"crossings\": [\n";
    for (size_t i = 0; i < result_.crossings.size(); i++) {
        auto& c = result_.crossings[i];
        out << "    {\"id\": \"" << jsonEscape(c.id) << "\", \"source\": \"" << jsonEscape(c.source_signal)
            << "\", \"dest\": \"" << jsonEscape(c.dest_signal) << "\", \"source_domain\": \""
            << jsonEscape(c.source_domain ? c.source_domain->canonical_name : "") << "\", \"dest_domain\": \""
            << jsonEscape(c.dest_domain ? c.dest_domain->canonical_name : "") << "\", \"source_root_domain\": \""
            << escapedRoot(c.source_domain) << "\", \"dest_root_domain\": \"" << escapedRoot(c.dest_domain) << "\"";

        out << ", \"capture_conditions\": [";
        for (size_t j = 0; j < c.capture_conditions.size(); ++j) {
            if (j)
                out << ", ";
            out << "\"" << jsonEscape(c.capture_conditions[j]) << "\"";
        }
        out << "]";

        // Path field
        out << ", \"path\": [";
        for (size_t j = 0; j < c.path.size(); j++) {
            out << "\"" << jsonEscape(c.path[j]) << "\"";
            if (j + 1 < c.path.size()) out << ", ";
        }
        out << "]";

        // Category, severity, sync_type
        out << ", \"category\": \"" << categoryToString(c.category) << "\"";
        out << ", \"severity\": \"" << severityToString(c.severity) << "\"";
        out << ", \"sync_type\": \"" << syncTypeToString(c.sync_type) << "\"";
        if (c.sync_stages)
            out << ", \"sync_stages\": " << *c.sync_stages;
        writeSourceLocation("source", c.source_signal);
        writeSourceLocation("dest", c.dest_signal);

        // Rule
        out << ", \"rule\": \"" << jsonEscape(c.rule) << "\"";
        if (includeSvaIds_) {
            std::vector<std::string> assertionIds;
            if (auto assertion = svaSyncAssertion(index, c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (auto assertion = svaFifoGrayAssertion(index, c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (auto assertion = svaFifoTransferAssertion(index, c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (auto assertion = svaReqAckAssertion(index, c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (auto assertion = svaReqAckDataAssertion(c, svaIds[i]))
                assertionIds.push_back(assertion->label);
            if (!assertionIds.empty())
                out << ", \"sva_assertion_id\": \"" << assertionIds.front() << "\"";
            if (assertionIds.size() > 1) {
                out << ", \"sva_assertion_ids\": [";
                for (size_t assertionIndex = 0; assertionIndex < assertionIds.size(); ++assertionIndex) {
                    if (assertionIndex)
                        out << ", ";
                    out << "\"" << assertionIds[assertionIndex] << "\"";
                }
                out << "]";
            }
        }

        // Recommendation
        out << ", \"recommendation\": \"" << jsonEscape(c.recommendation) << "\"";
        out << ", \"relationship\": \"" << jsonEscape(relationshipFor(c)) << "\"";
        out << ", \"rationale\": \"" << jsonEscape(c.rationale) << "\"";
        if (c.waiver) {
            const auto& w = *c.waiver;
            out << ", \"waiver\": {\"id\": \"" << jsonEscape(w.id) << "\", \"source\": \""
                << (w.inline_comment ? "inline_comment" : "waiver_file") << "\"";
            if (!w.crossing.empty())
                out << ", \"crossing\": \"" << jsonEscape(w.crossing) << "\"";
            if (!w.pattern.empty())
                out << ", \"pattern\": \"" << jsonEscape(w.pattern) << "\"";
            out << ", \"reason\": \"" << jsonEscape(w.reason) << "\", \"owner\": \"" << jsonEscape(w.owner)
                << "\", \"date\": \"" << jsonEscape(w.date) << "\", \"original_id\": \"" << jsonEscape(w.original_id)
                << "\", \"original_category\": \"" << categoryToString(w.original_category) << "\"}";
        }
        if (c.timing_basis_ns.has_value())
            out << ", \"timing_basis_ns\": " << c.timing_basis_ns.value();
        else
            out << ", \"timing_basis_ns\": null";
        out << ", \"sdc_false_path\": " << (c.sdc_false_path ? "true" : "false");
        if (c.sdc_max_delay_constraint_ns)
            out << ", \"sdc_max_delay_constraint_ns\": " << *c.sdc_max_delay_constraint_ns;
        else
            out << ", \"sdc_max_delay_constraint_ns\": null";
        out << ", \"sdc_max_delay_datapath_only\": " << (c.sdc_max_delay_datapath_only ? "true" : "false");
        out << ", \"sdc_max_delay_ambiguous\": " << (c.sdc_max_delay_ambiguous ? "true" : "false");

        out << "}";
        if (i + 1 < result_.crossings.size()) out << ",";
        out << "\n";
    }
    out << "  ],\n";
    // Waiver-file entries that matched nothing in this run (stale or mistyped).
    out << "  \"unused_waivers\": [";
    for (size_t i = 0; i < result_.unused_waivers.size(); ++i) {
        const auto& w = result_.unused_waivers[i];
        out << (i ? ", " : "") << "{\"waiver_id\": \"" << jsonEscape(w.id) << "\", \"crossing\": \""
            << jsonEscape(w.crossing) << "\", \"pattern\": \"" << jsonEscape(w.pattern) << "\", \"reason\": \""
            << jsonEscape(w.reason) << "\", \"owner\": \"" << jsonEscape(w.owner) << "\"}";
    }
    out << "]\n";
    out << "}\n";
}

bool ReportGenerator::generateHTML(const std::filesystem::path& output_path, const std::string& top_module) const {
    std::ostringstream json;
    writeJSON(json);
    std::string embedded = json.str();
    for (size_t pos = embedded.find("</"); pos != std::string::npos; pos = embedded.find("</", pos + 3))
        embedded.replace(pos, 2, "<\\/");

    std::string title;
    for (char c : top_module.empty() ? std::string("CDC analysis") : top_module) {
        switch (c) {
        case '&':
            title += "&amp;";
            break;
        case '<':
            title += "&lt;";
            break;
        case '>':
            title += "&gt;";
            break;
        case '"':
            title += "&quot;";
            break;
        case '\'':
            title += "&#39;";
            break;
        default:
            title += c;
            break;
        }
    }

    std::string html(CDC_HTML_TEMPLATE);
    auto replaceAll = [&](const std::string& marker, const std::string& value) {
        size_t pos = 0;
        while ((pos = html.find(marker, pos)) != std::string::npos) {
            html.replace(pos, marker.size(), value);
            pos += value.size();
        }
    };
    replaceAll("{{TOP_MODULE}}", title);
    replaceAll("{{JSON_DATA}}", embedded);
    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    out << html;
    return finishWrite(out);
}

bool ReportGenerator::generateSDC(const std::filesystem::path& output_path) const {
    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    out << "# Auto-generated CDC constraints by svlens cdc\n";
    out << "# " << result_.crossings.size() << " crossing(s)\n";
    out << "# No executable timing constraints are emitted. Review CDC structure,\n";
    out << "# cell/pin selectors, clock periods, and physical timing before using suggestions.\n\n";

    for (auto& c : result_.crossings) {
        if (c.category == ViolationCategory::Waived) {
            out << "# WAIVED: " << c.id << " " << c.source_signal << " -> " << c.dest_signal
                << "; a CDC waiver is not a timing exception.\n";
        } else if (c.category == ViolationCategory::Violation) {
            out << "# WARNING: unsynchronized crossing " << c.id << " " << c.source_signal << " -> " << c.dest_signal
                << "; add synchronization before considering timing exceptions.\n";
        } else if (c.sync_type != SyncType::None) {
            const auto period =
                c.dest_domain && c.dest_domain->source ? c.dest_domain->source->period_ns : std::nullopt;
            if (period && std::isfinite(*period) && *period > 0) {
                out << "# REVIEW: set_max_delay " << *period << " -from [get_cells {" << c.source_signal << "}]"
                    << " -to [get_cells {" << c.dest_signal << "}]" << "  ;# SYNCED: " << c.id << "\n";
            } else {
                out << "# REVIEW: SYNCED " << c.id << " " << c.source_signal << " -> " << c.dest_signal
                    << "; destination period unavailable, so no delay is guessed.\n";
            }
        } else {
            out << "# REVIEW: " << c.id << " " << c.source_signal << " -> " << c.dest_signal
                << "; no timing exception is inferred.\n";
        }
    }
    return finishWrite(out);
}

// Sanitize a hierarchical name into a SystemVerilog identifier. Used for
// generated property names (e.g. "VIOLATION-1" -> "VIOLATION_1") where
// every char that is not alphanumeric or underscore is replaced. SV
// identifiers cannot begin with a digit, so a leading-digit result is
// prefixed with '_'.
static std::string svaSanitize(const std::string& s) {
    std::string r;
    r.reserve(s.size() + 1);
    for (char c : s) {
        const bool isAlnum = (c >= 'a' && c <= 'z') ||
                             (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') ||
                             c == '_';
        r.push_back(isAlnum ? c : '_');
    }
    if (!r.empty() && r.front() >= '0' && r.front() <= '9')
        r.insert(r.begin(), '_');
    return r;
}

// Sanitize a hierarchical signal path so it can be embedded inside an SVA
// expression like `$stable(<expr>)`. Strips leading dots that the analyzer
// may emit when a top-module prefix is missing -- a leading-dot expression
// is rejected by SystemVerilog parsers. Returns true via `out` only when
// the resulting path uses characters that are valid in a hierarchical
// reference (alnum, '_', '$', '.', '[', ']'). Anything else (whitespace,
// operators) means we cannot recover a safe reference and the caller
// should skip the runtime property.
static bool svaExpressionSafe(const std::string& s, std::string& out) {
    out.clear();
    size_t i = 0;
    while (i < s.size() && s[i] == '.') ++i; // strip leading dots
    if (i == s.size())
        return false;
    out.assign(s, i, std::string::npos);
    for (char c : out) {
        const bool isAlnum = (c >= 'a' && c <= 'z') ||
                             (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') ||
                             c == '_';
        const bool isPathChar = c == '.' || c == '[' || c == ']' || c == '$';
        if (!isAlnum && !isPathChar)
            return false;
    }
    return true;
}

static const std::string& svaSignalPath(const FFNode& ff) {
    return ff.declared_path.empty() ? ff.hier_path : ff.declared_path;
}

static const std::string& svaResetPath(const ResetSignal& reset) {
    return reset.declared_path.empty() ? reset.hier_path : reset.declared_path;
}

// When a clock edge copies every bit of `stage` (FFNode::copy_conditions),
// as an SVA expression of values sampled at that edge: empty for every edge,
// nullopt when it cannot be stated. An alternative naming a path that is not
// a safe expression is left out, which only narrows when the check applies.
static std::optional<std::string> svaCopyCondition(const FFNode& stage) {
    std::vector<std::string> alternatives;
    for (const auto& levels : stage.copy_conditions) {
        if (levels.empty())
            return std::string{};
        std::string all;
        bool safe = true;
        for (const auto& level : levels) {
            std::string signal;
            safe = svaExpressionSafe(level.path, signal);
            if (!safe)
                break;
            all += (all.empty() ? "" : " && ") + (level.high ? signal : "!" + signal);
        }
        if (safe)
            alternatives.push_back(std::move(all));
    }
    if (alternatives.empty())
        return std::nullopt;
    if (alternatives.size() == 1)
        return alternatives.front();
    std::string any;
    for (const auto& alternative : alternatives)
        any += (any.empty() ? "(" : " || (") + alternative + ")";
    return "(" + any + ")";
}

static std::vector<std::string> svaUniqueIds(const std::vector<CrossingReport>& crossings) {
    std::vector<std::string> names;
    names.reserve(crossings.size());
    std::unordered_set<std::string> used;
    for (const auto& crossing : crossings) {
        const auto base = svaSanitize(crossing.id);
        std::string name = base;
        for (size_t suffix = 2; used.count(name) > 0; ++suffix)
            name = base + "_dup" + std::to_string(suffix);
        used.insert(name);
        names.push_back(std::move(name));
    }
    return names;
}

static std::optional<SvaSyncAssertion> svaSyncAssertion(const ReportIndex& index, const CrossingReport& crossing,
                                                        const std::string& safe_id) {
    if ((crossing.category != ViolationCategory::Info && crossing.category != ViolationCategory::Caution) ||
        !isFlopChainSync(crossing.sync_type) || !crossing.dest_domain || !crossing.dest_domain->source)
        return std::nullopt;

    // The chain's counted length: sync_stages, or the length a two_ff or
    // three_ff label implies when no count was recorded.
    const int defaultStages = crossing.sync_type == SyncType::TwoFF     ? 2
                              : crossing.sync_type == SyncType::ThreeFF ? 3
                                                                        : 0;
    const size_t stageCount = static_cast<size_t>(std::max(crossing.sync_stages.value_or(defaultStages), 0));
    if (stageCount < 2)
        return std::nullopt;
    SvaSyncAssertion assertion;

    const auto* first = index.unique(crossing.dest_signal);
    if (!first || first->domain != crossing.dest_domain || first->declared_path.empty() ||
        !svaExpressionSafe(first->clock_path, assertion.clock))
        return std::nullopt;

    // The assertion covers the counted chain up to the first stage it cannot
    // state as a transfer: one that is not a pure capture (an enable, logic
    // on the data, a later write overriding part of the copy), one whose
    // copy depends on a condition svlens cannot state (a case item, a
    // multi-bit or compound condition), a width change, a fan-out, an
    // unnamed or unsafe path, or a loop back (a self-shift register's own
    // edge, a ring). A synchronous reset or clear is stated: the transfer is
    // checked on the edges where it is inactive (the antecedent), as the
    // asynchronous reset disables the check. The stages before it still
    // transfer, so they keep their check; fewer than two stages is none. The
    // label always names the chain's length, so the id suffix never
    // contradicts sync_stages; generateSVA() says in a comment when fewer
    // stages are asserted.
    std::vector<std::string> resetConditions;
    std::vector<std::string> copyConditions;
    const FFNode* prior = first;
    std::vector<const FFNode*> stages{first};
    while (stages.size() < stageCount) {
        const FFNode* next = index.successor(prior);
        if (!next || std::find(stages.begin(), stages.end(), next) != stages.end() || next->declared_path.empty() ||
            next->width <= 0 || prior->width != next->width || !next->plain_capture)
            break;
        const auto copies = svaCopyCondition(*next);
        std::string priorExpr;
        std::string nextExpr;
        std::string reset;
        if (!copies || !svaExpressionSafe(svaSignalPath(*prior), priorExpr) ||
            !svaExpressionSafe(svaSignalPath(*next), nextExpr) ||
            (next->reset && !svaExpressionSafe(svaResetPath(*next->reset), reset)))
            break;
        assertion.stage_pairs.emplace_back(std::move(priorExpr), std::move(nextExpr));
        if (!copies->empty() &&
            std::find(copyConditions.begin(), copyConditions.end(), *copies) == copyConditions.end())
            copyConditions.push_back(*copies);
        if (next->reset) {
            const std::string active = next->reset->polarity == ResetSignal::Polarity::ActiveLow ? "!" + reset : reset;
            if (std::find(resetConditions.begin(), resetConditions.end(), active) == resetConditions.end())
                resetConditions.push_back(active);
        }
        stages.push_back(next);
        prior = next;
    }
    if (stages.size() < 2)
        return std::nullopt;
    assertion.chain_stages = stageCount;
    assertion.label = "cdc_" + safe_id + "_" + std::to_string(stageCount) + "ff";
    for (size_t i = 0; i < resetConditions.size(); ++i) {
        if (i)
            assertion.disable_condition += " || ";
        assertion.disable_condition += resetConditions[i];
    }
    for (size_t i = 0; i < copyConditions.size(); ++i) {
        if (i)
            assertion.antecedent += " && ";
        assertion.antecedent += copyConditions[i];
    }
    return assertion;
}

static std::optional<SvaFifoGrayAssertion>
svaFifoGrayAssertion(const ReportIndex& index, const CrossingReport& crossing, const std::string& safe_id) {
    if ((crossing.category != ViolationCategory::Info && crossing.category != ViolationCategory::Caution) ||
        crossing.sync_type == SyncType::None || !crossing.source_domain || !crossing.source_domain->source)
        return std::nullopt;

    const auto* source = index.unique(crossing.source_signal);
    if (!source || source->domain != crossing.source_domain || source->primitive_name != "prim_fifo_async" ||
        source->width < 2 || !source->reset || !source->reset->is_async ||
        source->reset->polarity != ResetSignal::Polarity::ActiveLow)
        return std::nullopt;

    const auto dot = source->hier_path.rfind('.');
    if (dot == std::string::npos)
        return std::nullopt;
    const auto leaf = source->hier_path.substr(dot + 1);
    const auto fifoPrefix = source->hier_path.substr(0, dot);
    const auto& emittedSource = svaSignalPath(*source);
    const auto emittedDot = emittedSource.rfind('.');
    if (emittedDot == std::string::npos)
        return std::nullopt;
    const auto emittedPrefix = emittedSource.substr(0, emittedDot);
    std::string syncPrefix;
    std::string expectedReset;
    std::string expectedClock;
    if (leaf == "fifo_wptr_gray_q") {
        syncPrefix = fifoPrefix + ".sync_wptr.";
        expectedReset = ".rst_wr_ni";
        expectedClock = emittedPrefix + ".clk_wr_i";
    } else if (leaf == "fifo_rptr_gray_q") {
        syncPrefix = fifoPrefix + ".sync_rptr.";
        expectedReset = ".rst_rd_ni";
        expectedClock = emittedPrefix + ".clk_rd_i";
    } else {
        return std::nullopt;
    }
    if (!crossing.dest_signal.starts_with(syncPrefix) || !source->reset->hier_path.ends_with(expectedReset))
        return std::nullopt;

    SvaFifoGrayAssertion assertion;
    assertion.label = "cdc_" + safe_id + "_fifo_gray";
    if (!svaExpressionSafe(expectedClock, assertion.clock) ||
        !svaExpressionSafe(svaResetPath(*source->reset), assertion.reset) ||
        !svaExpressionSafe(emittedSource, assertion.signal))
        return std::nullopt;
    return assertion;
}

static std::optional<SvaFifoTransferAssertion>
svaFifoTransferAssertion(const ReportIndex& index, const CrossingReport& crossing, const std::string& safe_id) {
    if (!crossing.fifo_transfer_contract)
        return std::nullopt;
    const auto gray = svaFifoGrayAssertion(index, crossing, safe_id);
    if (!gray)
        return std::nullopt;
    const auto& contract = *crossing.fifo_transfer_contract;
    const auto expectedPointer =
        contract.instance_path + (contract.write_pointer ? ".fifo_wptr_gray_q" : ".fifo_rptr_gray_q");
    if (contract.instance_path.empty() || crossing.source_signal != expectedPointer)
        return std::nullopt;

    SvaFifoTransferAssertion assertion;
    assertion.label = "cdc_" + safe_id + "_fifo_no_step";
    assertion.clock = gray->clock;
    assertion.reset = gray->reset;
    assertion.pointer = gray->signal;
    const auto emittedDot = gray->signal.rfind('.');
    if (emittedDot == std::string::npos)
        return std::nullopt;
    const auto emittedPrefix = gray->signal.substr(0, emittedDot);
    if (!svaExpressionSafe(emittedPrefix + (contract.write_pointer ? ".wvalid_i" : ".rvalid_o"), assertion.valid) ||
        !svaExpressionSafe(emittedPrefix + (contract.write_pointer ? ".wready_o" : ".rready_i"), assertion.ready))
        return std::nullopt;
    return assertion;
}

static std::optional<SvaReqAckAssertion> svaReqAckAssertion(const ReportIndex& index, const CrossingReport& crossing,
                                                            const std::string& safe_id) {
    if ((crossing.category != ViolationCategory::Info && crossing.category != ViolationCategory::Caution) ||
        crossing.sync_type != SyncType::Handshake || !crossing.source_domain || !crossing.dest_domain ||
        !crossing.dest_domain->source)
        return std::nullopt;

    const auto* source = index.unique(crossing.source_signal);
    const auto* dest = index.unique(crossing.dest_signal);
    if (!source || !dest || source->domain != crossing.source_domain || dest->domain != crossing.dest_domain ||
        source->primitive_name != "prim_sync_reqack" || source->width != 1 || dest->width != 1 || !source->reset ||
        !dest->reset || !source->reset->is_async || !dest->reset->is_async ||
        source->reset->polarity != ResetSignal::Polarity::ActiveLow ||
        dest->reset->polarity != ResetSignal::Polarity::ActiveLow)
        return std::nullopt;

    constexpr std::string_view sourceLeaf = ".src_req_q";
    if (!source->hier_path.ends_with(sourceLeaf))
        return std::nullopt;
    const auto prefix = source->hier_path.substr(0, source->hier_path.size() - sourceLeaf.size());
    const auto& emittedSource = svaSignalPath(*source);
    if (!emittedSource.ends_with(sourceLeaf))
        return std::nullopt;
    const auto emittedPrefix = emittedSource.substr(0, emittedSource.size() - sourceLeaf.size());
    if (source->reset->hier_path != prefix + ".rst_src_ni" ||
        !dest->hier_path.starts_with(prefix + ".req_sync.u_sync_1.") || !dest->reset->hier_path.ends_with(".rst_ni"))
        return std::nullopt;

    auto hasAlias = [&](const std::string& from, const std::string& to) {
        const auto it = index.clocks.directed_aliases.find(from);
        return it != index.clocks.directed_aliases.end() &&
               std::find(it->second.begin(), it->second.end(), to) != it->second.end();
    };
    const auto firstReset = prefix + ".req_sync.rst_ni";
    if (!hasAlias(prefix + ".rst_dst_ni", firstReset) || !hasAlias(firstReset, dest->reset->hier_path))
        return std::nullopt;

    SvaReqAckAssertion assertion;
    assertion.label = "cdc_" + safe_id + "_ack_requires_req";
    if (!svaExpressionSafe(emittedPrefix + ".clk_dst_i", assertion.clock) ||
        !svaExpressionSafe(emittedPrefix + ".rst_dst_ni", assertion.reset) ||
        !svaExpressionSafe(emittedPrefix + ".dst_req_o", assertion.request) ||
        !svaExpressionSafe(emittedPrefix + ".dst_ack_i", assertion.acknowledgment))
        return std::nullopt;
    return assertion;
}

static std::optional<SvaReqAckDataAssertion> svaReqAckDataAssertion(const CrossingReport& crossing,
                                                                    const std::string& safe_id) {
    if (crossing.category != ViolationCategory::Caution || crossing.sync_type != SyncType::Handshake ||
        crossing.rule != "Ac_cdc01" || !crossing.reqack_data_contract || !crossing.source_domain ||
        !crossing.dest_domain || crossing.source_domain->isSameDomain(*crossing.dest_domain))
        return std::nullopt;
    const auto& contract = *crossing.reqack_data_contract;
    if (contract.instance_path.empty() || contract.width == 0)
        return std::nullopt;
    const auto& prefix = contract.instance_path;
    if (contract.src_to_dst) {
        if (crossing.source_signal != prefix + ".src_req_i" || crossing.dest_signal != prefix + ".dst_req_o")
            return std::nullopt;
    } else if (crossing.source_signal != prefix + ".dst_ack_i" || crossing.dest_signal != prefix + ".src_ack_o") {
        return std::nullopt;
    }

    SvaReqAckDataAssertion assertion;
    assertion.src_to_dst = contract.src_to_dst;
    assertion.label = "cdc_" + safe_id + (contract.src_to_dst ? "_data_hold_src2dst" : "_data_hold_dst2src");
    if (!svaExpressionSafe(prefix + ".clk_src_i", assertion.clock) ||
        !svaExpressionSafe(prefix + ".rst_src_ni", assertion.reset) ||
        !svaExpressionSafe(prefix + ".src_req_i", assertion.request) ||
        !svaExpressionSafe(prefix + ".src_ack_o", assertion.acknowledgment) ||
        !svaExpressionSafe(prefix + (contract.src_to_dst ? ".data_i" : ".data_o"), assertion.data))
        return std::nullopt;
    return assertion;
}

bool ReportGenerator::generateSVA(const std::filesystem::path& output_path,
                                  const std::string& top_module) const {
    std::ofstream out(output_path);
    if (!out.is_open() || out.fail())
        return false;
    out << "// =====================================================================\n";
    out << "// svlens CDC analysis -- auto-generated SVA file\n";
    if (!top_module.empty())
        out << "// Top:        " << top_module << "\n";
    out << "// Crossings:  " << result_.crossings.size() << "\n";
    out << "// Note: flop-chain (_<N>ff) assertions check sampled stage transfer only;\n";
    out << "//       N is the chain's sync_stages. Where a stage cannot be stated as a\n";
    out << "//       plain transfer, the stages before it are checked, as the comment\n";
    out << "//       above that assertion says. Stages with a synchronous reset or\n";
    out << "//       clear are checked on clock edges where it is inactive (the\n";
    out << "//       antecedent before |=>).\n";
    out << "//       prim_fifo_async Gray assertions check pointer encoding only.\n";
    out << "//       prim_fifo_async transfer assertions check pointer hold without a transfer.\n";
    out << "//       prim_sync_reqack ACK assertions check an integration contract.\n";
    out << "//       prim_sync_reqack_data hold assertions check caller data stability.\n";
    out << "//       They do not prove metastability resolution or CDC safety.\n";
    out << "//       Bind scope and hierarchical references must be reviewed.\n";
    out << "// =====================================================================\n\n";
    out << "module svlens_cdc_assertions;\n\n";

    const auto ids = svaUniqueIds(result_.crossings);
    const ReportIndex index(result_, true);
    for (size_t i = 0; i < result_.crossings.size(); ++i) {
        const auto& c = result_.crossings[i];
        const auto& id_safe = ids[i];
        const char* category = categoryToString(c.category);
        const char* severity = severityToString(c.severity);
        const char* sync_type = syncTypeToString(c.sync_type);
        const std::string& src_clk = (c.source_domain && c.source_domain->source)
            ? c.source_domain->source->name : std::string("<unknown>");
        const std::string& dst_clk = (c.dest_domain && c.dest_domain->source)
            ? c.dest_domain->source->name : std::string("<unknown>");

        out << "// ----------------------------------------------------------------\n";
        out << "// Crossing  : " << c.id << "\n";
        out << "// Category  : " << category << "\n";
        out << "// Severity  : " << severity << "\n";
        out << "// Rule      : " << (c.rule.empty() ? std::string("-") : c.rule) << "\n";
        out << "// Source    : " << c.source_signal << "  (" << src_clk << ")\n";
        out << "// Dest      : " << c.dest_signal   << "  (" << dst_clk << ")\n";
        out << "// Sync type : " << sync_type << "\n";
        if (c.waiver)
            out << "// Waiver    : " << waiverSummary(*c.waiver) << "\n";
        if (!c.rationale.empty())
            out << "// Rationale : " << c.rationale << "\n";
        out << "// ----------------------------------------------------------------\n";

        if (c.category == ViolationCategory::Violation && c.sync_type == SyncType::None) {
            // Unsynchronized crossing: emit a cover property documenting the
            // glitch surface. Cover (not assert) so simulation does not
            // false-fail on legitimate async toggling -- the cover hits when
            // the source signal toggles within a single dst_clk window.
            //
            // The expression body must be a valid SV hierarchical reference;
            // svaExpressionSafe strips leading dots and rejects paths with
            // operator-class characters. When unsafe, fall through to a
            // doc-only block so the report stays parseable.
            std::string src_expr;
            std::string dst_clk_expr;
            const auto* destFF = index.unique(c.dest_signal);
            const auto* sourceFF = index.find(c.source_signal).last;
            const auto& sourcePath = sourceFF ? svaSignalPath(*sourceFF) : c.source_signal;
            if (destFF && destFF->domain == c.dest_domain && !destFF->declared_path.empty() &&
                (!sourceFF || !sourceFF->declared_path.empty()) && svaExpressionSafe(sourcePath, src_expr) &&
                svaExpressionSafe(destFF->clock_path, dst_clk_expr)) {
                out << "property cdc_" << id_safe << "_src_toggle;\n";
                out << "    @(posedge " << dst_clk_expr << ") " << "!$stable(" << src_expr << ");\n";
                out << "endproperty\n";
                out << "cdc_" << id_safe << "_cover_toggle: cover property (cdc_"
                    << id_safe << "_src_toggle);\n";
            } else {
                out << "// Source path or destination FF clock is unresolved for SVA;\n";
                out << "// cover property skipped. Triage via the JSON report.\n";
            }
        } else {
            const auto stageAssertion = svaSyncAssertion(index, c, id_safe);
            const auto fifoAssertion = svaFifoGrayAssertion(index, c, id_safe);
            const auto fifoTransferAssertion = svaFifoTransferAssertion(index, c, id_safe);
            const auto reqAckAssertion = svaReqAckAssertion(index, c, id_safe);
            const auto dataHoldAssertion = svaReqAckDataAssertion(c, id_safe);
            if (stageAssertion) {
                const size_t asserted = stageAssertion->stage_pairs.size() + 1;
                if (asserted < stageAssertion->chain_stages)
                    out << "// Checks stages 1-" << asserted << " of this " << stageAssertion->chain_stages
                        << "-stage chain: stage " << asserted + 1
                        << " cannot be stated as a plain transfer (an enable, logic on the data, a condition "
                           "svlens cannot state, a width change, fan-out or an unnamed path).\n";
                out << "property p_" << stageAssertion->label << ";\n";
                out << "    @(posedge " << stageAssertion->clock << ")";
                if (!stageAssertion->disable_condition.empty())
                    out << " disable iff (" << stageAssertion->disable_condition << ")";
                out << "\n        " << (stageAssertion->antecedent.empty() ? "1'b1" : stageAssertion->antecedent)
                    << " |=> (";
                for (size_t stage = 0; stage < stageAssertion->stage_pairs.size(); ++stage) {
                    if (stage)
                        out << " && ";
                    const auto& [prior, current] = stageAssertion->stage_pairs[stage];
                    out << current << " == $past(" << prior << ")";
                }
                out << ");\nendproperty\n";
                out << stageAssertion->label << ": assert property (p_" << stageAssertion->label << ");\n";
            }
            if (fifoAssertion) {
                out << "// Mirrors prim_fifo_async GrayWptr_A / GrayRptr_A; not a CDC safety proof.\n";
                out << "property p_" << fifoAssertion->label << ";\n";
                out << "    @(posedge " << fifoAssertion->clock << ") disable iff ((!" << fifoAssertion->reset
                    << ") !== '0)\n";
                out << "        $countones(" << fifoAssertion->signal << " ^ $past(" << fifoAssertion->signal
                    << ")) <= 1;\nendproperty\n";
                out << fifoAssertion->label << ": assert property (p_" << fifoAssertion->label << ");\n";
            }
            if (fifoTransferAssertion) {
                out << "// Checks pointer hold without an accepted FIFO transfer; not a CDC safety proof.\n";
                out << "property p_" << fifoTransferAssertion->label << ";\n";
                out << "    @(posedge " << fifoTransferAssertion->clock << ") disable iff ((!"
                    << fifoTransferAssertion->reset << ") !== '0)\n";
                out << "        !(" << fifoTransferAssertion->valid << " && " << fifoTransferAssertion->ready
                    << ") |=> $stable(" << fifoTransferAssertion->pointer << ");\nendproperty\n";
                out << fifoTransferAssertion->label << ": assert property (p_" << fifoTransferAssertion->label
                    << ");\n";
            }
            if (reqAckAssertion) {
                out << "// Mirrors prim_sync_reqack SyncReqAckAckNeedsReq; not a liveness or CDC safety proof.\n";
                out << "property p_" << reqAckAssertion->label << ";\n";
                out << "    @(posedge " << reqAckAssertion->clock << ") disable iff ((!" << reqAckAssertion->reset
                    << ") !== '0)\n";
                out << "        " << reqAckAssertion->acknowledgment << " |-> " << reqAckAssertion->request
                    << ";\nendproperty\n";
                out << reqAckAssertion->label << ": assert property (p_" << reqAckAssertion->label << ");\n";
            }
            if (dataHoldAssertion) {
                out << "// Mirrors prim_sync_reqack_data's caller hold contract; not a CDC safety proof.\n";
                out << "property p_" << dataHoldAssertion->label << ";\n";
                out << "    @(posedge " << dataHoldAssertion->clock << ") disable iff ((!" << dataHoldAssertion->reset
                    << ") !== '0)\n";
                if (dataHoldAssertion->src_to_dst) {
                    out << "        !$stable(" << dataHoldAssertion->data << ") |-> (!" << dataHoldAssertion->request
                        << " || (" << dataHoldAssertion->request << " && " << dataHoldAssertion->acknowledgment
                        << "));\n";
                } else {
                    out << "        " << dataHoldAssertion->request << " && " << dataHoldAssertion->acknowledgment
                        << " |-> ($past(" << dataHoldAssertion->data << ", 2) == " << dataHoldAssertion->data
                        << " && $stable(" << dataHoldAssertion->data << ")[*2]);\n";
                }
                out << "endproperty\n";
                out << dataHoldAssertion->label << ": assert property (p_" << dataHoldAssertion->label << ");\n";
            }
            if (!stageAssertion && !fifoAssertion && !fifoTransferAssertion && !reqAckAssertion && !dataHoldAssertion) {
                if (c.sync_type != SyncType::None) {
                    // A mux_sync capture is recognized from its enable; the data hold it relies on is not checked.
                    if (c.category == ViolationCategory::Info && c.sync_type == SyncType::MuxSync)
                        out << "// Recognized mux_sync capture under a synchronized enable; the data hold until "
                               "that enable is seen is not checked; no safe generic assertion for this record.\n";
                    else if (c.category == ViolationCategory::Info)
                        out << "// Verified " << sync_type
                            << " synchronizer; no safe generic assertion for this record.\n";
                    else
                        out << "// Review " << sync_type
                            << " pattern; synchronization is not verified for this record.\n";
                } else {
                    out << "// CAUTION/CONVENTION class — review manually.\n";
                }
            }
        }
        out << "\n";
    }
    out << "endmodule\n";
    return true;
}

bool ReportGenerator::generateDOT(const std::filesystem::path& output_path) const {
    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    out << "// Edge styles: red bold \"CDC\" = unsynchronized crossing (VIOLATION, or a cross-domain\n";
    out << "// edge with no crossing record); orange dashed = CAUTION/CONVENTION (review);\n";
    out << "// green = recognized synchronizer (INFO); gray dotted = waived.\n";
    out << "digraph CDC {\n";
    out << "  rankdir=LR;\n";
    out << "  node [shape=box, style=filled];\n\n";

    // Assign colors to domains
    static const char* palette[] = {
        "\"#A3CEF1\"", "\"#E8D5B7\"", "\"#B5EAD7\"", "\"#FFD6E0\"",
        "\"#C3B1E1\"", "\"#FFEAA7\"", "\"#DFE6E9\"", "\"#FAB1A0\""
    };
    constexpr int palette_size = 8;

    std::unordered_map<std::string, int> domain_color_idx;
    int color_counter = 0;
    for (auto& d : result_.clock_db.domains) {
        domain_color_idx[d->canonical_name] = color_counter % palette_size;
        color_counter++;
    }

    // Sanitize node name for DOT (replace dots with underscores)
    auto sanitize = [](const std::string& s) -> std::string {
        std::string out;
        for (char c : s) {
            out += (c == '.' || c == '[' || c == ']') ? '_' : c;
        }
        return out;
    };

    // Escape strings for DOT label="..." values
    auto dotEscape = [](const std::string& s) -> std::string {
        std::string out;
        for (char c : s) {
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else out += c;
        }
        return out;
    };

    // Emit FF nodes
    for (auto& ff : result_.ff_nodes) {
        std::string node_id = sanitize(ff->hier_path);
        std::string color = "\"#DFE6E9\""; // default grey
        if (ff->domain) {
            auto it = domain_color_idx.find(ff->domain->canonical_name);
            if (it != domain_color_idx.end()) {
                color = palette[it->second];
            }
        }
        out << "  " << node_id << " [label=\"" << dotEscape(ff->hier_path) << "\"";
        out << ", fillcolor=" << color;
        if (ff->domain)
            out << ", tooltip=\"domain: " << dotEscape(ff->domain->canonical_name) << "\"";
        out << "];\n";
    }

    out << "\n";

    // Crossing records keyed by "source\ndest" decide the edge style.
    std::unordered_map<std::string, const CrossingReport*> crossingByEdge;
    for (const auto& crossing : result_.crossings) {
        const auto key = crossing.source_signal + "\n" + crossing.dest_signal;
        auto [it, inserted] = crossingByEdge.emplace(key, &crossing);
        // Keep the most severe record when several share an edge.
        if (!inserted && crossing.category == ViolationCategory::Violation)
            it->second = &crossing;
    }

    // Emit edges
    for (auto& edge : result_.edges) {
        if (!edge.source || !edge.dest) continue;
        std::string src_id = sanitize(edge.source->hier_path);
        std::string dst_id = sanitize(edge.dest->hier_path);

        bool is_crossing = false;
        if (edge.source->domain && edge.dest->domain) {
            is_crossing = !edge.source->domain->isSameDomain(*edge.dest->domain);
        }
        const auto record = crossingByEdge.find(edge.source->hier_path + "\n" + edge.dest->hier_path);
        const CrossingReport* crossing = record == crossingByEdge.end() ? nullptr : record->second;

        out << "  " << src_id << " -> " << dst_id;
        if (crossing) {
            switch (crossing->category) {
            case ViolationCategory::Violation:
                out << " [color=red, penwidth=2.0, label=\"" << dotEscape("CDC") << "\"]";
                break;
            case ViolationCategory::Caution:
            case ViolationCategory::Convention:
                out << " [color=orange, style=dashed, label=\"" << dotEscape(crossing->id) << "\"]";
                break;
            case ViolationCategory::Info:
                out << " [color=darkgreen, label=\""
                    << dotEscape(crossing->sync_type == SyncType::None
                                     ? std::string("synchronized")
                                     : std::string("sync: ") + syncTypeToString(crossing->sync_type))
                    << "\"]";
                break;
            case ViolationCategory::Waived:
                out << " [color=gray50, style=dotted, label=\"" << dotEscape("waived") << "\"]";
                break;
            }
        } else if (is_crossing) {
            // No classification means no evidence of synchronization.
            out << " [color=red, penwidth=2.0, label=\"" << dotEscape("CDC") << "\"]";
        }
        out << ";\n";
    }

    out << "}\n";
    return finishWrite(out);
}

bool ReportGenerator::generateWaiverTemplate(const std::filesystem::path& output_path, bool includeCautions) const {
    std::ofstream out(output_path);
    if (!out.is_open())
        return false;
    out << "# svlens cdc waiver template: one entry per open finding.\n";
    out << "# Fill in 'reason' (required; entries with an empty reason are rejected),\n";
    out << "# delete entries you do not intend to waive, then pass the file with --waiver.\n";
    out << "waivers:\n";
    int waiver_num = 0;
    for (auto& c : result_.crossings) {
        const bool open =
            c.category == ViolationCategory::Violation || (includeCautions && c.category == ViolationCategory::Caution);
        if (!open)
            continue;
        waiver_num++;
        char id_buf[24];
        snprintf(id_buf, sizeof(id_buf), "WAIVE-%03d", waiver_num);
        out << "  - id: " << id_buf << "  # " << c.id << (c.rule.empty() ? "" : " " + c.rule) << "\n";
        out << "    crossing: \"" << c.source_signal << " -> " << c.dest_signal << "\"\n";
        out << "    reason: \"\"\n";
        out << "    owner: \"\"\n";
        out << "    date: \"\"\n";
    }
    if (waiver_num == 0)
        out << "  []\n";
    return finishWrite(out);
}

} // namespace sv_cdccheck
