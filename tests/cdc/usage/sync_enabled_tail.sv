// sync -> pipeline -> enabled register: the enabled register holds its value
// on some clocks, so it is not a synchronizer stage. Three counted stages
// (three_ff), all asserted (cdc_<id>_3ff).

module stage_count_enabled_tail (input logic clk_a, clk_b, en, d);
  logic a_q, s1, s2, p1, p2;
  always_ff @(posedge clk_a) a_q <= d;
  always_ff @(posedge clk_b) begin s1 <= a_q; s2 <= s1; p1 <= s2; end
  always_ff @(posedge clk_b) if (en) p2 <= p1;
endmodule
