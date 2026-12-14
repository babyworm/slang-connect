"""Clock provenance and setup diagnostics through the public CLI."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()


class Boundaries(unittest.TestCase):
    def report(self, body, *, extra="", options=(), extended=True, files=None, all_checks=False, vector="[3:0]"):
        with tempfile.TemporaryDirectory() as tmp:
            for name, data in (files or {}).items():
                Path(tmp, name).write_text(data)
            Path(tmp, "top.sv").write_text(extra + """
module top(input logic clk_a, clk_b, sel, input logic [3:0] d,
           output logic [1:0] y);
""".replace("[3:0]", vector) + body + "\nendmodule\n")
            cmd = [BINARY, "all" if all_checks else "cdc", "--top", "top", "top.sv", "-o", "out"]
            args = ["--strict", *options]
            if extended:
                args.append("--extended-checks")
            if all_checks:
                args = [s.replace("--", "--cdc-", 1) if s.startswith("--") else s for s in args]
            proc = subprocess.run([*cmd, *args], cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            reports = list(Path(tmp, "out").rglob("cdc_report.json"))
            self.assertEqual(len(reports), 1, proc.stderr)
            report = json.loads(reports[0].read_text())
            if not all_checks:
                self.assertEqual(proc.returncode, min(254, report["summary"]["violations"] +
                                                     report["summary"]["cautions"]))
            return report

    def test_output_port_extension(self):
        extra = """
module child(input logic c, input logic [1:0] d, output logic SIGN [1:0] o);
DRIVE
endmodule
"""
        body = """
wire [3:0] w;
child u(clk_a, d[1:0], w);
logic b;
always_ff @(posedge clk_b) b <= d[3];
always_ff @(posedge clk_b) y[1] <= w[BIT];
assign y[0] = sel ? w[BIT] : b;
"""
        for drive in ("always_ff @(posedge c) o <= d;",
                      "logic a,z; always_ff @(posedge c) {a,z} <= d; assign o = {a,z};"):
            for signed in (True, False):
                for bit in (1, 3):
                    with self.subTest(drive=drive, signed=signed, bit=bit):
                        module = extra.replace("SIGN", "signed" if signed else "").replace("DRIVE", drive)
                        rtl = body.replace("BIT", str(bit))
                        live = signed or bit == 1
                        rows = self.report(rtl, extra=module)["crossings"]
                        for rule in ("Ac_cdc01", "Port_output"):
                            self.assertEqual(any(r["rule"] == rule for r in rows), live, rows)
                        rows = self.report(rtl, extra=module, extended=False)["crossings"]
                        self.assertEqual(any(r["rule"] == "Ac_cdc01" for r in rows), live, rows)

    def test_temporary_field_slice(self):
        body = """
typedef struct packed { logic [1:0] hi, lo; } pair_t;
logic [1:0] src;
always_ff @(posedge clk_b) src <= d[1:0];
always_ff @(posedge clk_a) begin
    pair_t tmp, copy;
    tmp = {d[3:2],src};
    copy = tmp;
    tmp = {src,d[3:2]};
    y <= PICK;
end
"""
        for field, live in (("copy.hi", False), ("copy.lo", True), ("tmp.hi", True), ("tmp.lo", False)):
            for extended in (True, False):
                with self.subTest(field=field, extended=extended):
                    rows = self.report(body.replace("PICK", field), extended=extended)["crossings"]
                    self.assertEqual(any(r["rule"] == "Ac_cdc01" for r in rows), live, rows)

    def test_temporary_input_lanes(self):
        body = """
always_ff @(posedge clk_b) y[1] <= d[1];
always_ff @(posedge clk_a) begin
    logic [3:0] tmp;
    tmp = {d[1:0],d[3:2]};
    y[0] <= tmp[BIT];
end
"""
        for bit in range(4):
            with self.subTest(bit=bit):
                rows = self.report(body.replace("BIT", str(bit)))["crossings"]
                self.assertEqual(any(r["rule"] == "Port_input" for r in rows), bit == 3)

    def test_partial_masks(self):
        body = """
