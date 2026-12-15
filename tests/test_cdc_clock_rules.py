"""Clock tree diagnostics are independent of gated data-path filtering."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
GATE = """
module gate(input logic clk_i, en_i, test_i, output logic clk_o);
  logic held;
  always_latch if (!clk_i) held <= en_i | test_i;
  assign clk_o = held & clk_i;
endmodule
"""
TOP = """
module top(input logic clk_a, clk_b, en, d, output logic q, r);
  logic ena, src, gated;
  always_ff @(posedge clk_b) ena <= en;
  gate u(clk_a, ena, 1'b0, gated);
  always_ff @(posedge clk_a) src <= d;
  always_ff @(posedge gated) begin q <= src; r <= q; end
endmodule
"""


class ClockRules(unittest.TestCase):
    def report(self, rtl, *args):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.sv").write_text(rtl)
            proc = subprocess.run([BINARY, "cdc", "--top", "top", "case.sv", "--strict",
                                   "--extended-checks", "--format", "json", "-o", "out", "-q", *args],
                                  cwd=tmp, text=True, capture_output=True)
            report = Path(tmp, "out/cdc_report.json")
            self.assertTrue(report.exists(), proc.stderr)
            result = json.loads(report.read_text())
            rows = result["crossings"]
            self.assertEqual(proc.returncode, sum(row["category"] in ("VIOLATION", "CAUTION")
                                                  for row in rows), rows)
            return result

    def run_rtl(self, rtl, *args):
        return self.report(rtl, *args)["crossings"]

    def rows(self, rtl, *args):
        return [r for r in self.run_rtl(rtl, *args)
                if r["rule"].startswith("Clock_") or r["rule"] == "Ac_cdc05"]

    def test_conflicting_groups_keep_async_violation(self):
        rtl = """
module top(input logic clk_a, clk_b, d, output logic q);
  logic s;
  always_ff @(posedge clk_a) s <= d;
  always_ff @(posedge clk_b) q <= s;
endmodule
"""
        clocks = """create_clock -name A -period 10 [get_ports clk_a]
create_clock -name B -period 8 [get_ports clk_b]
"""
        async_group = "set_clock_groups -asynchronous -group A -group B\n"
        for kind in ("physically_exclusive", "logically_exclusive"):
            exclusive = f"set_clock_groups -{kind} -group B -group A\n"
            for groups in (exclusive, exclusive + async_group, async_group + exclusive):
                with self.subTest(groups=groups), tempfile.TemporaryDirectory() as tmp:
                    path = Path(tmp, "clocks.sdc")
                    path.write_text(clocks + groups)
                    rows = self.run_rtl(rtl, "--sdc", str(path))
                    conflict = async_group in groups
                    self.assertEqual([r["category"] for r in rows if r["rule"] == "Setup_constraint"],
                                     ["CAUTION"] if conflict else [])
                    self.assertEqual([(r["relationship"], r["category"]) for r in rows if r["rule"] == "Ac_cdc01"],
                                     [("asynchronous", "VIOLATION")] if conflict else [(kind, "CAUTION")])

    def test_struct_field_clock_targets(self):
        rtl = """
typedef struct packed {logic c; logic [1:0] clk;} clocks_t;
typedef struct {clocks_t leaf; clocks_t pair[2];} bundle_t;
module ff(input clocks_t b, input logic d, output logic q);
  always_ff @(posedge b.c) q <= d;
endmodule
module top(input bundle_t a, input clocks_t b, input logic d, output logic q);
  logic s;
  always_ff @(posedge a.leaf.clk[1]) s <= d;
  ff u(b, s, q);
endmodule
"""
        targets = ["b.c", "top.a.leaf.clk[1]", "u/b.c", "a.pair[1].c",
                   "b.typo", "a.leaf.clk[2]", "a.pair[2].c"]
        for kind in ("sdc", "sgdc"):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "clocks." + kind)
                path.write_text("".join(
                    f"clock -name {t} -period 10 -tag C{i}\n" if kind == "sgdc" else
                    f"create_clock -name C{i} -period 10 [get_pins {t}]\n"
                    for i, t in enumerate(targets)))
                rows = self.run_rtl(rtl, "--" + kind, str(path))
                self.assertEqual(sorted(r["dest"] for r in rows if r["rule"] == "Setup_port"),
                                 ["5", "6", "7"])

    def test_gate_enable_is_independent_of_data_path(self):
        rows = self.run_rtl(GATE + TOP)
        self.assertTrue(any(row["relationship"] == "gated" for row in rows))
        for options in ((), ("--ignore-gated",)):
            with self.subTest(options=options):
                rows = self.rows(GATE + TOP, *options)
                self.assertEqual([r["rule"] for r in rows], ["Clock_enable"])
                row = rows[0]
                self.assertEqual((row["source"], row["dest"]), ("top.ena", "top.u.clk_o"))
                self.assertEqual((row["source_domain"], row["dest_domain"]), ("clk_b", "clk_a"))
                self.assertEqual(row["category"], "CAUTION")
                self.assertIn("top.u.held", row["path"])

    def test_gate_enable_sources(self):
        local = TOP.replace("posedge clk_b", "posedge clk_a")
        self.assertEqual(self.rows(GATE + local), [])
        test = local.replace("gate u(clk_a, ena, 1'b0,", """
          logic te;
          always_ff @(posedge clk_b) te <= d;
          gate u(clk_a, ena, te,""")
        rows = self.rows(GATE + test)
        self.assertEqual([(r["source"], r["category"]) for r in rows], [("top.te", "CAUTION")])
        self.assertIn("top.u.test_i", rows[0]["path"])
        rows = self.rows(GATE + local.replace("ena, 1'b0,", "ena, en,"))
        self.assertEqual([(r["source"], r["category"]) for r in rows], [("top.en", "INFO")])
        tied = TOP.replace("ena, 1'b0,", "1'b0 ? ena : 1'b1, 1'b0,")
        self.assertFalse(any(r["rule"] == "Clock_enable" for r in self.rows(GATE + tied)))

    def test_inverted_gate_and_mux(self):
        template = """
module top(input logic clk_a, clk_b, en, d, output logic q);
  logic ena;
  always_ff @(posedge clk_b) ena <= en;
  wire gated = EXPR;
  always_ff @(negedge gated) q <= d;
endmodule
"""
        for expr, reason in (("~(clk_a & ena)", "unlatched"), ("!(ena ? clk_a : clk_b)", "mux"),
                             ("~(ena ? clk_a : clk_b)", "mux")):
            with self.subTest(expr=expr):
                rows = self.rows(template.replace("EXPR", expr))
                self.assertEqual([(r["rule"], r["category"]) for r in rows], [("Ac_cdc05", "VIOLATION")])
                self.assertIn(reason, rows[0]["rationale"])
                self.assertIn("top.ena", rows[0]["path"])
        self.assertEqual(self.rows(template.replace("EXPR", "~clk_a")), [])
        self.assertEqual(self.rows(template.replace("EXPR", "~(clk_a & ena)"), "--no-check-clock-mux"), [])
        via_wire = template.replace("wire gated = EXPR", "wire p = ena ? clk_a : clk_b; wire gated = ~p")
        self.assertEqual([r["rule"] for r in self.rows(via_wire)], ["Ac_cdc05"])

    def test_packed_gate_input(self):
        template = """
module gate(input logic clk, input logic [0:1] v, output logic gated);
  logic held;
  always_latch if (!clk) held <= v[BIT];
  assign gated = clk & held;
endmodule
module top(input logic clk_a, clk_b, en, d, output logic q);
  logic ena, a, gated;
  always_ff @(posedge clk_b) ena <= en;
  always_ff @(posedge clk_a) a <= d;
  wire [3:2] pair = {ena, a};
  wire [3:0] bundle = {a, pair, a};
  gate u(clk_a, INPUT, gated);
  always_ff @(posedge gated) q <= ~q;
endmodule
"""
        for actual in ("{ena, a}", "pair", "bundle[2:1]"):
            with self.subTest(actual=actual):
                case = template.replace("INPUT", actual)
                rows = self.rows(case.replace("BIT", "0"))
                self.assertEqual([(r["source"], r["category"]) for r in rows], [("top.ena", "CAUTION")])
                self.assertIn("top.u.v[0]", rows[0]["path"])
                self.assertEqual(self.rows(case.replace("BIT", "1")), [])
        fields = "typedef struct packed {logic foreign, local_en;} pair_t;\n" + template.replace(
            "logic [0:1] v", "pair_t v").replace("INPUT", "{ena, a}")
        self.assertEqual([r["source"] for r in self.rows(fields.replace("v[BIT]", "v.foreign"))], ["top.ena"])
        self.assertEqual(self.rows(fields.replace("v[BIT]", "v.local_en")), [])
        widened = template.replace("BIT", "0").replace("INPUT", "narrow").replace(
            "gate u", "wire signed [0:0] narrow = ena; gate u")
        self.assertEqual([r["source"] for r in self.rows(widened)], ["top.ena"])
        self.assertEqual(self.rows(widened.replace("signed", "unsigned")), [])

    def test_packed_gate_stage_uses_selected_lane(self):
        template = """
module top(input logic clk_a, clk_b, en, d, output logic q);
  logic ena, a, held;
  logic [0:1] v;
  always_ff @(posedge clk_b) ena <= en;
  always_ff @(posedge clk_a) a <= d;
  always_ff @(posedge clk_a) v <= {ena, a};
  always_latch if (!clk_a) held <= v[BIT];
  wire gated = clk_a & held;
  always_ff @(posedge gated) q <= ~q;
endmodule
"""
        self.assertEqual(self.rows(template.replace("BIT", "1")), [])
        rows = self.rows(template.replace("BIT", "0"))
        self.assertEqual([(r["source"], r["category"]) for r in rows], [("top.ena", "CAUTION")])
        self.assertIn("top.v[0]", rows[0]["path"])
        piped = template.replace("always_latch", """
  logic [3:2] copy;
  always_ff @(posedge clk_a) copy <= v;
  always_latch""").replace("held <= v", "held <= copy")
        self.assertEqual(self.rows(piped.replace("BIT", "3")), [])
        self.assertEqual(self.rows(piped.replace("BIT", "2"), "--sync-stages", "3"), [])
        rows = self.rows(piped.replace("BIT", "3"), "--sync-stages", "3")
        self.assertEqual([r["source"] for r in rows], ["top.ena"])
        self.assertIn("top.v[0]", rows[0]["path"])

    def test_gate_enable_across_sgdc_capture_clocks(self):
        top = TOP.replace("clk_b, en", "clk_b, clk_c, en").replace("gate u(clk_a, ena,", """
          logic s1, s2;
          always_ff @(posedge clk_c) begin s1 <= ena; s2 <= s1; end
          gate u(clk_a, STAGE,""")
        clocks = """clock -name clk_a -domain D -period 10 -tag A
clock -name clk_b -domain B -period 10 -tag B
clock -name clk_c -domain D -period 10 -tag C
"""
        foreign = [("top.ena", "asynchronous", "CAUTION")]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "clock.sgdc")
            for text, stage, expected in (
                (clocks, "s1", foreign), (clocks, "s2", []),
                (clocks.replace("-domain B", "-domain D"), "s1", []),
                (clocks.replace("-domain B", "-domain D") +
                 "sg_clock_group -group1 B -group2 C", "s1", foreign),
                (clocks + "sg_clock_group -group1 A -group2 C", "s2",
                 [("top.s2", "asynchronous", "CAUTION")]),
                (clocks.replace("10 -tag C", "20 -tag C"), "s2", [("top.s2", "same_source", "CAUTION")]),
                (clocks.replace("10 -tag C", "10 -edge {2 7} -tag C"), "s2",
                 [("top.s2", "same_source", "CAUTION")]),
            ):
                with self.subTest(text=text, stage=stage):
                    path.write_text(text)
                    rows = self.rows(GATE + top.replace("STAGE", stage), "--sgdc", str(path), "--ignore-gated")
                    self.assertEqual([(r["source"], r["relationship"], r["category"])
                                      for r in rows if r["rule"] == "Clock_enable"], expected)

    def test_gate_input_declaration_precedes_upstream_group(self):
        clocks = """clock -name clk_a -domain D -period 10 -tag A
clock -name clk_b -domain D -period 10 -tag B
clock -name u/clk_i -domain D -period 10 -tag G
"""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "gate.sgdc")
            for tag, expected in (("A", []), ("G", [("top.ena", "G")])):
                with self.subTest(tag=tag):
                    path.write_text(clocks + f"sg_clock_group -group1 {tag} -group2 B")
                    rows = self.rows(GATE + TOP, "--sgdc", str(path))
                    self.assertEqual([(r["source"], r["dest_domain"]) for r in rows
                                      if r["rule"] == "Clock_enable"], expected)

    def test_gate_stage_requires_clean_copy(self):
        for transfer, output, warning in (("s2<=s1;", "s2", False),
                                          ("s2<=~s1;", "s2", True),
                                          ("s2<=s1^src;", "s2", True),
                                          ("if(s1) s2<=s1;", "s2", True),
                                          ("if(s1) s2<=0; else s2<=1;", "s2", True),
                                          ("s2<=s1; y<=s2^src;", "y", False)):
            with self.subTest(transfer=transfer):
                rtl = TOP.replace("gate u(clk_a, ena,", f"""
                  logic s1, s2, y;
                  always_ff @(posedge clk_a) begin s1<=ena; {transfer} end
                  gate u(clk_a, {output},""")
                rows = self.rows(GATE + rtl)
                self.assertEqual([r["source"] for r in rows if r["rule"] == "Clock_enable"],
                                 ["top.ena"] if warning else [])

    def test_gate_shift_register_tap(self):
        for shift, first in (("{s[1:0],ena}", 0), ("{ena,s[2:1]}", 2)):
            for bit in range(3):
                with self.subTest(shift=shift, bit=bit):
                    rtl = TOP.replace("gate u(clk_a, ena,", f"""
                      logic [2:0] s;
                      always_ff @(posedge clk_a) s <= {shift};
                      gate u(clk_a, s[{bit}],""")
                    depth = abs(bit - first) + 1
                    for stages in (2, 3, 4):
                        rows = self.rows(GATE + rtl, "--sync-stages", str(stages))
                        self.assertEqual([(r["source"], f"after {depth} of {stages}" in r["rationale"])
                                          for r in rows if r["rule"] == "Clock_enable"],
                                         [("top.ena", True)] if depth < stages else [])

    def test_stage_count(self):
        rtl = TOP.replace("gate u(clk_a, ena,", """
          logic s1, s2;
          always_ff @(posedge clk_a) begin s1 <= ena; s2 <= s1; end
          gate u(clk_a, s2,""")
        self.assertEqual(self.rows(GATE + rtl), [])
        for case, options in ((rtl.replace("clk_a, s2,", "clk_a, s1,"), ()),
                              (rtl, ("--sync-stages", "3"))):
            with self.subTest(options=options):
                rows = self.rows(GATE + case, *options)
                self.assertEqual([(r["rule"], r["source"]) for r in rows], [("Clock_enable", "top.ena")])

    def test_inline_unused_and_inactive_branches(self):
        inline = TOP.replace("gate u(clk_a, ena, 1'b0, gated);", """
          logic held;
          always_latch if (!clk_a) held = ena;
          assign gated = clk_a & held;
        """)
        self.assertEqual([r["rule"] for r in self.rows(inline)], ["Clock_enable"])
        self.assertEqual(self.rows(inline.replace("posedge gated", "posedge clk_a")), [])
        self.assertEqual(self.rows(inline.replace("held = ena", "held = ena & 1'b0")
                                   .replace("posedge gated", "posedge clk_a")), [])

    def test_gate_storage_phase(self):
        base = """
module top(input logic clk_a, en, d, output logic q);
  logic held;
  always_latch if (clk_a) held = en;
  wire gated = clk_a & held;
  always_ff @(posedge gated) q <= d;
endmodule
"""
        for op, phase, expected in (("&", "clk_a", "high"), ("|", "!clk_a", "low")):
            rtl = base.replace("clk_a &", f"clk_a {op}").replace("if (clk_a)", f"if ({phase})")
            rows = self.rows(rtl)
            self.assertEqual([r["rule"] for r in rows], ["Ac_cdc05"])
            self.assertIn(expected, rows[0]["rationale"])
        raw = self.rows(base.replace("clk_a & held", "clk_a & en"))
        self.assertEqual([r["rule"] for r in raw], ["Ac_cdc05"])
        self.assertIn("unlatched", raw[0]["rationale"])
        valid = self.rows(base.replace("clk_a &", "clk_a |"))
        self.assertEqual([(r["rule"], r["category"]) for r in valid], [("Clock_enable", "INFO")])
        registered = base.replace("always_latch if (clk_a)", "always_ff @(negedge clk_a)")
        self.assertEqual(self.rows(registered), [])

    def test_constant_clock_and_data(self):
        rtl = """
module sink(input logic clk_i, d, output logic q);
  always_ff @(posedge clk_i) q <= d;
endmodule
module top(input logic clk_a, en, d, output logic q, r);
  localparam bit ENABLE = 0;
  wire tied = ENABLE;
  sink g(clk_a & tied, d, q);
  always_ff @(posedge clk_a) r <= tied;
endmodule
"""
        rows = self.rows(rtl)
        self.assertEqual(sorted((r["rule"], r["dest"]) for r in rows),
                         [("Clock_constant", "top.g.q"), ("Clock_data_constant", "top.r")])
        for r in rows:
            self.assertIn("constant 0", r["rationale"])
        free = rtl.replace("clk_a & tied", "clk_a").replace("r <= tied", "r <= en")
        self.assertEqual(self.rows(free), [])
        unknown = free.replace("sink g(clk_a,", "sink g(1'bx,")
        self.assertNotIn("Clock_constant", {r["rule"] for r in self.rows(unknown)})

    def test_mux_source_pair_and_feedback(self):
        rtl = """
module top(input logic clk_a, clk_b, en, d, output logic q, r);
  wire a = en ? clk_a : clk_b;
  wire b = q ? clk_b : clk_a;
  always_ff @(posedge a) q <= d;
  always_ff @(posedge b) r <= d;
endmodule
"""
        rows = self.rows(rtl)
        self.assertEqual([r["rule"] for r in rows], ["Ac_cdc05", "Ac_cdc05"])
        for r in rows:
            self.assertIn("mux", r["rationale"])
            self.assertIn("top.clk_a", r["path"])
            self.assertIn("top.clk_b", r["path"])
            self.assertIn("same inputs", r["rationale"])
        feedback = rtl.replace("wire b = q", "wire b = r")
        rows = self.rows(feedback)
        self.assertTrue(any("feedback" in r["rationale"] for r in rows))
        self.assertEqual(self.rows(feedback, "--no-check-clock-mux"), [])

    def test_convergence_and_bus_clock(self):
        rtl = """
module top(input logic [1:0] clk_bus, input logic en, d, output logic q, r);
  wire c1 = clk_bus[1] & en;
  wire c2 = clk_bus[1] & !en;
  wire ck = c1 | c2;
  always_ff @(posedge ck) q <= d;
  always_ff @(posedge clk_bus[0]) r <= d;
endmodule
"""
        rows = self.rows(rtl)
        self.assertTrue(any(r["rule"] == "Clock_driver" and r["source"] == "top.clk_bus[0]" for r in rows))
        self.assertTrue(any("reconverge" in r["rationale"] and "top.clk_bus[1]" in r["path"] for r in rows))

    def test_dual_edge_and_divider_chain(self):
        rtl = """
module top(input logic clk_a, d, output logic q, r);
  logic clk_2, clk_4;
  always_ff @(posedge clk_a) clk_2 <= ~clk_2;
  always_ff @(posedge clk_2) clk_4 <= ~clk_4;
  always_ff @(posedge clk_4) q <= d;
  always_ff @(negedge clk_a) r <= d;
endmodule
"""
        rows = self.rows(rtl)
        self.assertEqual(sorted(r["rule"] for r in rows), ["Clock_divider", "Clock_edges"])
        for r in rows:
            self.assertEqual(r["category"], "INFO")
            if r["rule"] == "Clock_divider":
                self.assertIn("depth 2", r["rationale"])

    def test_divider_uses_declared_scope_and_connected_bit(self):
        rtl = """
module ff(input logic [2:3] bundle, input logic d, output logic q);
  always_ff @(posedge bundle[3]) q <= d;
endmodule
module lane(input logic pulse, other, rst_n, d, output logic q);
  logic dq, s;
  if (1) begin : g
    always_ff @(posedge pulse or negedge rst_n)
      if (!rst_n) dq <= 0; else dq <= ~dq;
  end
  always_ff @(posedge pulse) s <= d;
  wire alias_clk = dq;
  ff u({other, alias_clk}, s, q);
endmodule
module top(input logic clk_a, clk_b, rst_n, d, output logic q);
  lane i(clk_a, clk_b, rst_n, d, q);
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            sdc = Path(tmp, "clocks.sdc")
            sdc.write_text("create_clock -name A -period 8 [get_ports clk_a]\n")
            for ports, related in (("other, alias_clk", True), ("alias_clk, other", False)):
                with self.subTest(ports=ports):
                    report = self.report(rtl.replace("other, alias_clk", ports), "--sdc", str(sdc))
                    rows = report["crossings"]
                    self.assertEqual([r["relationship"] for r in rows if r["rule"] == "Ac_cdc01"],
                                     ["divided" if related else "asynchronous"])
                    self.assertFalse([r for r in rows if r["rule"] in ("Ac_cdc09", "Ac_cdc10")])
                    derived = [c for c in report["structural"]["clocks"] if c["origin"] == "derived"]
                    self.assertEqual([(c["signal"], c["master"], c["period_ns"]) for c in derived],
                                     [("top.i.dq", "A", 16)] if related else [])

    def test_divider_master_and_output_alias(self):
        rtl = """
module top(input logic [1:0] phase, input logic d, output logic q, clk_o);
  logic dq, s;
  always_ff @(posedge phase[1]) dq <= ~dq;
  always_ff @(posedge phase[1]) s <= d;
  assign clk_o = dq;
  always_ff @(posedge clk_o) q <= s;
endmodule
"""
        for enabled in (False, True):
            with self.subTest(enabled=enabled):
                rows = self.run_rtl(rtl.replace("dq <=", "if (d) dq <=") if enabled else rtl)
                self.assertEqual([r["relationship"] for r in rows if r["rule"] == "Ac_cdc01"],
                                 ["asynchronous" if enabled else "divided"])
                self.assertEqual([r["dest"] for r in rows if r["rule"] == "Ac_cdc10"],
                                 ["top.q"] if enabled else [])

        copy = rtl.replace("posedge phase[1]", "posedge second").replace(
            "logic dq, s;", "logic dq, s; wire first = phase[1]; wire second = first;")
        rows = self.run_rtl(copy)
        self.assertEqual([(r["relationship"], r["source_root_domain"]) for r in rows if r["rule"] == "Ac_cdc01"],
                         [("divided", "phase[1]")])

    def test_clock_use_is_local_to_each_toggle(self):
        rtl = """
module lane(input logic ck, d, output logic q);
  logic dq, s;
  always_ff @(posedge ck) dq <= ~dq;
  always_ff @(posedge ck) s <= d;
  always_ff @(posedge dq) q <= s;
endmodule
module top(input logic clk_a, clk_b, d, output logic q, r, dq);
  lane a(clk_a, d, q);
  lane b(clk_b, d, r);
  always_ff @(posedge clk_b) dq <= !dq;
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "groups.yaml")
            path.write_text("domain_groups:\n  async:\n    - [clk_b, top.b.dq]\n")
            report = self.report(rtl, "--clock-yaml", str(path))
        derived = [c for c in report["structural"]["clocks"] if c["origin"] == "derived"]
        self.assertEqual(sorted((c["source"], c["master"]) for c in derived),
                         [("top.a.dq", "clk_a"), ("top.b.dq", "clk_b")])
        self.assertEqual(sorted((r["dest"], r["relationship"]) for r in report["crossings"]
                                if r["rule"] == "Ac_cdc01"),
                         [("top.a.q", "divided"), ("top.b.q", "asynchronous")])

    def test_divider_feedback_is_not_sampling_clock_data(self):
        rtl = """
module top(input logic clk_a, clk_b, d, output logic q, r);
  logic dq, s;
  if (1) begin : g
    always_ff @(posedge clk_a) dq <= ~dq;
  end
  always_ff @(posedge clk_a) s <= d;
  always_ff @(posedge dq) q <= s;
  always_ff @(posedge clk_b) r <= dq;
endmodule
"""
        rows = self.run_rtl(rtl)
        self.assertEqual([r["dest"] for r in rows if r["rule"] == "Ac_cdc09"], ["top.r"])

    def test_cascaded_gates(self):
        rtl = TOP.replace("gate u(clk_a, ena, 1'b0, gated);", """
          logic local_en, first;
          always_ff @(posedge clk_a) local_en <= en;
          gate u1(clk_a, ena, 1'b0, first);
          gate u2(first, local_en, 1'b0, gated);
        """)
        rows = self.rows(GATE + rtl, "--ignore-gated")
        self.assertEqual([(r["source"], r["dest"]) for r in rows], [("top.ena", "top.u1.clk_o")])

    def test_derived_controls_and_selected_bits(self):
        vector = TOP.replace("logic ena,", "logic [1:0] ena; logic").replace("ena <= en;", "ena <= {en, d};")
        vector = vector.replace("clk_a, ena,", "clk_a, ena[0],")
        self.assertEqual([(r["source"], r["category"]) for r in self.rows(GATE + vector)],
                         [("top.ena[0]", "CAUTION")])
        single_lane = vector.replace("[1:0] ena", "[0:0] ena").replace("{en, d}", "en")
        self.assertEqual([(r["source"], r["category"]) for r in self.rows(GATE + single_lane)],
                         [("top.ena[0]", "CAUTION")])
        derived = TOP.replace("gate u(clk_a, ena,", """
          logic ctrl;
          always_comb begin
            if (en) ctrl = ena; else ctrl = 1'b0;
          end
          gate u(clk_a, ctrl,""")
        rows = self.rows(GATE + derived)
        self.assertEqual(sorted((r["source"], r["category"]) for r in rows),
                         [("top.en", "INFO"), ("top.ena", "CAUTION")])
        masked = TOP.replace("gate u(clk_a, ena,", """
          wire disable_gate = 1'b0;
          gate u(clk_a, disable_gate ? ena : 1'b0,""")
        self.assertFalse(any(r["rule"] == "Clock_enable" for r in self.rows(GATE + masked)))

    def test_constant_clock_suppression_preserves_sync(self):
        rtl = """
module top(input logic clk_a, clk_b, d, output logic q, r);
  wire gated_clk = clk_a & 1'b0;
  logic a, s;
  always_ff @(posedge clk_a) a <= d;
  always_ff @(posedge clk_b) begin s <= a; r <= s; end
  always_ff @(posedge gated_clk) q <= d;
endmodule
"""
        rows = self.run_rtl(rtl)
        self.assertTrue(any(r["sync_type"] == "two_ff" and r["source"] == "top.a" for r in rows))
        self.assertEqual([r["rule"] for r in rows if r["dest"] == "top.q"], ["Clock_constant"])

    def test_clock_selection_and_trusted_primitive(self):
        rtl = """
module mux(input logic a, b, sel, output logic y);
  always_comb if (sel) y = a; else y = b;
endmodule
module top(input logic clk_a, clk_b, sel, d, output logic q);
  logic clk_mux;
  mux u(clk_a, clk_b, sel, clk_mux);
  always_ff @(posedge clk_mux) q <= d;
endmodule
"""
        rows = self.rows(rtl)
        self.assertEqual([r["rule"] for r in rows], ["Ac_cdc05"])
        self.assertIn("mux", rows[0]["rationale"])
        self.assertEqual(self.rows(rtl, "--glitch-free-mux-cell", "mux"), [])
        self.assertEqual(self.rows(rtl.replace("clk_b, sel, clk_mux", "clk_b, 1'b0, clk_mux")), [])

    def test_masked_and_static_clock_selection(self):
        for expr in ("clk_a & 1'b1", "clk_a | 1'b0", "sel ? clk_a : clk_b"):
            with self.subTest(expr=expr):
                rtl = f"""
module top(input logic clk_a, clk_b, d, output logic q);
  wire sel = 1'b1;
  wire gated_clk = {expr};
  always_ff @(posedge gated_clk) q <= d;
endmodule
"""
                self.assertEqual(self.rows(rtl), [])

    def test_gate_tapped_before_final_stage(self):
        rtl = TOP.replace("gate u(clk_a, ena,", """
          logic a_final, z_meta;
          always_ff @(posedge clk_a) begin z_meta <= ena; a_final <= z_meta; end
          gate u(clk_a, a_final | z_meta,""")
        rows = self.rows(GATE + rtl)
        self.assertEqual([(r["rule"], r["source"]) for r in rows], [("Clock_enable", "top.ena")])

    def test_gate_ff_inactive_edge_is_one_stage(self):
        rtl = TOP.replace("gate u(clk_a, ena, 1'b0, gated);", """
          logic held;
          always_ff @(negedge clk_a) held <= ena;
          assign gated = clk_a & held;
        """)
        rows = self.rows(rtl.replace("q <= src", "q <= d"))
        self.assertEqual(sorted((r["rule"], r["source"]) for r in rows),
                         [("Clock_edges", "top.clk_a"), ("Clock_enable", "top.ena")])

    def test_unsafe_source_before_gate(self):
        rtl = TOP.replace("gate u(clk_a, ena, 1'b0, gated);", """
          wire parent_clk = en ? clk_a : clk_b;
          gate u(parent_clk, 1'b1, 1'b0, gated);
        """)
        rows = self.rows(GATE + rtl)
        # q also exposes a first data stage. Count only clock findings.
        self.assertEqual(sorted(r["dest"] for r in rows if r["rule"] == "Ac_cdc05"
                                and r["relationship"] == "not_applicable"), ["top.q", "top.r"])

    def test_gate_review_preserves_early_fanout_on_the_same_ff(self):
        rtl = """
module top(input logic clk_a, clk_b, d, en, output logic q, r);
  logic src, first, second;
  wire c = clk_b & MASK;
  always_ff @(posedge clk_a) src <= d;
  always_ff @(posedge c) begin
    first <= src;
    second <= first;
    q <= second;
    r <= first & en;
  end
endmodule
"""
        for mask, count in (("1'b1", 0), ("en", 1)):
            with self.subTest(mask=mask):
                rows = [r for r in self.rows(rtl.replace("MASK", mask)) if r["dest"] == "top.first"]
                self.assertEqual([r["source"] for r in rows if r["category"] == "CAUTION"], ["top.src"])
                self.assertEqual(sum(r["category"] == "VIOLATION" for r in rows), count)
                self.assertFalse(any("gate" in r["rationale"] for r in rows if r["source"] == "top.src"))


if __name__ == "__main__":
    unittest.main()
