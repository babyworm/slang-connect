# TODO: usage-review fixes

This file records what is left on the `usage-review-fixes` branch after
wave 4 (2026-12-12). Delete it when the list is empty.

## Where it stands

- The six wave-4 branches and their review fixes are merged. The analyzer
  at 641ae65 passed 954/954 tests in a clean clone and in both sanitizer
  builds (UBSan and ASan, the latter with slang built without mimalloc).
- b100318 restores earlier Python baselines if preparing a later report
  fails and isolates each run's saved originals. All 27 Python API tests
  passed in the default build and both sanitizer builds. A forced stop
  immediately before launching svlens left the original file and mtime
  intact at `.<name>.<random suffix>/original` beside the report.
- The integrated tree at f036c7c passed 954/954 tests. See
  [release notes](docs/releases/v0.4.0.md) and [status](docs/svlens-status.md).
- The five bit-tracking cases from the re-review now have regression
  coverage in `tests/sv/bit_port_coverage.sv`. The `top_e` case reports
  undriven input bits [7:4]. Narrow port selects and four-bit copies via
  `assign` and `always_comb` retain their connected bits.
- `tests/test_conn_bit_paths.py` covers all 256 drive masks for eight
  routes through wires, packed structs, ports and registers. It checks
  both the source-to-destination map and the missing ordinal bits.
  The split-clock, trace, diff and metrics cases have separate regressions.
- Every OpenTitan benchmark gate passed on 641ae65. See section 3 for
  why that still leaves 55,313 reported CDC violations. The separate
  benchmark harness suite passed 40/40 after updating the mock slang
  installation to include its version.
- Install checks covered a clean build, relative `--prefix`, `DESTDIR`
  and `pip install` into a venv with `SVLENS_BINARY`.

How the ids work: A-D are the re-review groups, P/R/N/M/L ids come from the
wave-4 reviewers' reports.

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

## 1. Not fixed from the re-review

- [ ] **cdc C medium (partial)**: a module-level port written in a generate
  loop is reported under the writing scope (`gen_top.g_ch[0].q`). Keying it
  by its declaration would merge the loop entries again. Documented.
- [ ] **cdc generate-written variables, two limits** (documented in README
  and `docs/schema/cdc_report.md`): (a) a read from a scope that writes the
  variable itself finds only that scope's flop, so `q[1] <= q[0]` in `g[1]`
  with `q[0]` written on clk_a in `g[0]` gives no crossing, exit 0; (b) a
  variable the module body also writes resolves to the body's flop.

## 2. Further findings from wave 4

These cases remain open after the wave-4 fixes.

cdc:
- [ ] **(high) P2**: a name heuristic suppresses the Ac_cdc04 wide-bus
  CAUTION when the source leaf contains gray, gry, req, ack, valid, ready,
  start, done, enq, deq, push or pop, ignoring case (`src/cdc/sync_verifier.cpp`, the Ac_cdc04
  check). A binary counter named `wptr_gray`, synchronized as a vector, is
  INFO two_ff and passes `--strict`.
- [ ] **(high) P3**: an enable from another domain is not a crossing:
  `if (en_c) dout <= lb` with `en_c` on clk_c exits 0.
- [ ] **(high, benchmark)**: the same clock net reached through a renamed
  port becomes a domain of its own. OpenTitan: `rv_core_ibex.clk_esc_i`
  (wired to `clkmgr_aon_clocks.clk_io_div4_timers`, like
  `alert_handler.clk_i`), and ibex `clk` vs `u_ibex_core.clk_i` (3,424
  register-file VIOLATIONs between these two domains, 3,296 forward and
  128 reverse).
- [ ] (medium) P4: flops inside instance arrays are not extracted; a
  crossing into `u_s[1].q` is missed.
- [ ] (low) A flop sampling a top-level input of unknown domain can
  qualify as a settled term in `if (v_s2 && w_s1)` when `w_s1 <= async_in`.
  This gives INFO `mux_sync` and exit 0.
- [ ] (low) A counter and its gray register can have different asynchronous
  reset signals. If the reset constants correspond, the pair can still
  get INFO `gray_code` and exit 0 with `--strict`.
- [ ] (low) P5: a vector written bit by bit in several blocks gives
  duplicate VIOLATIONs whose dest line is 1.
- [ ] (low) a divider that clocks a local flop and also feeds a child's clock
  port keeps a `clk_div2_div2` domain; two dividers on different clocks are
  both named `dq_div2`, and clock-YAML groups match only the first.
- [ ] (low) a module-level register toggled inside a generate block keeps an
  Ac_cdc09 clock-as-data CAUTION (the divider flop is keyed by its writing
  scope).
- [ ] (low) reads of generate-written variables slow down faster than
  linearly (16000 reads 2.9 s, 32000 reads 7.2 s; a local-loop design with
  the same crossings takes 2.5 s).

metrics:
- [ ] (low) baseline warnings (older svlens, unrecorded options) go to
  stderr only; the JSON and markdown reports keep none.

packaging:
- [ ] (low) CMake stops at the first slang config on the search path, so a
  9.x earlier in `CMAKE_PREFIX_PATH` hides a 10.x later in it.

## 3. Policy choices and documented limits

- [ ] **OpenTitan gated clock branches.** top_earlgrey cdc VIOLATION /
  CAUTION / INFO: 3 / 220 / 21 before wave 3 (725cc2b), 44733 / 1377 / 266
  at wave 3 (d6d38bb), 55313 / 1838 / 264 at 641ae65.
  Exit 3 -> 254 -> 254, time 4.9 s -> 21.5 s -> 27.3 s. 48,773 of the 55,313 violations
  (88%) join domains with the same root label, mostly separate gated branches of one clock
  (`clk_io_div4_infra` vs `clk_io_div4_peri`, `clk_main_infra` vs
  `clk_main_secure`). They appear because wave 3 follows boundary logic and
  wave 4 follows generate-written variables. svlens treats such branches as
  asynchronous by its documented policy ("Equal root labels do not imply
  the local domains are synchronous"). Decide whether branches of one source
  through recognized single-input gates should be related
  (`same_source`/`gated`: CAUTION or INFO) instead.
- **D N4 kept as is**: when a later report write fails (exit 255), every
  mode keeps the reports it already wrote. Change only by decision, in all
  modes at once.
- [ ] `Ac_cdc05` has two meanings: a capture flop that also feeds other
  flops (CAUTION), and a run-time clock-mux glitch. `--no-check-clock-mux`
  is described only for the mux meaning.
- [ ] Inline cdc waivers (`// svlens: waive ...`) put an empty id, reason and
  owner in the report. This is documented in `docs/waiver-baselines.md`.
- [ ] cdc does not mark logic inside the capturing `always_ff` as
  combinational. It also does not follow a function body that reads module
  signals directly.
- [ ] Which metrics calls lose inlining after the 524288 design-wide budget
  depends on visit order.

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

## 4. Checks not run

- [ ] `brew install` and Docker (neither tool is on the wave-4 machine).
- [ ] The Python API's rewrite check on a coarse-clock filesystem (FAT, SMB).
- [ ] Windows drive-letter and UNC paths for the report-path rule.
