const path = require('node:path');

// Category display order for the CDC tree; unknown categories sort last.
const CATEGORY_ORDER = ['VIOLATION', 'CAUTION', 'CONVENTION', 'INFO', 'WAIVED'];

// Resolve a 1-based report location to a 0-based editor position. Report
// paths are relative to the directory svlens ran in (the workspace folder).
// Files outside that folder are still located, and flagged, so findings in
// shared IP or library RTL are not dropped. Returns null without a file/line.
function resolveLocation(file, line, column, workspaceRoot) {
  if (!file || !Number.isInteger(line) || line < 1) return null;
  const filename = path.resolve(workspaceRoot, file);
  const relative = path.relative(workspaceRoot, filename);
  const outsideWorkspace = relative === '..' || relative.startsWith('..' + path.sep)
    || path.isAbsolute(relative);
  return {file: filename, line: line - 1, column: Math.max(0, (column || 1) - 1),
          outsideWorkspace};
}

// Prefer the destination FF location; fall back to the source endpoint.
function crossingLocation(crossing, workspaceRoot) {
  const endpoint = crossing.dest_file && crossing.dest_line ? 'dest' : 'source';
  return resolveLocation(crossing[endpoint + '_file'], crossing[endpoint + '_line'],
                         crossing[endpoint + '_column'], workspaceRoot);
}

function locatedIssues(report, workspaceRoot) {
  const grouped = new Map();
  let withoutLocation = 0;
  let outsideWorkspace = 0;
  for (const issue of report.issues || []) {
    const location = resolveLocation(issue.file, issue.line, issue.column, workspaceRoot);
    if (!location) {
      withoutLocation += 1;
      continue;
    }
    if (location.outsideWorkspace) outsideWorkspace += 1;
    const items = grouped.get(location.file) || [];
    items.push({
      line: location.line,
      column: location.column,
      severity: issue.severity,
      rule: issue.type,
      message: issue.detail || issue.type,
    });
    grouped.set(location.file, items);
  }
  return {grouped, withoutLocation, outsideWorkspace};
}

// A recognized synchronizer has no recommendation; its generic rationale
// ("synchronization is required") would misdescribe it.
function crossingDetail(crossing) {
  if (crossing.recommendation) return crossing.recommendation;
  if (crossing.sync_type && crossing.sync_type !== 'none') {
    return `synchronized by a recognized ${crossing.sync_type} synchronizer; no action required`;
  }
  return crossing.rationale || crossing.category;
}

function locatedCrossings(report, workspaceRoot) {
  const issues = (report.crossings || [])
    .filter(crossing => crossing.category !== 'WAIVED')
    .map(crossing => {
      const endpoint = crossing.dest_file && crossing.dest_line ? 'dest' : 'source';
      return {
        file: crossing[endpoint + '_file'],
        line: crossing[endpoint + '_line'],
        column: crossing[endpoint + '_column'],
        severity: crossing.category === 'VIOLATION' ? 'ERROR'
          : crossing.category === 'CAUTION' ? 'WARN' : 'INFO',
        type: crossing.rule || 'CDC',
        detail: `${crossing.source} → ${crossing.dest}: ${crossingDetail(crossing)}`,
      };
    });
  return locatedIssues({issues}, workspaceRoot);
}

// One output-channel line describing where findings went.
function locationSummary(label, count, noun, {withoutLocation, outsideWorkspace}) {
  let text = `${label}: ${count} ${noun}; ${withoutLocation} without a source location`;
  if (outsideWorkspace) {
    text += `; ${outsideWorkspace} in files outside the workspace folder ` +
      '(listed in the Problems panel)';
  }
  return text + '.';
}

// Compiler diagnostics that svlens prints to stderr on failure, in the
// "file:line:column: severity: message" form, grouped like locatedIssues().
const DIAGNOSTIC_LINE = /^(.+?):(\d+):(\d+): (fatal error|error|warning|note): (.*)$/;
const DIAGNOSTIC_SEVERITY = {'fatal error': 'ERROR', error: 'ERROR', warning: 'WARN', note: 'INFO'};

function compilerDiagnostics(stderr, workspaceRoot) {
  const issues = [];
  for (const raw of String(stderr || '').split(/\r?\n/)) {
    const match = DIAGNOSTIC_LINE.exec(raw.replace(/\x1b\[[0-9;]*m/g, '').trim());
    if (!match) continue;
    issues.push({file: match[1], line: Number(match[2]), column: Number(match[3]),
                 severity: DIAGNOSTIC_SEVERITY[match[4]], detail: match[5]});
  }
  return locatedIssues({issues}, workspaceRoot);
}

// Group every CDC crossing by category for a tree view. Unlike diagnostics,
// crossings without a source location are kept (location: null) so they
// remain browsable.
function crossingTree(report, workspaceRoot) {
  const groups = new Map();
  for (const crossing of report.crossings || []) {
    const category = crossing.category || 'INFO';
    const items = groups.get(category) || [];
    items.push({
      id: crossing.id || '',
      label: `${crossing.rule || 'CDC'}: ${crossing.source} → ${crossing.dest}`,
      description: crossing.source_domain && crossing.dest_domain
        ? `${crossing.source_domain} → ${crossing.dest_domain}` : '',
      tooltip: crossingDetail(crossing) || category,
      location: crossingLocation(crossing, workspaceRoot),
    });
    groups.set(category, items);
  }
  const rank = category => {
    const index = CATEGORY_ORDER.indexOf(category);
    return index === -1 ? CATEGORY_ORDER.length : index;
  };
  return [...groups.entries()]
    .sort(([a], [b]) => rank(a) - rank(b) || a.localeCompare(b))
    .map(([category, items]) => ({
      category,
      label: `${category} (${items.length})`,
      items,
    }));
}

module.exports = {locatedIssues, locatedCrossings, crossingTree, compilerDiagnostics,
                  locationSummary};
