// A clock picked by a parameter is chosen at elaboration time: there is no
// runtime mux and nothing can glitch, so Ac_cdc05 must stay quiet both for a
// selector inside a submodule and for one in the flop's own module.

module param_clk_sel #(parameter bit USE_B = 1'b0) (input logic clk_a, clk_b, output logic clk_o);
  assign clk_o = USE_B ? clk_b : clk_a;
endmodule

module param_clock_select_child (input logic clk_a, clk_b, d, output logic q);
  logic clk_m;
  param_clk_sel #(.USE_B(1'b0)) u_sel (.clk_a(clk_a), .clk_b(clk_b), .clk_o(clk_m));
  always_ff @(posedge clk_m) q <= d;
endmodule

module param_clock_select_local #(parameter bit USE_B = 1'b0) (input logic clk_a, clk_b, d, output logic q);
  logic clk_m;
  assign clk_m = USE_B ? clk_b : clk_a;
  always_ff @(posedge clk_m) q <= d;
endmodule
