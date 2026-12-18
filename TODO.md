# TODO: usage-review fixes

This file records what is left from the usage reviews after the follow-up
branch `usage-fix/review-followups` (2026-12-17, on top of svlens 0.5.3).
Delete it when the list is empty.

## Where it stands

- The wave-4 work reached main through PR #16 (svlens 0.4.1). The 0.5.x
  work on main fixed most of the cdc items this file listed: P2 (name
  heuristic), P3 (enable from another domain), P4 (instance arrays), P5
  (duplicate per-bit VIOLATIONs), the first-stage-of-a-top-input and
  different-reset gray cases, renamed clock ports (`clk_esc_i`, ibex `clk`),
  divider domain names, the generate-block divider's Ac_cdc09, logic inside
  the capturing `always_ff` (now Ac_cdc02), and the gated-branch policy
  (842c2b6: verified gated branches are INFO `gated`). Each was re-run on
  6d543e1 with the reviewers' repro designs.
- `usage-fix/review-followups` fixes what was still open:
  - cdc: a generate scope that writes part of a variable now sees
    crossings into the bits other scopes write (ge4, also through module
    assigns), and a call reads what the called function or task body reads
    from outside it, resolved where the subroutine is declared (constant
    actuals fix indices; each task output reads only what reaches it);
    task output arguments are writes. Before, `q <= f()` with `f` returning
    a clk_a signal exited 0.
  - cdc crashes: `--extended-checks` segfaulted on a function call or a
    system function (`$time`) in a clock or level expression, also on main.
    Clock-level evaluation bound the design root's missing parent scope,
    undefined behaviour that UBSan reported in five suites, also on main.
  - cdc speed: reading generate-written bits and synchronizing one wide bus
    bit by bit were quadratic; 32000 bits now take 4.3 s and 3.7 s instead
    of 13.2 s and 35.6 s, with byte-identical reports.
  - metrics: baseline warnings are kept in the JSON (`baseline_diff.warnings`,
    report version 1.3) and markdown reports.
  - packaging: CMake uses the first slang 10.0 or newer on the search path,
    also behind an older slang.
  - docs: `--no-check-clock-mux` turns off only the clock-mux use of
    `Ac_cdc05`, not the capture fan-out CAUTION.
- An independent review of the branch found false VIOLATIONs in the first
  version of the body reads (an index formal bound to a genvar gave N^2
  findings; task outputs read every input); they were fixed and re-checked.
  A second review before the merge found that an inout argument's incoming
  value was lost (`t = a_q; inv(t); q <= t;` exited 0, a VIOLATION on
  main); it is read again (`task_inout_read`).
- Full ctest 1006/1006 at 89918c9, also in UBSan and ASan builds (ASan with
  slang built without mimalloc), with no sanitizer reports. OpenTitan: every
  gate passes; top_earlgrey cdc VIOLATION / CAUTION / INFO = 10045 / 918 /
  171605, exit 254, crossings identical to main.

## Rules for continuing

- Commit or merge into this branch only after `make build && make test`
  prints `100% tests passed`.
- Write commit messages in the Lore format described in AGENTS.md.
- Exit codes:
  - 255 is a tool, usage, input or I/O error, in every mode.
  - Finding counts cap at 254.
  - metrics exits 2 on a regression.
- Push this branch only. Never push to main.
- CI's format-check runs clang-format-diff on the lines a push changes.
  Check them before pushing: `git diff -U0 <base> -- <files> |
  clang-format-diff -p1 -style=file` (clang-format 18; `pip install
  clang-format==18.1.8` in a venv works when apt is not available).
- Parallel lanes in separate worktrees must not use `git stash`:
  `refs/stash` is shared by every worktree, and one lane's pop takes
  another lane's stash.

## 1. Open analysis limits

