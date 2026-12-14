#include "CdcRunnerUtils.h"
#include "cdc/clock_rules.h"
#include "cdc/reset_rules.h"
#include "cdc/setup_checks.h"
#include "CommonCli.h"
#include "InlineWaiver.h"

#include "sv-cdccheck/ast_utils.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/sdc_parser.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/crossing_detector.h"
#include "sv-cdccheck/sync_verifier.h"
#include "sv-cdccheck/report_generator.h"
#include "sv-cdccheck/waiver.h"
#include "sv-cdccheck/clock_yaml_parser.h"

#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/ParameterSymbols.h>
#include <slang/ast/symbols/PortSymbols.h>
#include <slang/ast/types/Type.h>
#include <slang/ast/Expression.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include <yaml-cpp/yaml.h>

namespace fs = std::filesystem;

namespace cdccli {

namespace {

// Built-in defaults for the safe-cell registry. Extended with the
// user-supplied --sync-cell / --glitch-free-mux-cell entries and any
// names from --cdc-config <yaml>.
const std::unordered_set<std::string>& defaultSafeMuxCells() {
    static const std::unordered_set<std::string> kCells = {
        "BUFGCTRL",            // Xilinx 7-series glitch-free clock mux
        "BUFGMUX",             // Xilinx Spartan-style mux
        "ICG_MUX",             // generic ASIC ICG-based mux primitive
        "prim_clock_mux2",     // OpenTitan prim
        "pulp_clock_mux2",     // pulp-platform prim
        "pulp_clock_inverter"
    };
    return kCells;
}

const std::unordered_set<std::string>& defaultSafeSyncCells() {
    static const std::unordered_set<std::string> kCells = {
        "prim_flop_2sync",     // OpenTitan prim
        "prim_pulse_sync",
        "sync",                // pulp-platform common_cells
        "sync_2ff",            // generic 2-flop synchroniser
        "sync_3ff"
    };
    return kCells;
}

std::optional<sv_cdccheck::ReqAckDataContract>
reqAckDataContract(const slang::ast::InstanceSymbol& child, const std::string& path,
                   const std::unordered_set<std::string>& connectedPorts) {
    auto parameterValue = [&](std::string_view name) -> std::optional<uint64_t> {
        for (const auto* parameter : child.body.getParameters()) {
            if (!parameter || parameter->symbol.name != name ||
                parameter->symbol.kind != slang::ast::SymbolKind::Parameter)
                continue;
            const auto& value = parameter->symbol.as<slang::ast::ParameterSymbol>().getValue();
            if (!value.isInteger() || value.hasUnknown())
                return std::nullopt;
            return value.integer().as<uint64_t>();
        }
        return std::nullopt;
    };
    const auto width = parameterValue("Width");
    const auto direction = parameterValue("DataSrc2Dst");
    const auto dataReg = parameterValue("DataReg");
    const auto reqStability = parameterValue("EnReqStabA");
    if (!width || *width == 0 || *width > std::numeric_limits<uint32_t>::max() || !direction || *direction > 1 ||
        !dataReg || *dataReg != 0 || !reqStability || *reqStability > 1)
        return std::nullopt;

    auto hasPort = [&](std::string_view name, slang::ast::ArgumentDirection expected, uint64_t expectedWidth) {
        const auto* symbol = child.body.findPort(name);
        if (!symbol || symbol->kind != slang::ast::SymbolKind::Port || !connectedPorts.contains(std::string(name)))
            return false;
        const auto& port = symbol->as<slang::ast::PortSymbol>();
        return port.direction == expected && port.getType().isIntegral() &&
               port.getType().getBitWidth() == expectedWidth;
    };
    using Direction = slang::ast::ArgumentDirection;
    if (!hasPort("clk_src_i", Direction::In, 1) || !hasPort("rst_src_ni", Direction::In, 1) ||
        !hasPort("clk_dst_i", Direction::In, 1) || !hasPort("rst_dst_ni", Direction::In, 1) ||
        !hasPort("src_req_i", Direction::In, 1) || !hasPort("src_ack_o", Direction::Out, 1) ||
        !hasPort("dst_req_o", Direction::Out, 1) || !hasPort("dst_ack_i", Direction::In, 1) ||
        !hasPort("data_i", Direction::In, *width) || !hasPort("data_o", Direction::Out, *width))
        return std::nullopt;
    return sv_cdccheck::ReqAckDataContract{path, *direction == 1, static_cast<uint32_t>(*width)};
}

void appendNamedReqackReviews(const slang::ast::Scope& scope, const std::string& parentPath,
                              const sv_cdccheck::ClockDatabase& clocks,
                              std::vector<sv_cdccheck::CrossingReport>& crossings, int& sequence) {
    for (const auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            const auto& child = member.as<slang::ast::InstanceSymbol>();
            const std::string path = parentPath + "." + std::string(child.name);
            if (child.getDefinition().name == "prim_sync_reqack_data") {
                std::unordered_set<std::string> ports;
                std::unordered_set<std::string> connectedPorts;
                for (const auto* connection : child.getPortConnections()) {
                    if (connection) {
                        ports.insert(std::string(connection->port.name));
                        const auto* expression = connection->getExpression();
                        if (expression && expression->kind != slang::ast::ExpressionKind::EmptyArgument)
                            connectedPorts.insert(std::string(connection->port.name));
                    }
                }
                const bool signature = ports.contains("clk_src_i") && ports.contains("clk_dst_i") &&
                                       ports.contains("src_req_i") && ports.contains("src_ack_o") &&
                                       ports.contains("dst_req_o") && ports.contains("dst_ack_i");
                auto* srcDomain = clocks.domainForSignal(path + ".clk_src_i");
                auto* dstDomain = clocks.domainForSignal(path + ".clk_dst_i");
                if (signature && srcDomain && dstDomain && !srcDomain->isSameDomain(*dstDomain)) {
                    const auto dataContract = reqAckDataContract(child, path, connectedPorts);
                    auto append = [&](sv_cdccheck::ClockDomain* from, sv_cdccheck::ClockDomain* to,
                                      const char* sourcePort, const char* destPort) {
                        sv_cdccheck::CrossingReport report;
                        report.id = "CAUTION-REQACK-" + std::to_string(++sequence);
                        report.category = sv_cdccheck::ViolationCategory::Caution;
                        report.severity = sv_cdccheck::Severity::Medium;
                        report.source_signal = path + "." + sourcePort;
                        report.dest_signal = path + "." + destPort;
                        report.source_domain = from;
                        report.dest_domain = to;
                        report.sync_type = sv_cdccheck::SyncType::Handshake;
                        report.rule = "Ac_cdc01";
                        report.recommendation =
                            "Review named prim_sync_reqack_data clock boundary; "
                            "port signature is recognized but internal synchronization is not verified";
                        report.rationale = "A two-clock req/ack primitive has source and destination "
                                           "clock ports in different domains; this is an integration review item.";
                        if (dataContract &&
                            ((dataContract->src_to_dst && std::string_view(sourcePort) == "src_req_i") ||
                             (!dataContract->src_to_dst && std::string_view(sourcePort) == "dst_ack_i")))
                            report.reqack_data_contract = *dataContract;
                        crossings.push_back(std::move(report));
                    };
                    if (connectedPorts.contains("src_req_i") && connectedPorts.contains("dst_req_o"))
                        append(srcDomain, dstDomain, "src_req_i", "dst_req_o");
                    if (connectedPorts.contains("dst_ack_i") && connectedPorts.contains("src_ack_o"))
                        append(dstDomain, srcDomain, "dst_ack_i", "src_ack_o");
                }
            }
            appendNamedReqackReviews(child.body, path, clocks, crossings, sequence);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
            if (!block.isUninstantiated)
                appendNamedReqackReviews(block, parentPath + "." + block.getExternalName(), clocks, crossings,
                                         sequence);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (const auto* entry : array.entries)
                if (entry && !entry->isUninstantiated)
                    appendNamedReqackReviews(*entry, parentPath + "." + sv_cdccheck::generateBlockName(*entry), clocks,
                                             crossings, sequence);
        }
    }
}

void annotateFifoTransferContracts(const slang::ast::Scope& scope, const std::string& parentPath,
                                   std::vector<sv_cdccheck::CrossingReport>& crossings) {
    for (const auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            const auto& child = member.as<slang::ast::InstanceSymbol>();
            const std::string path = parentPath + "." + std::string(child.name);
            if (child.getDefinition().name == "prim_fifo_async") {
                std::unordered_set<std::string> connectedPorts;
                for (const auto* connection : child.getPortConnections()) {
                    if (!connection)
                        continue;
                    const auto* expression = connection->getExpression();
                    if (expression && expression->kind != slang::ast::ExpressionKind::EmptyArgument)
                        connectedPorts.insert(std::string(connection->port.name));
                }
                auto hasPort = [&](std::string_view name, slang::ast::ArgumentDirection direction) {
                    const auto* symbol = child.body.findPort(name);
                    if (!symbol || symbol->kind != slang::ast::SymbolKind::Port ||
                        !connectedPorts.contains(std::string(name)))
                        return false;
                    const auto& port = symbol->as<slang::ast::PortSymbol>();
                    return port.direction == direction && port.getType().isIntegral() &&
                           port.getType().getBitWidth() == 1;
                };
                using Direction = slang::ast::ArgumentDirection;
                const bool writePort = hasPort("clk_wr_i", Direction::In) && hasPort("rst_wr_ni", Direction::In) &&
                                       hasPort("wvalid_i", Direction::In) && hasPort("wready_o", Direction::Out);
                const bool readPort = hasPort("clk_rd_i", Direction::In) && hasPort("rst_rd_ni", Direction::In) &&
                                      hasPort("rvalid_o", Direction::Out) && hasPort("rready_i", Direction::In);
                for (auto& crossing : crossings) {
                    if (writePort && crossing.source_signal == path + ".fifo_wptr_gray_q")
                        crossing.fifo_transfer_contract = sv_cdccheck::FifoTransferContract{path, true};
                    else if (readPort && crossing.source_signal == path + ".fifo_rptr_gray_q")
                        crossing.fifo_transfer_contract = sv_cdccheck::FifoTransferContract{path, false};
                }
            }
            annotateFifoTransferContracts(child.body, path, crossings);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
            if (!block.isUninstantiated)
                annotateFifoTransferContracts(block, parentPath + "." + block.getExternalName(), crossings);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (const auto* entry : array.entries)
                if (entry && !entry->isUninstantiated)
                    annotateFifoTransferContracts(*entry, parentPath + "." + sv_cdccheck::generateBlockName(*entry),
                                                  crossings);
        }
    }
}

