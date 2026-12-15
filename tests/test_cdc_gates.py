"""Exercise the public CDC classifications and strict exit status."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
GATE = """
module prim_clock_gating(input logic clk_i, en_i, output logic clk_o);
  logic held;
  always_latch begin
    if (!clk_i) begin
      held = en_i;
    end
  end
  assign clk_o = held & clk_i;
endmodule
"""
TOP = """
module top(input logic clk_i, clk_b, en, d, output logic q);
  logic src, gated;
  prim_clock_gating u_gate(clk_i, en, gated);
  always_ff @(posedge clk_i) src <= d;
  always_ff @(posedge gated) q <= src;
endmodule
"""


class GateCDC(unittest.TestCase):
    def report(self, rtl, status, *args, sdc="", yaml=""):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.sv").write_text(rtl)
            if yaml:
                Path(tmp, "case.yaml").write_text(yaml)
                args = (*args, "--clock-yaml", "case.yaml")
            if sdc:
                Path(tmp, "case.sdc").write_text(sdc)
                args = (*args, "--sdc", "case.sdc")
            proc = subprocess.run([BINARY, "cdc", "--top", "top", "case.sv", "--strict",
                                   "--format", "json", "-o", "out", "-q", *args],
                                  cwd=tmp, text=True, capture_output=True)
            rows = json.loads(Path(tmp, "out/cdc_report.json").read_text())["crossings"]
            self.assertEqual(proc.returncode, status, (proc.stderr, rows))
            return rows

    def test_low_latch_gate(self):
        rows = self.report(GATE + TOP, 0)
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual((row["source"], row["dest"]), ("top.src", "top.q"))
        self.assertEqual((row["category"], row["relationship"], row["severity"]), ("INFO", "gated", "low"))
        self.assertEqual(row["sync_type"], "none")
        self.assertNotEqual(row["source_domain"], row["dest_domain"])
        self.assertEqual(self.report(GATE + TOP, 0, "--ignore-gated"), [])

    def test_gated_fanout_is_not_async_fanout(self):
        rtl = GATE + """
