# svlens Implementation Status

Updated: 2026-12-11

## Summary

The repository has one user-facing executable, `svlens`, with these modes:

- `svlens conn` — connectivity and structural checks
- `svlens cdc` — structural clock-domain crossing checks
- `svlens metrics` — RTL transformation complexity
- `svlens all` — runs all three modes over a shared compilation session

`svlens both` remains a backward-compatible alias for `all`. The previous
standalone binaries are no longer the primary interface.

## Implemented Architecture

### Common layer

- `svlens-common-lib`
  - common CLI helper logic
  - shared compilation frontend
  - shared filelist expansion

Key files:

- [`src/CommonCli.h`](../src/CommonCli.h)
- [`src/CommonCli.cpp`](../src/CommonCli.cpp)
- [`src/CompilationSession.h`](../src/CompilationSession.h)
- [`src/CompilationSession.cpp`](../src/CompilationSession.cpp)

### Connectivity layer

- `svlens-conn-lib`

Key files:

- [`src/ConnRunner.h`](../src/ConnRunner.h)
- [`src/ConnRunner.cpp`](../src/ConnRunner.cpp)
- [`src/ConnRunnerUtils.h`](../src/ConnRunnerUtils.h)
- [`src/ConnRunnerUtils.cpp`](../src/ConnRunnerUtils.cpp)

### CDC layer

- `svlens-cdc-lib`

Key files:

- [`src/CdcRunner.h`](../src/CdcRunner.h)
- [`src/CdcRunner.cpp`](../src/CdcRunner.cpp)
- [`src/CdcRunnerUtils.h`](../src/CdcRunnerUtils.h)
- [`src/CdcRunnerUtils.cpp`](../src/CdcRunnerUtils.cpp)
- vendored CDC implementation under [`src/cdc/`](../src/cdc/)
- vendored public headers under [`include/sv-cdccheck/`](../include/sv-cdccheck/)

### Metrics layer

- `svlens-metrics-lib`
- transformation extraction, cone analysis, normalization, and baseline diffing

Key files:

- [`src/MetricsRunner.cpp`](../src/MetricsRunner.cpp)
- [`src/metrics/TransformExtractor.cpp`](../src/metrics/TransformExtractor.cpp)
- [`src/metrics/ConeAnalyzer.cpp`](../src/metrics/ConeAnalyzer.cpp)

### Unified orchestration

- [`src/svlens_main.cpp`](../src/svlens_main.cpp)

`svlens all` runs `conn`, `cdc`, and `metrics` over one shared
`CompilationSession`, writes split output directories, and emits
`svlens_summary.json`. The summary contains exit codes, artifact paths, and
exact-signal links between conn issues and CDC crossings when both JSON
reports are available.

## Testing Status

The repository now includes:

- legacy connectivity unit tests
- unified CLI integration tests
- CDC utility/unit tests
- CDC pipeline tests
- CDC runner tests
- CDC golden integration tests
- imported CDC upstream tests
- metrics feature and determinism tests

Representative scripts:

- [`tests/test_integration.sh`](../tests/test_integration.sh)
- [`tests/test_svlens_integration.sh`](../tests/test_svlens_integration.sh)
- [`tests/test_cdc_golden.sh`](../tests/test_cdc_golden.sh)
- [`tests/test_metrics_features.sh`](../tests/test_metrics_features.sh)

## Current Validation Result

The v0.4.0 development line and the v0.3.7 release line were validated
separately before v0.3.7 was merged back into main:

- main (v0.4.0 development), 2026-10-08: **743 / 743 tests** in a local
  default build (`cmake --build`, `ctest -j`) and in CI's build-and-test,
  coverage, and AddressSanitizer jobs. An earlier 739-test run on the same
  day also passed under UBSan. The OpenTitan benchmark workflow also passes
  in GitHub Actions with asserts enabled (see the 2026-10-08 benchmark
  follow-up).
- v0.3.7 release line, 2026-10-16: **746 / 746 tests** in both a default
  build (`ctest --test-dir build --output-on-failure -j8`) and a UBSan build
  (`ctest --test-dir build-ubsan --output-on-failure -j4`).