logic [1:0] a,b;
always_ff @(posedge clk_a) a <= d[1:0] & 2'b10;
always_ff @(posedge clk_b) b <= d[1:0] | MASK;
assign y = (a & 2'b10) | (b & ~MASK);
"""
        for overlap in (False, True):
            with self.subTest(overlap=overlap):
                rows = self.report(body.replace("MASK", "2'b00" if overlap else "2'b10"))["crossings"]
                for rule in ("Port_input", "Port_output"):
                    self.assertEqual(any(r["rule"] == rule for r in rows), overlap, rows)

    def test_masked_source(self):
        body = """
localparam logic [1:0] HIGH = 2'b10;
logic src;
always_ff @(posedge clk_b) src <= d[0];
wire [1:0] w = {d[1],src} MASK;
always_ff @(posedge clk_a) y <= w;
"""
        for mask, live in (("& 2'b10", False), ("| 2'b01", False), ("& 2'b01", True), ("| 2'b10", True),
                           ("& HIGH", False), ("| ~HIGH", False), ("& ~HIGH", True), ("| HIGH", True)):
            with self.subTest(mask=mask):
                rows = self.report(body.replace("MASK", mask))["crossings"]
                self.assertEqual(any(r["rule"] == "Ac_cdc01" for r in rows), live, rows)

    def test_masked_read_cannot_hide_live_memory_data(self):
        for decl in ("logic [3:0] mem [2];", "logic [1:0][3:0] mem;"):
            for data in ("mem[1][3]", "mem[sel][3]", "1'b0"):
                for extended in (False, True):
                    with self.subTest(decl=decl, data=data, extended=extended):
                        rows = self.report(f"""
{decl}
always_ff @(posedge clk_a) mem[sel] <= d;
wire unused_bit = mem[0][0] & 1'b0;
always_ff @(posedge clk_b) y[0] <= {data} | unused_bit;
""", extended=extended)["crossings"]
                        self.assertEqual(any(r["rule"] == "Ac_cdc01" for r in rows), data != "1'b0", rows)

    def test_input_shared_bit(self):
        body = """
always_ff @(posedge clk_a) y[0] <= d[2];
always_ff @(posedge clk_b) y[1] <= d[2];
"""
        self.assertFalse(self.report(body, extended=False)["crossings"])
        cases = self.report(body)["crossings"]
        self.assertEqual([(r["source"], r["category"]) for r in cases if r["rule"] == "Port_input"],
                         [("top.d[2]", "CAUTION")])
        self.assertNotIn("Port_output", {r["rule"] for r in cases})

    def test_output_drivers(self):
        rows = self.report("""
logic a,b;
always_ff @(posedge clk_a) a <= d[1];
always_ff @(posedge clk_b) b <= d[2];
assign y = {a,sel ? a : b};
""")["crossings"]
        self.assertEqual([(r["dest"], r["path"]) for r in rows if r["rule"] == "Port_output"],
                         [("top.y[0]", ["top.a", "top.b"])])

    def test_flattened_fields_and_port_directions(self):
        extra = """
typedef struct packed {logic [1:0] a,b;} pair_t;
module leaf(input logic c, input pair_t v, output logic o);
always_ff @(posedge c) o <= v.a[0];
endmodule
"""
        body = """
pair_t p;
assign p = d;
leaf u(clk_a, p, y[0]);
always_ff @(posedge clk_b) y[1] <= d[2];
"""
        for all_checks in (False, True):
            rows = self.report(body, extra=extra, all_checks=all_checks)["crossings"]
            self.assertEqual([r["source"] for r in rows if r["rule"] == "Port_input"], ["top.d[2]"])
        for change in (body.replace("d[2]", "d[1]"), body.replace("clk_b", "clk_a")):
            rows = self.report(change, extra=extra)["crossings"]
            self.assertFalse([r for r in rows if r["rule"].startswith("Port_")])

    def test_comb_control_and_last_stage(self):
        body = """
logic a, b;
always_ff @(posedge clk_a) if (sel) a <= d[0];
always_ff @(posedge clk_b) if (sel) b <= a;
assign y = {b,a};
"""
        rows = self.report(body)["crossings"]
        self.assertEqual([r["source"] for r in rows if r["rule"].startswith("Port_")], ["top.sel"])

    def test_clocked_reset_is_not_an_input_data_path(self):
        rows = self.report("""
wire rst_n = sel;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) y[0] <= 0; else y[0] <= d[0];
always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) y[1] <= 0; else y[1] <= d[1];
""")["crossings"]
        self.assertFalse([r for r in rows if r["rule"].startswith("Port_")])

    def test_scope_matrix(self):
        body = """