module sink(input logic clk, d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module top(input logic clk_i, clk_b, en, d, output logic q1, q2, q3);
  logic src, child, leaf, peer;
  always_ff @(posedge clk_i) src <= d;
  prim_clock_gating a(clk_i, en, child), b(child, d, leaf), c(clk_i, d, peer);
  sink x(leaf, src ^ en, q1), y(peer, src, q2), z(clk_b, src, q3);
endmodule
"""
        rows = self.report(rtl, 1)
        self.assertEqual(sorted((r["dest"], r["category"], r["relationship"]) for r in rows),
                         [("top.x.q", "INFO", "gated"), ("top.y.q", "INFO", "gated"),
                          ("top.z.q", "VIOLATION", "asynchronous")])
        self.assertFalse(any("Ac_cdc11" in row["recommendation"] for row in rows))
        self.assertEqual([r["dest"] for r in self.report(rtl, 1, "--ignore-gated")], ["top.z.q"])

    def test_gated_pipeline_is_not_a_synchronizer(self):
        rtl = TOP.replace("logic src,", "logic stage, src,").replace("q <= src;", "begin stage <= src; q <= stage; end")
        rows = self.report(GATE + rtl, 0, "--sync-stages", "3")
        self.assertEqual([(r["category"], r["sync_type"]) for r in rows], [("INFO", "none")])

    def test_gate_name_or_common_root_is_insufficient(self):
        for gate, top in (
            (GATE.replace("held & clk_i", "en_i & clk_i"), TOP),
            (GATE.replace("!clk_i", "clk_i"), TOP),
            (GATE.replace("!clk_i", "!en_i"), TOP),
            (GATE.replace("held & clk_i", "held ? clk_i : en_i"), TOP),
            (GATE.replace("held & clk_i", "~clk_i"), TOP),
            (GATE, TOP.replace("posedge gated", "negedge gated")),
            (GATE, TOP.replace("u_gate(clk_i", "u_gate(clk_b")),
        ):
            with self.subTest(gate=gate, top=top):
                rows = self.report(gate + top, 1, "--ignore-gated")
                self.assertEqual([(r["dest"], r["category"]) for r in rows], [("top.q", "VIOLATION")])

    def test_clock_divider_starts_a_new_branch(self):
        rtl = GATE + """
module prim_clock_div(input logic clk_i, output logic clk_o);
  always_ff @(posedge clk_i) clk_o <= ~clk_o;
endmodule
module top(input logic clk_i, en, d, output logic same, other);
  logic src, div_a, div_b, a, b;
  prim_clock_div first(clk_i, div_a), second(div_a, div_b);
  prim_clock_gating x(div_a, en, a), y(div_b, en, b);
  always_ff @(posedge div_a) src <= d;
  always_ff @(posedge a) same <= src;
  always_ff @(posedge b) other <= src;
endmodule
"""
        # div_a is the first toggle output, so the second divider has a
        # known clock. Its gated branch still has a different origin.
        rows = self.report(rtl, 1)
        self.assertEqual(sorted((r["dest"], r["category"], r["rule"], r["relationship"]) for r in rows),
                         [("top.other", "VIOLATION", "Ac_cdc01", "asynchronous"),
                          ("top.same", "INFO", "Ac_cdc01", "gated")])
        for row in rows:
            if row["source"] != "top.src":
                continue
            self.assertEqual((row["source_root_domain"], row["dest_root_domain"]), ("clk_i", "clk_i"))

    def test_explicit_asynchronous_group_wins(self):
        sdc = """create_clock -name CLK -period 10 [get_ports clk_i]
create_generated_clock -name GATE -source [get_ports clk_i] [get_pins u_gate/clk_o]
set_clock_groups -asynchronous -group {CLK} -group {GATE}
"""
        rows = self.report(GATE + TOP, 1, "--ignore-gated", sdc=sdc)
        self.assertEqual(rows[0]["relationship"], "asynchronous")
        yaml = "domain_groups:\n  async:\n    - [clk_i, gated]\n"
        rows = self.report(GATE + TOP, 1, "--ignore-gated", yaml=yaml)
        self.assertEqual(rows[0]["relationship"], "asynchronous")

    def test_icg_name_alone_does_not_merge_domains(self):
        rtl = GATE.replace("prim_clock_gating", "clk_gate").replace("clk_o", "clk_out")
        top = TOP.replace("prim_clock_gating", "clk_gate")
        unsafe = rtl.replace("held & clk_i", "en_i & clk_i")
        rows = self.report(unsafe + top, 1, "--ignore-gated")
        self.assertEqual(rows[0]["category"], "VIOLATION")
        rows = self.report(rtl + top, 0)
        self.assertEqual(rows[0]["relationship"], "gated")

    def test_clocked_always_in_ram(self):
        rtl = GATE + """
module ram(input logic clk, addr, output logic q);
  logic mem[2];
  always @(posedge clk) q <= mem[addr];
endmodule
module top(input logic clk_i, en, d, output logic q);
  logic src, gated;
  prim_clock_gating u_gate(clk_i, en, gated);
  always_ff @(posedge clk_i) src <= d;
  ram u_mem(gated, src, q);
endmodule
"""
        rows = self.report(rtl, 0)
        self.assertEqual([(r["source"], r["dest"], r["relationship"]) for r in rows],
                         [("top.src", "top.u_mem.q", "gated")])

    def test_inline_gate_is_not_a_clock_mux(self):
        rtl = TOP.replace("prim_clock_gating u_gate(clk_i, en, gated);", """
          logic held;
          always_latch if (~clk_i) held <= en;
          assign gated = clk_i & held;
        """)
        rows = self.report(rtl, 0)
        self.assertEqual([(r["dest"], r["relationship"]) for r in rows], [("top.q", "gated")])

    def test_port_fed_by_inline_gate(self):
        sink = """
module sink(input logic clk, d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
"""
        top = TOP.replace("prim_clock_gating u_gate(clk_i, en, gated);", """
          logic held;
          always_latch if (!clk_i) held = en;
          assign gated = held & clk_i;
        """).replace("always_ff @(posedge gated) q <= src;", "sink u(gated, src, q);")
        rows = self.report(sink + top, 0)
        self.assertEqual([(r["dest"], r["relationship"]) for r in rows], [("top.u.q", "gated")])
        unsafe = top.replace("held & clk_i", "en & clk_i")
        rows = self.report(sink + unsafe, 2, "--ignore-gated")
        self.assertEqual(sorted(r["rule"] for r in rows), ["Ac_cdc01", "Ac_cdc05"])

    def test_multiple_drivers_are_not_gate_evidence(self):
        top = TOP.replace("logic src, gated;", "logic src; wire gated; assign gated = clk_b;")
        rows = self.report(GATE + top, 1, "--ignore-gated")
        self.assertEqual(rows[0]["category"], "VIOLATION")

    def test_generated_clock_on_gate_input_stops_backtracking(self):
        top = TOP.replace("prim_clock_gating u_gate(clk_i, en, gated);", """
          logic middle;
          prim_clock_gating u1(clk_i, en, middle);
          prim_clock_gating u2(middle, en, gated);
        """)
        sdc = """create_clock -name CLK -period 10 [get_ports clk_i]
create_generated_clock -name MID -source [get_ports clk_i] -divide_by 2 [get_pins u1/clk_o]
"""
        rows = self.report(GATE + top, 1, "--ignore-gated", sdc=sdc)
        self.assertNotEqual(rows[0]["relationship"], "gated")


if __name__ == "__main__":
    unittest.main()
