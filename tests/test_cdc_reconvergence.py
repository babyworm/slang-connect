"""Check post-synchronizer bit paths and pre-synchronizer logic via the CDC CLI."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()


class Reconvergence(unittest.TestCase):
    def run_cdc(self, body, *args, extended=True, extra=""):
        rtl = extra + """
module top(input logic clk_a, clk_b, clk_c, rst_n, d, e, sel, output logic q, r);
""" + body + """
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "top.sv").write_text(rtl)
            cmd = [BINARY, "cdc", "--top", "top", "top.sv", "--strict",
                   "--format", "json", "-o", "out", "-q", *args]
            if extended:
                cmd += ["--extended-checks"]
            proc = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
            self.assertEqual(proc.returncode,
                             report["summary"]["violations"] + report["summary"]["cautions"])
            return sorted((c for c in report["crossings"] if c["rule"].startswith("Ac_cdc")),
                          key=lambda c: c["dest"])

    @staticmethod
    def pair(sink, clock="clk_a", second="s2"):
        return f"""
logic s1,s2,a1,a2,b1,b2,delay;
always_ff @(posedge clk_a) s1 <= d;
always_ff @(posedge {clock}) s2 <= e;
always_ff @(posedge clk_b) begin
  a1 <= s1;
  a2 <= a1;
  b1 <= {second};
  b2 <= b1;
  r <= b2;
end
{sink}
"""

    def test_same_domain_pair_is_insufficient(self):
        case = self.pair("always_ff @(posedge clk_b) q <= a2;")
        self.assertEqual([c["category"] for c in self.run_cdc(case)], ["INFO", "INFO"])
        self.assertEqual([c["rule"] for c in self.run_cdc(case, extended=False)],
                         ["Ac_cdc03", "Ac_cdc03"])

    def test_actual_join(self):
        for clock in ("clk_a", "clk_c"):
            for piped in (False, True):
                with self.subTest(clock=clock, piped=piped):
                    sink = "always_ff @(posedge clk_b) q <= a2 & b2;"
                    if piped:
                        sink = "always_ff @(posedge clk_b) delay <= a2; " + sink.replace("a2", "delay")
                    rows = self.run_cdc(self.pair(sink, clock=clock))
                    self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
                    for row in rows:
                        self.assertEqual(row["category"], "CAUTION")
                        self.assertIn("join=top.q", row["rationale"])
                        self.assertIn("clk_a", row["rationale"])
                        self.assertIn(clock, row["rationale"])
                        self.assertIn("depths=3,2" if piped else "depths=2,2", row["rationale"])

    def test_duplicate_is_separate_from_join(self):
        for expression in ("a2", "a2 ^ b2"):
            with self.subTest(expression=expression):
                case = self.pair(f"always_ff @(posedge clk_b) q <= {expression};", second="s1")
                rows = self.run_cdc(case)
                self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
                for row in rows:
                    self.assertIn("duplicate=top.s1[0]", row["rationale"])
                    self.assertIn("chains=2", row["rationale"])
                    self.assertEqual("join=top.q" in row["rationale"], expression != "a2")

    def test_name_does_not_prove_gray_encoding(self):
        for name in ("gray_q", "gry_code"):
            case = f"""
logic [1:0] {name}, first, last;
always_ff @(posedge clk_a) {name} <= {{e,d}};
always_ff @(posedge clk_b) first <= {name};
always_ff @(posedge clk_b) last <= first;
assign {{q,r}} = last;
"""
            self.assertEqual([c["category"] for c in self.run_cdc(case, extended=False)], ["INFO"])
            rows = self.run_cdc(case)
            self.assertEqual([c["rule"] for c in rows], ["Ac_cdc04"])
            self.assertEqual(rows[0]["category"], "CAUTION")

    def test_packed_bits_are_not_a_join(self):
        for packed, load in (("logic [1:0] bundle;", "bundle <= {a2,b2};"),
                             ("typedef struct packed {logic a,b;} pair_t; pair_t bundle;",
                              "bundle.a <= a2; bundle.b <= b2;")):
            with self.subTest(load=load):
                rows = self.run_cdc(self.pair(packed + " always_ff @(posedge clk_b) begin " +
                                              load + " q <= bundle[0]; end"))
                self.assertEqual([c["category"] for c in rows], ["INFO", "INFO"])
                joined = self.run_cdc(self.pair(packed + " always_ff @(posedge clk_b) begin " +
                                                load + " q <= bundle[0] ^ bundle[1]; end"))
                self.assertEqual([c["rule"] for c in joined], ["Ac_cdc03", "Ac_cdc03"])
                for row in joined:
                    self.assertIn("join=top.q", row["rationale"])

    def test_duplicate_uses_actual_bit(self):
        template = """
logic [1:0] payload;
logic a1,b1;
always_ff @(posedge clk_a) payload <= {e,d};
always_ff @(posedge clk_b) begin
   a1 <= payload[1]; q <= a1;
   b1 <= payload[1]; r <= b1;
end
"""
        rows = self.run_cdc(template)
        self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
        for row in rows:
            self.assertIn("duplicate=top.payload[1]", row["rationale"])

    def test_split_bus_and_single_bit(self):
        case = """
logic [1:0] payload;
logic a1,b1;
always_ff @(posedge clk_a) payload <= {e,d};
always_ff @(posedge clk_b) begin
   a1 <= payload[1]; q <= a1;
   b1 <= payload[0]; r <= b1;
end
"""
        scalar = case.replace("b1 <= payload[0]", "b1 <= 1'b0")
        self.assertEqual([c["category"] for c in self.run_cdc(scalar)], ["INFO"])
        rows = self.run_cdc(case)
        self.assertEqual([c["rule"] for c in rows], ["Ac_cdc04", "Ac_cdc04"])
        for row in rows:
            self.assertNotIn("duplicate=", row["rationale"])
            self.assertIn("bus=top.payload", row["rationale"])
            self.assertIn("chains=2", row["rationale"])
            bit = int(row["dest"] == "top.a1")
            self.assertIn(f"top.payload[{bit}] -> {row['dest']}[0]", row["rationale"])

    def test_output_join(self):
        for expression in ("a2", "a2 ^ b2"):
            case = self.pair(f"assign q = {expression};")
            rows = self.run_cdc(case)
            self.assertEqual([c["category"] for c in rows],
                             ["INFO", "INFO"] if expression == "a2" else ["CAUTION", "CAUTION"])
            if expression != "a2":
                for row in rows:
                    self.assertIn("join=top.q[0]", row["rationale"])
                    self.assertIn("op=^", row["rationale"])

    def test_glitch_evidence_preserves_unsafe_capture(self):
        for target in ("q <= s1 ? d : e;", "if(s1) q <= d; else q <= e;"):
            with self.subTest(target=target):
                rows = self.run_cdc("logic s1; always_ff @(posedge clk_a) s1 <= sel; " +
                                    "always_ff @(posedge clk_b) " + target)
                self.assertEqual([(c["rule"], c["category"]) for c in rows],
                                 [("Ac_cdc01", "VIOLATION")])
                self.assertIn("mux-select=top.s1", rows[0]["rationale"])

    def test_glitch_repeated_path(self):
        for other in ("s1", "d"):
            with self.subTest(other=other):
                rows = self.run_cdc(f"""
logic s1,first;
always_ff @(posedge clk_a) s1 <= d;
wire left = s1 & e;
wire right = {other} & sel;
wire merged = left ^ right;
always_ff @(posedge clk_b) first <= merged;
always_ff @(posedge clk_b) q <= first;
""")
                self.assertEqual([c["rule"] for c in rows], ["Ac_cdc02"])
                self.assertEqual("reconvergent-source=top.s1" in rows[0]["rationale"], other == "s1")
                self.assertIn("op=^", rows[0]["rationale"])

    def test_control_joins_data(self):
        case = self.pair("always_ff @(posedge clk_b) if (a2) q <= b2;")
        rows = self.run_cdc(case)
        self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
        for row in rows:
            self.assertIn("join=top.q", row["rationale"])
            self.assertIn("roles=control,data", row["rationale"])

    def test_encoding_does_not_excuse_duplicating_a_bit(self):
        gray = """
logic [3:0] counter, g;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) counter <= 0; else counter <= counter + 1'b1;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= 0; else g <= counter ^ (counter >> 1);
"""
        johnson = """
logic [3:0] g;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= 0; else g <= {g[2:0],~g[3]};
"""
        stages = """
logic a1,a2,b1,b2,c1;
always_ff @(posedge clk_b) begin
   a1 <= g[0]; a2 <= a1;
   b1 <= g[1]; b2 <= b1;
   c1 <= g[2]; r <= c1;
   q <= a2 & b2;
end
"""
        for driver in (gray, johnson):
            with self.subTest(driver=driver):
                rows = self.run_cdc(driver + stages)
                self.assertEqual([c["category"] for c in rows], ["INFO"] * 3)
                dup = self.run_cdc(driver + stages.replace("b1 <= g[1]", "b1 <= g[0]"))
                self.assertEqual([c["rule"] for c in dup], ["Ac_cdc03", "Ac_cdc03", "Ac_cdc01"])

    def test_bus_control_role(self):
        for stmt in ("q <= last[0];", "if (last[0]) q <= d;"):
            case = f"""
logic [1:0] payload, first, last;
always_ff @(posedge clk_a) payload <= {{e,d}};
always_ff @(posedge clk_b) begin
    first <= payload;
    last <= first;
    {stmt}
end
"""
            row, = self.run_cdc(case)
            self.assertEqual(row["rule"], "Ac_cdc04")
            self.assertEqual("control-use=top.q[0]" in row["rationale"], stmt.startswith("if"))

    def test_folded_selector_and_reduction(self):
        for stmt in ("always_ff @(posedge clk_b) q <= 1'b1 ? a2 : b2;",
                     "wire w = 1'b0 ? a2 : b2; always_ff @(posedge clk_b) q <= w;"):
            with self.subTest(stmt=stmt):
                self.assertEqual([c["category"] for c in self.run_cdc(self.pair(stmt))],
                                 ["INFO", "INFO"])
        case = self.pair("logic [1:0] bundle; always_ff @(posedge clk_b) begin " +
                         "bundle <= {a2,b2}; q <= |bundle; end")
        for row in self.run_cdc(case):
            self.assertIn("op=|", row["rationale"])

    def test_verified_vector_encoding(self):
        for step in (1, 2):
            with self.subTest(step=step):
                case = f"""
logic [3:0] b, enc, first, last;
always_ff @(posedge clk_a or negedge rst_n)
   if (!rst_n) begin b <= 0; enc <= 0; end
   else begin b <= b + {step}; enc <= b ^ (b >> 1); end
always_ff @(posedge clk_b) first <= enc;
always_ff @(posedge clk_b) last <= first;
assign q = |last;
"""
                row, = self.run_cdc(case)
                self.assertEqual(row["category"], "INFO" if step == 1 else "CAUTION")
                self.assertEqual("encoding=gray" in row["rationale"], step == 1)

    def test_hierarchy_feedback_and_short_chain(self):
        extra = """
module receiver(input logic clk, input logic [1:0] lanes, output logic z);
  logic held;
  always_ff @(posedge clk) begin
    held <= z | lanes[1];
    z <= held & lanes[0];
  end
endmodule
"""
        case = self.pair("receiver child(clk_b, {a2, b2}, q);")
        rows = self.run_cdc(case, "--sync-stages", "3", extra=extra)
        self.assertEqual([c["category"] for c in rows], ["VIOLATION", "VIOLATION"])
        for row in rows:
            self.assertIn("join=top.child.z[0]", row["rationale"])
            self.assertIn("depths=3,2", row["rationale"])
        isolated = self.run_cdc(case, extra=extra.replace("held & lanes[0]", "held"))
        self.assertEqual([c["category"] for c in isolated], ["INFO", "INFO"])

    def test_second_stage_lane_tracking(self):
        case = """
logic [3:0] payload, first, second;
always_ff @(posedge clk_a) payload <= {d,e,sel,d};
always_ff @(posedge clk_b) begin first <= payload; second <= first; end
assign {q,r} = second[2:1];
"""
        row, = self.run_cdc(case)
        self.assertEqual(row["rule"], "Ac_cdc04")
        self.assertIn("top.payload[3:0] -> top.first[3:0] -> top.second[3:0]", row["rationale"])

    def test_unused_first_stage_bits(self):
        case = """
logic [1:0] payload, first;
always_ff @(posedge clk_a) payload <= {d,e};
always_ff @(posedge clk_b) begin first <= payload; q <= first[1]; end
"""
        row, = self.run_cdc(case)
        self.assertEqual(row["category"], "INFO")
        self.assertIn("top.payload[1] -> top.first[1] -> top.q[0]", row["rationale"])


if __name__ == "__main__":
    unittest.main()
