const vscode = require('vscode');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {spawn} = require('node:child_process');
const {locatedIssues, locatedCrossings, crossingTree, compilerDiagnostics,
       locationSummary} = require('./report');

// svlens exit-code contract: 255 means svlens failed; 0..254 is a completed
// run whose code counts findings, so a report is expected.
const TOOL_ERROR_EXIT = 255;
// The extension sets these itself; a user value would move or reformat the
// JSON report it reads.
const RESERVED_ARGS = new Set(['-o', '--output', '--format', '--top']);
const HDL_LANGUAGES = new Set(['systemverilog', 'verilog']);
const HDL_EXTENSIONS = new Set(['.sv', '.svh', '.v', '.vh']);

function runBinary(binary, args, cwd) {
  return new Promise((resolve, reject) => {
    const process = spawn(binary, args, {cwd});
    let stderr = '';
    process.stderr.on('data', chunk => { stderr += chunk.toString(); });
    process.on('error', reject);
    process.on('close', code => resolve({code, stderr}));
  });
}

function spawnErrorMessage(error, binary) {
  if (error.code === 'ENOENT') {
    return `svlens executable not found: '${binary}'. Set svlens.binary to the ` +
      'svlens executable (an absolute path, a path relative to the workspace folder, ' +
      'or a command on PATH).';
  }
  if (error.code === 'EACCES') {
    return `svlens executable is not runnable: '${binary}' (permission denied). ` +
      'Check svlens.binary.';
  }
  return `could not start '${binary}': ${error.message}`;
}

// svlens.extraArgs plus svlens.connArgs or svlens.cdcArgs, validated.
function analysisArgs(config, mode) {
  const args = [];
  for (const key of ['extraArgs', mode === 'conn' ? 'connArgs' : 'cdcArgs']) {
    const value = config.get(key) || [];
    if (!Array.isArray(value) || value.some(arg => typeof arg !== 'string')) {
      throw new Error(`svlens.${key} must be an array of strings.`);
    }
    const reserved = value.find(arg => RESERVED_ARGS.has(arg));
    if (reserved) {
      throw new Error(`svlens.${key} must not contain ${reserved}: the extension ` +
                      'sets --top (from svlens.top), --format, and -o itself.');
    }
    args.push(...value);
  }
  return args;
}

function isHdlDocument(document) {
  return HDL_LANGUAGES.has(document.languageId)
    || HDL_EXTENSIONS.has(path.extname(document.uri.fsPath).toLowerCase());
}

function firstErrorLine(stderr) {
  const lines = stderr.split(/\r?\n/).map(line => line.trim()).filter(Boolean);
  return lines.find(line => /\berror\b/i.test(line)) || lines[0] || '';
}

function severityOf(name) {
  if (name === 'ERROR') return vscode.DiagnosticSeverity.Error;
  if (name === 'WARN') return vscode.DiagnosticSeverity.Warning;
  return vscode.DiagnosticSeverity.Information;
}

// Explorer view of CDC crossings grouped by category. Nodes come from
// report.crossingTree(); this class only adapts them to VS Code tree items.
class CrossingTreeProvider {
  constructor() {
    this.groups = [];
    this.changed = new vscode.EventEmitter();
    this.onDidChangeTreeData = this.changed.event;
  }

  update(groups) {
    this.groups = groups;
    this.changed.fire();
  }

  getChildren(node) {
    return node ? node.items || [] : this.groups;
  }

  getTreeItem(node) {
    if (node.items) {
      const state = node.category === 'VIOLATION'
        ? vscode.TreeItemCollapsibleState.Expanded
        : vscode.TreeItemCollapsibleState.Collapsed;
      return new vscode.TreeItem(node.label, state);
    }
    const item = new vscode.TreeItem(node.label, vscode.TreeItemCollapsibleState.None);
    item.description = node.description;
    item.tooltip = node.tooltip;
    if (node.location) {
      const {file, line, column} = node.location;
      item.command = {
        command: 'vscode.open',
        title: 'Open crossing location',
        arguments: [vscode.Uri.file(file),
                    {selection: new vscode.Range(line, column, line, column)}],
      };
    }
    return item;
  }
}

