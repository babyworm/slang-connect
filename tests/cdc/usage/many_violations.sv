// 300 independent unsynchronized crossings: the findings exit code saturates
// at 254 so it never collides with 255 (tool error).

module many_violations (input logic clk_a, clk_b, input logic [299:0] d, output logic [299:0] q);
  for (genvar i = 0; i < 300; i++) begin : g
    logic a, b;
    always_ff @(posedge clk_a) a <= d[i];
    always_ff @(posedge clk_b) b <= a;
    assign q[i] = b;
  end
endmodule