// Load a CDC YAML config: top-level `sync_cells: [...]` and
// `glitch_free_mux_cells: [...]` lists of module (definition) names. Both
// keys are optional; anything else is an error naming the key. `empty` is
// set for an empty document (0 bytes, comments only, '---'), which loads.
bool loadCdcConfigFile(const std::string& path, std::unordered_set<std::string>& mux_out,
                       std::unordered_set<std::string>& sync_out, std::string& error, bool& empty) {
    empty = false;
    std::ifstream file(path);
    if (!file.is_open()) {
        error = "cannot open file";
        return false;
    }
    std::stringstream content;
    content << file.rdbuf();
    YAML::Node root;
    try {
        root = YAML::Load(content.str());
    } catch (const YAML::Exception& ex) {
        error = "invalid YAML at line " + std::to_string(ex.mark.line + 1) + ": " + ex.msg;
        return false;
    }
    if (!root || root.IsNull()) {
        empty = true;
        return true;
    }
    if (!root.IsMap()) {
        error = "expected a mapping with 'sync_cells' and/or 'glitch_free_mux_cells' lists";
        return false;
    }
    for (const auto& item : root) {
        const auto key = item.first.as<std::string>("");
        std::unordered_set<std::string>* target = nullptr;
        if (key == "sync_cells")
            target = &sync_out;
        else if (key == "glitch_free_mux_cells")
            target = &mux_out;
        else {
            error = "unknown key '" + key + "' (expected sync_cells, glitch_free_mux_cells)";
            return false;
        }
        if (item.second.IsNull())
            continue;
        if (!item.second.IsSequence()) {
            error = "'" + key + "' must be a list of module names";
            return false;
        }
        for (const auto& value : item.second) {
            const auto name = value.IsScalar() ? value.as<std::string>("") : std::string();
            if (name.empty()) {
                error = "'" + key + "' entries must be non-empty module names";
                return false;
            }
            target->insert(name);
        }
    }
    return true;
}

