#pragma once

#include "CompilationSession.h"
#include "MetricsCli.h"
#include "metrics/BaselineDiff.h"

namespace metrics {

// Loads --baseline (when given) and checks that it can be compared with this
// run. On failure prints one 'svlens metrics: error:' line and returns false.
// Call it once per run: a pipe baseline (--baseline <(...), /dev/stdin) can be
// read only once, so keep the result and pass it to runMetricsWithCompilation.
bool loadBaselineForRun(const MetricsCliOptions& opts, BaselineReport& baseline);

// Runs metrics with a baseline already loaded by loadBaselineForRun (null when
// no --baseline was given).
int runMetricsWithCompilation(slang::ast::Compilation& compilation, const MetricsCliOptions& opts,
                              const BaselineReport* baseline);

// Loads and checks --baseline, then runs metrics.
int runMetricsWithCompilation(slang::ast::Compilation& compilation,
                              const MetricsCliOptions& opts);

} // namespace metrics
