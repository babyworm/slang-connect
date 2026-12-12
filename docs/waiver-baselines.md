# Waiver and baseline guidance for large SoC designs

`svlens` is intentionally positioned as a **pre-signoff structural analysis** tool.
On large SoC-scale RTL, the right workflow is usually:

1. run the tool on the full elaborated design,
2. separate tool noise from real design risk,
3. record reviewed intent in waiver files,
4. use baselines / diffs to keep CI focused on new changes.

This document captures the current recommended workflow, plus the replay
results from two large open SoC designs that were used to tune the tool.

---

## Scope and goals

This guide covers:

- **connectivity baselines and CI gates** for `svlens conn`
  (`--fail-on`, `--diff`, `--fail-on-diff`)
- **CDC waivers** for `svlens cdc`
- **metrics baselines** for `svlens metrics --fail-on-regression`
- large-design triage on designs with many expected warnings
- how to keep CI actionable after the first adoption wave

It does **not** redefine severity semantics:

- `ERROR` / `VIOLATION` still deserve review first
- `WARN` / `CAUTION` often need project context
- `INFO` should usually be tracked but not block CI (`svlens conn
  --fail-on warn` or `--fail-on error` keeps it out of the exit code)

---

## What the large-SoC replay showed

The following large designs were replayed against current `main` after the
false-alarm reduction work landed:

| Design | Top | Mode | Result |
|---|---|---|---|
| Cheshire | `cheshire_soc` | `conn` | `182` connections, `0` errors, `238` warnings |
| Cheshire | `cheshire_soc` | `cdc` | `0` violations, `7` cautions, `2` info |
| PULPissimo | `pulpissimo` | `cdc` | `0` violations, `16` cautions, `4` info |

### Key takeaways

- The highest-confidence false alarms that were observed during early SoC
  replay are now handled in-tool:
  - optional `id_queue`-style `exists_*` inputs disabled by `exists_req_i == 0`
  - intentional `isochronous_4phase_handshake` crossings
  - intentional `syncreg` crossings
  - combinational-only debug/JTAG mux logic being mistaken for FF state
- Large SoC designs can still produce **many warnings/cautions** even when
  hard failures are gone.
- That makes **reviewed waivers + baselines** essential for day-to-day CI use.

---

## Recommended adoption sequence

### 1. First connectivity snapshot

Generate a machine-readable report for the whole design:

```bash
svlens conn -F filelist.f --top soc_top --format json -o reports/conn
```

If your design intentionally contains many no-connect or tie-off ports, try:

```bash
svlens conn -F filelist.f --top soc_top \
  --ignore-nc --ignore-tie-off \
  --format json -o reports/conn
```

### 2. First CDC snapshot

Prefer JSON plus your best available clock intent:

```bash
svlens cdc -F filelist.f --top soc_top --format json -o reports/cdc
```

With timing intent:

```bash
svlens cdc -F filelist.f --top soc_top --sdc clocks.sdc --format json -o reports/cdc
```

or:

```bash
svlens cdc -F filelist.f --top soc_top --clock-yaml clock_domains.yaml --format json -o reports/cdc
```

### 3. Review before waiving

Use this order:

1. `ERROR` / `VIOLATION`
2. repeated `WARN` / `CAUTION` families
3. remaining noisy-but-intentional project conventions

### 4. Freeze reviewed intent

- connectivity: record reviewed patterns in a conn waiver file
- CDC: use a CDC waiver file only after confirming the crossing is intentional
- connectivity CI drift: compare new reports against a reviewed baseline

---

## Connectivity baseline strategy