// Hierarchical paths of instances whose definition is a registered
// synchronizer cell. Paths follow FFClassifier naming so destination FF paths
// can be matched by prefix.
void collectSyncCellInstances(const slang::ast::Scope& scope, const std::string& parentPath,
                              const std::unordered_set<std::string>& cells, std::vector<std::string>& out) {
    for (const auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            const auto& child = member.as<slang::ast::InstanceSymbol>();
            const std::string path = parentPath + "." + std::string(child.name);
            if (cells.contains(std::string(child.getDefinition().name))) {
                out.push_back(path);
                continue;
            }
            collectSyncCellInstances(child.body, path, cells, out);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
            if (block.isUninstantiated)
                continue;
            const std::string name = block.getExternalName();
            collectSyncCellInstances(block, name.empty() ? parentPath : parentPath + "." + name, cells, out);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (const auto* entry : array.entries) {
                if (!entry || entry->isUninstantiated)
                    continue;
                collectSyncCellInstances(*entry, parentPath + "." + sv_cdccheck::generateBlockName(*entry), cells, out);
            }
        }
    }
}

bool sameFile(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (fs::exists(a, ec) && fs::exists(b, ec))
        return fs::equivalent(a, b, ec);
    const auto left = fs::weakly_canonical(a, ec);
    if (ec)
        return false;
    const auto right = fs::weakly_canonical(b, ec);
    return !ec && left == right;
}

std::string domainName(const sv_cdccheck::ClockDomain* domain) {
    return domain ? domain->canonical_name : std::string();
}

void printFindingLine(const sv_cdccheck::CrossingReport& c) {
    std::cout << c.id;
    if (!c.rule.empty())
        std::cout << " [" << c.rule << "]";
    std::cout << " " << c.source_signal;
    if (c.source_domain)
        std::cout << " (" << domainName(c.source_domain) << ")";
    std::cout << " -> " << c.dest_signal;
    if (c.dest_domain)
        std::cout << " (" << domainName(c.dest_domain) << ")";
    std::cout << "\n";
}

