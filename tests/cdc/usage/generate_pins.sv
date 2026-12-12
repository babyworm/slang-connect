// SDC pins inside generate-for entries: g_cg[0]/u_cg/clk_o (or the
// g_cg[0].u_cg/clk_o form) names a real pin. Used only for the SDC target
// check, so the design has no flops.

module generate_pins_cell (input logic clk_i, output logic clk_o);
  assign clk_o = clk_i;
endmodule

module generate_pins_top (input logic clk_a, clk_b, output logic [1:0] gclk);
  for (genvar i = 0; i < 2; i++) begin : g_cg
    generate_pins_cell u_cg (.clk_i(i == 0 ? clk_a : clk_b), .clk_o(gclk[i]));
  end
endmodule
