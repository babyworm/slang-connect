"""Check post-synchronizer bit paths and pre-synchronizer logic via the CDC CLI."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()


class Reconvergence(unittest.TestCase):
    def run_cdc(self, body, *args, extended=True, extra="", sgdc=""):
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
            if sgdc:
                Path(tmp, "clocks.sgdc").write_text(sgdc)
                cmd += ["--sgdc", "clocks.sgdc"]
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

    shared = """clock -name clk_a -domain A -period 11 -tag A
clock -name clk_b -domain D -period 10 -tag B
clock -name clk_c -domain D -period 10 -tag C
"""
    separate = shared + "sg_clock_group -asynchronous -group1 B -group2 C\n"

    def test_sgdc_chain_and_enable(self):
        chain = """
logic s,m;
always_ff @(posedge clk_a) s<=d;
always_ff @(posedge clk_b) m<=s;
always_ff @(posedge clk_c) q<=m;
"""
        gate = """
logic s,m,n,t;
always_ff @(posedge clk_a) begin s<=d; t<=e; end
always_ff @(posedge clk_b) begin m<=s; n<=m; end
always_ff @(posedge clk_c) if(n) q<=t;
"""
        for text, edge in ((self.shared, "posedge"), (self.separate, "posedge"),
                           (self.shared.replace("10 -tag C", "15 -tag C"), "posedge"),
                           (self.shared, "negedge")):
            compatible = text == self.shared and edge == "posedge"
            for extended in (False, True):
                for body, dest, expected in ((chain, "top.m", "two_ff"), (gate, "top.q", "mux_sync")):
                    with self.subTest(sgdc=text, edge=edge, extended=extended, dest=dest):
                        rtl = body.replace("posedge clk_c", f"{edge} clk_c")
                        rows = self.run_cdc(rtl, sgdc=text, extended=extended)
                        row, = (c for c in rows if c["dest"] == dest and c["source_domain"] == "A")
                        self.assertEqual((row["category"], row["sync_type"]),
                                         ("INFO", expected) if compatible else ("VIOLATION", "none"))

    def test_sgdc_joins_and_duplicate_chains(self):
        body = """
logic s,t,m,n,x,y;
always_ff @(posedge clk_a) begin s<=d; t<=e; end
always_ff @(posedge clk_b) begin m<=s; n<=m; end
always_ff @(posedge clk_c) begin x<=t; y<=x; end
"""
        for sink in ("always_ff @(posedge clk_c) q<=y^n;", "assign q=y^n;"):
            for extended in (False, True):
                with self.subTest(sink=sink, extended=extended):
                    rows = self.run_cdc(body + sink, sgdc=self.shared, extended=extended)
                    self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
                    for row in rows:
                        if extended:
                            self.assertIn("join=top.q", row["rationale"])
                    rows = self.run_cdc(body + sink, sgdc=self.separate, extended=extended)
                    self.assertFalse(any(c["rule"] == "Ac_cdc03" for c in rows))

        rows = self.run_cdc(body.replace("x<=t", "x<=s") + "assign {q,r}={n,y};", sgdc=self.shared)
        self.assertEqual(len(rows), 2)
        for row in rows:
            self.assertIn("duplicate=top.s[0]", row["rationale"])
            self.assertNotIn("Ac_cdc11", row["recommendation"])

    def test_mux_enable_requires_a_settled_qualifier(self):
        for depth, qualifier, settled in ((2, "w1", False), (2, "mixed", False),
                                          (2, "w2", True), (2, "tick", True),
                                          (3, "w2", False), (3, "w3", True)):
            case = f"""
logic src, valid, v1, v2, v3, w1, w2, w3, tick, mixed;
always_ff @(posedge clk_a) begin src<=d; valid<=e; end
always_ff @(posedge clk_b) begin
    v1<=valid; v2<=v1; v3<=v2;
    w1<=sel; w2<=w1; w3<=w2;
    tick<=~tick;
    mixed<=sel^tick;
    if(v{depth} && {qualifier}) q<=src;
