// --trace fan-out follows an instance output only when it can depend on the
// input the trace reached (B N3). Each block below has one output that
// depends on i_a and one that does not.
module tpd_src(output logic o_a, output logic o_c);
  assign o_a = 1'b1;
  assign o_c = 1'b0;
endmodule

// The repro: o_b2 = i_b does not depend on i_a.
module tpd_mid(input logic i_a, input logic i_b, output logic o_b1, output logic o_b2);
  assign o_b1 = i_a;
  assign o_b2 = i_b;
endmodule

// A registered output still depends on its D input; an always_comb one
// depends only on what it reads.
module tpd_reg(input logic clk, input logic i_a, input logic i_b, output logic o_b1, output logic o_b2);
  always_ff @(posedge clk) o_b1 <= i_a;
  always_comb begin
    o_b2 = 1'b0;
    if (i_b) o_b2 = 1'b1;
  end
endmodule

// Dependence passes through a child instance and a for-loop temporary.
module tpd_inner(input logic [1:0] i_x, output logic o_y);
  always_comb begin
    o_y = 1'b0;
    for (int k = 0; k < 2; k++) o_y = o_y ^ i_x[k];
  end
endmodule
module tpd_wrap(input logic i_a, input logic i_b, output logic o_a, output logic o_b);
  tpd_inner u_in(.i_x({i_a, i_a}), .o_y(o_a));
  assign o_b = i_b;
endmodule

// A wrapper passes each child output's own input set through.
module tpd_wmid(input logic i_a, input logic i_b, output logic o_1, output logic o_2);
  tpd_mid u_mid(.i_a(i_a), .i_b(i_b), .o_b1(o_1), .o_b2(o_2));
endmodule

// A gate primitive is not modeled, so every output stays unknown.
module tpd_prim(input logic i_a, input logic i_b, output logic o_a, output logic o_b);
  and g1(o_a, i_a, i_a);
  assign o_b = i_b;
endmodule

// A child's inout may drive the net too, so o_a is unknown.
module tpd_io(input logic i_a, inout wire io_x);
  assign io_x = i_a ? 1'bz : 1'b0;
endmodule
module tpd_iow(input logic i_a, input logic i_b, output logic o_a);
  wire n;
  assign n = i_b;
  tpd_io u_io(.i_a(i_a), .io_x(n));
  assign o_a = n;
endmodule

// o_a depends on i_a through the module's own inout (a pad-cell loopback).
module tpd_iox(input logic i_a, inout wire io_x, output logic o_a);
  assign io_x = i_a;
  assign o_a = ~io_x;
endmodule

module tpd_sink(input logic i_x);
endmodule

module trace_port_deps(input logic clk, input logic i_b);
  logic a, c, m1, m2, r1, r2, w1, w2, p1, p2, iw, ix, v1, v2;
  tpd_src  u_src (.o_a(a), .o_c(c));
  tpd_mid  u_mid (.i_a(a), .i_b(i_b), .o_b1(m1), .o_b2(m2));
  tpd_reg  u_reg (.clk(clk), .i_a(a), .i_b(c), .o_b1(r1), .o_b2(r2));
  tpd_wrap u_wrap(.i_a(a), .i_b(c), .o_a(w1), .o_b(w2));
  tpd_prim u_prim(.i_a(a), .i_b(c), .o_a(p1), .o_b(p2));
  tpd_iow  u_iow (.i_a(a), .i_b(c), .o_a(iw));
  tpd_iox  u_iox (.i_a(a), .io_x(), .o_a(ix));
  tpd_wmid u_wmid(.i_a(a), .i_b(c), .o_1(v1), .o_2(v2));
  tpd_sink u_m1(.i_x(m1));
  tpd_sink u_m2(.i_x(m2));
  tpd_sink u_r1(.i_x(r1));
  tpd_sink u_r2(.i_x(r2));
  tpd_sink u_w1(.i_x(w1));
  tpd_sink u_w2(.i_x(w2));
  tpd_sink u_p1(.i_x(p1));
  tpd_sink u_p2(.i_x(p2));
  tpd_sink u_ix(.i_x(ix));
endmodule