// ifstream opens a directory on Linux and then reads nothing, so without
// this check a directory given as an input file loads like an empty file.
bool rejectDirectoryInput(const char* option, const std::string& path) {
    std::error_code ec;
    if (path.empty() || !fs::is_directory(path, ec))
        return true;
    std::cerr << "svlens cdc: error: " << option << " '" << path << "': not a regular file (it is a directory)\n";
    return false;
}

// The parser reports every command it reads: as a constraint, a skip count,
// or a warning. Nothing at all means the file held no command.
bool holdsNoSdcCommand(const sv_cdccheck::SdcConstraints& sdc) {
    return sdc.clocks.empty() && sdc.generated_clocks.empty() && sdc.clock_groups.empty() && sdc.false_paths.empty() &&
           sdc.max_delays.empty() && sdc.warnings.empty() && sdc.skipped_clock_groups == 0 &&
           sdc.skipped_max_delays == 0;
}

} // namespace

bool checkCdcOptionValues(const CdcCliOptions& opts) {
    if (!opts.parseError.empty()) {
        std::cerr << "svlens cdc: error: " << opts.parseError << "\n";
        return false;
    }
    const std::vector<std::string> formats = {"md", "json", "html", "sdc", "waiver", "all"};
    if (std::find(formats.begin(), formats.end(), opts.format) == formats.end()) {
        std::cerr << "svlens cdc: error: " << commoncli::invalidChoiceError("--format", opts.format, formats) << "\n";
        return false;
    }
    // The parser rejects these already; this guards options built in code.
    if (opts.syncStages < 2) {
        std::cerr << "svlens cdc: error: --sync-stages requires an integer >= 2, got '" << opts.syncStages << "'\n";
        return false;
    }
    return true;
}

bool loadCdcInputs(const CdcCliOptions& opts, CdcInputs& inputs) {
    inputs.safeMuxCells.clear();
    inputs.safeSyncCells.clear();
    for (const auto& name : opts.userGlitchFreeMuxCells)
        inputs.safeMuxCells.insert(name);
    for (const auto& name : opts.userSyncCells)
        inputs.safeSyncCells.insert(name);

    if (!rejectDirectoryInput("--cdc-config", opts.cdcConfigFile) ||
        !rejectDirectoryInput(opts.sgdc ? "--sgdc" : "--sdc", opts.sdcFile) ||
        !rejectDirectoryInput("--clock-yaml", opts.clockYamlFile) || !rejectDirectoryInput("--waiver", opts.waiverFile))
        return false;

    // Emptiness is judged from what the loader read, never by opening the
    // path again: a pipe or process substitution can be read only once.
    if (!opts.cdcConfigFile.empty()) {
        std::string error;
        bool empty = false;
        if (!loadCdcConfigFile(opts.cdcConfigFile, inputs.safeMuxCells, inputs.safeSyncCells, error, empty)) {
            std::cerr << "svlens cdc: error: --cdc-config '" << opts.cdcConfigFile << "': " << error << "\n";
            return false;
        }
        // Only adds to the built-in cell lists, so an empty file changes
        // nothing; warn rather than stop.
        if (empty)
            std::cerr << "svlens cdc: warning: --cdc-config '" << opts.cdcConfigFile
                      << "': the file is empty or holds only comments (an empty YAML document); only the "
                         "built-in and command-line cell lists apply\n";
    }

    inputs.declaredCells = {inputs.safeMuxCells.begin(), inputs.safeMuxCells.end()};
    inputs.declaredCells.insert(inputs.safeSyncCells.begin(), inputs.safeSyncCells.end());
    const auto& muxCells = defaultSafeMuxCells();
    const auto& syncCells = defaultSafeSyncCells();
    inputs.safeMuxCells.insert(muxCells.begin(), muxCells.end());
    inputs.safeSyncCells.insert(syncCells.begin(), syncCells.end());

    if (!opts.sdcFile.empty()) {
        auto sdc = opts.sgdc ? sv_cdccheck::SdcParser::parseSgdc(opts.sdcFile, opts.topModule)
                             : sv_cdccheck::SdcParser::parse(opts.sdcFile);
        if (!sdc.error.empty()) {
            std::cerr << "svlens cdc: error: " << (opts.sgdc ? "--sgdc" : "--sdc") << " '" << opts.sdcFile
                      << "': " << sdc.error << "\n";
            return false;
        }
        // Without SDC, clocks are inferred from the design as usual.
        if (holdsNoSdcCommand(sdc))
            std::cerr << "svlens cdc: warning: --sdc '" << opts.sdcFile
                      << "': the file is empty or holds only comments (no SDC command); no SDC constraints "
                         "are applied\n";
        inputs.sdc = std::move(sdc);
    }

    if (!opts.clockYamlFile.empty()) {
        sv_cdccheck::ClockYamlParser parser;
        if (!parser.loadFile(opts.clockYamlFile)) {
            std::cerr << "svlens cdc: error: --clock-yaml '" << opts.clockYamlFile << "': " << parser.error() << "\n";
            return false;
        }
        inputs.clockYaml = std::move(parser);
    }

    // Like --clock-yaml (and conn's --waiver), the loader rejects an empty
    // document: a gating input must not silently become "no waivers".
    if (!opts.waiverFile.empty() && !inputs.waivers.loadFile(opts.waiverFile)) {
        std::cerr << "svlens cdc: error: --waiver '" << opts.waiverFile << "': " << inputs.waivers.error() << "\n";
        return false;
    }
    return true;
}