After the wave-4 usage and CI-contract fixes (641ae65, 2026-12-12) the tree
passes **954 / 954 tests** in a local default build (`make build && make
test`) and in a clean clone. UBSan and ASan (ASan with the non-mimalloc
slang described below): **954 / 954** on 641ae65, with no sanitizer report.
The Python API now restores earlier baselines when preparing another
report fails. Its 27 tests passed on b100318 in all three builds.
Two earlier test infrastructure failures were fixed in ec9aa99.
`install_smoke` rewrote the install scripts of a build directory
other than `./build`, and `metrics_inline_budget`'s 1 GiB peak-RSS bound
measured 1.3 GiB under ASan (590 MiB in the plain build) and is now skipped
there. Install paths checked locally: a fresh clone build with the full
suite, a relative `--prefix` install, a `DESTDIR` install, and `pip install`
into a venv with `SVLENS_BINARY`. Homebrew and Docker installs were not
checked.

The OpenTitan benchmark was rerun locally, and every gated reference passes
in each run. `top_earlgrey` cdc VIOLATION / CAUTION / INFO counts are 3 /
220 / 21 before wave 3 (725cc2b), 44733 / 1377 / 266 at wave 3 (d6d38bb)
and 55313 / 1838 / 264 at wave 4 (641ae65); the cdc exit code goes 3 -> 254
-> 254 and its run time 4.9 s -> 21.5 s -> 27.3 s. The increase comes from
crossings found through boundary logic (wave 3) and through
generate-written variables (wave 4). 48773 of the 55313 VIOLATIONs (88%)
join domains with the same root clock label, mostly distinct gated branches
of one clock (clkmgr's `clk_io_div4_infra` vs `clk_io_div4_peri`,
`clk_main_infra` vs `clk_main_secure`), which svlens treats as asynchronous
by its documented policy: equal root labels do not imply that the local
domains are synchronous. The same clock net can also become its own
domain through a renamed port. The Ibex register file accounts for
3,424 VIOLATIONs between `clk` and the core's `clk_i` in both directions.
Another example is `rv_core_ibex.clk_esc_i`, wired to
`clkmgr_aon_clocks.clk_io_div4_timers` like `alert_handler.clk_i`. Root-provenance
domain-pair probes went from 2/6 to 4/6. The other SoC figures below come
from the dated snapshots and were not refreshed.