end
"""
            for extended in (False, True):
                with self.subTest(depth=depth, qualifier=qualifier, extended=extended):
                    rows = self.run_cdc(case, "--sync-stages", str(depth), extended=extended)
                    row, = (c for c in rows if c["dest"] == "top.q")
                    self.assertEqual((row["category"], row["sync_type"]),
                                     ("INFO", "mux_sync") if settled else ("VIOLATION", "none"))

    def test_mux_qualifier_tracks_input_through_comb_and_ports(self):
        cell = """
module combine(input logic [1:0] x, output logic y);
    assign y = x[0] ^ x[1];
endmodule
"""
        for driver, safe in (("wire x = tick ^ sel;", False),
                             ("wire x; combine u({sel,tick},x);", False),
                             ("wire x; combine u({other,tick},x);", True),
                             ("wire [1:0] bus = {sel, tick}; wire x = bus[0];", True),
                             ("wire [1:0] bus = {sel, tick}; wire x = bus[1];", False),
                             ("wire x = sel ? tick : other;", False)):
            case = f"""
logic src, valid, v1, v2, tick, other, mixed;
{driver}
always_ff @(posedge clk_a) begin src<=d; valid<=e; end
always_ff @(posedge clk_b) begin
    v1<=valid; v2<=v1;
    tick<=~tick; other<=~other;
    mixed<=x;
    if(v2 && mixed) q<=src;
end
"""
            for extended in (False, True):
                with self.subTest(driver=driver, extended=extended):
                    rows = self.run_cdc(case, extended=extended, extra=cell)
                    row, = (c for c in rows if c["dest"] == "top.q")
                    self.assertEqual((row["category"], row["sync_type"]),
                                     ("INFO", "mux_sync") if safe else ("VIOLATION", "none"))

    def test_mux_enable_respects_counted_stages(self):
        for tail, enough in (("v3<=v2;", True), ("if(sel) v3<=v2;", False),
                             ("v3<=v2; r<=v2;", False)):
            case = f"""
logic src, valid, v1, v2, v3;
always_ff @(posedge clk_a) begin src<=d; valid<=e; end
always_ff @(posedge clk_b) begin
    v1<=valid; v2<=v1;
    {tail}
    if(v3) q<=src;
end
"""
            for extended in (False, True):
                with self.subTest(tail=tail, extended=extended):
                    rows = self.run_cdc(case, "--sync-stages", "3", extended=extended)
                    valid, = (c for c in rows if c["dest"] == "top.v1")
                    self.assertEqual(valid["sync_stages"], 3 if enough else 2)
                    row, = (c for c in rows if c["dest"] == "top.q")
                    self.assertEqual((row["category"], row["sync_type"]),
                                     ("INFO", "mux_sync") if enough else ("VIOLATION", "none"))

    def test_first_stage_cannot_enable_its_own_copy(self):
        for control in ("v1", "sel"):
            case = f"""
logic src, valid, v1, v2;
always_ff @(posedge clk_a) begin src<=d; valid<=e; end
always_ff @(posedge clk_b) begin
    v1<=valid;
    if({control}) v2<=v1;
    if(v2) q<=src;
end
"""
            for extended in (False, True):
                with self.subTest(control=control, extended=extended):
                    rows = self.run_cdc(case, extended=extended)
                    kinds = {c["source"]: c["sync_type"] for c in rows}
                    self.assertEqual(kinds, {"top.src": "none", "top.valid": "none"} if control == "v1" else
                                     {"top.src": "mux_sync", "top.valid": "two_ff"})

    def test_sgdc_pairwise_exception_cannot_be_bridged(self):
        text = self.separate + "clock -name sel -domain D -period 10 -tag X\n"
        body = """
logic s,m,n,t;
always_ff @(posedge clk_a) s<=d;
always_ff @(posedge clk_a) t<=e;
always_ff @(posedge clk_b) m<=s;
always_ff @(posedge sel) n<=m;
always_ff @(posedge clk_c) q<=n;
"""
        for extended in (False, True):
            rows = self.run_cdc(body, "--sync-stages", "3", sgdc=text, extended=extended)
            first, = (row for row in rows if row["dest"] == "top.m")
            self.assertEqual((first.get("sync_stages"), first["category"]), (2, "VIOLATION"))
            gated = body.replace("q<=n;", "if(n) q<=t;")
            rows = self.run_cdc(gated, sgdc=text, extended=extended)
            gate, = (row for row in rows if row["dest"] == "top.q")
            self.assertEqual((gate["category"], gate["sync_type"]), ("VIOLATION", "none"))

    def test_sgdc_three_duplicate_chains(self):
        body = """
