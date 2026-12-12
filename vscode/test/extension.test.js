const assert = require('node:assert/strict');
const fs = require('node:fs');
const Module = require('node:module');
const os = require('node:os');
const path = require('node:path');
const test = require('node:test');

// Minimal stand-in for the `vscode` API surface the extension touches, so the
// command and tree-view glue can be exercised without a running editor.
function fakeVscode({root = '/ws', settings = {}, activeFile = path.join(root, 'top.sv'),
                     languageId = 'systemverilog', isDirty = false} = {}) {
  const registered = {commands: new Map(), trees: new Map(), errors: [], output: [],
                      collections: new Map()};
  class EventEmitter {
    constructor() { this.listeners = []; this.event = fn => this.listeners.push(fn); }
    fire(value) { for (const fn of this.listeners) fn(value); }
    dispose() {}
  }
  class TreeItem {
    constructor(label, collapsibleState) {
      this.label = label;
      this.collapsibleState = collapsibleState;
    }
  }
  class Range {
    constructor(startLine, startColumn, endLine, endColumn) {
      Object.assign(this, {startLine, startColumn, endLine, endColumn});
    }
  }
  class Diagnostic {
    constructor(range, message, severity) { Object.assign(this, {range, message, severity}); }
  }
  const collection = name => {
    const entries = new Map();
    registered.collections.set(name, entries);
    return {clear() { entries.clear(); }, set(uri, items) { entries.set(uri.fsPath, items); },
            dispose() {}};
  };
  const folder = {uri: {fsPath: root}};
  const api = {
    EventEmitter, TreeItem, Range, Diagnostic,
    TreeItemCollapsibleState: {None: 0, Collapsed: 1, Expanded: 2},
    DiagnosticSeverity: {Error: 0, Warning: 1, Information: 2},
    Uri: {file: fsPath => ({fsPath})},
    languages: {createDiagnosticCollection: collection},
    window: {
      createOutputChannel: () => ({appendLine: line => registered.output.push(line),
                                   show() {}, dispose() {}}),
      registerTreeDataProvider: (id, provider) => {
        registered.trees.set(id, provider);
        return {dispose() {}};
      },
      showErrorMessage: message => registered.errors.push(message),
      showInputBox: async () => undefined,
      activeTextEditor: activeFile
        ? {document: {uri: {fsPath: activeFile}, languageId, isDirty}} : undefined,
    },
    workspace: {
      workspaceFolders: [folder],
      getWorkspaceFolder: () => folder,
      getConfiguration: () => ({
        get: key => ({top: 'top', binary: '/nonexistent/svlens', ...settings})[key],
      }),
    },
    commands: {
      registerCommand: (id, fn) => {
        registered.commands.set(id, fn);
        return {dispose() {}};
      },
    },
  };
  return {api, registered};
}

function loadExtension(api) {
  const extensionPath = path.join(__dirname, '..', 'extension.js');
  const originalLoad = Module._load;
  Module._load = function (request, ...rest) {
    return request === 'vscode' ? api : originalLoad.call(this, request, ...rest);
  };
  try {
    delete require.cache[require.resolve(extensionPath)];
    return require(extensionPath);
  } finally {
    Module._load = originalLoad;
  }
}

// A workspace folder with a fake svlens executable. The fake records its
// argv, writes `report` (or report(root) when a function) into the -o
// directory unless it is undefined, echoes `stderr`, and exits with `exit`.
function fakeWorkspace(t, {exit = 0, report, stderr = ''}) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'svlens-ext-test-'));
  t.after(() => fs.rmSync(root, {recursive: true, force: true}));
  if (typeof report === 'function') report = report(root);
  const binary = path.join(root, 'fake-svlens');
  fs.writeFileSync(binary, `#!${process.execPath}
const fs = require('node:fs');
const path = require('node:path');
const args = process.argv.slice(2);
fs.writeFileSync(${JSON.stringify(path.join(root, 'argv.json'))}, JSON.stringify(args));
const out = args[args.indexOf('-o') + 1];
const report = ${JSON.stringify(report === undefined ? null : JSON.stringify(report))};
if (report !== null) {
  fs.writeFileSync(path.join(out, args[0] === 'conn' ? 'connect_report.json' : 'cdc_report.json'), report);
}
process.stderr.write(${JSON.stringify(stderr)});
process.exit(${exit});
`, {mode: 0o755});
  fs.writeFileSync(path.join(root, 'top.sv'), 'module top; endmodule\n');
  const argv = () => JSON.parse(fs.readFileSync(path.join(root, 'argv.json'), 'utf8'));
  return {root, binary, argv};
}