The shared inline-SV test helper now owns the slang driver for the full AST
lifetime. This removes a dangling-source dependency that could corrupt
hierarchical names and make CDC regressions depend on allocator behavior.
An earlier full ASan regression passed **746 / 746** when svlens was linked
to a separately built slang v10 at the same pinned commit with
`SLANG_USE_MIMALLOC=OFF`, as the wave-4 ASan run above was. The default installed slang exports mimalloc and the
same ASan test binary crashes inside `mi_free_block_delayed_mt` on standalone
DOT/JSON report tests. The opt-in prefix flow is documented in
[`docs/install.md`](install.md#addresssanitizer-validation). Branch CI runs
exercise that prefix and the parallel test suite. The default dependency
install remains unchanged.

The OpenTitan benchmark parser/evaluator suite passes 40/40 Python tests and
Ruff checks; branch CI runs the benchmark harness tests. Pinned AES and
full-SoC SVA elaborate with their RTL (0 errors;
the SoC's 12 implicit-conversion warnings also occur without SVA). The
benchmark gates AES's data-hold reference (1/1), six SoC 2FF/FIFO/req-ack
references (6/6), all 399 SoC assertion labels against JSON IDs (399/399),
and unchanged CDC classifications. These are structural emission and
elaboration checks, not protocol proofs.
With Verilator installed, `make test-sva-sim` runs generated 2FF, 4-FF
(`n_ff`), FIFO no-step and SRC-to-DST data-hold assertions, plus the
synchronous-clear and shared-synchronous-reset 3FF stage-transfer assertions
(fixtures 57 and 59). It runs them against six valid RTL fixtures and six
intentional mutations (verified with Verilator 5.054). Its assertion-id check
needs no Verilator and runs in `make test` as ctest `cdc_sva_labels`
(`tests/test_cdc_sva_sim.py --labels-only`): on eight fixtures, every
flop-chain id `_<N>ff` must equal `sync_stages`. The DST-to-SRC hold property
uses `[*2]`, which Verilator 5.046 did not support; it remains
Slang-elaborated but not dynamically checked here. The pinned SoC SVA is also
elaborated, not simulated.

The former 464-test figure predates metrics and is no longer representative.

## Packaging / CI

Primary build/install flow:

- [`Makefile`](../Makefile)
- [`.github/workflows/ci.yml`](../.github/workflows/ci.yml)

Dependency bootstrap:

- [`scripts/setup-deps.sh`](../scripts/setup-deps.sh)

## Current Boundaries

- Modport members have per-signal edges and width checking; directly used
  whole-interface members gain direction-aware approximate edges. Direct
  constant bit/part selects of an integral member now preserve only the
  overlapping ordinal bits, including modport-to-whole-interface pairings;
  direct slice assignments can forward those bits across two distinct
  interface instances without conflating unrelated instances. Constant member
  selects inside computed reads or procedural guards retain only the selected
  input bits, but stay approximate; unsupported expressions remain whole-member
  may-flow. `always_comb`
  and `always @*` if/case/ternary glue add directed dependencies. A sole
  unconditional blocking `always_comb` copy or constant select preserves direct
  bit lanes; guarded, overwritten, compound, and legacy `always @*` assignments
  stay approximate. Resolved guarded `if/case` copies additionally expose
  positional approximate lanes, while their coarse may-flow remains available
  across later unsupported casts. Compile-time-known `if`, `case`, `casez`, and `casex`
  prune inactive branches in both procedural dependencies and whole-interface
  member-use inference; runtime selectors stay conservative. Generated
  if/for member uses and declaring-scope procedural aliases are covered by
  small positive/negative fixtures, along with nested forwarding, AXI-lite
  modports, fixed/genvar-indexed parameterized interface-array elements, and
  whole-array modport ports with positional lane mapping even when connected
  unpacked ranges have opposite directions, including fixed multidimensional
  arrays. Direct continuous copies between modport members now retain
  directed bit-flow without reverse aliases.
  Same-width combinational copies through ordinary module ports also retain
  positional source-to-sink paths across multiple wrappers; clocked outputs
  remain a barrier, and untouched ports are not bridged.
  A pinned PULP AXI 2×2 crossbar probe found 76/76 direct boundary
  member paths and no wrong-lane boundary links. Flattened packed-struct
  array fields now recover all four manager AW/AR address inputs to their
  same-lane internal decoder ports, with no opposite-lane route. Four
  source-backed master-response to slave-demux routes remain positional
  `approximate` candidates. Plain packed-struct fields through whole-struct
  ports add 24 manager-to-subordinate AW/W/AR data candidates. The 108-pair
  frame is a committed optional manual-dispatch CI job; it is not evidence
  of the crossbar's mux-selection correctness or whole-design precision.
  The fixture now uses independent runtime AW/AR addresses and request data
  per manager, plus independent subordinate responses. Its previous fixed
  `8'h10` addresses could not exercise the second address-map region despite
  the analyzer reporting that structural candidate route.
  A manual-dispatch Verilator run now completes 28 writes and 28 reads across
  14 route cases, including eight resets with accepted addresses
  or blocked B/R responses. Recovery requires a quiet window and fresh traffic
  without another reset. Corrupted-response and two omitted-reset negative
  controls must fail at their expected assertions. This does not exhaust
  arbitration schedules or prove CDC safety. Assertion/release offsets of
  1, 4, 6, and 9 ns check both clock levels functionally; physical reset timing
  is outside the model. Endpoints must share reset and discard old traffic;
  independent resets require a separate flush/isolation contract.
  Direct constant slices, elaborated indexed `+:` / `-:` part-selects (including
  generated banks and modport members), constant-indexed integral unpacked-array elements,
  nested constant-indexed packed-array elements/bits (including packed fields
  inside constant-indexed unpacked elements), whole packed-array ports, and positional
  concatenations up to 4,096 bits include ordinal source/destination ranges
  through simple assignment chains. Directly resolved simple implicit width
  changes and explicit size casts now map retained low bits and repeated signed
  high bits; unsigned concatenations inside size casts map retained operand lanes.
  Width-changing type casts that also change signedness, casts changing
  two-state/four-state representation, and computed width conversions remain approximate; non-identity conversions
  no longer produce a contradictory range-free `direct` alias. Arithmetic leaves
  and branch controls remain approximate. Pinned slang v10 rejects nonconstant
  interface-instance array indexes during elaboration. Nonintegral array
  elements and full branch-sensitive/cast dataflow remain incomplete.
  Runtime-indexed part-select starts remain range-free approximate may-flow;
  runtime-indexed element reads and combinational procedural writes now connect to structurally
  bound candidate elements as range-free approximate may-flow edges; fixed
  index and member mismatches are excluded, but the selected lane and branch
  reachability are not proven. Equal-width ternary arms with resolved ranges
  add positional `approximate` may-flow for each runtime branch; a known
  constant condition uses only its selected arm and does not mark an
  unselected whole-interface member as read. This does not prove selector
  reachability. Connection JSON labels every edge `direct` or `approximate` and
  counts unmapped positional assignment instances by reason, retaining up to
  four source-located examples per reason. This gap count is not a measurement
  of missing edges or recall.
- CDC uses SDC clock relationships and exceptions. Finite positive periods
  propagate through uniquely resolved SDC generated-clock divide/multiply
  chains and recognized unconditional or reset-only scoped RTL toggle
  dividers. Enabled toggles need explicit SDC timing. Invalid, ambiguous, or
  cyclic generated masters are not linked. Periods add a conservative
  fast-to-slow `Ac_cdc08` data-stability review hint but do not prove capture
  timing or change structural categories. Conditional wide-bus FF assignments
  now expose their guard signals and receive an `Ac_cdc08` review hint without
  downgrading an async violation. `Ac_cdc12` is heuristic;
  `Ac_cdc10` detects registered data used as an undeclared clock when a unique
  FF drives the clock origin through direct assignments or directed ports;
  unrelated same-named FFs are not guessed as drivers. External data-named clock
  inputs remain naming hints. Instance-scoped auto-detected clocks no longer
  merge across siblings by leaf name. Full reset-domain crossing analysis is
  absent. CDC JSON exposes FF reset usage by signal and destination domain as
  a first topology inventory. `Ac_cdc06`
  now requires a unique FF reset driver through direct assignments, port
  aliases, exact hierarchical references, or one-bit inversion, including a
  sole unconditional `always_comb` assignment and cross-instance paths.
  Clocked packed-struct member writes now create member-path FFs with their
  declared widths, and member reads can feed CDC FF edges; scalar reset-named
  struct output fields can be followed through directed ports. A constant bit
  of a packed reset vector feeding a scalar reset port can retain its unique
  aggregate FF driver. Separately registered scalar output bits in one reset
  vector now retain their own indexed FF source without merging sibling bits;
  dynamic selectors and duplicate FF paths do not guess one. Scan-mode reset
  muxes remain nontransparent, but `reset_usage[*].conditional_muxes` now
  inventories reachable, signature-checked two-input mux output/input/select
  paths without choosing a branch or FF driver. A mux ancestor vetoes unique
  FF provenance even when another direct alias reaches an FF; a direct route
  through an indexed reset-struct field can still retain its scalar FF driver.
  Immediate mux input nets and constant-selected elements are distinguished
  from computed-expression may-dependencies; non-identity width/state casts
  no longer form transparent CDC clock aliases.
  A mux selector fixed to 0/1 at elaboration follows only that input and can
  retain a unique FF source only when that chosen branch independently
  resolves to one; another alias does not substitute for an external branch.
  Runtime or X/Z selectors, competing immediate drivers, and mux cycles
  remain unresolved. None of the 29 distinct mux outputs in the pinned SoC has an
  elaboration-time fixed selector, so its CDC classifications are unchanged.
  The source-only SoC run sees
  5,319 reset paths with candidates across 29 distinct mux outputs (zero
  truncated traces); 5,288 paths expose branch FF candidates spanning 21
  distinct FFs. HMAC's input-0 branch reaches
  `u_0_sys.u_sync_2.q_o` in `clk_main_i`, but its mux output remains
  driver-unresolved. Conditional or multiply
  assigned procedural resets, ambiguous driver/inversion-polarity paths, and name-only
  matches are left unresolved. `reset_usage` includes the driver FF and source
  domain when every sink for that reset path agrees, plus `driver_inverted`
  when inversion parity agrees (false for direct/even, true for odd). A data
  2FF path does not waive an
  asynchronous reset use.
  A one-bit `~` or `!` on a mux input can supply a branch FF candidate;
  a fixed selector can retain the inversion parity in `driver_inverted`.
  Candidate FF entries now carry mux-input-relative inversion parity, with
  direct/inverted reconvergence reported as ambiguous rather than guessed.
  A wider inversion is not promoted to a reset alias. The pinned SoC counts
  and crossing classifications are unchanged by this local fixture coverage.
  Indexed reset-array branches and nontransparent reset logic remain incomplete.
  `Ac_cdc09` now reports the resolved hierarchical clock-net path, including
  direct port renames, so a same-named net elsewhere is not confused with the
  source in JSON.
  A matching SDC `set_false_path` now appears as `sdc_false_path` timing
  context without downgrading the crossing; an unsynchronized path remains a
  VIOLATION. Generated `cdc_constraints.sdc` is a review-only comment template
  with no executable false paths or guessed maximum delays.
  Declared physically/logically exclusive clock groups retain their
  relationship labels, but an unsynchronized crossing remains a CAUTION
  requiring mode-transition review; `--strict` makes that a failing gate.
  Static `[get_clocks {name ...}]` groups resolve to their clock names, and
  `-include_generated_clocks` expands literal roots through verified generated
  master chains, including forward-declared SDC children. Missing/ambiguous
  names or overlapping groups skip the relationship with a CLI warning;
  other Tcl options, wildcards, and dynamic selectors skip the parsed command.
  A unique, valid clock-pair `set_max_delay` is reported as a declared
  constraint, not measured path delay or a CDC waiver. Duplicate limits and
  clock-name collisions are marked ambiguous; invalid or pin/path-specific
  forms are skipped with a warning. Exception precedence remains unverified.
  Unsynchronized multi-bit async crossings still fail, but their recommendation
  now asks for coherent bus transfer rather than an independent 2FF per bit.
  Single-bit async crossings still fail too; their recommendation distinguishes
  a stable level from a pulse/event and requires clock-relationship review
  before choosing 2FF or a pulse/toggle transfer protocol.
- CDC source resolution no longer connects unrelated sibling FFs by matching
  a leaf name; a connected input port's actual net takes precedence over an
  inherited same-named wire.
- In the capturing module, CDC connectivity resolves names through port
  connections, flop outputs, assigns, net declaration assignments
  (`wire w = a ^ b;`) and every whole-net write of an `always_comb` /
  `always_latch` block (a default first, if/else and case writes all count).
  When that finds no source flop, it walks the elaborated hierarchy:
  expressions in input port connections; assigns, net declaration
  assignments and combinational always blocks (`always_comb`,
  `always_latch`, level-sensitive `always`) in any instance or generate
  block; logic behind a child output port; and child outputs connected to a
  slice of a parent bus. Drivers are tracked by declaration and by bit. A
  reader of some bits of a net, or of a packed struct member, is fed only by
  the drivers of those bits: selects, concatenations, replications and
  conversions pass bits through, and any other operator is logic. Same-named
  nets in different generate blocks are distinct. A function call reads its
  arguments (`$bits`-like queries excepted) and the module signals its body
  reads, through nested calls; the body of a package, class or interface
  subroutine is not followed. A body read behind an index reads the bits
  the call's constant arguments select (`rd(i)` with a genvar `i` and
  `return q[k];` reads `q[i]`), and the whole signal otherwise (a
  run-time argument, an argument the body changes, a recursive call). A task
  called as a statement writes each output argument with each value its
  body can leave there (through if and case, the conditions on the way read
  too): a constant, an input argument's actual, a module signal read where
  the task is declared. An output written in a loop, partly, by a nested
  call, or with an expression of the task's arguments or locals is logic
  reading the arguments and module signals that reach it (every argument
  when a local or a loop is in the way, every body read when a call is).
  Paths through logic are marked combinational; a user function call the
  capturing flop
  assigns is logic unless its body only returns a signal, a select of one
  or an argument that is no logic, possibly through locals assigned in turn
  before. A function body's read is looked up where the function is
  declared, not in a calling generate block that declares a signal of the
  same name. Limits: logic inside the capturing `always_ff` is not
  marked combinational. The walk runs only when the name maps find no flop,
  and one query records at most 100000 new (instance, signal, bits) keys.
- Combinational logic in front of a crossing with no synchronizer (an
  `assign` alias included) keeps the `Ac_cdc01` VIOLATION (severity
  `high`); its recommendation adds `[Ac_cdc02, Ac_glitch01] combinational
  logic also feeds this crossing: register the value in the source domain
  before synchronizing it`. Only logic in front of a recognized synchronizer
  is an `Ac_cdc02` CAUTION.
- Direct assignments and directed module ports now preserve top-clock lineage
  across transparent buffers and clock-named struct output fields, regardless
  of instance declaration order. CDC JSON separately records root provenance
  through recognized one-input gates/dividers without merging their domains.
  FFs within generated scopes now prefer the nearest scoped clock over a global
  same-named source; an SDC generated clock at a child output pin follows its
  directed port connection, without applying to unrelated same-named FFs.
  Direct aliases and port connections inside instantiated generate scopes now
  use declaration paths for both root lineage and the FF's active clock net;
  inactive branches are skipped. Conditional muxes and unsupported clock cells remain
  incomplete; root equality must not be inferred as safe CDC.
- A connected `prim_sync_reqack_data` port signature now exposes both clock
  boundaries as CAUTION records without claiming the primitive is safe.
- Synchronizer stages (`sync_stages`, compared against `--sync-stages`): the
  capture flop and the flop it feeds directly form the recognized pair
  (stages 1 and 2). A flop from stage 3 on counts only if, on every pass
  through its always block outside the branch its recognized asynchronous
  reset runs: every bit is written; the last write to each bit either copies
  the same bits of the previous stage unchanged or sets a constant; and
  every bit is copied on some pass. The last write wins: `s3 <= s2; s3[0] <=
  1'b0;` is not a stage, and neither is `s3 <= s2; s3.a <= 1'b0;` (a write
  to a packed struct member writes that member's bits). svlens follows
  if/else, case items (with their default; without one, the pass on which no
  item matches writes nothing), constant conditions, for loops with constant
  start, stop and step, and foreach loops over fixed ranges (up to 1024
  iterations). A loop svlens cannot count, break/continue/return/disable, or
  a user task or function called as a statement makes the flop no stage;
  system tasks such as `$display` do not. A flop left out of its recognized
  asynchronous reset branch still counts (it holds only during that reset).
  A flop left out of a synchronous reset or clear branch holds like an
  enabled flop and does not count. A synchronous reset or clear to a
  constant in the stage's own writes is allowed. Flops written only inside
  case items or loop bodies are detected as flops.
- `--emit-sva` produces covers for eligible unsynchronized crossings and
  stage-transfer assertions for flop chains (`two_ff`, `three_ff`, `n_ff`)
  that check each counted stage up to the first one that is not a pure
  capture (an enable, logic on the data, a later write overriding part of
  the copy: a bit, a slice or a packed struct member), whose copy condition
  svlens cannot state (a case item, a multi-bit or compound test, a signal
  the block writes with a blocking assignment, or another event of the
  sensitivity list such as an asynchronous control not recognized as a
  reset, e.g. `por_n`), or that changes width or fans out. Stages under a
  1-bit synchronous reset or clear are checked on the clock edges where it
  is inactive, using an antecedent sampled at the edge:
  `!srst |=> (s2 == $past(s1) && s3 == $past(s2))`. The recognized
  asynchronous reset stays `disable iff`. The id suffix `_<N>ff` is always
  the chain's `sync_stages`, and a comment says when fewer stages are
  checked. A stage that cannot be stated keeps its structural sync
  classification; the stages before it keep their assertion.
  A verified `prim_fifo_async` Gray pointer can add a source-clock one-bit transition
  assertion. If its side-specific one-bit ready/valid ports are connected,
  it can also add a no-step-without-transfer pointer assertion. JSON links
  these alongside a stage assertion when applicable.
  A verified `prim_sync_reqack` request path can add the destination
  ACK-requires-REQ contract assertion. A fully connected, parameter-checked
  `prim_sync_reqack_data` with `DataReg=0` can add its direction-specific
  source-clock data-hold assertion, linked to the CAUTION crossing in JSON.
  Generic handshake liveness, FIFO full/empty correctness, and coherent data
  transfer assertions remain unimplemented. FF, reset, and
  clock paths in generated SVA now use AST declaration scopes; fixture tests
  compile the SVA module with its RTL, including a generate-array case.
- cdc analyzes only the design hierarchy under `--top`; other modules in the
  sources are elaborated but their flops, clocks and crossings are not
  reported.
- Metrics handles several procedural forms and approximate function calls;
  roots report maximum graph fanout and an uncalibrated gate-cost proxy.
  Function inlining is capped per outermost call (65536 nodes and calls) and
  for the whole design (524288; later calls are reported as
  `inline_budget`). A call that is not inlined depends on its arguments and
  on the signals its body reads. Writes through modports and hierarchical
  paths, and interface subroutines, write the interface instance's signals;
  reads through them stay approximate. Calibrated cell estimates and
  video-specific classification remain unimplemented.
- Conn and CDC waivers use separate YAML formats. Both accept a scoped
  `// svlens: waive ... reason: ...` source comment; CDC requires a destination
  FF path. `--user-rules` registers YAML name checkers, but
  arbitrary AST/plugin registration remains absent.
- An installable CLI-backed Python API, source-backed VS Code conn/CDC
  diagnostics with a CDC crossing tree view, and SARIF/PR-summary converters
  exist. In-process pybind11
  bindings and changed-file incremental analysis remain absent.
- Conn HTML has an interactive graph with search and port expansion. CDC HTML
  now supports module/category filtering and a selected crossing trace;
  a shared cross-mode trace view remains absent.
- The [latest OpenTitan benchmark snapshot](benchmarks/opentitan-2026-10-16.md) records
  semantically elaborated local results, and a scheduled/on-demand workflow
  uploads raw reports. The [latest on-demand run](https://github.com/babyworm/svlens/actions/runs/38762218763)
  passed its benchmark and SVA-elaboration steps. The generator substitutes
  generic OpenTitan primitives for source-only analysis. Four manually checked
  SoC FIFO crossings, one
  power-manager bundled-data path, and one LC-to-flash RMA seed path are
  present with expected roots (6/6);
  the power-manager `VIOLATION` category is also pinned (1/1), while path
  presence does not prove the data hold interval. Three SoC CDC guidance probes
  pin review-oriented recommendations for the two SPI paths and the
  power-manager path (3/3), without certifying safety. HMAC has three checked
  connectivity paths (3/3), including two runtime FIFO mux influences, and
  two selected absent-path probes (2/2). Six SoC EDN packed-array lanes, two AES
  SubBytes-to-ShiftRows share paths, and five generated AES PRNG seed lanes
  are checked for exact direct bit ranges (13/13); the seven AES paths are
  also checked in the standalone AES report (7/7).
  Two OTP response-valid sources are checked as possible dynamic-index paths,
  bringing the bounded SoC connectivity references to 10/10. The AES
  `crypt_q` feedback through sparse-signal checking to `crypt_d` adds one
  transitive approximate reference; with the five PRNG lanes, the current
  SoC connectivity total is 30/30 after adding an I2C FIFO-valid control
  path, three packed-field forwarding paths, two KMAC runtime app-data
  candidates, a preserved alert-handler constant-index route, Flash/USB
  runtime packed-vector candidates, a KeyMgr selector-to-input-port path,
  and four source-checked clock/reset, Ibex, and PLIC packed-field paths.
  Seven manually checked SoC absent-path probes (and two standalone AES probes)
  also pass; the evaluator requires both endpoints to occur elsewhere in the
  report. Two new probes keep separate KMAC and entropy-source SHA3 controls
  from being joined through a shared enum constant. A separate benchmark-only
  period projection from the pinned ASIC
  SDC gives all four base-clock domains their expected `period_ns` values
  (4/4), and 157/244 SoC crossings a reported 4750 ns timing basis while
  preserving every structural classification; the power-manager path and
  projected root names match 1/1. It does not establish the divided IO
  capture period or data hold time. These selected examples do not measure
  whole-design precision.
  Separately, the older topology-only domain-pair
  probes showed 0/6 local and 2/6 root-provenance pairs in that snapshot;
  root provenance finds 4/6 on the wave-4 tree (641ae65), and the two absent
  pairs are not established false negatives. In the snapshot, seventy-three
  of 244 crossing records
  involve an `auto_port_*` domain, and 23/244 lack at least one root label;
  some are mode-dependent SPI/JTAG mux clocks and must not be assigned a root
  by name alone. Mixed constant packed/unpacked mapping adds 215 exact SoC
  range rows before 53 redundant full-width coarse direct rows are removed,
  and reduces reported bit-flow gaps by 1,492 relative to that older local
  binary. Indexed generated-bank part-selects then add 45 direct SoC rows and
  reduce recorded gaps by another 802; five AES PRNG lanes are manually
  adjudicated in both hierarchies. Other new rows remain unlabeled.
  A deterministic four-stratum sample of 20 SoC connection rows now has 20
  source-backed confirmations and zero contradictions or unresolved rows. The
  selected 20 IDs remained unchanged when 53 constant-derived approximate
  SoC rows were removed. Subsequently, simple module-port bit-flow added
  8,661 ranged rows (4,714 direct, 3,947 approximate) without removing a
  previous row. That first through-module report had 28,010 connections
  (13,406 direct, 14,604 approximate). A later audit found that same-scope
  clocked D/Q aliases inflated the coarse connection population. Removing
  those aliases and adding runtime ternary-selector control dependencies
  initially left 24,095 SoC connections (13,407 direct, 10,688 approximate),
  with 27,175 recorded bit-flow gaps. Flattening packed-struct array fields
  through ordinary module ports then raised the SoC report to 31,697
  connections (20,135 direct, 11,562 approximate) and reduced recorded
  bit-flow gaps to 26,195. Bounded runtime packed-struct array reads add
  20 ranged approximate KMAC app-source rows without removing older rows;
  the report at that step had 31,717 connections (20,135 direct, 11,582
  approximate) and 26,179 recorded gaps. Bounded assignment-RHS runtime reads
  of bare packed vectors add 37 approximate ranged rows with no removals;
  the current report
  then had 31,754 connections (20,135 direct, 11,619 approximate) and 25,841
  recorded gaps. Input-port runtime selectors add one coarse KeyMgr control
  relation without changing the gap count; the next report had 31,755
  connections (20,135 direct, 11,620 approximate). Plain packed-struct field
  flow through whole-struct ports then raises the current report to 97,002
  rows (64,841 direct, 32,161 approximate), with the same 25,841 gap count.
  Eight new sample rows were checked against pinned RTL; the 20-row sample
  has zero contradictions or unresolved rows. These selected
  checks do not establish whole-design precision. The
  subsequent constant packed-field slice fix adds 215 rows without removals,
  bringing the report to 97,217 (64,879 direct, 32,338 approximate). Four
  source-backed exact-lane references and two approximate TL-address
  references bring positive gates to 36/36. The
  sampled 20 IDs remain unchanged and confirmed under the new population
  hash. The earlier binary-only classification of 16 correlated SPI Host CSID
  rows as false positives is withdrawn: the guarded binary output is zero,
  but X/Z inputs can propagate X. These structural paths remain approximate.
  The constant-arm promotion fix subsequently adds 333 approximate rows
  without removing earlier rows, for 97,550 connections and 25,545 gaps.
  The same 20 sampled IDs remain confirmed; 39/39 selected positive and 7/7
  negative gates pass. Most report rows are not individually adjudicated. The
  lockstep buffer bit index was independently checked by summing 30 operand
  widths. The evaluator gates annotation freshness and contradictions;
  the sample is too small and correlated to estimate whole-SoC precision or
  recall. A separate elaborated-AST oracle finds 358/358 direct scalar or
  whole-width one-dimensional vector sibling-port paths (up to 4,096 bits)
  across seven selected SoC IP scopes, with an explicit expected-pair manifest
  and pinned frame hash.
  Three paths cross one uniquely driven direct continuous alias; the other
  355 share a named net. The probe checks path presence, not vector bit
  correspondence. A separate four-hop direct module-copy oracle finds 16/16
  `direct` pass-through paths across three selected SoC scopes, with its own
  pinned expected-pair hash. A separate I2C continuous-ternary control frame
  finds six source-derived one-bit selector paths, all as range-free
  `approximate` rows, and pins a third expected-pair hash. These probes exclude
  sliced or converted buses, procedural glue, interfaces, and other scopes;
  whole-design recall remains unmeasured. The
  [2026-09-26 snapshot](benchmarks/opentitan-2026-09-26.md) preserves the
  earlier baseline before direct clock-alias propagation.

See [`README.md`](../README.md) for current user-facing limits and
[`docs/design/feature-roadmap.md`](design/feature-roadmap.md) for planned work.
