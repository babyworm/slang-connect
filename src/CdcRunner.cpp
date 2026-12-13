#include "CdcRunner.h"

#include "CommonCli.h"
#include "CdcRunnerUtils.h"

#include <iostream>
#include <optional>
#include <unordered_set>

namespace {

// Options that take a value. All of them except the repeatable cell lists
// may appear only once: a second --sdc or --waiver used to replace the first
// silently, which made the gate depend on argument order.
const std::unordered_set<std::string>& cdcValueOptions() {
    static const std::unordered_set<std::string> kOptions = {"-o",
                                                             "--output",
                                                             "--top",
                                                             "--format",
                                                             "--sdc",
                                                             "--clock-yaml",
                                                             "--waiver",
                                                             "--dump-graph",
                                                             "--sync-stages",
                                                             "--sync-cell",
                                                             "--glitch-free-mux-cell",
                                                             "--cdc-config",
                                                             "--emit-sva"};
    return kOptions;
}

const std::unordered_set<std::string>& repeatableCdcOptions() {
    static const std::unordered_set<std::string> kOptions = {"--sync-cell", "--glitch-free-mux-cell"};
    return kOptions;
}

} // namespace

void cdccli::printCdcUsage() {
    const std::string usage =
        std::string("svlens cdc v") + SVLENS_VERSION +
        " -- Structural clock-domain crossing analysis\n\n"
        "Usage:\n"
        "  " +
        commoncli::usageLine("cdc") +
        "\n\n"
        "Required:\n"
        "  --top <module>          Top-level module name\n"
        "  <SV_FILES...> / -f / -F SystemVerilog sources or filelists\n\n"
        "Common:\n"
        "  -o, --output <dir>      Output directory, created if missing (default: ./cdc_reports/)\n"
        "  -h, --help              Show this help\n"
        "  --version               Show version\n"
        "  " +
        commoncli::passThroughNote() +
        "\n\n"
        "Outputs:\n"
        "  md      -> cdc_report.md\n"
        "  json    -> cdc_report.json\n"
        "  html    -> cdc_report.html\n"
        "  sdc     -> cdc_constraints.sdc (review-only, no active constraints)\n"
        "  waiver  -> cdc_waiver_template.yaml (never written over the --waiver file)\n"
        "  dot     -> file from --dump-graph\n"
        "  all     -> every file above except dot (default)\n\n"
        "Filelist:\n"
        "  -f <filelist>           Read source files and options from filelist;\n"
        "                          relative paths resolve from the filelist's directory\n"
        "  -F <filelist>           Same as -f\n\n"
        "Options:\n"
        "  --format <fmt>          md|json|html|sdc|waiver|all (default: all)\n"
        "  --dump-graph <file>     Export DOT graph to file (unsynchronized crossings in red)\n"
        "  --sdc <file>            SDC file with clock definitions\n"
        "  --clock-yaml <file>     Clock specification YAML file\n"
        "  --waiver <file>         Waiver YAML file: entries need an id, a crossing\n"
        "                          ('src -> dst') and/or pattern glob, and a non-empty reason\n"
        "  --sync-stages <n>       Required synchronizer stages, at least 2 (default: 2).\n"
        "                          A recognized flop chain (two_ff/three_ff/n_ff, gray code,\n"
        "                          FIFO pointer, handshake, pulse) with fewer counted stages\n"
        "                          (sync_stages) is a VIOLATION; it keeps a more specific rule\n"
        "                          (e.g. Ac_cdc02) if it has one. Sync cells and mux-sync data\n"
        "                          paths are not counted\n"
        "  --strict                Treat CAUTION as VIOLATION in exit code\n"
        "  --extended-checks       Check reset domains, gate controls, bit-level joins and port boundaries.\n"
        "  --ignore-gated          Leave low-severity gated-clock crossings out of the report\n"
        "  --auto-clocks           No-op flag (auto-detection is always on); kept\n"
        "                          for backward compatibility with older invocations\n"
        "  --no-check-clock-mux    Disable Ac_cdc05 clock-mux glitch detection\n"
        "  --sync-cell <name>      Trust instances of module <name> as synchronizers (repeatable);\n"
        "                          a crossing captured inside one is INFO (sync_type sync_cell)\n"
        "                          unless a flop chain is recognized inside it: that chain is\n"
        "                          reported as two_ff/three_ff/n_ff and gated by --sync-stages\n"
        "  --glitch-free-mux-cell <name>\n"
        "                          Trust instances of module <name> as glitch-free clock muxes\n"
        "                          (repeatable); other clock muxes, including 'sel ? a : b'\n"
        "                          inside submodules, are Ac_cdc05 VIOLATIONs\n"
        "  --cdc-config <file>     YAML config with sync_cells / glitch_free_mux_cells lists\n"
        "  --emit-sva <path>       Emit CDC SVA to <path>\n"
        "                          (covers for eligible unsynchronized violations;\n"
        "                          stage-transfer asserts for verified flop chains)\n"
        "  --verbose               Detailed progress output\n"
        "  -q, --quiet             Print only one line per VIOLATION (and per CAUTION with\n"
        "                          --strict) plus a one-line summary\n\n"
        "  Input files given with --sdc, --clock-yaml, --waiver, or --cdc-config must exist\n"
        "  and parse; otherwise the run stops with exit code 255. An empty or comment-only\n"
        "  file (e.g. /dev/null) is also an error for --clock-yaml and --waiver (write\n"
        "  'waivers: []' to waive nothing); for --sdc and --cdc-config it is a warning and\n"
        "  the run continues without them. -v <file> is forwarded to slang as a library file.\n\n"
        "Examples:\n"
        "  svlens cdc --top soc_top rtl/top.sv --format json\n"
        "  svlens cdc --top soc_top rtl/*.sv --sdc syn/clocks.sdc\n"
        "  svlens cdc --top soc_top rtl/*.sv --clock-yaml clock_domains.yaml --strict -q\n\n"
        "Exit Codes:\n"
        "  0      No VIOLATION crossings (and no CAUTION crossings with --strict)\n"
        "  1-254  Number of VIOLATION crossings, plus CAUTION crossings with --strict; capped at 254\n"
        "  255    Usage, input file, compile, or report write error\n\n"
        "Limitations:\n"
        "  Clock periods add fast-to-slow data-stability review hints; they do not prove safe timing.\n"
        "  " +
        commoncli::productBoundaryNote() +
        "\n\n"
        "Notes:\n"
        "  Stable report fields are documented in docs/schema/cdc_report.md.\n"
        "  Use 'svlens help all' for combined-run behavior.\n";
    std::cout << usage << "\nDocs:\n  " << commoncli::docsHint() << "\n\n";
}