cdc (each is documented where noted):
- [ ] In a generate scope that writes part of `q`, a child instance whose
  input port is fed from `q` still sees only that scope's flop; a crossing
  from the other writers is missed (exit 0). The lookup is shared by every
  reader (`findFFByName`'s parent-path rule). Documented in
  `docs/schema/cdc_report.md`.
- [ ] A function called through another instance's hierarchical name
  (`u_a.rd()`) is not followed; its crossing is missed.
- [ ] Bodies of package, class and interface subroutines are not followed.
- [ ] A task body that writes a module variable or a flop directly
  (`task t(); q <= a;`) is not modelled as its driver.
- [ ] `--emit-sva` writes no assertion for a synchronizer stage written by a
  task (the inline form gets one).
- [ ] A `disable` (and likely a `wait`) in a task body is not a condition:
  `if (en) disable blk; o = a;` writes o with a alone, so a crossing from
  the flop driving en is missed (exit 0). Main misses it too, since it did
  not treat task outputs as writes.
- [ ] Task outputs written in loops, by partial or compound assignment or by
  nested calls read every argument, and a `return` inside a branch or loop
  makes the whole body do so; comb drivers and `--extended-checks` read the
  union of those reads. This over-reports rather than misses.
- [ ] A two-source logic function at a synchronizer input (`return a ^ b`)
  is a VIOLATION; the inline form is CAUTION Ac_cdc02. Stricter, not missed.
- [ ] A `case` with a constant selector reads every arm, inline (`case
  (SEL)` on a localparam) and in a task called with a constant: the arms
  not taken can give false VIOLATIONs. An `if` chain with a constant
  condition reads only the branch taken.
- [ ] Designs with many calls to large functions cost more than on main,
  linearly (2000 calls of a 400-statement function: 0.09 s -> 0.6 s).
- [ ] (benchmark) 1,413 top_earlgrey VIOLATIONs join domains with the same
  root label: `clk_io_div4_peri` with `clk_io_peri` and `clk_io_div2_peri`
  (666 each), and `clkmgr_aon_clocks.clk_io_div4_powerup` with the io
  branches. These are divided branches of `clk_io_i` reported as
  asynchronous, for example spi_host register `qe` into the
  `u_cmd_cdc` reqack destination FSM. Decide whether divided clkmgr
  branches should be related, or confirm the findings.
- [ ] (benchmark) Root pair probes find 3 of 6: `clk_main_i`<->`clk_usb_i`
  and `clk_aon_i` -> `clk_main_i` have no crossing. Probes are not gates.

## 2. Policy choices and documented behavior

- [ ] Inline cdc waivers (`// svlens: waive ...`) put an empty id, reason and
  owner in the report. This is documented in `docs/waiver-baselines.md`.
- [ ] Which metrics calls lose inlining after the 524288 design-wide budget
  depends on visit order.
- [ ] metrics report version 1.3 makes every baseline written by svlens
  0.4.0-0.5.3 (version 1.2) print and record the "another version, cone rules
  can change" warning, although 1.3 only adds `baseline_diff.warnings`.
- **D N4 kept as is**: when a later report write fails (exit 255), every
  mode keeps the reports it already wrote. Change only by decision, in all
  modes at once.
- A module-level variable written in a generate loop is reported per writing
  scope (`gen_top.g_ch[0].q`), a path that is not a declaration. Keying it by
  its declaration would merge the loop entries again.

Known limits that are safe (a real crossing still fails) and documented:
- mux_sync is not recognized when a load-condition term is a net or a port,
  a synchronous reset input included (OpenTitan `pinmux_wkup`: 24 legitimate
  captures stay VIOLATIONs).
- The gray check accepts only a unit-step counter of the same domain.

The following behaviors are documented on purpose. Change them only by
decision:
- Filelist and slang option errors add a second line: "invalid compiler
  option (slang's error is shown above)".
- Slang option problems are reported last, while compiling, and possibly
  several at once.
- A hint line can come before the error line it belongs to.
- `svlens all` reports an unknown prefixed option in an extended form.
- The convention-regex ReDoS check is a heuristic. It accepts `.*a.*a.*a`,
  `(_a*a*)+` and `(_[a-z]+[a-z0-9]*)*`, and it refuses the safe
  `(_[a-z]+|_[0-9]+)*`.

## 3. Checks not run

- [ ] `brew install` and Docker (neither tool is on this machine).
- [ ] The Python API's rewrite check on a coarse-clock filesystem (FAT, SMB).
- [ ] Windows drive-letter and UNC paths for the report-path rule.
