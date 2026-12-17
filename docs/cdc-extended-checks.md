# Extended structural CDC and RDC checks

Use `--extended-checks` to review data and control dependencies, reset release,
clock gates, and analysis coverage. In `svlens all`, use `--cdc-extended-checks`.
The option is off by default. Run both modes with the same elaboration and
constraints before changing a CI baseline.

```sh
svlens cdc -F rtl/filelist.f --top soc_top --format json -o before
svlens cdc -F rtl/filelist.f --top soc_top --format json -o after --extended-checks
jq '.structural.rdc_matrix | sort_by(-.edges)[:10]' after/cdc_report.json
jq '.crossings[] | select(.rule == "Rdc_crossing") | {source,dest,path,rationale}' after/cdc_report.json
```

`CAUTION` contributes to the exit code with `--strict`. `INFO` never does.
Existing waivers apply to the reported endpoints. A broad endpoint waiver can
also match a new finding. Check `waiver.original_category` and `rule` when
comparing runs. The [JSON inventory](schema/cdc_report.md#structural)
counts paths before waivers and gated-data filtering.

## Interpreting the findings

| svlens rule | What to check |
|---|---|
| `Rdc_crossing` | A source FF can change asynchronously while a same-clock receiver has a different effective reset or no active asynchronous reset. Review reset ordering and isolation. `path` lists the source reset, both FFs and the destination reset when present. |
| `Reset_release` | Review the destination clock, assertion polarity, release value and consecutive copies. A short chain or use of an intermediate tap needs review. Unknown external release and recognized complete chains are informational. Existing foreign-driver findings keep `Ac_cdc06`. |
| `Reset_duplicate` | Independent chains release the same reset into one clock domain. Sharing the final stage does not create an independent chain. |
| `Reset_logic` | A reset cone combines inputs or uses a runtime selector. Look for diverging paths that meet again. The representative pin and fanout count identify the affected group. |
| `Reset_data`, `Reset_style`, `Reset_polarity` | A reset also feeds data or control, selects a synchronous constant load, or has conflicting effective polarities. A normal outer asynchronous guard and release-stage copies are excluded. |
| `Reset_constant`, `Clock_constant`, `Clock_data_constant` | Check whether a tied-off reset, clock or single unconditional D input is intentional in this elaboration. The D-input hint is informational. A value that calls a user function is not evaluated, so it gives none of these. |
| `Clock_enable` | A gate control comes from another clock with insufficient synchronization, or its origin is unresolved. `--ignore-gated` only hides low-severity gated data crossings. |
| `Ac_cdc05` | Review combinational clocks, latch phase, shared mux inputs and upstream clock logic. A separate use of this ID covers early synchronizer fanout. Both can occur on the same FF. |
| `Clock_edges`, `Clock_driver`, `Clock_divider` | Review both-edge use, selected bus bits, FF-driven clocks and cascaded dividers. |
| `Port_input`, `Port_output` | One top-level bit range reaches first captures in multiple domains, or combines last drivers from multiple domains. `path` lists the participating FFs. One representative FF appears in the endpoint pair. |
| `Ac_cdc01`, `Ac_cdc02` | Look for a capture selector, a repeated path from the same source, and the operation before capture. An unsynchronized violation retains its severity. |
| `Ac_cdc03` | Inspect the first common receiving bit, operation, data/control roles, originating clocks and path depths. Independent chains for the same source bit also merit review, even without a later join. |
| `Ac_cdc04` | Multiple bits of one register reach the receiving domain through a bus or split chains. A Gray-like name alone no longer bypasses the check. Review the structural encoding evidence and transfer protocol. |
| `Setup_clock`, `Setup_port`, `Setup_constraint` | Check SDC targets, ambiguous or cyclic generated masters, period and relationship conflicts, unused YAML outputs, skipped groups, and ineffective or repeated delay constraints. |
| `Setup_false_path`, `Setup_cell`, `Setup_blackbox` | Check exception direction, uninstantiated or conflicting cell declarations and unresolved module boundaries. A timing exception cannot establish safe transfer. |
| `Setup_trace` | `path` lists FF inputs and outputs with incomplete bit evidence due to a loop or traversal limit. Review these endpoints separately. |

## Evidence and limits

* Both modes check whether the next synchronizer stage samples the
  captured bits. A disjoint lane cannot establish a second stage. An
  exposed first-stage output warrants `Ac_cdc05` review even if another
  path reaches a second stage. This includes the first bit of a packed
  shift register exposed through a parallel output. Consecutive copies
  of one-bit packed struct fields in a whole-register concatenation can
  form a shift chain. Extended checks also look for duplicate first
  captures in separate lanes of a packed register.
* An enable that qualifies a bundled data transfer must have reached the
  required synchronization depth. A first sample of a top-level input
  cannot serve as a settled qualifier, including when combined with a local
  register through a wire or a child module. The data stability requirement
  still needs a separate protocol check.
* Gray encoding requires a matching counter, capture domain, update guard,
  reset root and asserted level. Both modes reject a known binary counter
  or a mismatched encoder even when the register name contains `gray` or
  `gry`. Use extended checks to require structural evidence for other
  Gray-like names.
* If bit tracing cannot map a combinational dependency to a receiving
  lane, a downstream copy alone cannot establish a synchronizer.
  Review the affected crossing and any `Setup_trace` entries.
* A copy of the captured data cannot synchronize an asynchronous enable,
  address or mux selector. This also applies when one register supplies
  both data and control. A runtime-indexed write cannot serve as either
  stage of a two-flop synchronizer. A proven bit-for-bit copy in a bounded
  loop can still count as a stage.
* Both modes check which sources can reach an indexed write. A true
  guard can select one branch of a mux or a default-zero request block.
  If a priority loop copies an entire packed request, rows with a constant
  zero write bit cannot supply the write address or data. Arbitration
  controls, independent masks, other writes and reads remain separate.
  The checker can split one mutually exclusive choice into at most eight
  possible writes. It drops a source only if every feasible choice excludes
  it. Earlier reads of a temporary in the same block retain their own
  dependencies. Each choice has a budget of 64 levels and 2,048 steps for
  guard facts and 4,096 signal-slice states for reachability. Additional
  choices or incomplete traces can leave extra dependencies.
* Fixed-size arrays of integral elements use the full storage width for
  bit tracking. A dynamic read may select several rows while the receiving
  bit remains known. FIFO pointer synchronization alone cannot establish
  that the data is stable at capture.
* Signed child outputs replicate the sign bit on extension. Unsigned
  extension contributes no FF dependency in the padded bits. Simple
  constant bit masks up to 4,096 bits can exclude inactive inputs.
* Plain copies carry packed offsets from the least significant bit through
  slices, fields, concatenations and ports. Simple vector port endpoints use
  declared indices. Arithmetic, reductions, dynamic selects, unknown indices
  and opaque expressions may conservatively mix bits. The graph follows
  possible influences and does not prove reachability under protocol constraints.
* The same-domain walk follows new bit ranges until they have been seen.
  It retains a first join witness per crossing. A joined pair can produce
  one finding for each original crossing, preserving its waiver identity.
  The witness names the common receiving FF or top output. Intermediate
  combinational gates may be absent from the path. A stronger existing
  finding can keep its rule while the join appears in `rationale`.
  Signals combined before a single capture bit share that synchronizer.
  For a registered sync cell, a visible scalar first stage and a verified
  internal copy can provide a join witness even when the cell input bit
  mapping is unknown. This leaves the cell classification unchanged.
  A data/control join calls for review of data stability and pulse spacing.
* Supplemental hierarchy walks cache partial results on cycles. They limit
  expansions to 100,000 per walk and incoming bit dependencies to 4,096
  per merge. Large replications and dynamic array selections can fall back
  to whole-value dependencies. Unresolved synchronizer bit mappings are
  recorded in the crossing rationale. A missing witness cannot establish safety.
* A clock declaration on a gate input pin takes precedence over upstream
  aliases. Gate-enable checks compare the receiving clocks pairwise.
  Logic between stages interrupts the copy chain. For a serial shift
  register the selected tap determines how many stages the enable passed.
  `--ignore-gated` keeps these enable findings.
* Gate level propagation handles one-bit expressions up to depth 64.
  Use elaboration parameters for static modes. Unknown controls remain
  review inputs. Explicitly trusted cells and the supported SDC and clock
  YAML subset retain their existing meaning.
* Release recognition checks structural patterns including constant heads,
  discrete stages and selected taps of packed shifts. Timing, recovery and
  removal, data hold, glitch occurrence, reset sequencing and physical skew
  require additional constraints, timing analysis or functional verification.

## Reference topics

The table maps structural topics reviewed in the Clock/Reset Rules Reference
Guide (P-2019.06-SP2) to local checks. Reference names identify topics only.
svlens keeps its own rule IDs and semantics. The mappings do not imply
one-to-one coverage or a comparison against a commercial run.

| Review group | Reference IDs | Local evidence |
|---|---|---|
| Same-clock RDC | Ac_resetcross01, Ar_resetcross01, Setup_rdc01 | `Rdc_crossing`, `rdc_matrix` |
| Release | Ar_cross_analysis01, Ar_asyncdeassert01, Ar_syncdeassert01, Ar_sync01, Ar_unsync01, Reset_sync02, Reset_sync04 | `Ac_cdc06`, `Reset_release`, `Reset_duplicate` |
| Reset logic | Reset_info05, Ar_converge01, Ar_converge02, Reset_check07 | `Reset_logic`, `Reset_data` |
| Gate control | Clock_glitch01, Clock_glitch02, Clock_glitch05 | `Clock_enable`, `Ac_cdc05` |
| Independent chains | Ac_coherency06, Ac_conv01, Ac_conv02, Ac_conv03 | `Ac_cdc03` |
| Reset consistency | Reset_check02, Reset_check03, Reset_check04, Reset_check09, Reset_check10, Reset_check11, Reset_overlap01 | Reset cone dependencies, style, polarity and non-reset use |
| Setup and constants | Clock_info03a, Clock_info03b, Clock_info03c, Reset_info09a, Reset_info09b, Setup_clockreset01, Setup_port01, Setup_blackbox01, Clock_info18 | Clock provenance, constant drivers, missing targets and unresolved boundaries |
| External ports | Clock_sync05, Clock_sync06 | First captures and last drivers by bit |
| Bus consistency | Clock_sync08a, Ac_cdc08, Ac_conv04, Ac_conv05 | `Ac_cdc04`, duplicate lanes, control use and encoding evidence |
| Data logic | Ac_glitch01, Ac_glitch02 | `Ac_cdc01` and `Ac_cdc02` rationale |
| Clock tree | Clock_info05, Clock_info05a, Clock_info05b, Clock_info05c, Clock_info05d, Clock_glitch03, Clock_glitch04, Clock_converge01, Ac_converge01, Clock_check01, Clock_check03, Clock_check04, Clock_check05, Clock_check07 | Mux inputs, clock drivers, phase, edge and divider checks |
| Coverage | Clock_info01, Clock_info02, Clock_info06, Clock_info07, Clock_info15, Clock_info17, Clockmatrix01, Derived_clocks_info, Reset_info01, Reset_info02, Derived_resets_info, Clock_Reset_info01, Ar_resetcross_matrix01, Ac_crossing01, Ar_syncrstTree, Setup_clock01, Setup_req01, Ac_topology01 | `structural`, `domains`, `reset_usage` and path evidence |
| Configuration | Ac_clockperiod01, Ac_resetvalue01, Setup_check01, Setup_CGC, FalsePathSetup, SyncCellSetup, Ac_sanity03, Ac_sanity04 | Supported SDC/YAML consistency checks and reset tie-off review |

Run the focused regressions with
`ctest --test-dir build -R '^cdc_(boundaries|reset_rules|clock_rules|reconvergence)$' --output-on-failure`.
