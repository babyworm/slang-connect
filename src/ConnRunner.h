#pragma once

#include "CompilationSession.h"
#include "ConnectionGraph.h"

#include <string>
#include <vector>

namespace connect {

struct ConnInputs; // ConnRunnerUtils.h

struct ConnCliOptions {
    std::string topModule;
    std::string outputDir = "./connect_reports/";
    std::string format = "all";
    std::string waiverFile;
    int depth = -1;
    bool checkWidth = true;
    bool checkType = true;
    bool checkDangling = true;
    bool checkUndriven = true;
    bool checkProtocol = false;
    bool checkConvention = false;
    bool checkClockReset = false;
    bool checkSynth = false;
    std::string conventionFile;
    std::string userRulesFile;
    std::string expectFile;
    std::string diffFile;
    std::string traceSignal;
    bool ignoreTieOff = false;
    bool ignoreNc = false;
    bool showHelp = false;
    bool showVersion = false;
    bool quiet = false;          // -q: write reports, print one summary line
    std::string failOn = "info"; // error|warn|info|none: lowest severity counted in the exit code
    bool failOnDiff = false;     // with --diff: diff changes also count toward the exit code
    std::string parseError;      // first command-line error; validateConnOptions rejects it
};

void printConnUsage();
// Never stops early: the first problem (a missing, empty or repeated value,
// else an invalid one) is recorded in `parseError` so --help still works.
ConnCliOptions parseConnArgs(int argc, const char* const* argv,
                             std::vector<std::string>& compilationArgs);
// Prints "svlens conn: error: ..." and returns false for any usage error in
// the options or -o.
[[nodiscard]] bool validateConnOptions(const ConnCliOptions& opts);
// Then the input files named by options: "<option> '<path>': cannot open
// file[: <reason>]". 'svlens all' checks every analysis's options first.
[[nodiscard]] bool checkConnInputFiles(const ConnCliOptions& opts);
// Exit code: commoncli::kToolErrorExit (255) on any error, otherwise the
// number of counted findings capped at commoncli::kMaxFindingsExit (254).
int runConnWithCompilation(slang::ast::Compilation& compilation,
                           const ConnCliOptions& opts);
// Same, with input files already loaded by loadConnInputs (a pipe given as
// --diff or --waiver can be read only once).
int runConnWithInputs(slang::ast::Compilation& compilation, const ConnCliOptions& opts, const ConnInputs& inputs);

} // namespace connect

int runConnMain(int argc, char* argv[]);