wire rst_n = sel;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) y[0] <= 0; else y[0] <= d[0];
always_ff @(posedge clk_b) y[1] <= y[0];
"""
        self.assertNotIn("structural", self.report(body, extended=False))
        scope = self.report(body)["structural"]
        self.assertEqual(scope["flops"], 2)
        self.assertEqual(scope["clock_matrix"], [{"from": "clk_a", "to": "clk_b", "edges": 1}])
        self.assertEqual(scope["reset_matrix"], [{"from": "top.rst_n", "to": "", "edges": 1}])
        self.assertEqual({(c["source"], c["origin"]) for c in scope["clocks"]},
                         {("clk_a", "inferred"), ("clk_b", "inferred")})
        self.assertEqual({p["port"] for p in scope["ports"] if p["domains"] == ["clk_a"]},
                         {"top.d"})
        self.assertEqual(scope["reset_clocks"], [{"reset": "top.rst_n", "clock": "clk_a",
                                                  "async": True, "flops": 1}])

    def test_constraints_and_cell_registry(self):
        body = """
always_ff @(posedge clk_a) y[0] <= d[0];
always_ff @(posedge clk_b) y[1] <= y[0];
"""
        clocks = """create_clock -name A -period 10 [get_ports clk_a]
create_clock -name B -period 12 [get_ports clk_b]
"""
        sdc = clocks + """set_false_path -from [get_clocks A] -to [get_clocks B]
set_false_path -from [get_clocks B] -to [get_clocks A]
"""
        report = self.report(body, files={"timing.sdc": sdc, "cells.yml": "sync_cells: [not_here]\n"},
                             options=["--sdc", "timing.sdc", "--cdc-config", "cells.yml"])
        cases = [r for r in report["crossings"] if r["rule"].startswith("Setup_")]
        self.assertEqual({(r["rule"], r["source"]) for r in cases},
                         {("Setup_false_path", "B"), ("Setup_cell", "not_here")})
        self.assertTrue(all(r["category"] == "INFO" for r in cases))
        self.assertEqual({c["origin"] for c in report["structural"]["clocks"]}, {"sdc"})

    def test_invalid_clock_graph(self):
        sdc = """create_generated_clock -name A -source [get_ports clk_b] -divide_by 2 [get_ports clk_a]
create_generated_clock -name B -source [get_ports clk_a] -divide_by 2 [get_ports clk_b]
"""
        body = "always_ff @(posedge clk_a) y <= d[1:0];"
        report = self.report(body, files={"clock.sdc": sdc}, options=["--sdc", "clock.sdc"])
        self.assertTrue(any("cyclic" in r["rationale"] and r["category"] == "CAUTION"
                            for r in report["crossings"] if r["rule"] == "Setup_clock"))

    def test_conflicting_periods_and_yaml(self):
        body = "always_ff @(posedge clk_a) y <= d[1:0];"
        yaml = """clock_sources:
  - name: pll
    outputs:
      - signal: clk_a
        frequency: 200MHz
"""
        sdc = "create_clock -period 10 [get_ports clk_a]\n"
        report = self.report(body, files={"clock.sdc": sdc, "clock.yaml": yaml},
                             options=["--sdc", "clock.sdc", "--clock-yaml", "clock.yaml"])
        self.assertTrue(any("period" in r["rationale"] and r["category"] == "CAUTION"
                            for r in report["crossings"] if r["rule"] == "Setup_clock"))

    def test_unresolved_instance(self):
        report = self.report("absent u(.d(d), .q(y));", options=["--ignore-unknown-modules"])
        cells = [r for r in report["crossings"] if r["rule"] == "Setup_blackbox"]
        self.assertEqual([r["source"] for r in cells], ["top.u"])

    def test_declared_port_indices(self):
        for vector, select in (("[0:3]", "[0]"), ("[7:4]", "[6]")):
            case = f"""
always_ff @(posedge clk_a) y[0] <= d{select};
always_ff @(posedge clk_b) y[1] <= d{select};
"""
            rows = self.report(case, vector=vector)["crossings"]
            self.assertEqual([r["source"] for r in rows if r["rule"] == "Port_input"], ["top.d" + select])

    def test_limited_walk_is_visible(self):
        rows = self.report("""
wire a,b; assign a = sel ? d[0] : b;
assign b = a;
always_ff @(posedge clk_a) y[0] <= b;
always_ff @(posedge clk_b) y[1] <= d[0];
""")["crossings"]
        self.assertTrue(any(r["rule"] == "Setup_trace" and "top.y[0]" in r["path"] for r in rows))

    def test_alias_and_mode_settings(self):
        case = """