bool prepareCdcOutputs(const CdcCliOptions& opts) {
    auto ensureDirectory = [](const fs::path& dir, const std::string& what) {
        if (dir.empty())
            return true;
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec || !fs::is_directory(dir)) {
            std::cerr << "svlens cdc: error: cannot create " << what << " '" << dir.string()
                      << "': " << (ec ? ec.message() : std::string("a file with that name exists")) << "\n";
            return false;
        }
        return true;
    };
    if (const auto error = commoncli::createOutputDirectory(opts.outputDir); !error.empty()) {
        std::cerr << "svlens cdc: error: " << error << "\n";
        return false;
    }
    if (!opts.dumpGraphFile.empty() &&
        !ensureDirectory(fs::path(opts.dumpGraphFile).parent_path(), "--dump-graph directory"))
        return false;
    if (!opts.svaOutputFile.empty() &&
        !ensureDirectory(fs::path(opts.svaOutputFile).parent_path(), "--emit-sva directory"))
        return false;
    return true;
}

sv_cdccheck::AnalysisResult analyzeCdcCompilation(slang::ast::Compilation& compilation, const CdcCliOptions& opts,
                                                  const CdcInputs& inputs) {
    compilation.getRoot();
    compilation.getAllDiagnostics();

    if (!opts.quiet)
        std::cout << "svlens cdc: Design elaborated successfully.\n";

    sv_cdccheck::ClockDatabase clockDb;
    sv_cdccheck::ClockTreeAnalyzer clockAnalyzer(compilation, clockDb);

    // Glitch-free mux registry: built-in defaults ∪ --glitch-free-mux-cell ∪
    // --cdc-config. Synchronizer cells are resolved to instances below.
    clockAnalyzer.setSafeMuxCells(inputs.safeMuxCells);
    if (opts.verbose) {
        std::cout << "  Safe glitch-free mux cells: " << inputs.safeMuxCells.size() << "\n";
        std::cout << "  Safe sync cells: " << inputs.safeSyncCells.size() << "\n";
    }

    std::vector<sv_cdccheck::SdcDiagnostic> unresolvedTargets;
    std::vector<sv_cdccheck::SdcFalsePath> sdcFalsePaths;
    std::vector<sv_cdccheck::SdcMaxDelay> sdcMaxDelays;
    if (inputs.sdc) {
        const auto& sdc = *inputs.sdc;
        if (opts.verbose)
            std::cout << (opts.sgdc ? "  Loading SGDC: " : "  Loading SDC: ") << opts.sdcFile << "\n";
        for (const auto& warning : sdc.warnings)
            std::cerr << "svlens cdc: warning: " << opts.sdcFile << ":" << warning.line << ": " << warning.message
                      << "\n";
        if (sdc.skipped_clock_groups)
            std::cerr << "svlens cdc: warning: skipped " << sdc.skipped_clock_groups
                      << " unsupported set_clock_groups command(s); CDC relationships may be incomplete\n";
        if (sdc.skipped_max_delays)
            std::cerr << "svlens cdc: warning: skipped " << sdc.skipped_max_delays
                      << " unsupported or invalid set_max_delay command(s); timing context may be incomplete\n";
        sdcFalsePaths = sdc.false_paths;
        sdcMaxDelays = sdc.max_delays;
        clockAnalyzer.loadSdc(sdc);
        unresolvedTargets = clockAnalyzer.checkSdcTargets();
        for (const auto& warning : unresolvedTargets)
            std::cerr << "svlens cdc: warning: " << opts.sdcFile << ":" << warning.line << ": " << warning.message
                      << "\n";
    }

    if (inputs.clockYaml) {
        if (opts.verbose)
            std::cout << "  Loading clock YAML: " << opts.clockYamlFile << "\n";
        inputs.clockYaml->applyTo(clockDb);
        if (opts.verbose)
            std::cout << "  Clock sources from YAML: " << inputs.clockYaml->getConfig().clock_sources.size() << "\n";
    }

    clockAnalyzer.analyze();
    if (clockAnalyzer.skippedSdcRelationshipGroups())
        std::cerr << "svlens cdc: warning: skipped " << clockAnalyzer.skippedSdcRelationshipGroups()
                  << " SDC clock relationship group(s) with unresolved, ambiguous, or overlapping clocks\n";
    if (opts.checkClockMux)
        clockAnalyzer.detectUnsafeCombClocks();

    if (opts.verbose) {
        std::cout << "  Clock sources: " << clockDb.sources.size() << "\n";
        for (const auto& src : clockDb.sources)
            std::cout << "    " << src->name << " (" << src->origin_signal << ")\n";
    }

    auto classifier = std::make_unique<sv_cdccheck::FFClassifier>(compilation, clockDb);
    classifier->analyze();
    if (inputs.clockYaml) {
        // Domain groups may name clocks that only auto-detection discovers
        // (a clock found only on a flop's event control, such as aclk, is
        // registered by the flop classifier), so they are resolved again once
        // every clock is known. Nothing before this reads relationships.
        const auto known = clockDb.relationships.size();
        const auto unresolved = inputs.clockYaml->applyTo(clockDb);
        // applyTo re-adds pairs that already resolved on the first pass; the
        // rest are declared pairs between auto-detected clocks. Those go first
        // so the declaration wins over the relationship analyze() inferred.
        std::vector<sv_cdccheck::DomainRelationship> merged;
        for (size_t i = known; i < clockDb.relationships.size(); ++i) {
            const auto& declared = clockDb.relationships[i];
            const bool seen = std::any_of(clockDb.relationships.begin(), clockDb.relationships.begin() + known,
                                          [&](const auto& existing) {
                                              return existing.a == declared.a && existing.b == declared.b &&
                                                     existing.relationship == declared.relationship;
                                          });
            if (!seen)
                merged.push_back(declared);
        }
        merged.insert(merged.end(), clockDb.relationships.begin(), clockDb.relationships.begin() + known);
        clockDb.relationships = std::move(merged);
        for (const auto& name : unresolved)
            std::cerr << "svlens cdc: warning: --clock-yaml '" << opts.clockYamlFile << "': domain group clock '"
                      << name << "' matches no clock in the design; its relationships are ignored\n";
    }

    if (!opts.quiet)
        std::cout << "  FFs detected: " << classifier->getFFNodes().size() << "\n";

    for (const auto& err : classifier->getErrors())
        std::cerr << "svlens cdc: error: " << err.hier_path << ": " << err.message << "\n";

    sv_cdccheck::ConnectivityBuilder connectivity(compilation, classifier->getFFNodes());
    std::vector<sv_cdccheck::CrossingReport> boundaries;
    std::vector<sv_cdccheck::OutputRoute> outputRoutes;
    sv_cdccheck::AnalysisResult result;
    // The synchronizer verifier needs exact lanes and observable first-stage
    // taps even when the extra boundary diagnostics are disabled.
    connectivity.analyzeWithRoutes(outputRoutes, opts.extendedChecks ? &boundaries : nullptr,
                                   opts.extendedChecks ? &result.structural.emplace().ports : nullptr, &clockDb);

    if (opts.verbose)
        std::cout << "  FF-to-FF edges: " << connectivity.getEdges().size() << "\n";

    sv_cdccheck::CrossingDetector detector(connectivity.getEdges(), clockDb);
    if (!sdcFalsePaths.empty())
        detector.setFalsePaths(sdcFalsePaths);
    if (!sdcMaxDelays.empty())
        detector.setMaxDelays(sdcMaxDelays);
    detector.analyze();
    auto crossings = detector.getCrossings();

    // Emit Ac_cdc05 violations for any flop using a comb-driven (unsafe)
    // clock. Each flop in such a domain gets a structural violation
    // independent of any FF-to-FF crossing. The corresponding clock
    // source has already been marked by detectUnsafeCombClocks() above.
    if (opts.checkClockMux) {
        int ac05_counter = 0;
        for (const auto& ff : classifier->getFFNodes()) {
            if (!ff || !ff->domain || !ff->domain->source) continue;
            if (!ff->domain->source->is_unsafe_comb_clock) continue;
            sv_cdccheck::CrossingReport r;
            r.id = "VIOLATION-CLKMUX-" + std::to_string(++ac05_counter);
            r.category = sv_cdccheck::ViolationCategory::Violation;
            r.severity = sv_cdccheck::Severity::High;
            r.source_signal = !ff->clock_path.empty() ? ff->clock_path : ff->domain->source->origin_signal;
            r.dest_signal = ff->hier_path;
            r.dest_domain = ff->domain;
            r.sync_type = sv_cdccheck::SyncType::None;
            r.rule = "Ac_cdc05";
            r.relationship = "not_applicable";
            r.rationale = "The flop's clock net is driven by combinational logic (for example a clock mux), "
                          "which can glitch. This is a single-clock structural finding, so no clock-pair "
                          "relationship applies.";
            r.recommendation = "[Ac_cdc05] Flop clock is driven by a "
                "combinational expression. Use a glitch-free clock mux "
                "primitive (e.g. BUFGCTRL / ICG_MUX / prim_clock_mux2) "
                "or declare the mux output as an SDC generated clock. "
                "User-configurable safe-cell list: --glitch-free-mux-cell "
                "<name> or --cdc-config <yaml>.";
            crossings.push_back(std::move(r));
        }
    }

    // Only instances below a top qualify: a block-level run whose top happens
    // to be named like a sync cell ('sync', 'sync_2ff', ...) is the design
    // under review, not a trusted synchronizer.
    std::vector<std::string> syncCellInstances;
    for (const auto* top : compilation.getRoot().topInstances) {
        if (top)
            collectSyncCellInstances(top->body, std::string(top->name), inputs.safeSyncCells, syncCellInstances);
    }
    if (opts.verbose)
        std::cout << "  Sync cell instances: " << syncCellInstances.size() << "\n";

    sv_cdccheck::SyncVerifier verifier(crossings, classifier->getFFNodes(),
                                       connectivity.getEdges(), &clockDb);
    verifier.setExtendedChecks(opts.extendedChecks);
    verifier.setOutputRoutes(outputRoutes);
    verifier.setRequiredStages(opts.syncStages);
    verifier.setSyncCellInstances(std::move(syncCellInstances));
    verifier.analyze();
    if (opts.extendedChecks) {
        sv_cdccheck::appendClockRules(compilation, clockDb, classifier->getFFNodes(), connectivity.getEdges(),
                                      opts.syncStages, crossings, inputs.safeMuxCells, opts.checkClockMux);
        sv_cdccheck::appendResetRules(compilation, clockDb, classifier->getFFNodes(), connectivity.getEdges(),
                                      opts.syncStages, crossings, *result.structural);
        checkSetup(compilation, inputs, clockDb, connectivity.getEdges(), classifier->getFFNodes(), unresolvedTargets,
                   clockAnalyzer.skippedSdcRelationshipGroups(), crossings);
    }
    for (auto& report : boundaries)
        crossings.push_back(std::move(report));

    // Record the clock boundary of a named req/ack primitive even when its
    // internal FF graph is opaque to the generic crossing detector. A name
    // and port signature merit CAUTION, not a claim of safe synchronization.
    int reqackSequence = 0;
    for (const auto* top : compilation.getRoot().topInstances) {
        if (top && top->name == opts.topModule) {
            appendNamedReqackReviews(top->body, std::string(top->name), clockDb, crossings, reqackSequence);
            annotateFifoTransferContracts(top->body, std::string(top->name), crossings);
        }
    }

    // Each phase numbers the records it makes or reclassifies, so a crossing
    // that sync verification turned from VIOLATION-1 into INFO-1 left a gap and
    // the only violation could read VIOLATION-3. Number each id series
    // (VIOLATION-, CAUTION-REQACK-, ...) anew in report order.
    std::unordered_map<std::string, int> idSequence;
    for (auto& c : crossings) {
        const auto dash = c.id.rfind('-');
        if (dash == std::string::npos)
            continue;
        const auto series = c.id.substr(0, dash + 1);
        c.id = series + std::to_string(++idSequence[series]);
    }

    // Apply waivers. A waived crossing keeps its original id and category in
    // its waiver record and is renumbered WAIVED-n so no report lists it as an
    // open VIOLATION-n.
    const auto& waivers = inputs.waivers.getWaivers();
    if (opts.verbose && !opts.waiverFile.empty())
        std::cout << "  Waivers loaded: " << waivers.size() << "\n";
    std::vector<bool> waiverUsed(waivers.size(), false);
    svlens::InlineWaiver inlineWaiver;
    std::unordered_map<std::string, slang::SourceLocation> ffLocations;
    for (const auto& ff : classifier->getFFNodes())
        ffLocations.emplace(ff->hier_path, ff->location);
    int waivedSequence = 0;
    for (auto& c : crossings) {
        std::optional<sv_cdccheck::WaiverRecord> record;
        // The first matching entry is the one recorded; every other entry
        // that matches is still in use (shadowed, not stale).
        if (const auto matches = inputs.waivers.findWaiverIndices(c.source_signal, c.dest_signal); !matches.empty()) {
            for (const auto index : matches)
                waiverUsed[index] = true;
            const auto& w = waivers[matches.front()];
            record = sv_cdccheck::WaiverRecord{w.id, w.crossing, w.pattern, w.reason, w.owner, w.date};
        } else if (const auto it = ffLocations.find(c.dest_signal);
                   it != ffLocations.end() &&
                   inlineWaiver.matches(compilation.getSourceManager(), it->second, {c.rule}, c.dest_signal, true)) {
            record = sv_cdccheck::WaiverRecord{};
            record->inline_comment = true;
        }
        if (!record)
            continue;
        record->original_id = c.id;
        record->original_category = c.category;
        c.category = sv_cdccheck::ViolationCategory::Waived;
        c.id = "WAIVED-" + std::to_string(++waivedSequence);
        c.waiver = std::move(record);
    }

    for (size_t i = 0; i < waivers.size(); ++i) {
        if (waiverUsed[i])
            continue;
        const auto& w = waivers[i];
        result.unused_waivers.push_back(
            sv_cdccheck::WaiverRecord{w.id, w.crossing, w.pattern, w.reason, w.owner, w.date});
        std::cerr << "svlens cdc: warning: --waiver '" << opts.waiverFile << "': waiver " << w.id
                  << " matched no crossing; remove it or update its crossing/pattern\n";
    }

    if (opts.ignoreGated) {
        crossings.erase(std::remove_if(crossings.begin(), crossings.end(),
                        [](const sv_cdccheck::CrossingReport& c) {
                            return c.severity == sv_cdccheck::Severity::Low;
                        }),
                        crossings.end());
    }

    result.sourceManager = compilation.getSourceManager();
    result.clock_db = std::move(clockDb);
    result.crossings = std::move(crossings);
    result.ff_nodes = classifier->releaseFFNodes();
    result.edges = connectivity.getEdges();
    return result;
}