logic s,b1,b2,c1,c2,x1,x2;
always_ff @(posedge clk_a) s<=d;
always_ff @(posedge clk_b) begin b1<=s; b2<=b1; end
always_ff @(posedge clk_c) begin c1<=s; c2<=c1; end
always_ff @(posedge sel) begin x1<=s; x2<=x1; end
assign q=b2|c2|x2;
"""
        for text, count in ((self.shared, 3), (self.separate, 2)):
            rows = self.run_cdc(body, sgdc=text + "clock -name sel -domain D -period 10 -tag X\n")
            self.assertEqual(len(rows), 3)
            for row in rows:
                self.assertIn(f"duplicate=top.s[0] chains={count}", row["rationale"])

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

    def test_combined_sources_share_one_capture(self):
        for chain in ("logic m,p; always_ff @(posedge clk_b) begin m<=combined; p<=m; end assign q=p;",
                      "logic m,p; always_ff @(posedge clk_b) begin m<=combined; p<=m; q<=p; end",
                      "logic [1:0] m; always_ff @(posedge clk_b) m<={m[0],combined}; assign q=m[1];"):
            with self.subTest(chain=chain):
                rows = self.run_cdc("""
logic a,b;
wire combined=a^b;
always_ff @(posedge clk_a) begin a<=d; b<=e; end
""" + chain)
                self.assertEqual([c["rule"] for c in rows], ["Ac_cdc02", "Ac_cdc02"])
                for row in rows:
                    self.assertNotIn("Independent synchronizers", row["rationale"])

    def test_first_stage_binary_logic_is_independent_of_wire_alias(self):
        body = """
logic a,b,m,p;
always_ff @(posedge clk_a) a<=d;
always_ff @(posedge OTHER) b<=e;
wire combined=a^b;
always_ff @(posedge clk_b) begin m<=EXPR; p<=m; q<=p; end
"""
        for extended in (True, False):
            for other in ("clk_a", "clk_b", "clk_c"):
                for expr in ("combined", "a^b"):
                    with self.subTest(extended=extended, other=other, expr=expr):
                        rows = self.run_cdc(body.replace("OTHER", other).replace("EXPR", expr), extended=extended)
                        row, = (r for r in rows if r["source"] == "top.a")
                        self.assertEqual((row["category"], row["rule"], row["sync_type"]),
                                         ("CAUTION", "Ac_cdc02", "three_ff") if other == "clk_a"
                                         else ("VIOLATION", "Ac_cdc01", "none"))

    def test_shared_alias_preserves_each_consumers_bit_mapping(self):
        for extended in (False, True):
            for reverse in (False, True):
                with self.subTest(extended=extended, reverse=reverse):
                    loads = ["m <= bus;", "n <= {bus[0], bus[1]};"]
                    if reverse:
                        loads.reverse()
                    rows = self.run_cdc("""
logic a, b;
logic [1:0] m, n;
always_ff @(posedge clk_a) begin a <= d; b <= e; end
wire [1:0] pair = {a, b};
wire [1:0] link = pair;
wire [1:0] bus = link;
always_ff @(posedge clk_b) begin
""" + "\n".join(loads) + """
    q <= m[0];
    r <= n[0];
end
""", extended=extended)
                    synced = {(c["source"], c["dest"]) for c in rows if c["sync_type"] == "two_ff"}
                    self.assertEqual(synced, {("top.b", "top.m"), ("top.a", "top.n")})

    def test_packed_capture_join_requires_distinct_lanes(self):
        for load, joined in (("{1'b0,a^b}", False), ("{a,b}", True)):
            with self.subTest(load=load):
                rows = self.run_cdc(f"""
