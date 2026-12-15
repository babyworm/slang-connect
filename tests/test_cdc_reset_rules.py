"""Exercise reset paths at the opt-in CDC CLI boundary."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
SGDC = ("clock -name clk_a -period 10 -domain D -tag A\n"
        "clock -name clk_b -period 10 -domain D -tag B\n")
ASYNC = SGDC + "sg_clock_group -asynchronous -group1 A -group2 B\n"


def ff(name, value, reset="rst_a_n", clock="clk_a", high=False, init="0"):
    if not reset:
        return f"always_ff @(posedge {clock}) {name} <= {value};\n"
    edge, test = ("posedge", "") if high else ("negedge", "!")
    return (f"always_ff @(posedge {clock} or {edge} {reset}) "
            f"if ({test}{reset}) {name} <= {init}; else {name} <= {value};\n")


def chain(tag="s", reset="rst_a_n"):
    return (f"logic rst_{tag}1, rst_{tag}2;\n" + ff(f"rst_{tag}1", "1'b1", reset)
            + ff(f"rst_{tag}2", f"rst_{tag}1", reset))


class ResetRules(unittest.TestCase):
    def run_case(self, body, *args, prefix="", sgdc=None):
        rtl = prefix + """
module top(input logic clk_a, clk_b, rst_a_n, rst_b_n, d, e, sel, output logic q, r);
""" + body + "\nendmodule\n"
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.sv").write_text(rtl)
            if sgdc is not None:
                Path(tmp, "clocks.sgdc").write_text(sgdc)
                args = (*args, "--sgdc", "clocks.sgdc")
            proc = subprocess.run([BINARY, "cdc", "--top", "top", "case.sv", "--strict",
                                   "--extended-checks", "--format", "json", "-o", "out", "-q", *args],
                                  cwd=tmp, text=True, capture_output=True)
            self.assertGreaterEqual(proc.returncode, 0, proc.stderr)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
            self.assertEqual(proc.returncode, report["summary"]["violations"] + report["summary"]["cautions"])
            self.assertEqual(sum(row["edges"] for row in report["structural"]["rdc_matrix"]),
                             sum(row["rule"] == "Rdc_crossing" for row in report["crossings"]))
            return report["crossings"]

    def findings(self, rule, *args, **kwargs):
        return [c for c in self.run_case(*args, **kwargs) if c["rule"] == rule]

    def test_async_guard_is_not_data(self):
        for name in ("clear_n", "rst_sync_n"):
            body = ("logic s1, " + name + ";\n" + ff("s1", "1'b1")
                    + ff(name, "s1") + ff("q", "d", name))
            self.assertFalse(self.findings("Rdc_crossing", body))

    def test_async_guard_distinguished_from_functional_use(self):
        release = "logic s1, clear_n;" + ff("s1", "1'b1") + ff("clear_n", "s1")
        for expr in ("clear_n & d", "clear_n ? d : e"):
            rows = self.run_case(release + ff("q", expr, "clear_n"))
            self.assertIn("Reset_data", {r["rule"] for r in rows})
            self.assertIn("Rdc_crossing", {r["rule"] for r in rows})
        nested = ff("q", "d", "clear_n").replace("else q", "else if (clear_n & sel) q")
        self.assertTrue(self.findings("Rdc_crossing", release + nested))
        nested = nested.replace("clear_n & sel", "en")
        for enable, live in (("clear_n & sel", True), ("sel", False)):
            body = release + f"wire en = {enable};" + nested
            self.assertEqual(bool(self.findings("Rdc_crossing", body)), live)

    def test_partial_source_reset(self):
        for bit in (0, 1):
            for read in ("x[0]", "x[1]", "|x"):
                with self.subTest(bit=bit, read=read):
                    body = f"""
logic [1:0] x;
always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) x[{bit}] <= 0; else x <= {{d,e}};
""" + ff("q", read, "rst_b_n")
                    hits = self.findings("Rdc_crossing", body)
                    self.assertEqual(len(hits), int(read == "|x" or read == f"x[{bit}]"))
                    if hits:
                        self.assertIn(f"[{bit}] -> [0]", hits[0]["rationale"])

    def test_partial_destination_reset(self):
        for bit in (0, 1):
            body = ff("q", "d") + ff("r", "e") + f"""
