// --extended-checks folds the gate's enable to a constant level when it can.
// Here the enable is a system function's value: evaluating it at the design
// root crashed svlens (no scope to bind it in).
module time_gated_clock (
    input  logic clk_b,
    input  logic d,
    output logic q
);
    logic x, gclk;
    assign x = 1'($time);
    assign gclk = clk_b & x;
    always_ff @(posedge gclk) q <= d;
endmodule
