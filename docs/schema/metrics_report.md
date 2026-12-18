# metrics_report.json schema contract (stable-now)

This document records the **stable-now** contract for `svlens metrics` output.
The schema defines deterministic, quantitative guardrails for RTL complexity
based on backward transformation cones and repeated bit-lane normalization.

`svlens metrics --format json` (the default) or `--format all` writes this
file; `svlens all` always writes it as `metrics/metrics_report.json`. The
file in a `file:line` location is relative to the directory svlens ran in
when the file is below it, and absolute otherwise, never `../`.

## Determinism rules

- `roots[]` ordering: `root_kind` ascending, then `root_id` ascending
- `normalization.groups[]` ordering: `signature` ascending
- `ff_paths[]` ordering: `source_ff`, `dest_ff`
- Same input + same options => identical JSON output

## Top-level keys
- `version` -- report format version, `"1.3"` (see [Versions](#versions))
- `tool_version` -- svlens version, e.g. `"0.4.0"`
- `top` -- the `--top` module
- `options` -- run options a baseline must share
- `summary`
- `analysis`
- `roots` -- limited by `--topk`
- `ff_paths`
- `normalization`
- `unsupported`
- optional `baseline_diff` -- present only with `--baseline`
- optional `cone_detail` -- present only with `--emit-cones`
- optional `raw_graph` -- present only with `--emit-raw-graph`

## `options`
- `roots` -- the `--roots` selection: `outputs`, `ffd`, or `all`
- `topk` -- the `--topk` value; `0` means every root is listed
- `max_depth` -- the `--max-depth` value
- `max_for_unroll` -- the `--max-for-unroll` value
- `normalize_bit_lanes` -- `false` with `--no-normalize-bit-lanes`
- `lane_min_width` -- the `--lane-min-width` value

The last four change the measured numbers, so a `--baseline` must have been
written with the same values.

## `summary`

`summary` and `analysis` always describe every analyzed root, whatever
`--topk` is.

- `outputs_analyzed`
- `ff_d_roots_analyzed`
- `cones_analyzed`
- `approximate_cones`
- `unsupported_count` -- unsupported-construct events (the sum of
  `unsupported[*].count`)
- `roots_listed` -- number of entries in `roots[]`
- `roots_truncated` -- `true` when `--topk` left roots out of `roots[]`. A
  truncated report cannot be used as a `--baseline`.

## `analysis`
- `raw_transform_count` -- sum of `raw_node_count` over the analyzed roots
- `normalized_transform_count` -- sum of `normalized_transform_count`
- `repeated_lane_groups` -- sum of `repeated_lane_group_count` over the
  analyzed roots. `normalization.groups` summarizes group shapes by
  signature, so its length can be smaller.
- `ff_to_ff_paths` -- number of entries in `ff_paths[]`
- `max_output_cone` -- largest `raw_node_count` of an `output` root
- `max_ffd_cone` -- largest `raw_node_count` of an `ff_d` root

## `roots[*]`

With `--topk N`, `roots[]` (and `cone_detail[]`) list only the N roots with
the largest `raw_node_count`, ties broken by `root_kind`, then `root_id`,
in report order.

- `root_id` -- the output port, or the register a `ff_d` root feeds. A
  register's root is named after the register: a `<=` target of a register
  block, or an `=` target whose held value is read. Variables of unnamed
  begin/end blocks are named `unnamedblk<N>.<var>`, N counting such blocks in
  their scope.
- `root_kind` -- `output` or `ff_d`
- `raw_node_count` -- transform nodes in the backward cone, counted as
  written: a case of distinct constant items is one N-input mux node however
  many items it has, while the same mux written as nested `?:` is one node
  per `?:`. `logic_depth_est` and `gate_cost_proxy` are the same for both
  forms.
- `logic_depth_est` -- longest path of logic levels; wiring such as assigns,
  port links, selects, concatenations and casts counts 0; a mux over N data
  inputs counts ceil(log2 N). `--max-depth N` keeps logic up to N such levels
  from the root on its shortest path; a cone cut by it is `approximate`.
- `max_fanout` -- maximum number of distinct transform nodes consuming any
  signal in this cone, counted across the whole extracted graph
- `gate_cost_proxy` -- uncalibrated operation-weighted logic cost; wiring
  costs zero, adders and multipliers scale with width, and a mux over N data
  inputs costs 3*width*(N-1), the cost of N-1 2:1 muxes. Not a mapped cell
  count.
- `normalized_transform_count` -- node count after collapsing repeated lanes
- `repeated_lane_group_count` -- lane groups collapsed in this cone
- `source_inputs` -- primary inputs feeding the cone
- `source_ffs` -- FF outputs feeding the cone
- `approximate` -- `true` when the cone is a lower bound: it reaches an
  unsupported construct or is cut by `--max-depth`. Every root with
  `approximate: true` is named in the `roots` of at least one
  `unsupported[]` entry.

Cone semantics: a read sees earlier writes in the same procedural block,
including bit writes. A read after part writes that cover the whole variable
(or the whole part read), such as `f[3:0] = ...; f[7:4] = ...` or
`rev[i] = ...` for every `i`, does not read the variable's value from before
the block.

Function variables: a variable of an inlined function that every path
assigns, whole or by parts that together cover it (a default followed by a
conditional override, such as `f = x; if (en) f[0] = 0;`), stays exact.
Bits that some path leaves unassigned are an unknown value, not a source
input: the roots that read them are approximate, with a `function_call`
event `function F inlined approximately: it reads F.V before writing it`.

Calls that are not inlined (an interface function, a task or function
called as a statement, a call over the inlining budget) depend on their
arguments and on the signals their body reads; an interface subroutine
reads the interface instance's signals. Writes through modports, hierarchical
paths and interface subroutines are linked to the interface signal they name
(`bus.data`, `bus.q`); an `always_ff` write through a modport gives an
`ff_d` root named after the interface register. Reads through interface
ports or hierarchical references stay approximate (an `expression` event),
but their cones continue into the named signal, and a constant part or
packed-struct field select (`b.data[7:4]`, `b.req.addr`) reads only that
part.

## `ff_paths[*]`

One entry per (source register, destination register) pair where the
source's Q reaches the destination's D.

- `source_ff`
- `dest_ff`
- `has_comb_logic` -- per source register: some path from that register's Q
  to the destination's D passes at least one logic level; wiring (renames,
  selects, concatenations, casts, port connections) is not logic
- `comb_signal_count` -- describes the destination's whole D cone
- `normalized_comb_count` -- describes the destination's whole D cone
- `sync_type` -- per source register: `unknown` when the destination cone is
  approximate, else `combinational` when `has_comb_logic`, else `direct`
  (`q2 <= q1`; `q3 = q2` in `always_ff`; `q1` into
  `q3 <= {q1[7:4], q2[3:0] & a[3:0]}`)
- `path` -- signals of the destination's D cone
- `approximate` -- the destination's D cone is approximate
- `provenance_level` -- `partial_slice` or `provenance_backed`

`comb_signal_count`, `normalized_comb_count`, `path` and `approximate`
describe the destination's whole D cone, so they are the same for every
source of one destination.

## `normalization`
- `enabled`
- `lane_min_width`
- `groups`

Nodes collapse into one lane group only when they differ only in bit-lane or
generate/instance-array index and no member reads (through the cone) another
member's result; a serial chain is not collapsed.

## `normalization.groups[*]`
- `signature` -- `<op>[:<detail>]:<width>:<input count>`
- `multiplicity` -- lanes in the groups with this signature, summed over roots
- `representative_width`
- `collapsed_from` -- nodes collapsed into these groups, summed over roots

## `unsupported[*]`

One entry per kind, sorted by `kind`.

- `kind` -- see the table below
- `count` -- events of this kind
- optional `examples` -- at most 3, each
  `<detail> at <file:line>; affects roots: <kind:id>, ...`; at most 10 roots
  are named, then `, ... (N more)`
- `source_locs` -- sorted unique `file:line` list
- `roots` -- sorted `root_kind:root_id` list of the roots made approximate

| Kind | Detail |
|---|---|
| `procedural_block` | `unsupported procedural block kind: always_latch` (also `initial`, `final`); `always block without an @* or edge event control, analyzed as always @*` |
| `procedural_statement` | while/repeat/forever/foreach loops, fork/join, `return` and other statements in a procedural block |
| `sensitivity_list` | `sensitivity list misses <signals>, analyzed as always @*` |
| `for_loop_too_large` | `for loop runs more than N iterations (--max-for-unroll N); body analyzed once` |
| `for_loop_dynamic_bounds` | `for loop bounds or steps are not elaboration-time constants; body analyzed once` |
| `function_call` | `system function $x is not modeled`; `function F is not inlined: <reason>`; `function F inlined approximately: it reads F.V before writing it` (recorded only when the call's value depends on bits of V that some path leaves unassigned); `function F inlined approximately: no return value is assigned`; `function F called as a statement is not inlined; the signals it writes are approximate` |
| `inline_budget` | `function F is not inlined: inlining budget exceeded (524288 nodes and calls for the whole design)`: the whole design has inlined 524288 nodes and calls, so later calls are not inlined (which calls lose inlining follows visit order) |
| `task_call` | `task T called as a statement is not inlined; the signals it writes are approximate` |
| `unpacked_member` | `member X of an unpacked struct or union is a separate signal, not linked to whole-variable reads and writes` |
| `assignment_target` | a nested concatenation or another unsupported expression as an assignment target; its signals are not linked |
| `inout_concat` | an inout port connected to a concatenation that cannot be linked slice by slice; linked as a whole signal |
| `expression` | `unsupported expression kind: <kind>`, for example `unsupported expression kind: HierarchicalValue` for a read through an interface port or a hierarchical reference (its cone still continues into the named signal) |
| `depth_limit` | `cone cut at --max-depth N logic levels` |

`function F is not inlined` reasons: `it is a task`, `it is a DPI import`,
`it is a class method`, `it is declared in interface|module|program D,
outside the calling instance`, `it is recursive`, `calls are nested more
than 64 deep`, `inlining budget exceeded (65536 nodes and calls for one
outermost call)`, `it has output, inout or ref arguments`, `it returns before
its last statement`, `it assigns X, which is declared outside it`, `its call
of G assigns X, which is declared outside it`. The per-call budget (65536,
one outermost call) is a `function_call` reason; the design-wide budget
(524288 for the whole design) is the separate `inline_budget` kind. A call
made as a statement is reported only when it writes a signal (output
arguments, or outside assignments including those of nested calls).

## `baseline_diff` (with `--baseline`)

Roots are matched by `root_kind` + `root_id`. A matched root regresses when
`raw_node_count` or `logic_depth_est` grows, or when it becomes approximate
(`approximate: true` now, `false` in the baseline: a lower bound cannot show
that it did not grow); a new root regresses when its `raw_node_count` > 0
(the baseline cannot vouch for it); shrinking and removed roots are
improvements. `--fail-on-regression` exits 2 when
`regressions` > 0. A baseline root without `approximate` (a hand-written
report) never "becomes approximate"; a non-boolean `approximate` makes the
baseline invalid (exit 255).

A root approximate in both runs is compared by lower bounds, so the gate
cannot prove it unchanged or improved: it regresses when `raw_node_count` or
`logic_depth_est` grows, but a drop is not an improvement (`regression` and
`improvement` are both `false`).

The baseline must be a complete `metrics_report.json`: a report written with
`--topk`, for another `--top`, with a different `--roots` selection, with a
different `--max-depth`, `--max-for-unroll`, `--lane-min-width` or bit-lane
normalization (`options`), or by svlens 0.3.x (which lists a root key twice)
is rejected with exit 255. A baseline whose `tool_version` or `version`
differs from this run's is compared with a warning (cone rules can change
between versions). An option the baseline does not record (a report written
before svlens recorded it) is not checked; a warning names it. The warnings
go to stderr and to `warnings`, so an archived report keeps them.

- `baseline` -- the path as given on the command line; for a pipe this is,
  e.g., `/dev/fd/63` or `/dev/stdin`
- `warnings` -- the baseline warnings in stderr order, each the text that
  follows `--baseline '<path>' ` on its stderr line (option names as
  `svlens metrics` spells them, also under `svlens all`); `[]` when there
  are none. `metrics_report.md` lists them under "Baseline warnings".
- `total_raw_delta` -- sum of `root_diffs[*].raw_delta`
- `total_norm_delta` -- sum of `root_diffs[*].norm_delta`
- `regressions`
- `improvements`
- `matched_roots`
- `new_roots`
- `removed_roots`
- `root_diffs` -- every current root in report order, then removed roots

## `baseline_diff.root_diffs[*]`
- `root_id`
- `root_kind`
- `raw_delta` -- current minus baseline; a new root carries its full value,
  a removed root the negated baseline value
- `depth_delta` -- the same for `logic_depth_est`
- `norm_delta` -- the same for `normalized_transform_count`
- `is_new`
- `is_removed`
- `became_approximate` -- a matched root that is approximate now but was not
  in the baseline; always a regression
- `regression`
- `improvement` -- never for a root that is approximate now

## `cone_detail[*]` (with `--emit-cones`)

One entry per root in `roots[]`, in the same order.

- `root_id`
- `nodes`

## `cone_detail[*].nodes[*]`
- `id` -- node id in the extracted graph (the same as `raw_graph`)
- `op` -- see the op values below
- `detail`
- `width` -- bit width
- `approx` -- the node exists because a construct was not decomposed

## `raw_graph` (with `--emit-raw-graph`)
- `node_count`
- `nodes`

## `raw_graph.nodes[*]`
- `id`
- `op` -- `alias`, `slice`, `concat`, `replicate`, `cast`, `unary`, `binary`,
  `mux`, `compare`, or `unknown`
- `detail` -- e.g. `assign`, `proc_assign`, `port_in`, `port_out`,
  `port_inout_in`, `port_inout_out`, `port_inout_out_slice[h:l]`,
  `part_merge` (a `concat` that merges part writes), `if_mux`, `ternary`,
  `case_mux` (inputs: the selector, one value per item, then the default or
  held value), `casez_mux`, `add`, `xor`, `eq`, `unsupported:<kind>`
- `output` -- the signal the node writes
- `inputs` -- the signals it reads
- `width`
- `approx`
- `source_loc` -- `file:line`

## Provenance level semantics

| Level | Meaning |
|---|---|
| `partial_slice` | The destination's D cone is approximate (unsupported constructs or `--max-depth`) |
| `provenance_backed` | Full backward cone extracted with provenance-preserving transform graph |

## Versions
- `1.3`, first written by svlens builds after the 0.5.3 release (their
  `tool_version` can still say `0.5.3`). Differs from `1.2` by
  `baseline_diff.warnings`.
- `1.2`, written by svlens 0.4.0 through 0.5.3. Differs from `1.1` by the
  `options` object (`roots`, `topk`, `max_depth`, `max_for_unroll`,
  `normalize_bit_lanes`, `lane_min_width`), `summary.roots_listed` and
  `summary.roots_truncated`, `unsupported[*].source_locs` and
  `unsupported[*].roots` (and examples that name their location and roots),
  `baseline_diff.baseline` and `baseline_diff.matched_roots`, and
  `root_diffs[*].became_approximate`, `regression` and `improvement`. Root
  ids and cone rules also changed. `--baseline` still reads a `1.x` report;
  one in another version is compared with a warning.
- `1.1` -- written by svlens 0.3.x and by 0.4.0 development builds before
  `1.2`. A `1.1` report without `options` cannot have its `--roots` or the
  measured options checked; the warning names them.

## Out of scope for MVP
- per-module aggregate scoring / CI threshold profiles
- function/task inlining beyond the rules above, `always_latch`,
  while/repeat/foreach loops, exact (non-approximate) reads through
  interface ports and hierarchical references
