#pragma once

#include "sv-cdccheck/types.h"
#include <string>
#include <filesystem>
#include <ostream>

namespace sv_cdccheck {

// cdc_report.json "version"; docs/schema/cdc_report.md lists what each one changed.
inline constexpr const char* kCdcReportVersion = "1.0";

/// Pass 6: Report generation
class ReportGenerator {
public:
    explicit ReportGenerator(const AnalysisResult& result, bool includeSvaIds = false);

    // Each generator returns false when the file cannot be opened or written.
    bool generateMarkdown(const std::filesystem::path& output_path) const;
    bool generateJSON(const std::filesystem::path& output_path) const;
    bool generateHTML(const std::filesystem::path& output_path, const std::string& top_module = "") const;
    /// Unsynchronized crossings are drawn as red "CDC" edges; synchronized and
    /// waived crossings get their own styles (see the legend in the file).
    bool generateDOT(const std::filesystem::path& output_path) const;
    bool generateSDC(const std::filesystem::path& output_path) const;
    /// One entry per VIOLATION (and per CAUTION when includeCautions, i.e.
    /// --strict). Entries carry an empty reason, which the waiver loader
    /// rejects, so the template cannot waive anything until it is reviewed.
    bool generateWaiverTemplate(const std::filesystem::path& output_path, bool includeCautions = false) const;

    /// Emit SystemVerilog Assertions (SVA) for each crossing in the report.
    /// VIOLATION crossings produce a `cover property` when the source path is
    /// safe. Recognized flop chains (two_ff/three_ff/n_ff) with unambiguous stage paths produce
    /// assertions checking stage-to-stage sampled transfer. Verified
    /// prim_fifo_async Gray pointers can also emit a source-clock encoding
    /// assertion. A verified prim_sync_reqack request path can emit the
    /// primitive's destination ACK-requires-REQ integration assertion;
    /// generic handshake/FIFO protocol patterns remain documentation-only.
    /// The emitted assertion module uses AST-declared hierarchical paths and
    /// can be compiled alongside the analyzed design top. Users must still
    /// review simulation binding scope and temporal assumptions. See
    /// docs/schema/cdc_report.md for field semantics.
    ///
    /// Returns true on success, false when the output stream cannot be
    /// opened (e.g. permission denied). The cdc runner creates the parent
    /// directory first and reports a failed write as an error (exit 255),
    /// like any other requested report.
    [[nodiscard]] bool generateSVA(const std::filesystem::path& output_path,
                                   const std::string& top_module = "") const;

    /// RFC 8259 JSON string escaping
    static std::string jsonEscape(const std::string& s);

    /// Clock relationship reported for a crossing; never empty. Records from
    /// single-clock rules (e.g. Ac_cdc05) report "not_applicable".
    std::string relationshipFor(const CrossingReport& crossing) const;

    /// Stable string for a SyncType ("two_ff", "sync_cell", ...)
    static const char* syncTypeName(SyncType type);

private:
    const AnalysisResult& result_;
    bool includeSvaIds_ = false;
    void writeJSON(std::ostream& out) const;
};

} // namespace sv_cdccheck