logic [1:0] x;
always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) x[{bit}] <= 0; else x <= {{q,r}};
"""
            [hit] = self.findings("Rdc_crossing", body)
            self.assertEqual(hit["source"], "top.q" if bit == 0 else "top.r")
            self.assertIn(f"[0] -> [{1 - bit}]", hit["rationale"])
            self.assertIn(" -> none", hit["rationale"])
            self.assertEqual(hit["path"][-1], "top.x")

    def test_partial_reset_preserves_lane_mapping(self):
        body = """
logic [3:0] x, y;
always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) x[2:1] <= 0; else x <= {d,e,d,e};
always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) y[1:0] <= 0; else y <= x;
"""
        [hit] = self.findings("Rdc_crossing", body)
        self.assertIn("[2] -> [2]", hit["rationale"])
        self.assertNotIn("[1] -> [1]", hit["rationale"])
        self.assertFalse(self.findings("Rdc_crossing", body.replace("y[1:0]", "y[2:1]")))

    def test_packed_reset_cone_through_port(self):
        defs = """
module child(input logic clk_a, d, input logic [0:1] rst_bus, output logic q);
""" + ff("q", "d", "rst_bus[1]") + "endmodule\n"
        for source, risky in (("rst_a_n & sel", True), ("rst_a_n", False)):
            body = f"child u(clk_a, d, {{rst_b_n, {source}}}, q);"
            self.assertEqual(bool(self.findings("Reset_logic", body, prefix=defs)), risky)

    def test_packed_reset_cone(self):
        for packed, bit in (("[1:0]", 0), ("[0:1]", 1), ("[4:3]", 3)):
            with self.subTest(packed=packed):
                wire = f"wire {packed} rst_bus = {{rst_b_n,VALUE}};"
                reset = f"rst_bus[{bit}]"
                [hit] = self.findings("Reset_logic", wire.replace("VALUE", "rst_a_n & sel") + ff("q", "d", reset))
                self.assertIn("top.sel", hit["rationale"])
                self.assertNotIn("top.rst_b_n", hit["rationale"])
                tied = wire.replace("VALUE", "1'b1") + ff("q", "d", reset) + ff("r", "q")
                self.assertTrue(self.findings("Reset_constant", tied))
                self.assertFalse(self.findings("Rdc_crossing", tied))
                inverted = wire.replace("VALUE", "~rst_a_n") + ff("q", "d", reset, high=True) + ff("r", "q")
                self.assertFalse(self.findings("Rdc_crossing", inverted))

    def test_rdc_data_and_control(self):
        for expr, reset, role in (("q", "rst_b_n", "data"), ("q", None, "data"),
                                  ("q ? e : r", "rst_b_n", "control")):
            with self.subTest(expr=expr, reset=reset):
                [hit] = self.findings("Rdc_crossing", ff("q", "d") + ff("r", expr, reset))
                self.assertEqual((hit["source"], hit["dest"], hit["category"]), ("top.q", "top.r", "CAUTION"))
                self.assertEqual(hit["source_domain"], hit["dest_domain"])
                for detail in ("top.rst_a_n", "top." + reset if reset else "none", role):
                    self.assertIn(detail, hit["rationale"])

    def test_rdc_uses_the_declared_capture_domain(self):
        for rules, edge, reset, expected in (
            (SGDC, "posedge", "rst_b_n", "Rdc_crossing"),
            (SGDC, "posedge", "rst_a_n", None),
            (ASYNC, "posedge", "rst_b_n", "Ac_cdc01"),
            (SGDC, "negedge", "rst_b_n", "Ac_cdc01"),
            (SGDC.replace("10 -domain D -tag B", "20 -domain D -tag B"), "posedge", "rst_b_n", "Ac_cdc01"),
            (SGDC.replace("-tag B", "-tag B -edge {1 6}"), "posedge", "rst_b_n", "Ac_cdc01"),
        ):
            with self.subTest(rules=rules, edge=edge, reset=reset):
                body = ff("q", "d") + ff("r", "q", reset, "clk_b").replace("posedge", edge)
                hits = [h for h in self.run_case(body, sgdc=rules)
                        if (h["source"], h["dest"]) == ("top.q", "top.r")]
                self.assertEqual([h["rule"] for h in hits], [expected] if expected else [])
                if expected == "Rdc_crossing":
                    self.assertEqual(hits[0]["category"], "CAUTION")
                    self.assertEqual((hits[0]["source_domain"], hits[0]["dest_domain"]), ("A", "B"))

    def test_sgdc_release_stages_and_receiver(self):
        for second in ("clk_a", "clk_b"):
            with self.subTest(second=second):
                body = ("logic rst_s1, rst_s2;\n" + ff("rst_s1", "1'b1")
                        + ff("rst_s2", "rst_s1", clock=second) + ff("q", "d", "rst_s2", "clk_b"))
                hits = self.run_case(body, sgdc=SGDC)
                self.assertFalse([h for h in hits if h["rule"] == "Ac_cdc06"])
                [release] = [h for h in hits if h["rule"] == "Reset_release" and h["dest"] == "top.q"]
                self.assertEqual((release["category"], release.get("sync_stages")), ("INFO", 2))
                self.assertFalse([h for h in self.findings("Reset_release", body, sgdc=ASYNC)
                                  if h.get("sync_stages") == 2])

    def test_sgdc_independent_release_chains(self):
        body = (chain() + ff("q", "d", "rst_s2")
                + (chain("t") + ff("r", "e", "rst_t2")).replace("clk_a", "clk_b"))
        [duplicate] = self.findings("Reset_duplicate", body, sgdc=SGDC)
        self.assertEqual((duplicate["source_domain"], duplicate["dest_domain"]), ("A", "B"))
        self.assertFalse(self.findings("Reset_duplicate", body, sgdc=ASYNC))

    def test_release_domain_exceptions_are_pairwise(self):
        rules = (SGDC + "clock -name sel -period 10 -domain D -tag C\n"
                 "sg_clock_group -asynchronous -group1 A -group2 C\n")
        body = ("logic rst_s1, rst_s2;\n" + ff("rst_s1", "1'b1")
                + ff("rst_s2", "rst_s1", clock="clk_b") + ff("q", "d", "rst_s2", "sel"))
        [release] = [h for h in self.findings("Reset_release", body, sgdc=rules) if h["dest"] == "top.q"]
        self.assertEqual(release["category"], "CAUTION")

    def test_rdc_same_effective_reset(self):
        for expr, high in (("rst_a_n", False), ("!rst_a_n", True), ("~(~rst_a_n)", False),
                           ("1'b1 ? rst_a_n : rst_b_n", False)):
            with self.subTest(expr=expr):
                body = f"wire rst_n = {expr};\n" + ff("q", "d") + ff("r", "q", "rst_n", high=high)
                self.assertFalse(self.findings("Rdc_crossing", body))
        self.assertFalse(self.findings("Rdc_crossing", ff("q", "d", None) + ff("r", "q")))

    def test_rdc_selected_bit_through_port(self):
        child = """