`svlens conn` supports **waivers**, **severity gating** and **JSON diffing**.
Its exit code is the number of counted issues (capped at 254), so each of
these decides what a CI job fails on; 255 always means the tool itself
failed (bad option, unreadable input, compile error). See
[`cli-help.md`](cli-help.md#exit-codes).

### Use waivers for stable intent

Good candidates:

- intentional debug outputs left open
- well-known test-only ports
- permanently unused ports in validated wrappers

### Use severity gating for the first CI gate

`--fail-on <level>` counts only active issues at or above `error`, `warn` or
`info` (the default, which counts every active issue); `--fail-on none`
counts none:

```bash
svlens conn -F filelist.f --top soc_top --format json -o reports/conn -q --fail-on error
```

### Use diff baselines for regression control

Good candidates:

- block-level reports already reviewed once
- top-level reports with many legacy warnings
- CI flows where the goal is “no new connectivity regressions”

Store a reviewed baseline once:

```bash
svlens conn -F filelist.f --top soc_top --format json -o reports/conn
mkdir -p baseline
cp reports/conn/connect_report.json baseline/connect_report.json
```

**Mature CI gate** -- in CI, count only changes against that baseline:

```bash
svlens conn -F filelist.f --top soc_top --format json -o reports/conn \
  --diff baseline/connect_report.json --fail-on none --fail-on-diff
```

- `--fail-on none` stops legacy issues from counting.
- `--fail-on-diff` counts each added, removed or changed connection and each
  new issue, so the job exits 0 on an unchanged design and with the number of
  changes (capped at 254) otherwise. Resolved issues do not count.
- A connection changes when its status, its ports' declared widths or its
  connected bits change. An issue whose severity changes (a `WARN`
  zero-extension that becomes an `ERROR` truncation) is a new issue plus a
  resolved one, so it counts too, even when the severity goes down.
- The comparison is printed and written to `connect_report.json` under
  `diff` (`counts`, `connections_added` / `_removed` / `_changed`,
  `issues_added`, `issues_resolved`).
- A missing, unreadable or malformed baseline exits 255; the gate never
  passes on a baseline it could not read.
- Line shifts and a different working directory do not count as changes for
  source-text convention findings: they are matched by type, severity, rule
  id, file (trailing path components) and message, nearest line first.
- After reviewing the reported changes, refresh the baseline with the new
  `connect_report.json`.

### Suggested connectivity rollout policy

| Stage | Policy | Flags |
|---|---|---|
| Initial bring-up | Review all `ERROR`, inspect major warning families | (none; read the report) |
| First CI gate | Fail on active `ERROR`, allow reviewed legacy warnings | `--fail-on error` |
| Mature CI gate | Fail only on changes against a reviewed JSON baseline | `--diff baseline/connect_report.json --fail-on none --fail-on-diff` |

---

## Connectivity waiver format

Connectivity waivers use glob-style matching on the issue's `port` locator:
a hierarchical port path, or `<file>:<line>` for source-text findings. The
file is written as the reports write every path (relative below the run
directory, else absolute, never `../`), so match that form, e.g.
`/ip/uart/uart.sv:*`, not the `../ip/uart/uart.sv` you passed.

```yaml
waivers:
  - pattern: "*.o_debug*"
    type: DANGLING_OUTPUT
    reason: "Debug outputs are intentionally left open at SoC top"

  - pattern: "top.u_test_*"
    type: "*"
    reason: "Temporary test harness block"

  - id: CONN-007
    source: "top.u_legacy_block.i_unused_cfg"
    type: UNDRIVEN_INPUT
    reason: "Reviewed legacy optional port; wrapper leaves it intentionally open"
    owner: "soc-infra"
    date: "2026-04-05"
```

- `pattern` is a glob; `source` is an exact locator.
- `type` is `"*"`, a `--user-rules` checker id, a built-in convention rule
  id such as `input_naming`, or one of `WIDTH_MISMATCH`,
  `TYPE_MISMATCH`, `DANGLING_OUTPUT`, `UNDRIVEN_INPUT`, `PROTOCOL_INCOMPLETE`,
  `CONVENTION`, `EXPECT_MISSING`, `EXPECT_FORBIDDEN`, `SYNTH_RISK`.
- `id`, `owner` and `date` are optional and are copied into the report.
- Unknown keys, unknown types and a null `type` are errors (exit 255). A file
  with the CDC key `crossing` is rejected as a CDC waiver file.
- Waived issues never count toward the exit code. They are listed in
  `connect_report.json` under `waived_issues`, each with the `waiver` that
  matched (file and entry index, or the inline comment's file and line).
- An entry that matches no issue is warned about on stderr and listed in
  `connect_report.json` under `unused_waivers`, as in cdc. Every entry that
  matches an issue counts as used, even when an earlier entry already waived
  it.

An inline waiver is a source comment on, or on the line above, the
declaration of the issue's port (for connection issues, the driving output
port). The `reason:` text is required:

```systemverilog
// svlens: waive DANGLING_OUTPUT path=top.u_dbg.o_debug reason: debug-only port
output logic o_debug
```

### Connectivity waiver advice

- Prefer **narrow patterns** over broad `"*"` waivers.
- Prefer `source:` exact matches for one-off exceptions.
- Do not waive an entire subsystem until you have reviewed the individual issue
  family and know why it is safe.

---

## CDC waiver strategy

For a reviewed crossing tied to a specific destination FF declaration,
an inline directive is also supported on that declaration or the line above:

```systemverilog
// svlens: waive Ac_cdc01 path=top.u_sync.q_b reason: reviewed intentional crossing
logic q_b;
```

The rule, exact destination path, and nonempty reason are required. A
directive applies only to the matching path; unrelated crossings from the
same source remain active. The report records only that a source comment
waived the crossing (`waiver.source: inline_comment`); its `id`, `reason`,
`owner` and `date` are empty, so the reason lives in the source comment.
YAML waivers remain available for crossings that cannot be anchored to a
destination FF declaration, or when the report must carry the reason and
owner.

Use CDC waivers for **reviewed intentional crossings**, not for “unknown but
probably okay” paths.

Good candidates:

- debug-domain crossings that are architecturally intentional
- reset / bring-up sequences with known synchronization wrappers
- top-level lab / DFT structures documented by the owning team

Bad candidates:

- unsynchronized raw data crossings that were never architecturally reviewed
- crossings whose severity changed only because clock intent is incomplete
- broad pattern waivers used as a substitute for SDC / clock YAML

---

## CDC waiver format

Each entry waives the crossings its `crossing` or `pattern` matches.

```yaml
waivers:
  - id: WAIVE-001
    crossing: "top.u_dbg.req_sync_q -> top.u_core.req_q"
    reason: "Reviewed debug synchronizer path"
    owner: "soc-infra"
    date: "2026-04-05"

  - id: WAIVE-002
    pattern: "top.u_dbg.*"
    reason: "Reviewed debug-domain crossings in bring-up logic"
    owner: "soc-infra"
```

- `id` and a non-empty `reason` are required; `owner` and `date` are optional.
  Unknown keys are errors (exit 255); a conn waiver file is named as such.
- `crossing` is `"<source> -> <dest>"`; `pattern` matches either end. Both
  sides of `crossing` and `pattern` are **globs** (`*`, `?`); without a glob
  character the match is exact. Write `top.u_dbg.*`, not `top.u_dbg.` -- a
  trailing dot is not a prefix match. `[` and `]` match themselves, so a
  generate loop entry is written as reported: `top.g_ch[0].q`. A waiver that
  names a loop entry `genblk<slot>` (the form before v0.4.0) no longer
  matches; see the path form in `docs/schema/cdc_report.md` (`crossings[*]`).
- An empty file, or one that holds only comments or an empty YAML document,
  is an error; write `waivers: []` to waive nothing.
- A waived crossing is renumbered `WAIVED-n` and carries a `waiver` object
  (`id`, `source`, `reason`, `owner`, `date`, `original_id`,
  `original_category`) in `cdc_report.json`; Markdown shows "Waived by". For
  an inline source comment (`source: inline_comment`), `id`, `reason`,
  `owner` and `date` are empty.
- A waiver that matches no crossing is warned about on stderr and listed in
  `cdc_report.json` under `unused_waivers`. Every entry that matches a
  crossing counts as used, even when an earlier entry already waived it.
- In `svlens all`, pass CDC waivers with `--cdc-waiver` (and conn waivers with
  `--conn-waiver`).

### CDC waiver advice

- Prefer `crossing:` for specific reviewed paths.
- Use `pattern:` only for tightly-scoped ownership boundaries.
- Keep `owner` and `date` populated so waivers can be re-reviewed later.
- Remove entries listed in `unused_waivers` after a design or tool change.

You can generate a starting template with:

```bash
svlens cdc -F filelist.f --top soc_top --format waiver -o reports/cdc
cp reports/cdc/cdc_waiver_template.yaml waivers/cdc_waivers.yaml
```

The template lists one entry per open VIOLATION (and CAUTION with
`--strict`) with an empty `reason`. Copy it out of the output directory
before editing: svlens never writes the template over the `--waiver` file,
and an unedited template (empty reasons) is rejected when passed to
`--waiver`. Fill in each `reason`, delete the entries you do not intend to
waive, then pass the file with `--waiver`.

---

## Suggested CI policy for large SoCs

### Connectivity in CI

Recommended progression:

1. fail on active `ERROR`: `--fail-on error`
2. store reviewed baseline JSON
3. run the mature gate in CI:
   `--diff baseline/connect_report.json --fail-on none --fail-on-diff`
4. only page humans for new connectivity regressions

### CDC in CI

Recommended progression:

1. fail on active `VIOLATION` (the default exit code counts VIOLATIONs)
2. keep reviewed intentional paths in a CDC waiver file
3. keep clock intent (`--sdc` or `--clock-yaml`) under version control
4. track `CAUTION` trends even if they do not block merges; `--strict` makes
   them count
5. raise `--sync-stages` only after checking which synchronizers it gates:
   with `--sync-stages 3`, 2-FF gray-code, FIFO-pointer and handshake syncs
   fail too

### Metrics in CI

Compare against the report committed on the main branch and fail on growth:

```bash
svlens metrics -F filelist.f --top soc_top -o reports \
  --baseline <(git show origin/main:reports/metrics_report.json) --fail-on-regression
```

The job exits 2 when a matched root's raw node count or logic depth grows or
the root becomes approximate, or when a new root has any logic. The baseline must be a complete report
written with the same `--roots`, `--max-depth`, `--max-for-unroll` and
lane-normalization options, and without `--topk`. Regenerate baselines
after upgrading svlens: cone semantics changed in v0.4.0. See
[`cli-help.md`](cli-help.md#metrics-reference).

### In every job

Treat exit code 255 as "the tool failed", never as a pass or a finding
count. In `svlens all`, check the exit code before reading
`svlens_summary.json`: a run that fails before compiling leaves the previous
run's summary in a reused output root.

---

## Interpreting the Cheshire / PULPissimo replay

These two designs are useful references for what “healthy but noisy” can look
like on a large open SoC:

- **Cheshire connectivity** still has many warnings after hard errors were
  removed. That is a baseline-management problem, not necessarily a tool
  failure.
- **Cheshire / PULPissimo CDC** now show reviewed non-zero `CAUTION` / `INFO`
  counts but no remaining `VIOLATION` in the replayed configuration.

That means the practical next step for similar designs is usually **waiver and
baseline discipline**, not more blanket suppression.

---

## Practical rules of thumb

- Review every new `ERROR` / `VIOLATION` as potentially real.
- Keep waivers **specific, owned, and dated**.
- Prefer **clock intent** over waiver growth for CDC.
- Prefer **diff baselines** over giant wildcard waivers for connectivity.
- Treat exit code 255 as a tool failure in every mode, never as a pass.
- Re-run SoC snapshots after upgrading `svlens`; a tool improvement may let you
  delete legacy waivers.

---

## Related references

- CLI contract, exit codes and option rules: [`docs/cli-help.md`](cli-help.md)
- install / offline usage: [`docs/install.md`](install.md)
- JSON report contracts:
  - [`docs/schema/connect_report.md`](schema/connect_report.md)
  - [`docs/schema/cdc_report.md`](schema/cdc_report.md)
  - [`docs/schema/metrics_report.md`](schema/metrics_report.md)
  - [`docs/schema/svlens_summary.md`](schema/svlens_summary.md)