bool emitCdcReports(const CdcCliOptions& opts, const sv_cdccheck::AnalysisResult& result) {
    auto writeFailed = [](const fs::path& path) {
        std::cerr << "svlens cdc: error: cannot write '" << path.string()
                  << "' (permission denied, disk full, or not a writable file)\n";
        return false;
    };

    bool svaWritten = false;
    if (!opts.svaOutputFile.empty()) {
        sv_cdccheck::ReportGenerator svaReport(result);
        svaWritten = svaReport.generateSVA(opts.svaOutputFile, opts.topModule);
        if (!svaWritten)
            return writeFailed(opts.svaOutputFile);
    }
    sv_cdccheck::ReportGenerator report(result, svaWritten);

    const fs::path dir(opts.outputDir);
    const bool all = opts.format == "all";
    if ((opts.format == "md" || all) && !report.generateMarkdown(dir / "cdc_report.md"))
        return writeFailed(dir / "cdc_report.md");
    if ((opts.format == "json" || all) && !report.generateJSON(dir / "cdc_report.json"))
        return writeFailed(dir / "cdc_report.json");
    if ((opts.format == "html" || all) && !report.generateHTML(dir / "cdc_report.html", opts.topModule))
        return writeFailed(dir / "cdc_report.html");
    if ((opts.format == "sdc" || all) && !report.generateSDC(dir / "cdc_constraints.sdc"))
        return writeFailed(dir / "cdc_constraints.sdc");
    if (opts.format == "waiver" || all) {
        const auto templatePath = dir / "cdc_waiver_template.yaml";
        if (!opts.waiverFile.empty() && sameFile(templatePath, opts.waiverFile)) {
            // Never replace the reviewed waiver file this run just applied.
            std::cerr << "svlens cdc: warning: not writing the waiver template over the --waiver file '"
                      << opts.waiverFile << "'; keep reviewed waivers outside the output directory\n";
        } else if (!report.generateWaiverTemplate(templatePath, opts.strict)) {
            return writeFailed(templatePath);
        }
    }
    if (!opts.dumpGraphFile.empty() && !report.generateDOT(opts.dumpGraphFile))
        return writeFailed(opts.dumpGraphFile);
    return true;
}

