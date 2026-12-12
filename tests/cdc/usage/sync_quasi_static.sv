// A quasi-static source (cfg_*) adds an Ac_cdc12 hint that repeats its 4-FF
// chain: n_ff with sync_stages 4 and its own stage-transfer assertion.

module stage_count_quasi_static (input logic clk_a, clk_b, d);
  logic cfg_mode_q, s1, s2, s3, s4;
  always_ff @(posedge clk_a) cfg_mode_q <= d;
  always_ff @(posedge clk_b) begin s1 <= cfg_mode_q; s2 <= s1; s3 <= s2; s4 <= s3; end
endmodule
