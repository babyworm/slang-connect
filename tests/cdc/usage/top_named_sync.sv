// A block-level run whose top module shares a built-in sync-cell name
// ('sync') is the design under review, not a trusted synchronizer: its
// unsynchronized capture stays a VIOLATION.

module sync (input logic clk_a, clk_b, d, output logic q);
  logic a_q;
  always_ff @(posedge clk_a) a_q <= d;
  always_ff @(posedge clk_b) q <= a_q;
endmodule