module child(input logic clk_a, rst_a_n, d, output logic q);
""" + ff("q", "d") + "endmodule\n"
        for bit in (0, 1):
            with self.subTest(bit=bit):
                body = ("wire [1:0] resets = {rst_b_n, rst_a_n};\n"
                        f"child u(clk_a, resets[{bit}], d, q);\n" + ff("r", "q"))
                self.assertEqual(len(self.findings("Rdc_crossing", body, prefix=child)), bit)

    def test_release_stages_and_bypass(self):
        [raw] = self.findings("Reset_release", ff("q", "d"))
        self.assertEqual(raw["category"], "INFO")
        self.assertIn("unknown", raw["rationale"])
        first = "logic rst_s1;\n" + ff("rst_s1", "1'b1") + ff("q", "d", "rst_s1")
        [short] = self.findings("Reset_release", first)
        self.assertEqual((short["category"], short["dest"], short["sync_stages"]), ("CAUTION", "top.q", 1))
        valid = chain() + ff("q", "d", "rst_s2")
        [full] = self.findings("Reset_release", valid)
        self.assertEqual((full["category"], full["sync_stages"]), ("INFO", 2))
        [more] = self.findings("Reset_release", valid, "--sync-stages", "3")
        self.assertEqual(more["category"], "CAUTION")
        hits = self.run_case(valid + ff("r", "e", "rst_s1"))
        self.assertEqual([h["dest"] for h in hits if h["category"] == "CAUTION"], ["top.r"])

    def test_combination_can_glitch_at_the_chain_input(self):
        body = ("wire rst_gate = rst_a_n & sel;" + chain(reset="rst_gate")
                + ff("q", "d", "rst_s2"))
        [hit] = self.findings("Reset_logic", body)
        self.assertEqual(hit["source"], "top.rst_gate")

    def test_reset_chain_requires_unconditional_release_and_correct_levels(self):
        for expr in ("d", "1'b0"):
            with self.subTest(expr=expr):
                body = "logic rst_s1, rst_s2;\n" + ff("rst_s1", expr) + ff("rst_s2", "rst_s1") + ff("q", "d", "rst_s2")
                self.assertFalse([h for h in self.findings("Reset_release", body) if h.get("sync_stages") == 2])
        body = ("logic rst_s1, rst_s2;" + ff("rst_s1", "1'b1") +
                ff("rst_s2", "rst_s1").replace("else rst_s2", "else if (sel) rst_s2") +
                ff("q", "d", "rst_s2"))
        self.assertFalse([h for h in self.findings("Reset_release", body) if h.get("sync_stages") == 2])
        active = ("logic rst_hi1, rst_hi2;" + ff("rst_hi1", "1'b0", high=True, init="1") +
                  ff("rst_hi2", "rst_hi1", high=True, init="1") + ff("q", "d", "rst_hi2", high=True))
        self.assertEqual([c.get("sync_stages") for c in self.findings("Reset_release", active)], [2])

    def test_duplicate_chains_vs_shared_endpoint(self):
        common = chain() + ff("q", "d", "rst_s2")
        self.assertFalse(self.findings("Reset_duplicate", common + ff("r", "e", "rst_s2")))
        self.assertFalse(self.findings("Reset_duplicate", common + chain("t", "rst_b_n") + ff("r", "e", "rst_t2")))
        [hit] = self.findings("Reset_duplicate", common + chain("t") + ff("r", "e", "rst_t2"))
        self.assertEqual({hit["source"], hit["dest"]}, {"top.rst_s2", "top.rst_t2"})

    def test_foreign_driver_reported_once(self):
        body = chain() + ff("q", "d", "rst_s2", "clk_b")
        hits = [h["rule"] for h in self.run_case(body) if h["category"] == "CAUTION" and h["dest"] == "top.q"]
        self.assertEqual(hits, ["Ac_cdc06"])

    def test_logic_grouped_and_mux_domain(self):
        sinks = ff("q", "d", "rst_y") + ff("r", "e", "rst_y")
        for logic in ("wire rst_y = mode ? rst_a_n : rst_b_n;",
                      "logic rst_y; always_comb if(mode) rst_y=rst_a_n; else rst_y=rst_b_n;"):
            with self.subTest(logic=logic):
                body = "logic mode;" + ff("mode", "sel", None, "clk_b") + logic + sinks
                [hit] = self.findings("Reset_logic", body)
                for detail in ("top.rst_a_n", "top.rst_b_n", "top.mode", "clk_b", "2 pins"):
                    self.assertIn(detail, hit["rationale"])
        for expr in ("1'b0 ? rst_b_n : rst_a_n", "!rst_a_n", "rst_a_n"):
            self.assertFalse(self.findings("Reset_logic", f"wire rst_y = {expr};" + sinks))
        [join] = self.findings("Reset_logic", "wire a = rst_a_n & d, b = rst_a_n & sel, rst_y = a | b;" + sinks)
        self.assertIn("reconverges", join["rationale"])
        self.assertIn("top.rst_a_n", join["rationale"])

    def test_reset_as_data_and_guard(self):
        ordinary = ff("q", "d")
        self.assertFalse(self.findings("Reset_data", ordinary + ff("r", "q")))
        for body in (ff("r", "rst_a_n & e", None), ff("r", "rst_a_n & e"),
                     "wire ctrl = rst_a_n & e; always_ff @(posedge clk_a) if(ctrl) r <= d;"):
            with self.subTest(body=body):
                [hit] = self.findings("Reset_data", ordinary + body)
                self.assertEqual((hit["source"], hit["dest"]), ("top.rst_a_n", "top.r"))

    def test_mixed_style_and_polarity(self):
        ordinary = ff("q", "d")
        mixed = ordinary + "always_ff @(posedge clk_a) if (!rst_a_n) r <= 0; else r <= e;"
        self.assertEqual(len(self.findings("Reset_style", mixed)), 1)
        self.assertFalse(self.findings("Reset_data", mixed))
        self.assertEqual(len(self.findings("Reset_polarity", ordinary + ff("r", "e", high=True))), 1)
        inverted = ordinary + "wire rst_inv = !rst_a_n;" + ff("r", "e", "rst_inv", high=True)
        self.assertFalse(self.findings("Reset_polarity", inverted))

    def test_constant_connection_is_not_unknown(self):
        for level, state in ((0, "asserted"), (1, "inactive")):
            body = f"wire tied = 1'b{level}, rst_n = tied;" + ff("q", "d", "rst_n") + ff("r", "q")
            [hit] = self.findings("Reset_constant", body)
            self.assertIn(state, hit["rationale"])
            self.assertFalse(self.findings("Rdc_crossing", body))

    def test_clocked_release_taps_are_not_independent_chains(self):
        body = ("logic rst_s3;" + chain() + ff("rst_s3", "rst_s2")
                + ff("q", "d", "rst_s2") + ff("r", "e", "rst_s3"))
        self.assertFalse(self.findings("Reset_duplicate", body))

    def test_no_asynchronous_write_is_not_an_async_source(self):
        body = """logic tmp;
