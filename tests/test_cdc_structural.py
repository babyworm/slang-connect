"""Check structural CDC through the public CLI against equivalent RTL forms."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
FF = "always_ff @(posedge clk_b) "


class StructuralCDC(unittest.TestCase):
    def crossings(self, body, extra=""):
        rtl = extra + """
module top(input logic clk_a, clk_b, d, other, output logic q);
    logic src;
    always_ff @(posedge clk_a) src <= d;
    """ + body + """
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.sv").write_text(rtl)
            proc = subprocess.run([BINARY, "cdc", "--top", "top", "case.sv", "--strict",
                                   "--format", "json", "-o", "out", "-q"],
                                  cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
            self.assertEqual(proc.returncode, report["summary"]["violations"] + report["summary"]["cautions"])
            return sorted((c["source"], c["dest"], c["category"], c["sync_type"])
                          for c in report["crossings"])

    def violation(self, body, extra="", dest="q"):
        self.assertEqual(self.crossings(body, extra), [("top.src", "top." + dest, "VIOLATION", "none")])

    def test_index_is_not_a_second_stage(self):
        self.violation("logic s1; logic [1:0] v; " + FF +
                       "begin v <= {other,d}; s1 <= src; q <= v[s1]; end", dest="s1")

    def test_logic_is_not_a_stage_copy(self):
        for expr in ("~s1", "s1 ^ 1'b1", "v[s1]"):
            with self.subTest(expr=expr):
                self.violation("logic s1; logic [1:0] v; " + FF +
                               "begin logic m; v <= {other,d}; s1 <= src; m=" + expr +
                               "; q <= m; end", dest="s1")
        self.violation("logic s1; " + FF + "begin s1<=src; q<=~s1; end", dest="s1")

    def test_capture_conditions(self):
        for stmt in ("if (src) q <= other;", "q <= src ? other : q;",
                     "case (src) 1: q<=other; default: q<=d; endcase",
                     "case (other) src: q<=1; default: q<=0; endcase"):
            with self.subTest(stmt=stmt):
                self.violation(FF + stmt)

    def test_mux_controls(self):
        for stmt in ("if (src) m=d; else m=other;", "case (src) 1:m=d; default:m=other; endcase"):
            with self.subTest(stmt=stmt):
                self.violation("logic m; always_comb " + stmt + " " + FF + "q<=m;")
                self.violation("wire m; mux u(src,d,other,m); " + FF + "q<=m;",
                               "module mux(input logic src,d,other,output logic m); always_comb " +
                               stmt + " endmodule")

    def test_memory_enable(self):
        self.violation("logic mem[0:1]; " + FF + "if(src) mem[d]<=other; " + FF + "q<=mem[d];", dest="mem")

    def test_assignment_pattern(self):
        decl = "typedef struct packed {logic a,b;} pair_t; pair_t m; "
        for expr in ("'{b:other,a:src}", "'{src,other}", "{src,other}"):
            with self.subTest(expr=expr):
                self.violation(decl + "assign m=" + expr + "; " + FF + "q<=m.a;")
                self.assertFalse(self.crossings(decl + "assign m=" + expr + "; " + FF + "q<=m.b;"))
                self.violation(decl + FF + "m<=" + expr + "; assign q=m.a;", dest="m")

    def test_deep_aliases(self):
        aliases = "wire n0=src;" + "".join(f"wire n{i}=n{i-1};" for i in range(1, 32))
        self.violation(aliases + FF + "q<=n31;")

    def test_same_source_aliases(self):
        self.violation("wire m=src, n=src; " + FF + "q<=other ? m:n;")

    def test_inside(self):
        self.violation(FF + "q <= src inside {1'b1};")

    def test_local_blocking_temporary(self):
        self.violation(FF + "begin logic m; m=src; q<=m; end")
        self.violation(FF + "begin logic m; m=src; q<=m; m=other; end")
        self.assertFalse(self.crossings(FF + "begin logic m; m=src; m=other; q<=m; end"))

    def test_unreachable_writes(self):
        for body in (FF + "if(1'b0) q<=src; else q<=d;",
                     FF + "begin q<=src; q<=d; end",
                     "logic m; always_comb begin m=src; m=d; end " + FF + "q<=m;"):
            with self.subTest(body=body):
                self.assertFalse(self.crossings(body))
        self.violation(FF + "begin q<=src; if(other) q<=d; end")
        self.violation(FF + "begin q<=src; for (int i=0; i<0; i++) q<=d; end")
        self.violation("logic m; always_comb begin m=src; m=m & d; end " + FF + "q<=m;")


if __name__ == "__main__":
    unittest.main()
