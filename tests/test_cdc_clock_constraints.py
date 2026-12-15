"""Check constraints against the FFs and clocks actually used by the elaboration."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BIN = Path(sys.argv.pop(1)).resolve()
TWO = """module top(input logic clk_a, aclk, d, output logic q);
 logic s;
 always_ff @(posedge clk_a) s <= d;
 always_ff @(posedge aclk) q <= s;
endmodule"""
DIV = (Path(__file__).parent / 'cdc/basic/generated_period_hint.sv').read_text().replace(
    'generated_period_hint', 'top')
SGDC = """current_design top
clock -name top.clk_a -domain D -period 10
clock -name aclk -domain D -period 10
"""


class ClockConstraints(unittest.TestCase):
    def run_case(self, rtl, text, *, sgdc=False, combined=False, extended=True, invalid=False, extra=()):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, 'top.sv').write_text(rtl)
            Path(tmp, 'constraints').write_text(text)
            prefix = '--cdc-' if combined else '--'
            args = [BIN, 'all' if combined else 'cdc', '--top', 'top', 'top.sv', '-o', 'out',
                    prefix + 'format', 'json', prefix + ('sgdc' if sgdc else 'sdc'), 'constraints', *extra]
            if extended:
                args.append(prefix + 'extended-checks')
            proc = subprocess.run(args, text=True, capture_output=True, cwd=tmp)
            if invalid:
                self.assertEqual(proc.returncode, 255, proc.stderr)
                self.assertIn('sgdc', proc.stderr.lower())
                return
            self.assertIn(proc.returncode, range(255), proc.stderr)
            return json.loads(Path(tmp, 'out', 'cdc' if combined else '', 'cdc_report.json').read_text())

    @staticmethod
    def data(out):
        return [(r['relationship'], r['category']) for r in out['crossings'] if r['rule'] == 'Ac_cdc01']

    def test_name_cannot_bind_another_input(self):
        for name in ('aclk', 'SRC'):
            for extended in (False, True):
                with self.subTest(name=name, extended=extended):
                    result = self.run_case(TWO, f'create_clock -name {name} -period 10 [get_ports clk_a]',
                                           extended=extended)
                    self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')])

    def divider(self, source='[get_ports clk_fast]', target='u_div/clk_o', ratio='-divide_by 2'):
        return self.run_case(DIV, 'create_clock -name A -period 10 [get_ports clk_fast]\n'
                             f'create_generated_clock -name B -source {source} {ratio} [get_pins {target}]')

    def test_pin_spelling_and_transparent_master(self):
        for pin in ('u_div/clk_o', 'u_div.clk_o', 'top.u_div.clk_o', 'top/u_div/clk_o'):
            for source in ('[get_ports clk_fast]', '[get_pins u_div/clk_i]', '[get_clocks A]'):
                with self.subTest(pin=pin, source=source):
                    result = self.divider(source, pin)
                    self.assertEqual(self.data(result), [('divided', 'CAUTION')])
                    self.assertFalse([c for c in result['crossings'] if c['rule'].startswith('Setup_')])
                    b, = [c for c in result['structural']['clocks'] if c['source'] == 'B']
                    self.assertEqual((b['period_ns'], b['master'], b['flops']), (20, 'A', 1))

    def test_no_invented_master_or_period(self):
        for opts in (dict(source='[get_ports A]'), dict(source='[get_clocks clk_fast]'),
                     dict(ratio='-divide_by 0'), dict(ratio='-edges {1 3 5}')):
            with self.subTest(opts=opts):
                result = self.divider(**opts)
                b, = [c for c in result['structural']['clocks'] if c['source'] == 'B']
                self.assertIsNone(b['period_ns'])
                self.assertTrue(any(c['rule'].startswith('Setup_') for c in result['crossings']))

    def test_declared_master_name_has_priority_over_an_inferred_port(self):
        rtl = DIV.replace('clk_fast, rst_n, d_i', 'clk_fast, clk_other, rst_n, d_i')
        result = self.run_case(rtl, """create_clock -name clk_other -period 10 [get_ports clk_fast]