always_ff @(posedge clk_a or negedge rst_a_n)
  if (!rst_a_n) tmp <= 0; else begin tmp <= e; q <= d; end
""" + ff("r", "q", "rst_b_n")
        self.assertFalse(self.findings("Rdc_crossing", body))

    def test_nonstandard_async_event_and_vector_bit(self):
        body = ("wire clear_n = rst_a_n; logic [3:0] source;\n"
                + ff("source", "{d, e, d, e}", "clear_n") + ff("r", "source[2]", "rst_b_n"))
        [hit] = self.findings("Rdc_crossing", body)
        self.assertIn("top.rst_a_n", hit["rationale"])
        self.assertIn("[2] -> [0]", hit["rationale"])

    def test_source_domain_preserved_through_fixed_selection(self):
        text = "logic local_n;" + ff("local_n", "d", None, "clk_b")
        for expr in ("1'b0 ? rst_a_n : local_n", "local_n"):
            body = text + f"wire rst_y = {expr};" + ff("q", "e", "rst_y")
            hits = [h for h in self.run_case(body) if h["category"] == "CAUTION" and h["dest"] == "top.q"]
            self.assertEqual(len(hits), 1)
            self.assertEqual(hits[0]["source_domain"], "clk_b")

    def test_static_mode_selects_one_reset_through_a_port(self):
        child = """