logic a,b;
logic [1:0] m,p;
wire [1:0] combined = {load};
always_ff @(posedge clk_a) begin a<=d; b<=e; end
always_ff @(posedge clk_b) begin
    m<=combined;
    p<={{m[0],m[1]}};
    q<=p[0]^p[1];
end
""")
                self.assertEqual(len(rows), 2)
                for row in rows:
                    self.assertEqual("join=top.q" in row["rationale"], joined, row)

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

    def test_binary_counter_cannot_claim_gray_by_name(self):
        case = """
logic [3:0] wptr_gray, first, last;
always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) wptr_gray <= 0; else wptr_gray <= wptr_gray + 1'b1;
always_ff @(posedge clk_b) begin first <= wptr_gray; last <= first; end
assign q = |last;
"""
        for extended in (False, True):
            row, = self.run_cdc(case, extended=extended)
            self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc04"))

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

    def test_guard_and_read_index_share_a_control_path(self):
        rows = self.run_cdc("""
logic s1;
wire [1:0] data = {d, e};
always_ff @(posedge clk_a) s1 <= sel;
always_ff @(posedge clk_b) if (s1) q <= data[s1];
""")
        row, = rows
        self.assertEqual(row["category"], "VIOLATION")
        self.assertIn("reconvergent-source=top.s1", row["rationale"])
        self.assertIn("mux-select=top.s1", row["rationale"])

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

    def test_visible_copy_inside_registered_cell_can_rejoin_control(self):
        cell = """
module sync_2ff(input logic clk, a, b, output logic z);
logic m;
always_ff @(posedge clk) begin m <= a ^ b; z <= COPY; end
endmodule
"""
        body = """
logic a,b,v,v1,v2,z;
always_ff @(posedge clk_a) a<=d;
always_ff @(posedge clk_c) begin v<=sel; b<=e; end
sync_2ff u(clk_b,a,b,z);
always_ff @(posedge clk_b) begin
    v1 <= v; v2 <= v1;
    if (v2) q <= DATA;
end
"""
        for copy, data in (("m", "z"), ("m", "d"), ("1'b0", "z")):
            with self.subTest(copy=copy, data=data):
                rows = self.run_cdc(body.replace("DATA", data), extra=cell.replace("COPY", copy))
                valid, = (r for r in rows if r["source"] == "top.v")
                join = copy == "m" and data == "z"
                self.assertEqual(valid["rule"], "Ac_cdc03" if join else "Ac_cdc01")
                self.assertEqual("join=top.q[0]" in valid["rationale"], join)
                if join:
                    self.assertIn("roles=data,control", valid["rationale"])
                    data_inputs = [r for r in rows if r["dest"] == "top.u.m"]
                    self.assertEqual(len(data_inputs), 2)
                    for row in data_inputs:
                        self.assertEqual((row["sync_type"], row["rule"]), ("sync_cell", "Ac_cdc02"))
                        self.assertIn("join=top.q", row["rationale"])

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

    def test_gray_encoder_requires_shared_reset_and_clock(self):
        for reset, active, valid in (("negedge rst_n", "!rst_n", True),
                                     ("negedge rst_copy_n", "!rst_copy_n", True),
                                     ("posedge rst_inv", "rst_inv", True),
                                     ("negedge rst_b_n", "!rst_b_n", False),
                                     ("posedge rst_n", "rst_n", False)):
            case = f"""
logic [3:0] b, gray_q, first, last;
wire rst_b_n = sel;
wire rst_copy_n = rst_n;
wire rst_inv;
assign rst_inv = ~rst_n;
always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) b <= 0; else b <= b + 1'b1;
always_ff @(posedge clk_c or {reset})
    if ({active}) gray_q <= 0; else gray_q <= b ^ (b >> 1);