create_generated_clock -name B -source [get_clocks clk_other] -divide_by 2 [get_pins u_div/clk_o]""")
        b, = [c for c in result['structural']['clocks'] if c['source'] == 'B']
        self.assertEqual(b['period_ns'], 20)

    def test_sgdc_reports_unknown_pins_and_commands(self):
        result = self.run_case(TWO, SGDC.replace('aclk', 'absent') + 'reset -name rst_n', sgdc=True)
        setup = {c['rule']: c for c in result['crossings'] if c['rule'].startswith('Setup_')}
        for rule in ('Setup_port', 'Setup_constraint'):
            self.assertEqual(setup[rule]['source'], 'SGDC')
        self.assertIn("clock 'absent'", setup['Setup_port']['rationale'])
        self.assertNotIn('create_clock', setup['Setup_port']['rationale'])
        self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')])

    def test_indexed_clock_exceptions_apply_to_exact_lanes(self):
        rtl = TWO.replace('clk_a, aclk, d', '[1:0] clk, input logic d').replace(
            'logic s;', 'logic s; wire clk_a=clk[0], aclk=clk[1];')
        clocks = """create_clock -period 10 [get_ports {clk[0]}]
create_generated_clock -divide_by 2 -source [get_clocks {clk[0]}] [get_ports {clk[1]}]
set_false_path -from [get_clocks {clk[0]}] -to [get_clocks {clk[1]}]
set_max_delay 3 -from [get_clocks {clk[0]}] -to [get_clocks {clk[1]}]
"""
        for group in ('-group {clk[0]} -group {clk[1]}',
                      '-group [get_clocks {clk[0]}] -group [get_clocks {clk[1]}]'):
            for extended in (True, False):
                with self.subTest(group=group, extended=extended):
                    out = self.run_case(rtl, clocks + 'set_clock_groups -asynchronous ' + group, extended=extended)
                    self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                    row, = [c for c in out['crossings'] if c['rule'] == 'Ac_cdc01']
                    self.assertTrue(row['sdc_false_path'])
                    self.assertEqual(row['sdc_max_delay_constraint_ns'], 3)
        for bad in ('clk[*]', 'clk[0:1]', 'clk[$i]', 'clk[0] missing'):
            with self.subTest(bad=bad):
                out = self.run_case(rtl, clocks + 'set_clock_groups -asynchronous -group {' + bad +
                                    '} -group {clk[1]}')
                self.assertEqual(self.data(out), [('divided', 'CAUTION')])
                self.assertIn('Setup_constraint', [c['rule'] for c in out['crossings']])

    def test_selector_whitespace_preserves_source_kind(self):
        for selector in ('[get_clocks\tA ]', '[get_ports  {clk_fast} ]', '[get_pins  u_div/clk_i ]'):
            with self.subTest(selector=selector):
                out = self.divider(source=selector)
                self.assertEqual(self.data(out), [('divided', 'CAUTION')])
        self.assertEqual(self.data(self.divider(source='[get_clocks\tclk_fast]')),
                         [('asynchronous', 'VIOLATION')])

    def test_ambiguous_generated_clock_stays_unresolved(self):
        for option in ('-divide_by 2 -divide_by 3', '-multiply_by 2 -multiply_by 3',
                       '-source [get_clocks A] -divide_by 2'):
            with self.subTest(option=option):
                out = self.divider(ratio=option)
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                self.assertIn('Setup_clock', [c['rule'] for c in out['crossings']])

    def test_partial_exceptions_do_not_apply_to_the_whole_pair(self):
        clocks = """create_clock -name A -period 10 [get_ports clk_a]
create_clock -name B -period 20 [get_ports aclk]
"""
        for extra in ('-through [get_pins u/path]', '-from [get_clocks A]', '-setup', '-rise'):
            with self.subTest(extra=extra):
                out = self.run_case(TWO, clocks + f'set_false_path -from [get_clocks A] -to [get_clocks B] {extra}')
                row, = [c for c in out['crossings'] if c['rule'] == 'Ac_cdc01']
                self.assertFalse(row['sdc_false_path'])
                self.assertIn('Setup_false_path', [c['rule'] for c in out['crossings']])
        for flags in ('-asynchronous -physically_exclusive', '-logically_exclusive -asynchronous'):
            out = self.run_case(TWO, clocks + f'set_clock_groups {flags} -group A -group B')
            self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
            self.assertIn('Setup_constraint', [c['rule'] for c in out['crossings']])

    def test_declared_group_and_timing_exceptions_ignore_shadow_names(self):
        rtl = DIV.replace('clk_fast, rst_n, d_i', 'clk_fast, clk_other, rst_n, d_i').replace(
            'logic fast_q;', '''logic fast_q, extra, capture;
    always_ff @(posedge clk_other) extra <= d_i;
    always_ff @(posedge clk_slow) capture <= extra;''')
        clocks = """create_clock -name clk_other -period 10 [get_ports clk_fast]