logic a,b;
always_ff @(posedge clk_a) a <= d[0];
always_ff @(posedge clk_b) b <= d[1];
assign y = {a,1'b0 ? b : a};
"""
        rows = self.report(case)["crossings"]
        self.assertFalse([r for r in rows if r["rule"] == "Port_output"])
        yaml = """clock_sources:
  - name: pll
    outputs:
      - signal: clk_a
        frequency: 200MHz
      - signal: absent_clk
        frequency: 100MHz
"""
        report = self.report(case, files={"clocks.yml": yaml}, options=["--clock-yaml", "clocks.yml"])
        self.assertTrue(any(c["origin"] == "yaml" and c["source"] == "clk_a" and c["period_ns"] == 5
                            for c in report["structural"]["clocks"]))
        self.assertEqual([r["source"] for r in report["crossings"] if r["rule"] == "Setup_clock"],
                         ["absent_clk"])

    def test_folded_paths_do_not_create_rdc_or_port_overlap(self):
        body = """
wire rst_a_n = d[2], rst_b_n = d[3];
logic src;
always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) src <= 0; else src <= d[0];
always_ff @(posedge clk_a or negedge rst_b_n) if (!rst_b_n) y[0] <= 0; else y[0] <= EXPR;
always_ff @(posedge clk_b) y[1] <= sel;
"""
        for expr in ("1'b0 ? src : d[1]", "src & 1'b0", "1'b1 | src", "sel & 1'b0"):
            for alias in (True, False):
                with self.subTest(expr=expr, alias=alias):
                    case = body.replace("EXPR", "net_d" if alias else expr)
                    if alias:
                        case = case.replace("logic src;", f"logic src; wire net_d = {expr};")
                    rows = self.report(case)["crossings"]
                    self.assertFalse([r["rule"] for r in rows if r["rule"] in ("Rdc_crossing", "Port_input")])
        for expr in ("1'b1 ? src : d[1]", "src & 1'b1", "src | 1'b0", "src ^ 1'b1"):
            rows = self.report(body.replace("EXPR", expr))["crossings"]
            self.assertIn("Rdc_crossing", [r["rule"] for r in rows])

    def test_rdc_inventory_uses_effective_resets_before_waivers(self):
        case = """
wire rst_a_n = sel;
wire rst_b_n = d[3];
wire rst_local = !rst_b_n;
logic src;
always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) src <= 0; else src <= d[0];
always_ff @(posedge clk_a or negedge rst_b_n) if (!rst_b_n) y[0] <= 0; else y[0] <= src;
always_ff @(posedge clk_a or posedge rst_local) if (rst_local) y[1] <= 0; else y[1] <= src;
"""
        waiver = """waivers:
  - id: R1
    crossing: "top.src -> top.y[1]"
    reason: held during boot
"""
        report = self.report(case, files={"review.yaml": waiver}, options=["--waiver", "review.yaml"])
        self.assertEqual(sorted(r["category"] for r in report["crossings"] if r["rule"] == "Rdc_crossing"),
                         ["CAUTION", "WAIVED"])
        self.assertEqual(report["structural"]["rdc_matrix"],
                         [{"from": "top.sel (active low)", "to": "top.d[3] (active low)", "edges": 2}])

    def test_hierarchy_fold_keeps_live_aliases(self):
        extra = """
module select_child(input logic v, s, output logic out);
assign out = (1'b0 ? s : v) ^ OTHER;
endmodule
"""
        case = """
wire rst_a_n = d[2], rst_b_n = d[3];
logic src;
wire mixed;
always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) src <= 0; else src <= d[0];
select_child u(sel, src, mixed);
always_ff @(posedge clk_a or negedge rst_b_n) if (!rst_b_n) y[0] <= 0; else y[0] <= mixed;
always_ff @(posedge clk_b) y[1] <= mixed;
"""
        for other in ("s", "1'b0"):
            with self.subTest(other=other):
                rows = self.report(case, extra=extra.replace("OTHER", other))["crossings"]
                self.assertEqual({r["rule"] for r in rows if r["source"] == "top.src"},
                                 {"Rdc_crossing", "Ac_cdc01"} if other == "s" else set())
                self.assertIn("Port_input", {r["rule"] for r in rows if r["source"] == "top.sel"})


if __name__ == "__main__":
    unittest.main()