always_ff @(posedge clk_a) begin first <= gray_q; last <= first; end
assign q = |last;
"""
            for extended in (False, True):
                for clocks, sgdc in (("clk_b", ""), ("clk_c", self.shared), ("clk_c", self.separate)):
                    with self.subTest(reset=reset, clocks=clocks, sgdc=sgdc, extended=extended):
                        rows = self.run_cdc(case.replace("clk_c", clocks), sgdc=sgdc, extended=extended)
                        row, = (c for c in rows if c["dest"] == "top.first")
                        if valid and sgdc != self.separate:
                            self.assertEqual(row["category"], "INFO")
                        else:
                            self.assertEqual(row["rule"], "Ac_cdc04")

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

    def test_shift_register_output_taps(self):
        for decl, expr, bits in (
                ('[2:0]', '{m[1:0],s}', (0, 1, 2)),
                ('[2:0]', '{s,m[2:1]}', (2, 1, 0)),
                ('[0:2]', '{m[1:2],s}', (2, 1, 0))):
            for tap, category in ((f'm[{bits[0]}]', 'CAUTION'), (f'm[{bits[1]}]', 'INFO'),
                                  (f'm[{bits[2]}]', 'INFO'), ('^m', 'CAUTION')):
                for extended in (False, True):
                    with self.subTest(decl=decl, expr=expr, tap=tap, extended=extended):
                        row, = self.run_cdc(f"""
logic s;
logic {decl} m;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) m <= {expr};
assign q = {tap};
""", extended=extended)
                        self.assertEqual(row['category'], category)
                        if category == 'CAUTION':
                            self.assertEqual(row['rule'], 'Ac_cdc05')
                            self.assertIn('top.q', row['rationale'])
                        elif tap == f'm[{bits[2]}]':
                            self.assertEqual(row['sync_stages'], 3)

    def test_packed_struct_shift_must_link_each_stage(self):
        for shift, tap, expected in (
                ('{m.mid, m.head, s}', 'head', ('CAUTION', 'Ac_cdc05', 'two_ff')),
                ('{m.mid, m.head, s}', 'tail', ('INFO', 'Ac_cdc01', 'three_ff')),
                ('{s, m.tail, m.mid}', 'head', ('INFO', 'Ac_cdc01', 'three_ff')),
                ('{m.head, m.mid, s}', 'tail', ('VIOLATION', 'Ac_cdc01', 'none')),
                ('{m.mid, m.head ^ e, s}', 'tail', ('VIOLATION', 'Ac_cdc01', 'none'))):
            for extended in (False, True):
                with self.subTest(shift=shift, tap=tap, extended=extended):
                    row, = self.run_cdc(f"""