cdccli::CdcCliOptions cdccli::parseCdcArgs(int argc, const char* const* argv,
                                           std::vector<std::string>& compilationArgs) {
    CdcCliOptions opts;
    compilationArgs.push_back(argv[0]);
    std::unordered_set<std::string> seen;
    auto fail = [&](const std::string& message) {
        if (opts.parseError.empty())
            opts.parseError = message;
    };
    // An invalid value ("--sync-stages x") counts only when the command line
    // has no syntax error (a missing, empty or repeated value, ...) anywhere:
    // conn, metrics and the 'svlens all' router check the syntax first too.
    std::string valueError;

    for (int i = 1; i < argc; i++) {
        // "--name=value": the value of a value option, whatever it starts
        // with; an error for a flag. Anything else reaches slang as typed.
        std::string arg = argv[i];
        std::optional<std::string> inlineValue;
        if (arg.starts_with("--")) {
            if (const auto eq = arg.find('='); eq != std::string::npos) {
                inlineValue = arg.substr(eq + 1);
                arg.erase(eq);
            }
        }
        auto flag = [&](bool& dst, bool value) {
            if (inlineValue)
                fail(commoncli::flagValueError(arg));
            dst = value;
        };

        if (arg == "-h" || arg == "--help") {
            flag(opts.showHelp, true);
            continue;
        }
        if (arg == "--version") {
            flag(opts.showVersion, true);
            continue;
        }

        if (cdcValueOptions().contains(arg)) {
            const std::string name = arg == "-o" ? "--output" : arg;
            std::string value;
            // The next argument is the value unless it is an option itself
            // ("--sync-stages --help" must still show the help).
            if (inlineValue) {
                value = *inlineValue;
            } else if (i + 1 < argc && !commoncli::looksLikeOption(argv[i + 1])) {
                value = argv[++i];
            } else {
                fail(commoncli::missingValueError(arg));
                continue;
            }
            if (value.empty()) {
                fail(commoncli::emptyValueError(arg));
                continue;
            }
            if (!repeatableCdcOptions().contains(name) && !seen.insert(name).second) {
                fail(commoncli::duplicateOptionError(arg));
                continue;
            }

            if (name == "--output") {
                opts.outputDir = value;
            } else if (name == "--top") {
                opts.topModule = value;
                compilationArgs.push_back("--top");
                compilationArgs.push_back(value);
            } else if (name == "--format") {
                opts.format = value;
            } else if (name == "--sdc") {
                opts.sdcFile = value;
            } else if (name == "--clock-yaml") {
                opts.clockYamlFile = value;
            } else if (name == "--waiver") {
                opts.waiverFile = value;
            } else if (name == "--dump-graph") {
                opts.dumpGraphFile = value;
            } else if (name == "--sync-stages") {
                auto error = commoncli::parseIntValue(arg, value, 2, opts.syncStages);
                if (!error.empty() && valueError.empty())
                    valueError = std::move(error);
            } else if (name == "--sync-cell") {
                opts.userSyncCells.push_back(value);
            } else if (name == "--glitch-free-mux-cell") {
                opts.userGlitchFreeMuxCells.push_back(value);
            } else if (name == "--cdc-config") {
                opts.cdcConfigFile = value;
            } else if (name == "--emit-sva") {
                opts.svaOutputFile = value;
            }
            continue;
        }

        if (arg == "--strict")
            flag(opts.strict, true);
        else if (arg == "--extended-checks")
            flag(opts.extendedChecks, true);
        else if (arg == "--ignore-gated")
            flag(opts.ignoreGated, true);
        else if (arg == "--auto-clocks")
            flag(opts.autoClocks, true);
        else if (arg == "--no-check-clock-mux")
            flag(opts.checkClockMux, false);
        else if (arg == "--check-clock-mux")
            flag(opts.checkClockMux, true);
        else if (arg == "-q" || arg == "--quiet")
            flag(opts.quiet, true);
        else if (arg == "--verbose")
            flag(opts.verbose, true);
        else if (arg == "-f" || arg == "-F") {
            if (auto error = commoncli::passThroughFilelist(argc, argv, i, compilationArgs); !error.empty())
                fail(error);
        } else
            compilationArgs.push_back(argv[i]); // slang option or source file (-v <lib> included)
    }

    if (opts.parseError.empty())
        opts.parseError = std::move(valueError);
    (void)opts.autoClocks; // no-op flag: auto-detection is always on
    return opts;
}