module child(input logic clk_a, rst_a_n, rst_b_n, mode, d, output logic q);
wire rst_n = mode ? rst_b_n : rst_a_n;
""" + ff("q", "d", "rst_n") + "endmodule\n"
        for bit in (0, 1):
            body = f"child u(clk_a, rst_a_n, rst_b_n, 1'b{bit}, d, q);\n" + ff("r", "q")
            self.assertFalse(self.findings("Reset_logic", body, prefix=child))
            self.assertEqual(len(self.findings("Rdc_crossing", body, prefix=child)), bit)

    def test_reset_behind_a_gate_and_data_use_have_a_common_source(self):
        body = "wire rst_y = rst_a_n & sel;\n" + ff("q", "d & rst_a_n", "rst_y")
        [hit] = self.findings("Reset_data", body)
        self.assertEqual(hit["source"], "top.rst_a_n")

    def test_packed_reset_shift_register(self):
        shift = "logic [1:0] stages;\n" + ff("stages", "{stages[0], 1'b1}")
        for bit in (0, 1):
            with self.subTest(bit=bit):
                body = shift + f"wire rst_y = stages[{bit}];\n" + ff("q", "e", "rst_y")
                [hit] = self.findings("Reset_release", body)
                self.assertEqual(hit["sync_stages"], bit + 1)
                self.assertEqual(hit["category"], "INFO" if bit else "CAUTION")

    def test_reverse_shift_and_nonshift_registers(self):
        for expr, stages in (("{1'b1, bank[2:1]}", 3), ("{bank[2:1], 1'b1}", None),
                             ("{d, bank[2:1]}", None), ("{1'b1, bank[1:0]}", None)):
            with self.subTest(expr=expr):
                body = ("logic [2:0] bank;" + ff("bank", expr) + "wire rst_y = bank[0];"
                        + ff("q", "d", "rst_y"))
                [hit] = [h for h in self.findings("Reset_release", body) if h["dest"] == "top.q"]
                self.assertEqual(hit.get("sync_stages"), stages)

    def test_packed_struct_fields_are_projected_across_ports(self):
        defs = """
