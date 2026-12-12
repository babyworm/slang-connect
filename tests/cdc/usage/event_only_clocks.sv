// Two clocks not named like clocks (aclk, pclk): svlens finds them only on
// the flops' event controls, after the clock tree is built.
module event_only_clocks(input logic aclk, pclk, d, output logic q);
    logic a_q;
    always_ff @(posedge aclk) a_q <= d;
    always_ff @(posedge pclk) q <= a_q;
endmodule
