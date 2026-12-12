const assert = require('node:assert/strict');
const test = require('node:test');
const path = require('node:path');
const {locatedIssues, locatedCrossings, crossingTree, compilerDiagnostics,
       locationSummary} = require('../report');

test('maps only source-backed issues to diagnostic positions', () => {
  const root = path.resolve('workspace');
  const report = {issues: [
    {file: 'rtl/top.sv', line: 12, column: 3, severity: 'ERROR',
     type: 'WIDTH_MISMATCH', detail: '8 to 16', port: 'top.u_a.o'},
    {severity: 'INFO', type: 'CONVENTION', detail: 'missing location'},
  ]};
  const {grouped, withoutLocation} = locatedIssues(report, root);
  assert.equal(grouped.size, 1);
  assert.equal(withoutLocation, 1);
  assert.deepEqual(grouped.get(path.join(root, 'rtl/top.sv'))[0], {
    line: 11, column: 2, severity: 'ERROR', rule: 'WIDTH_MISMATCH',
    message: '8 to 16',
  });
});

test('maps source-backed CDC crossings to their destination FF', () => {
  const root = path.resolve('workspace');
  const {grouped, withoutLocation} = locatedCrossings({crossings: [
    {dest_file: 'rtl/sync.sv', dest_line: 9, dest_column: 5,
     source: 'top.q_a', dest: 'top.q_b', category: 'VIOLATION', rule: 'Ac_cdc01'},
  ]}, root);
  assert.equal(withoutLocation, 0);
  assert.equal(grouped.get(path.join(root, 'rtl/sync.sv'))[0].line, 8);
});

test('keeps report paths outside the workspace and counts them separately', () => {
  const root = path.resolve('workspace');
  const located = locatedIssues({issues: [
    {file: '../shared/fifo.sv', line: 2, type: 'CONVENTION'},
    {file: path.resolve('/abs/ip/core.sv'), line: 7, type: 'WIDTH_MISMATCH'},
    {file: 'rtl/top.sv', line: 1, type: 'WIDTH_MISMATCH'},
  ]}, root);
  assert.deepEqual([...located.grouped.keys()],
                   [path.resolve('shared/fifo.sv'), path.resolve('/abs/ip/core.sv'),
                    path.join(root, 'rtl/top.sv')]);
  assert.equal(located.withoutLocation, 0);
  assert.equal(located.outsideWorkspace, 2);
  assert.equal(locationSummary('Connectivity', 3, 'issues', located),
               'Connectivity: 3 issues; 0 without a source location; 2 in files outside ' +
               'the workspace folder (listed in the Problems panel).');
  assert.equal(locationSummary('CDC', 1, 'crossings', {withoutLocation: 1, outsideWorkspace: 0}),
               'CDC: 1 crossings; 1 without a source location.');
});

test('a recognized synchronizer is not described as needing synchronization', () => {
  const root = path.resolve('workspace');
  const synchronized = {category: 'INFO', rule: 'Ac_cdc01', source: 'top.a', dest: 'top.b',
                        sync_type: 'two_ff', recommendation: '',
                        rationale: 'CDC synchronization is required.',
                        dest_file: 'rtl/sync.sv', dest_line: 3};
  const {grouped} = locatedCrossings({crossings: [synchronized]}, root);
  const [diagnostic] = grouped.get(path.join(root, 'rtl/sync.sv'));
  assert.equal(diagnostic.message,
               'top.a → top.b: synchronized by a recognized two_ff synchronizer; ' +
               'no action required');
  assert.equal(crossingTree({crossings: [synchronized]}, root)[0].items[0].tooltip,
               'synchronized by a recognized two_ff synchronizer; no action required');
});

test('parses compiler diagnostics from svlens stderr', () => {
  const root = path.resolve('workspace');
  const stderr = [
    'rtl/bad.sv:2:16: error: expected expression',
    '  assign b = a +;',
    '               ^',
    '\x1b[1mrtl/bad.sv:5:1: \x1b[33mwarning: \x1b[0mimplicit net',
    '/abs/lib.sv:10:3: note: declared here',
    'svlens conn: error: elaboration reported 1 error(s)',
  ].join('\n');
  const {grouped, withoutLocation} = compilerDiagnostics(stderr, root);
  assert.equal(withoutLocation, 0);
  assert.deepEqual(grouped.get(path.join(root, 'rtl/bad.sv')), [
    {line: 1, column: 15, severity: 'ERROR', rule: undefined, message: 'expected expression'},
    {line: 4, column: 0, severity: 'WARN', rule: undefined, message: 'implicit net'},
  ]);
  assert.equal(grouped.get(path.resolve('/abs/lib.sv'))[0].severity, 'INFO');
  assert.equal(compilerDiagnostics('', root).grouped.size, 0);
});

test('groups CDC crossings by category in severity order', () => {
  const root = path.resolve('workspace');
  const tree = crossingTree({crossings: [
    {id: 'INFO-1', category: 'INFO', rule: 'Ac_cdc12', source: 'top.a', dest: 'top.b'},
    {id: 'VIOLATION-1', category: 'VIOLATION', rule: 'Ac_cdc01',
     source: 'top.q_a', dest: 'top.q_b', source_domain: 'clk_a', dest_domain: 'clk_b',
     dest_file: 'rtl/sync.sv', dest_line: 9, dest_column: 5,
     recommendation: 'use a 2-FF synchronizer'},
    {id: 'CAUTION-1', category: 'CAUTION', source: 'top.c', dest: 'top.d'},
    {id: 'VIOLATION-2', category: 'VIOLATION', rule: 'Ac_cdc01',
     source: 'top.e', dest: 'top.f'},
  ]}, root);
  assert.deepEqual(tree.map(group => group.label),
                   ['VIOLATION (2)', 'CAUTION (1)', 'INFO (1)']);
  assert.deepEqual(tree[0].items[0], {
    id: 'VIOLATION-1',
    label: 'Ac_cdc01: top.q_a → top.q_b',
    description: 'clk_a → clk_b',
    tooltip: 'use a 2-FF synchronizer',
    location: {file: path.join(root, 'rtl/sync.sv'), line: 8, column: 4,
               outsideWorkspace: false},
  });
  // Location-free crossings stay browsable instead of being dropped.
  assert.equal(tree[0].items[1].location, null);
  assert.equal(tree[1].items[0].label, 'CDC: top.c → top.d');
});

test('tree locations fall back to the source and include files outside the workspace', () => {
  const root = path.resolve('workspace');
  const tree = crossingTree({crossings: [
    {category: 'CAUTION', source: 'a', dest: 'b', source_file: 'rtl/a.sv', source_line: 3},
    {category: 'CAUTION', source: 'c', dest: 'd', dest_file: '../out.sv', dest_line: 1},
  ]}, root);
  assert.deepEqual(tree[0].items[0].location,
                   {file: path.join(root, 'rtl/a.sv'), line: 2, column: 0,
                    outsideWorkspace: false});
  assert.deepEqual(tree[0].items[1].location,
                   {file: path.resolve('out.sv'), line: 0, column: 0, outsideWorkspace: true});
});

test('empty or missing crossings produce an empty tree', () => {
  assert.deepEqual(crossingTree({}, path.resolve('workspace')), []);
});