function activate(context) {
  const diagnostics = vscode.languages.createDiagnosticCollection('svlens');
  const cdcDiagnostics = vscode.languages.createDiagnosticCollection('svlens-cdc');
  const compileDiagnostics = vscode.languages.createDiagnosticCollection('svlens-compile');
  const output = vscode.window.createOutputChannel('svlens');
  const crossingView = new CrossingTreeProvider();
  context.subscriptions.push(
    diagnostics, cdcDiagnostics, compileDiagnostics, output, crossingView.changed,
    vscode.window.registerTreeDataProvider('svlens.cdcCrossings', crossingView));

  function publish(collection, grouped) {
    collection.clear();
    for (const [filename, issues] of grouped) {
      const entries = issues.map(issue => {
        const range = new vscode.Range(issue.line, issue.column,
                                       issue.line, issue.column + 1);
        const diagnostic = new vscode.Diagnostic(range, issue.message,
                                                 severityOf(issue.severity));
        diagnostic.code = issue.rule;
        diagnostic.source = 'svlens';
        return diagnostic;
      });
      collection.set(vscode.Uri.file(filename), entries);
    }
  }

  async function run(mode) {
    const editor = vscode.window.activeTextEditor;
    // In a multi-root workspace, use the folder of the active file.
    const folder = (editor && vscode.workspace.getWorkspaceFolder
                    && vscode.workspace.getWorkspaceFolder(editor.document.uri))
      || vscode.workspace.workspaceFolders?.[0];
    if (!folder) {
      vscode.window.showErrorMessage('Open a workspace before running svlens.');
      return;
    }
    const root = folder.uri.fsPath;
    const config = vscode.workspace.getConfiguration('svlens', folder.uri);
    let extraArgs;
    try {
      extraArgs = analysisArgs(config, mode);
    } catch (error) {
      vscode.window.showErrorMessage(`svlens ${mode}: ${error.message}`);
      return;
    }
    const filelist = config.get('filelist');
    const document = editor?.document;
    if (!filelist && (!document || !isHdlDocument(document))) {
      vscode.window.showErrorMessage(
        'svlens: open a SystemVerilog or Verilog file (.sv, .svh, .v, .vh) to analyze ' +
        'it, or set svlens.filelist to analyze a multi-file design.');
      return;
    }
    const top = config.get('top') || await vscode.window.showInputBox({prompt: 'Top module'});
    if (!top) return;
    const configuredBinary = config.get('binary') || 'svlens';
    const binary = configuredBinary.includes(path.sep) || configuredBinary.includes('/')
      ? path.resolve(root, configuredBinary) : configuredBinary;
    const sources = filelist ? ['-F', path.resolve(root, filelist)] : [document.uri.fsPath];

    output.appendLine(`svlens ${mode}: analyzing ` +
                      (filelist ? `filelist ${sources[1]}` : `active file ${sources[0]}`) +
                      ` with top ${top} (working directory ${root})`);
    if (!filelist && document.isDirty) {
      output.appendLine('  note: the active file has unsaved changes; svlens reads the ' +
                        'saved file on disk.');
    }
    compileDiagnostics.clear();
    const temp = fs.mkdtempSync(path.join(os.tmpdir(), 'svlens-vscode-'));
    try {
      const args = [mode, '--top', top, '--format', 'json', '-o', temp,
                    ...extraArgs, ...sources];
      let result;
      try {
        result = await runBinary(binary, args, root);
      } catch (error) {
        throw new Error(spawnErrorMessage(error, binary));
      }
      if (result.stderr.trim()) output.appendLine(result.stderr.trimEnd());
      if (result.code === TOOL_ERROR_EXIT || result.code === null) {
        const {grouped} = compilerDiagnostics(result.stderr, root);
        publish(compileDiagnostics, grouped);
        const located = [...grouped.values()].reduce((sum, items) => sum + items.length, 0);
        throw new Error(
          (result.code === null ? 'svlens was terminated' : `failed (exit ${result.code})`) +
          (firstErrorLine(result.stderr) ? `: ${firstErrorLine(result.stderr)}` : '') +
          (located ? ` (${located} compiler diagnostic(s) in the Problems panel)` : '') +
          '. See the svlens output channel for details.');
      }
      const reportName = mode === 'conn' ? 'connect_report.json' : 'cdc_report.json';
      const reportPath = path.join(temp, reportName);
      if (!fs.existsSync(reportPath)) {
        throw new Error(`svlens exited ${result.code} without writing ${reportName}` +
                        (firstErrorLine(result.stderr) ? `: ${firstErrorLine(result.stderr)}` : '.'));
      }
      const report = JSON.parse(fs.readFileSync(reportPath, 'utf8'));
      if (mode === 'conn') {
        const located = locatedIssues(report, root);
        publish(diagnostics, located.grouped);
        output.appendLine(locationSummary('Connectivity', report.issues?.length || 0,
                                          'issues', located));
      } else {
        const located = locatedCrossings(report, root);
        publish(cdcDiagnostics, located.grouped);
        crossingView.update(crossingTree(report, root));
        output.appendLine(locationSummary('CDC', report.crossings?.length || 0,
                                          'crossings', located));
        for (const crossing of report.crossings || []) {
          if (crossing.category === 'VIOLATION' || crossing.category === 'CAUTION') {
            output.appendLine(`${crossing.category} ${crossing.rule}: ` +
                              `${crossing.source} -> ${crossing.dest}`);
          }
        }
      }
      output.show(true);
    } catch (error) {
      // Drop findings from an earlier run so stale locations are not shown
      // as if they belonged to the current sources.
      if (mode === 'conn') {
        diagnostics.clear();
      } else {
        cdcDiagnostics.clear();
        crossingView.update([]);
      }
      output.appendLine(`svlens ${mode}: ${error.message}`);
      vscode.window.showErrorMessage(`svlens ${mode}: ${error.message}`);
    } finally {
      fs.rmSync(temp, {recursive: true, force: true});
    }
  }

  context.subscriptions.push(
    vscode.commands.registerCommand('svlens.runConn', () => run('conn')),
    vscode.commands.registerCommand('svlens.runCdc', () => run('cdc')),
  );
}

module.exports = {activate};