create_generated_clock -name B -source [get_clocks clk_other] -divide_by 2 [get_pins u_div/clk_o]
set_false_path -from [get_clocks clk_other] -to [get_clocks B]
set_max_delay 4 -from [get_clocks clk_other] -to [get_clocks B]
"""
        for kind, category in [('asynchronous', 'VIOLATION'), ('physically_exclusive', 'CAUTION')]:
            with self.subTest(kind=kind):
                out = self.run_case(rtl, clocks + f'set_clock_groups -{kind} -group clk_other -group B')
                data = {c['source']: c for c in out['crossings'] if c['rule'] == 'Ac_cdc01'}
                src, other = data['top.fast_q'], data['top.extra']
                self.assertEqual((src['relationship'], src['category']), (kind, category))
                self.assertEqual((other['relationship'], other['category']), ('asynchronous', 'VIOLATION'))
                self.assertTrue(src['sdc_false_path'])
                self.assertFalse(other['sdc_false_path'])
                self.assertEqual(src['sdc_max_delay_constraint_ns'], 4)
                self.assertIsNone(other['sdc_max_delay_constraint_ns'])
                self.assertFalse([c for c in out['crossings'] if c['rule'].startswith('Setup_')])
        unused = self.run_case(rtl.replace('q_o <= fast_q', 'q_o <= d_i'), clocks)
        self.assertIn('Setup_false_path', [c['rule'] for c in unused['crossings']])
        self.assertIn('Setup_constraint', [c['rule'] for c in unused['crossings']])

    def test_yaml_and_constraint_clock_share_one_target(self):
        yaml = """clock_sources:
  - name: pll
    outputs:
      - signal: clk_a
        frequency: 100MHz
      - signal: aclk
        frequency: 100MHz
"""
        tagged = SGDC.replace('clk_a ', 'clk_a -tag A ').replace('aclk ', 'aclk -tag B ')
        sdc = """create_clock -name A -period 10 [get_ports top/clk_a]
create_clock -name B -period 10 [get_ports aclk]
"""
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp, 'clocks.yaml')
            for text, sgdc, groups, expected in (
                (tagged, True, '', []),
                (tagged, True, 'async: [[clk_a, aclk]]', [('asynchronous', 'VIOLATION')]),
                (tagged + 'sg_clock_group -group1 A -group2 B', True,
                 'related: [[clk_a, aclk]]', [('asynchronous', 'VIOLATION')]),
                (sdc + 'set_clock_groups -asynchronous -group A -group B', False,
                 'related: [[clk_a, aclk]]', [('asynchronous', 'VIOLATION')]),
                (sdc + 'set_clock_groups -physically_exclusive -group A -group B', False,
                 '', [('physically_exclusive', 'CAUTION')]),
            ):
                with self.subTest(text=text, groups=groups):
                    path.write_text(yaml + ('domain_groups:\n  ' + groups + '\n' if groups else ''))
                    out = self.run_case(TWO, text, sgdc=sgdc, extra=('--clock-yaml', path))
                    self.assertEqual(self.data(out), expected)
                    self.assertEqual(sorted((c['source'], c['flops']) for c in out['structural']['clocks']),
                                     [('A', 1), ('B', 1)])
                    self.assertNotIn('Setup_clock', [c['rule'] for c in out['crossings']])
                    if groups.startswith('related'):
                        self.assertIn('Setup_constraint', [c['rule'] for c in out['crossings']])

    def test_bus_alias_keeps_declared_clocks(self):
        rtl = TWO.replace('clk_a, aclk, d', '[1:0] clk, input logic d').replace(
            'logic s;', 'logic s; wire clk_a=clk[0], aclk=clk[1];')
        sdc = """create_clock -name C0 -period 5 [get_ports {clk[0]}]