typedef struct packed { logic rst_x_n, rst_y_n; } bundle_t;
module child(input logic clk_a, d, input bundle_t ctrl, output logic q);
""" + ff("q", "d", "ctrl.rst_x_n") + "endmodule\n"
        for source, count in (("rst_a_n", 0), ("rst_b_n", 1)):
            for assign in (f"assign ctrl.rst_x_n={source}; assign ctrl.rst_y_n=rst_b_n;",
                           f"assign ctrl='{{rst_y_n: rst_b_n, rst_x_n: {source}}};"):
                with self.subTest(assign=assign):
                    body = "bundle_t ctrl;" + assign + " child u(clk_a,d,ctrl,q);" + ff("r", "q")
                    self.assertEqual(len(self.findings("Rdc_crossing", body, prefix=defs)), count)

    def test_no_false_warning_on_constant_guarded_reset_driver(self):
        body = ("wire cfg = 1'b1; logic rst_n; "
                "always_comb if (cfg) rst_n=rst_a_n; else rst_n=rst_b_n;"
                + ff("q", "d", "rst_n") + ff("r", "q"))
        self.assertFalse(self.findings("Rdc_crossing", body))
        self.assertFalse(self.findings("Reset_logic", body))

    def test_reset_chain_does_not_report_first_stage_data_tap_twice(self):
        hits = self.run_case(chain() + ff("q", "d", "rst_s2") + ff("r", "rst_s1", None))
        self.assertEqual(sum(h["category"] == "CAUTION" and h["dest"] == "top.r" for h in hits), 1)
        self.assertFalse(any(h["category"] == "CAUTION" and h["dest"] == "top.q" for h in hits))

    def test_nested_enable_is_not_the_reset_guard(self):
        body = ("wire enable = rst_a_n & e;"
                "always_ff @(posedge clk_a or negedge rst_a_n) "
                "if (!rst_a_n) q<=0; else if (enable) q<=d;")
        [hit] = self.findings("Reset_data", body)
        self.assertIn("control", hit["rationale"])

    def test_static_masks_on_resets(self):
        for value in ("1'b1 & rst_a_n", "rst_a_n | 1'b0", "rst_a_n && tie", "rst_a_n ^ 1'b0",
                      "tie ? rst_a_n : rst_b_n"):
            with self.subTest(expr=value):
                body = f"wire tie = 1'b1, rst_g_n = {value};" + ff("q", "d") + ff("r", "q", "rst_g_n")
                self.assertFalse([h["rule"] for h in self.run_case(body) if h["category"] != "INFO"])
        for expr, asserted in (("rst_a_n & 1'b0", True), ("rst_a_n | 1'b1", False)):
            body = f"wire rst_g_n = {expr};" + ff("q", "d") + ff("r", "q", "rst_g_n")
            hits = self.run_case(body)
            self.assertEqual(sum(h["rule"] == "Reset_constant" for h in hits), 1)
            self.assertEqual(any(h["rule"] == "Rdc_crossing" for h in hits), not asserted)
        for mask in ("1'bx", "1'bz", "sel"):
            body = f"wire rst_g_n = rst_a_n & {mask};" + ff("q", "d") + ff("r", "q", "rst_g_n")
            self.assertTrue(self.findings("Reset_logic", body))


if __name__ == "__main__":
    unittest.main()
