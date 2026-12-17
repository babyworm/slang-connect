# cdc_report.json schema contract (stable-now)

This document records the **stable-now** Phase 1B contract.
Additional confidence / rationale fields remain provisional until CDC analytical-trust
milestones freeze them.

`svlens cdc --format json` (or `all`) writes this file. svlens cdc analyzes
only the design hierarchy under `--top`; flops, clocks and crossings of other
modules in the sources are not reported.

## Top-level keys
- `version` -- report format version, `"1.0"` (see [Versions](#versions))
- `tool_version` -- svlens version that wrote the report, e.g. `"0.4.0"`
- `summary`
- `structural` (only with `--extended-checks`)
- `domains`
- `reset_usage`
- `crossings`
- `unused_waivers` -- waiver-file entries that matched no crossing (always
  present; `[]` when none)

## `summary`
- `violations` -- crossings with category `VIOLATION`
- `cautions` -- crossings with category `CAUTION`
- `conventions` -- crossings with category `CONVENTION`
- `info` -- crossings with category `INFO`
- `waived` -- crossings with category `WAIVED`

The exit code is `violations` (plus `cautions` with `--strict`), capped at
254; see [`cli-help.md`](../cli-help.md#exit-codes).

## `structural`

The optional [extended checks](../cdc-extended-checks.md) add an inventory of the
elaborated design before waiver application and gated-crossing filtering.

- `flops` counts classified FF nodes.
- `clocks` gives each used or declared source, its `origin` (`sdc`, `sgdc`,
  `yaml`, `derived` or `inferred`), signal, master, FF count and nullable period in ns.
  SGDC clocks include `domain` and `edges_ns` (rise and fall times) when specified.
  A clock tag replaces the source name while `signal` retains the physical path.
- `clock_matrix` and `reset_matrix` count directed physical FF edges by
  clock domain and by local reset pin respectively. Each entry has `from`,
  `to` and `edges`. An absent pin is an empty string.
- `rdc_matrix` counts only same-clock RDC candidates. It groups the
  effective reset roots with active polarity after resolving aliases and
  inversions. `none` denotes a receiver without an effective async reset.
- `reset_clocks` counts classified FFs by reset pin, clock and async flag.
- `ports` lists top input and output ports and the domains of their first
  captures or last drivers. An empty domain list means no data or control
  endpoint was resolved. Clock and asynchronous reset pins are separate.

## `domains[*]`
- `name`
- `source` -- clock source name for this domain
- `root_source` -- top-level clock provenance when structurally established;
  otherwise empty. This is not a CDC safety classification.
- `period_ns` -- finite positive period attached to this domain's clock source,
  or `null` when unknown. A declared/derived period is timing context, not a
  measured delay or a CDC safety classification.

## `reset_usage[*]`

- `signal` -- reset path observed at FF sinks
- `asynchronous` -- whether any sink uses it asynchronously
- `polarity` -- `active_low`, `active_high`, or `mixed`
- `ff_count` -- number of FF nodes using this reset
- `dest_domains` -- sorted destination-domain names
- optional `driver_ff`, `source_domain` (provisional) -- emitted together only
  when every sink resolves to the same unique FF with a known source domain.
  Supported routes include direct assignments/ports, simple one-bit inversions
  (including one unconditional `always_comb` assignment), and one fixed-selected
  vector bit feeding a scalar reset port. A distinct FF driving that indexed
  output bit can also be identified without choosing a sibling bit's driver.
  Omission means the driver is
  unresolved or conflicting, not that the reset is safe.
- optional `driver_inverted` -- emitted with unique driver provenance when
  every sink agrees on inversion parity from the FF output to the reset pin:
  `false` for direct/even inversions, `true` for odd one-bit inversions.
  Conflicting parity omits the driver and parity fields. It does not prove
  reset assertion/deassertion timing or a safe RDC protocol.
- optional `conditional_muxes` -- sorted structural candidates reachable
  backwards from the reset sink through direct, selected-bit, and inversion
  aliases. Each object has exact hierarchical `output`, `input0`, `input1`,
  and `select` port paths of a signature-checked `prim_clock_mux2` or
  `prim_generic_clock_mux2`. The mux itself is nontransparent: both inputs
  are candidates, not a chosen runtime branch or a unique reset driver. A
  reachable mux also blocks `Ac_cdc06` from claiming a unique FF through a
  separate direct alias path.
  Optional `input0_source`, `input1_source`, and `select_source` give the
  immediately connected hierarchical net or constant-selected integral
  element when that expression is structurally direct. Optional sorted
  `input0_dependencies`, `input1_dependencies`, and `select_dependencies`
  list runtime signals read by a computed expression instead; they are
  may-influences, not direct bit correspondence. Width- or state-changing
  casts are not transparent aliases. An absent source/dependency field is
  unresolved, not a tie-off or proof of independence.
  Optional `selected_input: 0|1` means the mux selector evaluates to a known
  elaboration-time value; reset-driver tracing follows only that input. A
  selector that is runtime-dependent or X/Z leaves this field absent and
  blocks a unique FF claim. A `driver_ff` can coexist with a known-selected
  mux only when its selected input independently resolves to a unique FF;
  an unrelated direct FF alias cannot stand in for an external selected
  branch. This still does not establish reset deassertion safety. Competing
  immediate drivers and cycles remain unresolved.
  Optional `input0_candidate_ffs` and `input1_candidate_ffs` list sorted
  `{path, domain?, inverted?}` FF ancestors of each structurally traceable
  input. `inverted` is parity from that FF output to the mux input, not to
  the downstream reset sink. If both direct and inverted paths reach the same
  FF, `inversion_ambiguous: true` replaces `inverted` rather than choosing one.
  Runtime selectors may list candidates on both branches; a fixed selector
  lists candidates only on its selected branch. These are candidates, not
  `driver_ff` for the mux output. A scalar `~` or `!` at an input is traced
  as a reset-only inversion, while wider inversions and other computed
  expressions can have no listed FF despite reading one. The trace stops at
  FF boundaries and does not merge clock domains.
- optional `conditional_mux_trace_truncated: true` -- traversal reached the
  4,096-node bound; candidate muxes or FF ancestors may be missing from this
  record.

## `reset_usage[*].conditional_muxes[*]`
- `output`, `input0`, `input1`, `select` -- hierarchical port paths of the mux
- optional `selected_input` -- `0` or `1` when the selector is known at
  elaboration
- optional `input0_source`, `input1_source`, `select_source`
- optional `input0_dependencies`, `input1_dependencies`,
  `select_dependencies`
- optional `input0_candidate_ffs`, `input1_candidate_ffs`

## `reset_usage[*].conditional_muxes[*].input0_candidate_ffs[*]`
- `path` -- hierarchical FF path
- optional `domain` -- the FF's clock domain, when known
- optional `inverted` -- inversion parity from the FF output to the mux input
- optional `inversion_ambiguous` -- `true` in place of `inverted` when both
  parities reach the FF

## `reset_usage[*].conditional_muxes[*].input1_candidate_ffs[*]`
- `path`
- optional `domain`
- optional `inverted`
- optional `inversion_ambiguous`

This is a sink-side reset inventory with limited registered-driver and mux
topology evidence. It does not trace the full reset tree or classify all
reset-domain crossings.
Separately, `Ac_cdc06` reports a
unique FF-generated asynchronous reset reaching a different clock domain
through direct assignments, directed module ports (including scalar reset
fields of packed structs), exact hierarchical
references, or simple one-bit inversions.
Inversions are reset-only provenance; conditional/multiply assigned procedural
resets and conflicting polarity paths remain unresolved. The rule does not
prove a reset synchronizer is absent, nor establish external reset lineage or
safe deassertion timing.
The fixed-selected vector-to-scalar route is not a complete reset-array tree.
Dynamic selectors, duplicate FF paths, and nontransparent reset logic stay
unresolved; a selected bit does not establish timing or mode safety.

## `crossings[*]`
- `id` -- `<CATEGORY>-<n>` (for example `VIOLATION-1`, `INFO-3`; clock-mux
  records read `VIOLATION-CLKMUX-<n>`, named req/ack reviews
  `CAUTION-REQACK-<n>`). Each series is numbered from 1 in report order,
  without gaps (`--ignore-gated` removes its records after numbering).
  Waived crossings are then renumbered `WAIVED-<n>`; their former id is in
  `waiver.original_id`.
- `source` -- for `Ac_cdc09` clock-as-data cautions, the resolved hierarchical
  clock-net path when available, rather than an unscoped leaf name. For
  `Ac_cdc05` clock-mux records, the hierarchical clock net driven by the mux;
  `source_domain` is then empty and `rationale` explains the finding.
- `dest`

A flop's path in `source` and `dest` is the hierarchical path of the scope
whose always block writes it, then the variable name. Generate scopes are
named as in SystemVerilog hierarchical names: the block label (`g_a`), a loop
entry's label and index (`g_ch[0]`), and `genblk<n>` for an unlabeled block
(`genblk2[0]` for an entry of an unlabeled loop). A variable declared outside
the generate scope that writes it is one flop per writing scope: `q[i]`
written in loop `g_ch` is `top.g_ch[0].q`, `top.g_ch[1].q`, and so on. A read
of `q` is fed by the flops that write the bits it reads: `z <= q` crosses
from both, `z <= q[1]` from `top.g_ch[1].q` only. This also holds in the
module body or a generate scope that writes other bits of `q`, in a scope
nested inside one, and through a module-level assign; only the bits the
reading scope writes come from its own flop. Limit: a child instance in a
generate scope that writes part of `q`, with `q` or a slice of it on an input
port, is fed by that scope's flop alone; crossings from the other writers are
missed. Before v0.4.0 a loop entry was `genblk<slot>`, shared by every loop.

- `source_domain`
- `dest_domain`
- `source_root_domain`, `dest_root_domain` -- top-level clock provenance when
  established through direct aliases or recognized single-input clock
  gates/dividers; empty when unresolved or ambiguous. Equal root labels do
  not imply the local domains are synchronous or safe to cross.
  A structural `gated` classification requires matching edges and a unique
  path from both clock pins to one origin through aliases, ports and at least
  one low-latched AND gate. The enable latch must open while that same clock
  is low. A `prim_clock_div` output or explicit generated-clock target starts
  a new branch. An unrecognized driver, mux, inversion or conflicting drive
  blocks this inference. Explicit asynchronous groups take precedence.
  These paths remain visible as low-severity `INFO` unless `--ignore-gated`
  removes them. They do not contribute to asynchronous fanout or require a
  synchronizer. Gate timing and transfer stability are unverified.
- `capture_conditions` -- signals in conditions guarding assignments to the
  destination FF. This is a review inventory, not proof that the enable is
  synchronized or that source data is stable when captured. A conditional
  wide-bus async crossing can carry an `Ac_cdc08` recommendation while
  remaining a `VIOLATION`.
- `path` -- list of the combinational signals between source and
  destination (`[]` for a direct flop-to-flop connection)
- `category` -- `VIOLATION`, `CAUTION`, `CONVENTION`, `INFO`, or `WAIVED`
- `severity` -- `high`, `medium`, `low`, `info`, or `none`. A waived crossing
  keeps its severity.
- `sync_type` -- see [Recognized `sync_type` values](#recognized-sync_type-values)
- optional `sync_stages` -- integer; counted synchronizer stages. Stage 1 is
  the recognized capture flop. A control-only dependency (enable, case
  selector or address) does not start a chain. Control uses count as fanout.
  Stage 2 is a flop on the destination clock
  that the capture flop feeds directly, with no logic in between, whose data
  is the capture flop alone (an `if` enable or a `case` selector aside). It
  forms the recognized pair with the capture flop and need not be a plain
  copy: it may be enabled, written in `case` items, or read only part of the
  capture flop, and the capture flop may also feed other flops (that makes
  the crossing an `Ac_cdc05` CAUTION). Each further stage (3 and up) is a
  flop on the destination clock, fed directly by the previous stage at the
  same width, with the previous stage driving no other flop, that is a plain
  copy of it: on every pass through its always block, outside the branch its
  recognized asynchronous reset runs, every bit is written; the last write to
  each bit either copies the same bits of the previous stage unchanged or
  sets a constant; and every bit is copied on some pass. The last write
  wins: `s3 <= s2; s3[0] <= 1'b0;` is not a stage, and neither is
  `s3 <= s2; s3.a <= 1'b0;` (a write to a packed struct member writes that
  member's bits). svlens follows if/else, case items (with their default;
  without one, the pass on which no item matches writes nothing), constant
  conditions, for loops with constant start, stop and step, and foreach loops
  over fixed ranges (up to 1024 iterations). A loop svlens cannot count,
  break/continue/return/disable, or a user task or function called as a
  statement makes the flop no stage; system tasks such as `$display` do not.
  A flop left out of its recognized asynchronous reset branch still counts
  (it holds only during that reset). A flop left out of a synchronous reset
  or clear branch holds like an enabled flop and does not count. A
  synchronous reset or clear to a constant in the stage's own writes is
  allowed. A self-shift register (`q <= {q[N-2:0], d}` or `q[i] <= q[i-1]`)
  as the capture flop counts its N elements only when nothing but the
  element shifted out last is read; the flop after it may then be one
  element wide. A deserializer read in parallel, an enabled shift or a shift
  register that is itself a port counts 2 when the pair qualifies. XOR/LFSR
  feedback does not qualify as a direct shift. From stage 3
  on, an enabled flop, an observer flop on one bit of the synchronized
  value, and an edge detector's delay flop are not stages. `--sync-stages N`
  compares against this count. Present only when a chain was counted; absent
  for `none`, `sync_cell` and `mux_sync` except that extended `Reset_release`
  reports can record the release stage count with `sync_type: none`. `sync_type` and `sync_stages`
  always agree for flop chains, including the `Ac_cdc12` quasi-static hint
  record.
- `rule` -- the rule id (`Ac_cdc01` ... `Ac_cdc12`, a convention rule or
  an [extended rule](../cdc-extended-checks.md#interpreting-the-findings)).
  When `--sync-stages` makes a short chain a VIOLATION, `rule` keeps a more
  specific rule the crossing already had (`Ac_cdc02`, `Ac_cdc03`,
  `Ac_cdc04`, ...); `Ac_cdc01` is used only when none applies. The
  recommendation then starts with `[Ac_cdc01] Synchronizer has N stages but M
  are required (--sync-stages M); ...`. An `Ac_cdc12` quasi-static hint record
  repeats the crossing's `sync_type` and `sync_stages`, but `--sync-stages`
  never makes it a VIOLATION; the crossing's own record carries the
  requirement.
- `recommendation` -- for an unsynchronized multi-bit async crossing, this points to a
  coherent bus-transfer scheme rather than independent per-bit 2FFs; it does
  not verify a bundled-data hold interval, Gray constraints, or FIFO protocol.
  For a single-bit unsynchronized crossing, it asks for clock-relationship and
  signal-semantics review before suggesting a level synchronizer or event
  transfer; neither capture assumptions nor mode-dependent timing are proven.
  When combinational logic (including an `assign` alias) feeds a crossing
  that has no synchronizer, the crossing stays an `Ac_cdc01` VIOLATION with
  severity `high`, and its recommendation ends with `[Ac_cdc02, Ac_glitch01]
  combinational logic also feeds this crossing: register the value in the
  source domain before synchronizing it`. Only logic in front of a
  recognized synchronizer makes an `Ac_cdc02` CAUTION.
- `relationship` -- one of `asynchronous`, `same_source`, `divided`,
  `physically_exclusive`, `logically_exclusive`, `gated`, or
  `not_applicable` (single-clock records such as `Ac_cdc05` clock-mux
  findings). Extended checks can also use `reset`, `port_boundary` or
  `unknown`. Never empty. `asynchronous` is declared (SDC
  `set_clock_groups -asynchronous`, clock YAML `async`) or assumed for two
  clocks with different root sources that nothing relates; the clocks' names
  do not change it (before v0.4.0 a clock not named like one read
  `inferred_asynchronous`). An exclusive label
  by itself leaves an unsynchronized crossing at `CAUTION`; it is not a CDC
  waiver or proof that data cannot be captured across a mode change.
- `rationale` -- human-readable string explaining why the relationship
  was inferred or asserted
- `timing_basis_ns` -- nullable number; the destination clock period when
  known, otherwise the source period, in nanoseconds. A period may be derived
  from a uniquely resolved SDC generated-clock divide/multiply chain or a
  recognized unconditional or reset-only RTL toggle divider. Periods can add an `Ac_cdc08` fast-to-slow
  review hint, but do not include phase or path delay and cannot prove safe
  capture timing.
- `sdc_false_path` -- boolean; an exact directional clock-name match for an
  SDC `set_false_path` whose only options are one `-from` and one `-to`,
  each using `get_clocks`. Pin, port, edge and path filters cannot apply to
  an entire domain pair. A declared clock takes precedence over a
  same-named inferred source for both timing exception fields. The
  flag records a declared timing exception, not measured timing or proof that
  the crossing is synchronized or safe. It does not alter category or severity.
- `sdc_max_delay_constraint_ns` -- nullable number; one finite positive,
  directional clock-to-clock `set_max_delay` declaration when uniquely
  matched. This is a requested upper bound, not measured path delay or proof
  of data stability. It does not alter CDC category or severity.
- `sdc_max_delay_datapath_only` -- boolean; whether the uniquely matched
  declaration specified `-datapath_only` (false when no unique match exists).
- `sdc_max_delay_ambiguous` -- boolean; more than one declaration matches or
  either matched clock name resolves to multiple sources. No numeric bound
  is selected in that case. STA must resolve exception applicability and
  precedence, especially alongside false paths or clock groups.
- optional `source_file`, `source_line`, `source_column` -- source FF
  declaration location when known (`source_file` is relative to the
  directory svlens ran in when the file is below it, and absolute
  otherwise, never `../`; `dest_file` likewise)
- optional `dest_file`, `dest_line`, `dest_column` -- destination FF
  declaration location when known
- optional `waiver` -- present only on `WAIVED` crossings; see below
- optional `sva_assertion_id` -- emitted only when `--emit-sva` successfully
  writes an assertion for this crossing. It is the first assertion label in
  the generated SVA file (flop-chain (`_<N>ff`) stage transfer takes
  precedence when both styles apply).
- optional `sva_assertion_ids` -- emitted when more than one assertion is
  written for the crossing; ordered stage-transfer, FIFO Gray encoding,
  FIFO no-step, req/ack ACK contract, then req/ack-data hold contract when applicable.
  Every label appears in the SVA file.

A flop-chain stage-transfer assertion (`cdc_<id>_<N>ff`, for `two_ff`,
`three_ff` or `n_ff`) is labelled with N equal to `sync_stages`. It checks
each counted stage up to the first one that is not a pure capture (an
enable, logic on the data, a later write overriding part of the copy: a
bit, a slice or a packed struct member), whose copy condition svlens cannot
state (a case item, a multi-bit or compound test, a signal the block writes
with a blocking assignment, or another event of the sensitivity list such
as an asynchronous control not recognized as a reset, e.g. `por_n`), or
that changes width or fans out. At least two stages must be asserted.
Stages under a 1-bit synchronous reset or clear are checked on the clock
edges where it is inactive, using an antecedent sampled at the edge:
`!srst |=> (s2 == $past(s1) && s3 == $past(s2))` (`1'b1 |=> ...` when every
stage copies on every edge). The recognized asynchronous reset stays a
`disable iff`. An assertion that checks fewer stages than the chain has
carries the comment `// Checks stages 1-K of this N-stage chain: stage K+1
cannot be stated as a plain transfer (...)` above it in the SVA file, and its
id keeps the chain's `_<N>ff`. A chain under an asynchronous control svlens
does not recognize as a reset gets no stage-transfer assertion. A stage that
cannot be stated keeps its structural `two_ff`/`three_ff`/`n_ff`
classification, and the stages before it keep their assertion.
The absence of an observed guard is not a proof of unconditional capture,
especially for opaque library cells.

The FIFO Gray property is emitted only for a uniquely identified
`prim_fifo_async` `fifo_wptr_gray_q` or `fifo_rptr_gray_q` FF with a matching
`sync_wptr`/`sync_rptr` destination, width >= 2, known source clock, and
matching asynchronous active-low reset. It mirrors the primitive's one-bit
Gray-pointer transition assertion. It does not prove synchronizer safety,
metastability resolution, or protocol-level data stability.

The `_fifo_no_step` assertion additionally requires a qualified Gray-pointer
crossing and relevant `prim_fifo_async` clock, reset, valid, and ready ports
that are connected, integral, one bit wide, and directionally correct.
At the write/read source clock it checks that no accepted transfer implies
the corresponding Gray pointer is unchanged at the next sample. An
unconnected ready/valid port suppresses only that side's no-step assertion.
The generated signal paths come from the pointer FF's declaration scope,
including generated arrays. This checks pointer gating, not FIFO full/empty
logic, data stability, throughput, or CDC safety. Other FIFO records remain
documentation-only unless a separately qualified assertion applies.

The `prim_sync_reqack` ACK-needs-REQ property is emitted only for a recognized
`src_req_q` FF crossing into the primitive's first `req_sync` stage, with
single-bit source/destination FFs, known destination clock, and matching
asynchronous active-low resets. A directed reset alias must connect the
primitive's `rst_dst_ni` port to the first synchronization FF. It mirrors the
primitive's destination-side
`dst_ack_i |-> dst_req_o` integration contract. It does not assert eventual
ACK, source request hold, data stability, or CDC safety; those require
additional caller and parameter assumptions.

The `prim_sync_reqack_data` hold property is emitted only for a connected
two-clock primitive with all ten clock, reset, handshake, and data ports
connected, matching integral port widths and directions, known positive
`Width`, boolean `DataSrc2Dst` and `EnReqStabA`, and `DataReg=0`. The
`DataSrc2Dst=1` property samples `data_i` on `clk_src_i` and requires a data
change to occur outside a pending request, or with ACK already visible. The
`DataSrc2Dst=0` property samples `data_o` on `clk_src_i` and checks its hold
window around `src_req_i && src_ack_o`, including two previous source-clock
samples. Both use `rst_src_ni` and mirror OpenTitan's primitive assertions;
they are caller obligations, not proof that data remains stable in every
clock window. Buffered (`DataReg=1`), partially connected, and generic
handshake instances get no hold assertion. JSON links the generated
`_data_hold_src2dst` or `_data_hold_dst2src` label on the corresponding
CAUTION crossing without changing its classification.

Generated SVA expressions use AST-declared signal/reset paths and scoped FF
clock paths. The standalone assertion module should be compiled alongside the
design top; successful elaboration does not establish simulation reachability
or prove CDC safety.

## `crossings[*].waiver`

Present only on crossings with category `WAIVED`.

- `id` -- the waiver entry's `id`; empty for `inline_comment`
- `source` -- `waiver_file` (a `--waiver` entry) or `inline_comment` (a
  `// svlens: waive` comment on the destination FF declaration)
- optional `crossing` -- the entry's `crossing` glob, when given
- optional `pattern` -- the entry's `pattern` glob, when given
- `reason` -- the entry's `reason`; empty for `inline_comment`
- `owner` -- empty when not given, and always for `inline_comment`
- `date` -- empty when not given, and always for `inline_comment`
- `original_id` -- the crossing's id before waiving (e.g. `VIOLATION-1`)
- `original_category` -- the category before waiving

An inline comment needs a non-empty `reason:` to waive anything, but the
report does not copy it: for `source: inline_comment`, `id`, `reason`,
`owner` and `date` are empty strings, and the reason stays in the source
comment. (conn's inline waivers do record their reason; see
[`connect_report.md`](connect_report.md).)

## `unused_waivers[*]`

Waiver-file entries that matched no crossing in this run (also warned about
on stderr). Every entry that matches a crossing counts as used, even when an
earlier entry already waived it.

- `waiver_id`
- `crossing` -- empty when the entry used `pattern`
- `pattern` -- empty when the entry used `crossing`
- `reason`
- `owner`

### Recognized `sync_type` values
- `none` -- no synchronizer recognized
- `two_ff` -- flop-chain synchronizer of exactly 2 counted stages (see
  `sync_stages`)
- `three_ff` -- flop-chain synchronizer of exactly 3 counted stages
- `n_ff` -- flop-chain synchronizer of 4 or more counted stages (also a
  self-shift-register synchronizer of that width); `sync_stages` gives N
- `sync_cell` -- the destination is inside an instance of a registered
  synchronizer cell (`--sync-cell`, cdc-config `sync_cells`, or a built-in
  name) below the top, and no flop chain is recognized inside it. A cell
  whose flops form a visible chain is reported as `two_ff` / `three_ff` /
  `n_ff` instead, with `sync_stages`, and is gated by `--sync-stages`
- `gray_code` -- three or more bits of one gray-coded register, each
  crossing on its own flop chain into the same domain. The register is
  gray-coded when, outside its asynchronous reset (which may load a
  constant), every write loads the whole register with a binary-to-gray
  conversion `b ^ (b >> 1)`, directly or through a net or variable one
  continuous assignment drives with it, and `b` is a counter flop of the
  same clock domain stepping by one (`cnt <= cnt + 1`, or `+ en` with a
  1-bit `en`, directly or through one continuous assignment), or a net
  driven with `cnt + 1` / `cnt + en` that the counter itself loads
  (`cnt <= cnt_next`, so both take the same step). The register must update
  in the same if/case branches as the counter: both unconditionally, or
  under the same `if` in one `always_ff`. Both must share an asynchronous
  reset root and effective polarity through any direct or inverted aliases.
  Both reset to constants, the register to the gray code of the counter's reset value
  (both 0, for example). The gray code of a data register, of a counter
  stepping by more than one, of an input port, of a next-value net the
  counter does not load, a gray register that samples the counter only now
  and then, or one whose reset does not match is a plain bus.
  A function call (`bin2gray(b)`), an `always_comb` driver, a synchronous
  load or clear is not recognized, and a name alone never is. A counter
  that wraps early (a non-power-of-2 depth) is not a unit-step counter.
  Such a crossing is INFO and not an `Ac_cdc03` / `Ac_cdc04` finding; a
  gray-coded register synchronized as one bus keeps its flop-chain
  `sync_type` and is not an `Ac_cdc04` finding either
- `johnson_counter` -- a synchronized crossing (bit by bit or as one bus)
  from a Johnson (twisted-ring) counter: a register whose every write shifts
  it one place and feeds the bit shifted out back in inverted
  (`q <= {q[N-2:0], ~q[N-1]}` or `q <= {~q[0], q[N-1:1]}`, possibly under an
  enable), and whose asynchronous reset loads a Johnson state (`0..01..1`
  or `1..10..0`). One bit changes per clock, so the crossing is INFO and not
  an `Ac_cdc03` / `Ac_cdc04` finding. A binary counter, a ring without an
  asynchronous reset, a synchronous reset, load or clear, or a ring built
  from separate flops is not recognized
- `mux_sync` -- data captured under a synchronized enable: an
  unsynchronized crossing where every load of the destination flop (a write
  of a value other than the flop itself or a constant) happens only while a
  stage at least `--sync-stages` deep (never the first) of a recognized
  synchronizer chain, carrying a signal from the data's own source domain,
  is 1, or on an edge of it
  (`s != t` or `s ^ t`, t the stage after s). That stage must be the
  condition of an `if` whose true branch holds the load, or the select of a
  `q <= c ? a : q` hold, or one side of `&&` / `&` in it; an `else`
  branch, a `case` item, `||` or `!` does not qualify. Every other signal
  the load conditions read must be a settled flop of the destination domain
  (the flop's own asynchronous reset aside), found by its declaration: a
  net, a port, a flop of another domain, a crossing's capture flop, a first
  sample of a top input or a synchronizer stage before `--sync-stages`
  keeps the VIOLATION. svlens does not
  check that the protocol holds the data stable until the enable is seen.
  The crossing is INFO with no `sync_stages` and is not counted for
  `Ac_cdc03` reconvergence; the enable's own crossing carries the stage
  requirement, so with `--sync-stages 3` a 2-stage enable qualifies no data. A flop chain whose capture flop also reads the source of
  another synchronized crossing into the same domain is labeled `mux_sync`
  too
- `pulse_sync` -- toggle + 2-FF + XOR edge-detector pulse synchronizer
- `handshake` -- single-bit req/ack chains crossing in opposite directions.
  The ack responds to the synchronized request, or both registered endpoints
  belong to the same `prim_sync_reqack` instance. Protocol timing is unverified.
- `async_fifo` -- a `gray_code` crossing whose register name contains
  `ptr`, `addr` or `fifo` (a FIFO pointer)

## Versions
- `1.0`, first written by svlens 0.4.0. Reports from earlier svlens
  versions have no `version` or `tool_version`.

## Out of scope for Phase 1B freeze
- confidence levels
- unsupported construct summaries