void printCdcSummary(const CdcCliOptions& opts,
                     const sv_cdccheck::AnalysisResult& result) {
    // Every mode lists the findings that set the exit code: VIOLATIONs, plus
    // CAUTIONs with --strict.
    std::vector<const sv_cdccheck::CrossingReport*> gating;
    for (const auto& c : result.crossings) {
        if (c.category == sv_cdccheck::ViolationCategory::Violation ||
            (opts.strict && c.category == sv_cdccheck::ViolationCategory::Caution))
            gating.push_back(&c);
    }

    if (opts.quiet) {
        for (const auto* c : gating)
            printFindingLine(*c);
        std::cout << "svlens cdc: " << result.violation_count() << " violation(s), " << result.caution_count()
                  << " caution(s), " << result.convention_count() << " convention(s), " << result.info_count()
                  << " info, " << result.waived_count() << " waived\n";
        return;
    }

    if (!gating.empty()) {
        std::cout << "\n  === CDC Findings ===\n";
        for (const auto* c : gating) {
            std::cout << "  ";
            printFindingLine(*c);
        }
    }
    std::cout << "\n  === CDC Summary ===\n";
    std::cout << "  VIOLATION:  " << result.violation_count() << "\n";
    std::cout << "  CAUTION:    " << result.caution_count() << "\n";
    std::cout << "  CONVENTION: " << result.convention_count() << "\n";
    std::cout << "  INFO:       " << result.info_count() << "\n";
    std::cout << "  WAIVED:     " << result.waived_count() << "\n";
    std::cout << "\n  Reports written to: " << opts.outputDir << "/\n";
}

int runCdcWithInputs(slang::ast::Compilation& compilation, const CdcCliOptions& opts, const CdcInputs& inputs) {
    if (!prepareCdcOutputs(opts))
        return commoncli::kToolErrorExit;
    auto result = analyzeCdcCompilation(compilation, opts, inputs);
    if (!emitCdcReports(opts, result))
        return commoncli::kToolErrorExit;
    printCdcSummary(opts, result);
    size_t findings = static_cast<size_t>(result.violation_count());
    if (opts.strict)
        findings += static_cast<size_t>(result.caution_count());
    return commoncli::findingsExit(findings);
}

} // namespace cdccli
