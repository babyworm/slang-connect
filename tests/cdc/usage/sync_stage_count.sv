// --sync-stages counts the real chain length: a 4-FF chain has 4 stages, and
// a pulp-style shift-register synchronizer (reg_q <= {reg_q[N-2:0], d}) has
// as many stages as its register is wide.

module stage_count_four_ff (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q, s1, s2, s3, s4;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) begin s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; s4 <= 1'b0; end
    else begin s1 <= a_q; s2 <= s1; s3 <= s2; s4 <= s3; end
  assign q = s4;
endmodule

module stage_count_shift_sync #(parameter int STAGES = 3) (
    input logic clk_i, rst_ni, serial_i, output logic serial_o);
  logic [STAGES-1:0] reg_q;
  always_ff @(posedge clk_i, negedge rst_ni)
    if (!rst_ni) reg_q <= '0;
    else         reg_q <= {reg_q[STAGES-2:0], serial_i};
  assign serial_o = reg_q[STAGES-1];
endmodule

module stage_count_shift3 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  stage_count_shift_sync #(.STAGES(3)) u_s (.clk_i(clk_b), .rst_ni(rst_n), .serial_i(a_q), .serial_o(q));
endmodule

module stage_count_shift4 (input logic clk_a, clk_b, rst_n, d, output logic q);
  logic a_q;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  stage_count_shift_sync #(.STAGES(4)) u_s (.clk_i(clk_b), .rst_ni(rst_n), .serial_i(a_q), .serial_o(q));
endmodule