create_clock -name C1 -period 12 [get_ports {clk[1]}]
set_clock_groups -physically_exclusive -group {C0} -group {C1}"""
        result = self.run_case(rtl, sdc)
        self.assertEqual(self.data(result), [('physically_exclusive', 'CAUTION')])
        self.assertEqual({c['source']: c['period_ns'] for c in result['structural']['clocks'] if c['flops']},
                         {'C0': 5, 'C1': 12})
        invalid = self.run_case(rtl, sdc.replace('clk[1]', 'clk[7]'))
        self.assertTrue(any(c['rule'] == 'Setup_port' for c in invalid['crossings']))

    def test_shadowed_clock_bus_uses_connected_lane(self):
        rtl = """module ff(input logic [1:0] clk, input logic d, output logic q);
  if (1) begin : g
    always_ff @(posedge clk[0]) q <= d;
  end
endmodule
module top(input logic [1:0] clk, other, input logic d, output logic q);
  logic s;
  always_ff @(posedge clk[0]) s <= d;
  ff u(ACTUAL, s, q);
endmodule"""
        declarations = (('clk[0]', 'M', 10), ('clk[1]', 'I', 12), ('other[0]', 'S', 14))
        for sgdc in (False, True):
            text = '\n'.join(f'clock -name {pin} -domain {tag} -tag {tag} -period {period}' if sgdc else
                             f'create_clock -name {tag} -period {period} [get_ports {{{pin}}}]'
                             for pin, tag, period in declarations)
            for expr, domain in [('clk', 'M'), ('other', 'S'), ('{clk[0], clk[1]}', 'I')]:
                for extended in (False, True):
                    with self.subTest(expr=expr, sgdc=sgdc, extended=extended):
                        result = self.run_case(rtl.replace('ACTUAL', expr), text, sgdc=sgdc, extended=extended)
                        self.assertEqual(self.data(result), [] if domain == 'M' else [('asynchronous', 'VIOLATION')])
                        if domain != 'M':
                            row, = [c for c in result['crossings'] if c['rule'] == 'Ac_cdc01']
                            self.assertEqual((row['source_domain'], row['dest_domain']), ('M', domain))

    def test_vector_copies_preserve_declared_order(self):
        rtl = """module ff(input logic [3:4] bus, input logic d, output logic q);
  always_ff @(posedge bus[4]) q <= d;
endmodule
module top(input logic [7:4] clks, input logic d, output logic q);
  logic s;
  always_ff @(posedge clks[4]) s <= d;
  logic [5:6] copy;
  DRIVER
  ff u(copy, s, q);
endmodule"""
        text = """clock -name clks[4] -domain D -tag A
clock -name clks[5] -domain D -tag B
clock -name clks[6] -domain E -tag C"""
        for driver in ('assign', 'always_comb'):
            for expr, domain in [('clks[5:4]', 'A'), ('clks[6:5]', 'B'), ('clks[7:6]', 'C')]:
                with self.subTest(driver=driver, expr=expr):
                    result = self.run_case(rtl.replace('DRIVER', f'{driver} copy = {expr};'), text, sgdc=True)
                    self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')] if domain == 'C' else [])
                    self.assertEqual({c['source'] for c in result['structural']['clocks'] if c['flops']},
                                     {'A', domain})

    def test_bundle_clock_does_not_depend_on_field_name(self):
        rtl = """typedef struct packed {logic c, spare;} bundle;
module ff(input bundle b, input logic d, output logic q);
  always_ff @(posedge b.c) q <= d;
endmodule
module top(input bundle b, alt, input logic d, output logic q);
  logic s;
  always_ff @(posedge b.c) s <= d;
  ff u(ACTUAL, s, q);