test('registers the CDC crossing view and renders grouped crossings', () => {
  const {api, registered} = fakeVscode();
  loadExtension(api).activate({subscriptions: []});
  const provider = registered.trees.get('svlens.cdcCrossings');
  assert.ok(provider, 'svlens.cdcCrossings tree provider not registered');

  const {crossingTree} = require('../report');
  provider.update(crossingTree({crossings: [
    {id: 'VIOLATION-1', category: 'VIOLATION', rule: 'Ac_cdc01',
     source: 'top.q_a', dest: 'top.q_b', dest_file: 'rtl/sync.sv', dest_line: 9},
    {id: 'CAUTION-1', category: 'CAUTION', source: 'top.c', dest: 'top.d'},
  ]}, '/ws'));

  const groups = provider.getChildren();
  assert.equal(groups.length, 2);
  const violationGroup = provider.getTreeItem(groups[0]);
  assert.equal(violationGroup.label, 'VIOLATION (1)');
  assert.equal(violationGroup.collapsibleState, api.TreeItemCollapsibleState.Expanded);
  assert.equal(provider.getTreeItem(groups[1]).collapsibleState,
               api.TreeItemCollapsibleState.Collapsed);

  const [located] = provider.getChildren(groups[0]);
  const locatedItem = provider.getTreeItem(located);
  assert.equal(locatedItem.command.command, 'vscode.open');
  assert.equal(locatedItem.command.arguments[0].fsPath, path.resolve('/ws', 'rtl/sync.sv'));
  assert.equal(locatedItem.command.arguments[1].selection.startLine, 8);

  const [unlocated] = provider.getChildren(groups[1]);
  assert.equal(provider.getTreeItem(unlocated).command, undefined);
});

test('a missing executable clears the crossing view and names svlens.binary', async () => {
  const {api, registered} = fakeVscode({root: os.tmpdir()});
  loadExtension(api).activate({subscriptions: []});
  const provider = registered.trees.get('svlens.cdcCrossings');
  provider.update([{category: 'VIOLATION', label: 'VIOLATION (1)', items: []}]);

  // The configured binary does not exist, so the run fails without a report.
  await registered.commands.get('svlens.runCdc')();
  assert.deepEqual(provider.getChildren(), []);
  assert.equal(registered.errors.length, 1);
  assert.match(registered.errors[0], /svlens executable not found: '\/nonexistent\/svlens'/);
  assert.match(registered.errors[0], /Set svlens\.binary/);
  assert.doesNotMatch(registered.errors[0], /ENOENT/);
});

test('exit 255 is a failure and compiler diagnostics reach the Problems panel', async t => {
  const stderr = 'rtl/bad.sv:2:16: error: expected expression\n' +
    '  assign b = a +;\n               ^\n' +
    'svlens conn: error: elaboration reported 1 error(s)\n';
  const work = fakeWorkspace(t, {exit: 255, stderr, report: {issues: []}});
  const {api, registered} = fakeVscode({root: work.root, activeFile: path.join(work.root, 'top.sv'),
                                        settings: {binary: work.binary}});
  loadExtension(api).activate({subscriptions: []});
  await registered.commands.get('svlens.runConn')();

  assert.equal(registered.errors.length, 1);
  assert.match(registered.errors[0], /failed \(exit 255\): rtl\/bad\.sv:2:16: error: expected expression/);
  assert.match(registered.errors[0], /1 compiler diagnostic\(s\) in the Problems panel/);
  const compile = registered.collections.get('svlens-compile');
  const [diagnostic] = compile.get(path.join(work.root, 'rtl/bad.sv'));
  assert.equal(diagnostic.message, 'expected expression');
  assert.deepEqual([diagnostic.range.startLine, diagnostic.range.startColumn], [1, 15]);
  assert.equal(diagnostic.severity, api.DiagnosticSeverity.Error);
  assert.equal(registered.collections.get('svlens').size, 0, 'no stale conn findings');
  assert.ok(registered.output.some(line => line.includes('assign b = a +;')));
});

