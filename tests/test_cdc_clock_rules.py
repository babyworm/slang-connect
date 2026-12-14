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
    def run_rtl(self, rtl, *args):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.sv").write_text(rtl)
            proc = subprocess.run([BINARY, "cdc", "--top", "top", "case.sv", "--strict",
                                   "--extended-checks", "--format", "json", "-o", "out", "-q", *args],
                                  cwd=tmp, text=True, capture_output=True)
            report = Path(tmp, "out/cdc_report.json")
            self.assertTrue(report.exists(), proc.stderr)
            rows = json.loads(report.read_text())["crossings"]
            self.assertEqual(proc.returncode, sum(row["category"] in ("VIOLATION", "CAUTION")
                                                  for row in rows), rows)
            return rows

    def rows(self, rtl, *args):
        return [r for r in self.run_rtl(rtl, *args)
                if r["rule"].startswith("Clock_") or r["rule"] == "Ac_cdc05"]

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