endmodule"""
        for actual in ('b', 'alt'):
            text = 'clock -name b.c -domain D -tag M\nclock -name alt.c -domain E -tag S'
            out = self.run_case(rtl.replace('ACTUAL', actual), text, sgdc=True)
            self.assertEqual(self.data(out), [] if actual == 'b' else [('asynchronous', 'VIOLATION')])
            if actual == 'alt':
                self.assertEqual({c['source'] for c in out['structural']['clocks'] if c['flops']}, {'M', 'S'})

    def test_divider_does_not_override_child_with_same_port_name(self):
        rtl = """module ff(input logic clk, d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module top(input logic clk_in, other, d, output logic q);
  logic s, clk;
  always_ff @(posedge clk_in) clk <= ~clk;
  always_ff @(posedge clk) s <= d;
  ff u(other, s, q);
endmodule"""
        text = """create_clock -name P -period 10 [get_ports clk_in]
create_clock -name S -period 15 [get_ports other]
create_generated_clock -name C -source [get_ports clk_in] -divide_by 2 [get_pins top.clk]"""
        out = self.run_case(rtl, text)
        self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
        row, = [c for c in out['crossings'] if c['rule'] == 'Ac_cdc01']
        self.assertEqual((row['source_domain'], row['dest_domain']), ('C', 'S'))

    def test_divider_pin_spelling_preserves_async_exception(self):
        rtl = """module div(input logic clk_i, d, output logic clk_o, q);
  always_ff @(posedge clk_i) clk_o <= ~clk_o;
  always_ff @(posedge clk_o) q <= d;
endmodule
module top(input logic clk_in, d, output logic q, clk_o);
  logic s;
  always_ff @(posedge clk_in) s <= d;
  div u_div(clk_in, s, clk_o, q);
endmodule"""
        for pin in ('u_div/clk_o', 'u_div.clk_o', 'top/u_div/clk_o', 'top.u_div.clk_o'):
            with self.subTest(pin=pin):
                text = f"""create_clock -name P -period 10 [get_ports clk_in]
create_generated_clock -name C -source [get_ports clk_in] -divide_by 2 [get_pins {pin}]
set_clock_groups -asynchronous -group P -group C"""
                out = self.run_case(rtl, text)
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                self.assertEqual({c['source'] for c in out['structural']['clocks'] if c['flops']}, {'P', 'C'})

    def test_shared_clock_through_bundle_outputs(self):
        rtl = """typedef struct packed {logic clk_x, clk_y;} clocks_t;
module gen(input logic a, b, en, output clocks_t c);
  wire w = en ? a : b;
  assign c.clk_x = w;
  assign c.clk_y = OTHER;
endmodule
module top(input logic clk_a, clk_b, d, en, output logic q);
  clocks_t clocks;
  gen g(clk_a, clk_b, en, clocks);
  logic s;
  always_ff @(posedge clocks.clk_x) s <= d;
  always_ff @(posedge clocks.clk_y) q <= s;
endmodule"""
        for other in ('w', 'b'):
            with self.subTest(other=other):
                out = self.run_case(rtl.replace('OTHER', other), '')
                self.assertEqual(self.data(out), [] if other == 'w' else [('asynchronous', 'VIOLATION')])
                self.assertEqual({c['dest'] for c in out['crossings'] if c['rule'] == 'Ac_cdc05'},
                                 {'top.s', 'top.q'} if other == 'w' else {'top.s'})

    def test_clock_mux_and_gate_tied_to_pass(self):
        for expr in ("clk_a & 1'b1", 'mode ? clk_a : aclk', '1 ? clk_a : aclk', 'clk_a | ~mode'):
            for extended in (False, True):
                with self.subTest(expr=expr, extended=extended):
                    rtl = TWO.replace('logic s;', f"wire mode = 1'b1; wire gated_clk = {expr}; logic s;")
                    rtl = rtl.replace('posedge aclk', 'posedge gated_clk')
                    out = self.run_case(rtl, 'create_clock -period 10 [get_ports clk_a]', extended=extended)
                    self.assertFalse([r for r in out['crossings'] if r['rule'] in ('Ac_cdc01', 'Ac_cdc05')])
                    other = self.run_case(rtl.replace("wire mode = 1'b1;", 'wire mode = d;')
                                          .replace(expr, 'mode ? clk_a : aclk'), '', extended=extended)
                    self.assertIn('Ac_cdc05', [c['rule'] for c in other['crossings']])

    def test_folded_clock_source_at_top(self):
        for name, sdc in (("aclk", ""), ("clk_a", "create_clock -name S -period 10 [get_ports top.clk_a]")):
            with self.subTest(name=name):
                rtl = TWO.replace("logic s;", f"logic s; wire gated_clk = {name} & 1'b1;")
                rtl = rtl.replace("posedge aclk", "posedge gated_clk").replace("posedge clk_a", f"posedge {name}")
                self.assertEqual(self.data(self.run_case(rtl, sdc)), [])

    def test_shared_internal_clock_through_wrappers(self):
        rtl = """module ff(input logic clk_i, d, output logic q);
  always_ff @(posedge clk_i) q <= d;
endmodule
module wrap(input logic clk_i, d, output logic q);
  if (1) begin : g
    ff inner(clk_i, d, q);
  end
endmodule
module top(input logic clk_a, clk_b, en, d, output logic q);
  wire branch = en ? clk_a : clk_b;
  wire copy = branch;
  logic s;
  wrap u(ORIGIN, d, s);
  ff v(branch, s, q);
endmodule"""
        for origin in ('branch', 'copy', 'clk_a'):
            for reverse in (False, True):
                with self.subTest(origin=origin, reverse=reverse):
                    body = rtl.replace('ORIGIN', origin)
                    if reverse:
                        body = body.replace('  ff v(branch, s, q);', '').replace(
                            'logic s;', 'logic s; ff v(branch, s, q);')
                    result = self.run_case(body, '')
                    self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')] if origin == 'clk_a' else [])
                    self.assertIn('Ac_cdc05', [c['rule'] for c in result['crossings']])
        declared = 'create_clock -name separate -period 10 [get_pins u/clk_i]'
        result = self.run_case(rtl.replace('ORIGIN', 'branch'), declared)
        self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')])

    def test_sgdc_scoped_child_pin(self):
        rtl = """module child(input logic clk_i, d, output logic q);
  always_ff @(posedge clk_i) q <= d;
endmodule
module top(input logic clk_a, b, d, output logic q);
  logic s;
  always_ff @(posedge clk_a) s <= d;
  child u(b, s, q);
endmodule"""
        for pin in ('top.u.clk_i', 'u/clk_i'):
            with self.subTest(pin=pin):
                result = self.run_case(rtl, SGDC.replace('aclk', pin), sgdc=True)
                self.assertEqual(self.data(result), [])
                self.assertEqual({c['signal'] for c in result['structural']['clocks'] if c['flops']},
                                 {'clk_a', 'u.clk_i'})

    def test_sgdc_domain_requires_explicit_grouping(self):
        for combined in (True, False):
            for domain in ('D', 'OTHER', ''):
                with self.subTest(combined=combined, domain=domain):
                    text = SGDC.replace('aclk -domain D', 'aclk' + (' -domain ' + domain if domain else ''))
                    result = self.run_case(TWO, text, sgdc=True, combined=combined)
                    self.assertEqual(self.data(result), [] if domain == 'D' else [('asynchronous', 'VIOLATION')])
                    clocks = [c for c in result['structural']['clocks'] if c['flops']]
                    self.assertEqual(len(clocks), 2)
                    self.assertTrue(all(c['origin'] == 'sgdc' and c['period_ns'] == 10 for c in clocks))
                    self.assertEqual(next(c['domain'] for c in clocks if c['signal'] == 'clk_a'), 'D')

    def test_sgdc_boundaries_keep_physical_clocks_but_check_capture_domains(self):
        rtl = TWO.replace('logic s;', 'logic s, t; assign q = s ^ t;').replace('q <= s;', 't <= d;')
        for other, rules in (('D -period 10', []), ('D -period 20', ['Port_input', 'Port_output']),
                             ('OTHER -period 10', ['Port_input', 'Port_output'])):
            with self.subTest(other=other):
                text = SGDC.replace('aclk -domain D -period 10', 'aclk -domain ' + other)
                out = self.run_case(rtl, text, sgdc=True)
                self.assertEqual(sorted(c['rule'] for c in out['crossings'] if c['rule'].startswith('Port_')), rules)
                ports = {p['port']: p['domains'] for p in out['structural']['ports']}
                self.assertEqual(ports['top.d'], ['aclk', 'clk_a'])
                self.assertEqual(ports['top.q'], ['aclk', 'clk_a'])

    def test_sgdc_related_edges_and_periods_remain_visible(self):
        text = 'clock -name "clk_a" -domain D -period 10 -edge {"0" "5"}\n'
        for period, edges, expected in ((10, '0 5', []), (20, '0 10', [('same_source', 'CAUTION')]),
                                        (10, '2 7', [('same_source', 'CAUTION')])):
            with self.subTest(period=period, edges=edges):
                other = f'clock -name aclk -domain D -period {period} -edge {{{edges}}}'
                out = self.run_case(TWO, text + other, sgdc=True)
                self.assertEqual(self.data(out), expected)
                if period == 20:
                    self.assertIn('Ac_cdc08', out['crossings'][0]['recommendation'])
        other = SGDC.replace('aclk -domain D -period 10', 'aclk -domain D -period 15')
        self.assertEqual(self.data(self.run_case(TWO, other, sgdc=True)), [('same_source', 'CAUTION')])
        falling = TWO.replace('posedge aclk', 'negedge aclk')
        self.assertEqual(self.data(self.run_case(falling, SGDC, sgdc=True)), [('same_source', 'CAUTION')])

    def test_sgdc_async_tag_pair_overrides_domain(self):
        clocks = SGDC.replace('clk_a ', 'clk_a -tag T1 ').replace('aclk ', 'aclk -tag T2 ')
        for group in ('-group1 T1 -group2 T2', '-asynchronous -group2 {T1} -group1 T2'):
            with self.subTest(group=group):
                out = self.run_case(TWO, 'sg_clock_group ' + group + '\n' + clocks, sgdc=True)
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                self.assertEqual({c['source']: c['signal'] for c in out['structural']['clocks'] if c['flops']},
                                 {'T1': 'clk_a', 'T2': 'aclk'})
        self.assertEqual(self.data(self.run_case(TWO, clocks, sgdc=True)), [])
        for group in ('-group1 T1 -group2 T1', '-group1 T1 -group2 T3', '-group1 T1',
                      '-group1 T2 -group1 T1', '-group1 T1 -group2 {T2 T1}'):
            self.run_case(TWO, clocks + 'sg_clock_group ' + group, sgdc=True, invalid=True)
        self.run_case(TWO, clocks.replace('T1', 'T2'), sgdc=True, invalid=True)

    def test_sgdc_tag_group_affects_only_the_named_pairs(self):
        rtl = """module top(input logic clk_a, aclk, clk_c, d, output logic q);
 logic s, t, u;
 always_ff @(posedge clk_a) s <= d;
 always_ff @(posedge aclk) t <= d;
 always_ff @(posedge clk_c) u <= d;
 assign q = s ^ t ^ u;
endmodule"""
        clocks = SGDC.replace('clk_a ', 'clk_a -tag T1 ').replace('aclk ', 'aclk -tag T2 ')
        clocks += 'clock -name clk_c -domain D -period 10 -tag T3\n'
        for group in ('-group1 {T1 T2} -group2 T3', '-group1 T1 -group2 T2',
                      '-group1 T1 -group2 T3', '-group1 T2 -group2 T3'):
            out = self.run_case(rtl, clocks + 'sg_clock_group ' + group, sgdc=True)
            self.assertEqual(sorted(c['rule'] for c in out['crossings']), ['Port_input', 'Port_output'])
        chain = rtl.replace('t <= d;', 't <= s;').replace('u <= d;', 'u <= t;')
        out = self.run_case(chain, clocks + 'sg_clock_group -group1 T1 -group2 T2', sgdc=True)
        self.assertEqual([(c['source'], c['dest']) for c in out['crossings'] if c['rule'] == 'Ac_cdc01'],
                         [('top.s', 'top.t')])

    def test_sgdc_rejects_bad_declarations(self):
        for text in ('', 'current_design other\nclock -name clk_a', 'clock -name aclk -period 0',
                     'clock -name aclk -domain', 'clock -name clk*', SGDC + 'clock -name top.aclk',
                     'clock -name clk_a -period 10 -edge {2 11}', 'clock -name aclk -edge {5 2}'):
            with self.subTest(text=text):
                self.run_case(TWO, text, sgdc=True, invalid=True)
        self.run_case(TWO, SGDC, sgdc=True, invalid=True, extra=('--sdc', 'constraints'))


if __name__ == '__main__':
    unittest.main()