typedef struct packed {{logic tail, mid, head;}} pipe_t;
logic s;
pipe_t m;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) m <= {shift};
assign q = m.{tap};
""", extended=extended)
                    self.assertEqual((row['category'], row['rule'], row['sync_type']), expected)

    def test_memory_read_preserves_the_captured_lane(self):
        for source in ("logic [3:0] mem [2];", "logic [1:0][3:0] mem;"):
            for index in ('1', 'sel'):
                for lane in (0, 1):
                    for extended in (False, True):
                        with self.subTest(source=source, index=index, lane=lane, extended=extended):
                            row, = self.run_cdc(f"""
{source}
logic [1:0] first;
always_ff @(posedge clk_a) mem[sel] <= {{e,d,e,d}};
always_ff @(posedge clk_b) begin
  first <= {{mem[{index}][3], 1'b0}};
  q <= first[{lane}];
end
""", extended=extended)
                            if lane:
                                self.assertEqual(row["sync_type"], "two_ff")
                                self.assertNotIn("unresolved bit mapping", row["rationale"])
                            else:
                                self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))

    def test_same_register_supplies_data_and_async_enable(self):
        for enable in ("s[1]", "sel"):
            for extended in (False, True):
                with self.subTest(enable=enable, extended=extended):
                    row, = self.run_cdc(f"""
logic [1:0] s;
logic first;
always_ff @(posedge clk_a) s <= {{d, e}};
always_ff @(posedge clk_b) begin
  if ({enable}) first <= s[0];
  q <= first;
end
""", extended=extended)
                    if enable == "sel":
                        self.assertEqual(row["sync_type"], "two_ff")
                    else:
                        self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))
                        self.assertIn("control", row["rationale"].lower())

    def test_dynamic_memory_write_is_not_a_sync_stage(self):
        for write in ("first <= src; mem[sel] <= first;", "mem[sel] <= src; first <= mem[sel];"):
            for extended in (False, True):
                with self.subTest(write=write, extended=extended):
                    row, = self.run_cdc(f"""
logic src, first;
logic mem [2];
always_ff @(posedge clk_a) src <= d;
always_ff @(posedge clk_b) begin {write} end
assign q = {"mem[0]" if write.startswith("first") else "first"};
""", extended=extended)
                    self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))

    def test_selector_is_not_a_disjoint_data_bit(self):
        for extended in (False, True):
            row, = self.run_cdc("""
logic s, first;
always_ff @(posedge clk_a) s <= sel;
wire value = s ? d : e;
always_ff @(posedge clk_b) begin first <= value; q <= first; end
""", extended=extended)
            self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))
            self.assertNotIn("different bit", row["rationale"])
            self.assertIn("control", row["rationale"].lower())

    def test_second_stage_must_copy_the_crossing_bit(self):
        for extended in (False, True):
            for lane in (0, 1):
                with self.subTest(extended=extended, lane=lane):
                    row, = self.run_cdc(f"""
logic s;
logic [1:0] meta;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) begin
    meta <= {{s, 1'b0}};
    q <= meta[{lane}];
end
assign r = meta[1];
""", extended=extended)
                    if lane == 0:
                        self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))
                        self.assertIn("bit", row["rationale"])
                    else:
                        self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc05"))

    def test_first_stage_output_tap_is_bit_specific(self):
        for extended in (False, True):
            for tap in ("meta[1]", "meta[0]", "q", "meta[1] & e"):
                with self.subTest(extended=extended, tap=tap):
                    row, = self.run_cdc(f"""
logic s;
logic [1:0] meta;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) begin
    meta <= {{s, 1'b0}};
    q <= meta[1];
end
assign r = {tap};
""", extended=extended)
                    if "meta[1]" in tap:
                        self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc05"))
                        self.assertIn("top.r", row["rationale"])
                    else:
                        self.assertEqual(row["category"], "INFO")

    def test_duplicate_synchronizers_inside_a_packed_register(self):
        for load, capture, duplicate in (("{s, s}", "meta", True),
                                         ("{2{s}}", "meta", True),
                                         ("{s, s}", "{2{meta[0]}}", False),
                                         ("{s, s}", "{1'b0, meta[0]}", False)):
            with self.subTest(load=load, capture=capture):
                row, = self.run_cdc(f"""
logic s;
logic [1:0] meta, last;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) begin
    meta <= {load};
    last <= {capture};
end
assign {{q,r}} = last;
""")
                if duplicate:
                    self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc03"))
                    self.assertIn("duplicate=top.s[0] chains=2", row["rationale"])
                else:
                    self.assertNotIn("duplicate=", row["rationale"])
                    expected = "Ac_cdc05" if capture == "{2{meta[0]}}" else "Ac_cdc01"
                    self.assertEqual(row["rule"], expected)

    def test_split_second_stage_uses_distinct_bits(self):
        for load, other, rule in (("{s,s}", 1, "Ac_cdc03"),
                                  ("{s,s}", 0, "Ac_cdc05"),
                                  ("payload", 1, "Ac_cdc04"),
                                  ("{1'b0,s}", 1, "Ac_cdc01")):
            with self.subTest(load=load, other=other):
                row, = self.run_cdc(f"""
logic s;
logic [1:0] payload, meta;
always_ff @(posedge clk_a) begin s <= d; payload <= {{d,e}}; end
always_ff @(posedge clk_b) begin
    meta <= {load};
    q <= meta[0];
    r <= meta[{other}];
end
""")
                self.assertEqual(row["rule"], rule)

    def test_output_shortens_required_chain(self):
        for tap in ("second", "third"):
            with self.subTest(tap=tap):
                row, = self.run_cdc(f"""
logic s, first, second, third;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) begin
    first <= s;
    second <= first;
    third <= second;
end
assign q = third;
assign r = {tap};
""", "--sync-stages", "3")
                self.assertEqual(row["sync_stages"], 2 if tap == "second" else 3)
                self.assertEqual(row["category"], "VIOLATION" if tap == "second" else "INFO")


if __name__ == "__main__":
    unittest.main()