bool cdccli::validateCdcOptions(const CdcCliOptions& opts) {
    // The command-line errors, then --top, then the values: the order conn,
    // metrics and all use.
    if (opts.parseError.empty() && opts.topModule.empty()) {
        std::cerr << "svlens cdc: error: --top <module> is required (see 'svlens help cdc')\n";
        return false;
    }
    if (!checkCdcOptionValues(opts))
        return false;
    // As in conn: an -o that names a file stops the run before the compile.
    if (const auto conflict = commoncli::outputDirectoryConflict(opts.outputDir); !conflict.empty()) {
        std::cerr << "svlens cdc: error: " << conflict << "\n";
        return false;
    }
    return true;
}

bool cdccli::checkCdcInputFiles(const CdcCliOptions& opts) {
    // In the order they are loaded, before any is read.
    const std::pair<const char*, const std::string*> inputFiles[] = {{"--cdc-config", &opts.cdcConfigFile},
                                                                     {"--sdc", &opts.sdcFile},
                                                                     {"--clock-yaml", &opts.clockYamlFile},
                                                                     {"--waiver", &opts.waiverFile}};
    for (const auto& [option, path] : inputFiles) {
        if (path->empty())
            continue;
        if (const auto error = commoncli::inputFileError(option, *path); !error.empty()) {
            std::cerr << "svlens cdc: error: " << error << "\n";
            return false;
        }
    }
    return true;
}

int cdccli::runCdcWithCompilation(slang::ast::Compilation& compilation,
                                  const CdcCliOptions& opts) {
    if (!checkCdcOptionValues(opts))
        return commoncli::kToolErrorExit;
    CdcInputs inputs;
    if (!loadCdcInputs(opts, inputs))
        return commoncli::kToolErrorExit;
    return runCdcWithInputs(compilation, opts, inputs);
}

int runCdcMain(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "svlens cdc: error: no input given (see 'svlens help cdc')\n";
        cdccli::printCdcUsage();
        return commoncli::kToolErrorExit;
    }

    std::vector<std::string> compilationArgs;
    auto opts = cdccli::parseCdcArgs(argc, argv, compilationArgs);

    // Like conn and all: --help first, whatever else the command line holds.
    if (opts.showHelp) {
        cdccli::printCdcUsage();
        return 0;
    }
    if (opts.showVersion) {
        std::cout << "svlens cdc " << SVLENS_VERSION << "\n";
        return 0;
    }
    if (!cdccli::validateCdcOptions(opts) || !cdccli::checkCdcInputFiles(opts))
        return commoncli::kToolErrorExit;

    // Input files are read before the (possibly long) compile, which then
    // reports slang's own options as conn, metrics and all do.
    cdccli::CdcInputs inputs;
    if (!cdccli::loadCdcInputs(opts, inputs))
        return commoncli::kToolErrorExit;

    compilationArgs.front() = "svlens cdc";
    connect::CompilationSession session;
    std::string error;
    if (!session.compile(compilationArgs, &error)) {
        std::cerr << "svlens cdc: error: " << error << "\n";
        return commoncli::kToolErrorExit;
    }

    return cdccli::runCdcWithInputs(session.compilation(), opts, inputs);
}