test('finding-count exits are completed runs, including findings outside the workspace',
     async t => {
  // svlens writes paths relative to its working directory (the workspace
  // folder), so shared RTL outside it appears as ../shared-ip/fifo.sv.
  const work = fakeWorkspace(t, {exit: 1, report: root => ({issues: [
    {type: 'WIDTH_MISMATCH', severity: 'ERROR', detail: '8 to 16', file: 'top.sv', line: 1},
    {type: 'DANGLING_OUTPUT', severity: 'WARN', detail: 'unused',
     file: path.relative(root, path.join(path.dirname(root), 'shared-ip', 'fifo.sv')),
     line: 4},
  ]})});
  const {api, registered} = fakeVscode({root: work.root, activeFile: path.join(work.root, 'top.sv'),
                                        settings: {binary: work.binary}});
  loadExtension(api).activate({subscriptions: []});
  await registered.commands.get('svlens.runConn')();

  assert.deepEqual(registered.errors, []);
  const conn = registered.collections.get('svlens');
  assert.equal(conn.get(path.join(work.root, 'top.sv')).length, 1);
  const [outside] = conn.get(path.join(path.dirname(work.root), 'shared-ip', 'fifo.sv'));
  assert.equal(outside.range.startLine, 3, 'out-of-workspace finding was dropped');
  assert.ok(registered.output.includes(
    'Connectivity: 2 issues; 0 without a source location; 1 in files outside the ' +
    'workspace folder (listed in the Problems panel).'), registered.output.join('\n'));
});

test('analysis option settings are passed to svlens', async t => {
  const work = fakeWorkspace(t, {exit: 0, report: {crossings: []}});
  const {api, registered} = fakeVscode({root: work.root, activeFile: path.join(work.root, 'top.sv'),
    settings: {binary: work.binary, extraArgs: ['-I', 'rtl/include'],
               cdcArgs: ['--sdc', 'syn/clocks.sdc'], connArgs: ['--check-protocol']}});
  loadExtension(api).activate({subscriptions: []});
  await registered.commands.get('svlens.runCdc')();

  assert.deepEqual(registered.errors, []);
  const argv = work.argv();
  assert.deepEqual(argv.slice(0, 5), ['cdc', '--top', 'top', '--format', 'json']);
  assert.deepEqual(argv.slice(7), ['-I', 'rtl/include', '--sdc', 'syn/clocks.sdc',
                                   path.join(work.root, 'top.sv')]);
});

test('reserved analysis arguments are rejected before running svlens', async t => {
  const work = fakeWorkspace(t, {exit: 0, report: {issues: []}});
  const {api, registered} = fakeVscode({root: work.root, activeFile: path.join(work.root, 'top.sv'),
    settings: {binary: work.binary, connArgs: ['-o', 'elsewhere']}});
  loadExtension(api).activate({subscriptions: []});
  await registered.commands.get('svlens.runConn')();

  assert.equal(registered.errors.length, 1);
  assert.match(registered.errors[0], /svlens\.connArgs must not contain -o/);
  assert.equal(fs.existsSync(path.join(work.root, 'argv.json')), false);
});

test('without a filelist only SystemVerilog/Verilog files are analyzed', async t => {
  const work = fakeWorkspace(t, {exit: 0, report: {issues: []}});
  const filelist = path.join(work.root, 'rtl.f');
  const {api, registered} = fakeVscode({root: work.root, activeFile: filelist,
                                        languageId: 'plaintext',
                                        settings: {binary: work.binary}});
  loadExtension(api).activate({subscriptions: []});
  await registered.commands.get('svlens.runConn')();

  assert.equal(registered.errors.length, 1);
  assert.match(registered.errors[0], /open a SystemVerilog or Verilog file/);
  assert.match(registered.errors[0], /set svlens\.filelist/);
  assert.equal(fs.existsSync(path.join(work.root, 'argv.json')), false);
});

test('the output channel says what is analyzed and warns about unsaved edits', async t => {
  const work = fakeWorkspace(t, {exit: 0, report: {issues: []}});
  const active = path.join(work.root, 'top.sv');
  const {api, registered} = fakeVscode({root: work.root, activeFile: active, isDirty: true,
                                        settings: {binary: work.binary}});
  loadExtension(api).activate({subscriptions: []});
  await registered.commands.get('svlens.runConn')();

  assert.deepEqual(registered.errors, []);
  assert.ok(registered.output.includes(
    `svlens conn: analyzing active file ${active} with top top (working directory ${work.root})`),
    registered.output.join('\n'));
  assert.ok(registered.output.some(line => line.includes('unsaved changes')));
});

test('a filelist is passed with -F relative to the workspace folder', async t => {
  const work = fakeWorkspace(t, {exit: 0, report: {issues: []}});
  const {api, registered} = fakeVscode({root: work.root, activeFile: undefined,
    settings: {binary: work.binary, filelist: 'rtl/files.f'}});
  loadExtension(api).activate({subscriptions: []});
  await registered.commands.get('svlens.runConn')();

  assert.deepEqual(registered.errors, []);
  assert.deepEqual(work.argv().slice(-2), ['-F', path.join(work.root, 'rtl/files.f')]);
});
