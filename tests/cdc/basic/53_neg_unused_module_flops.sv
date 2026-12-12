// Negative: only the hierarchy under --top is analyzed. The file also holds
// a module nothing instantiates, with an unsynchronized crossing of its own
// and a clock port of its own. slang elaborates it as a placeholder instance;
// its flops used to appear as '.a_q -> .b_q' (a VIOLATION) and turned the
// real 2-FF synchronizer into an Ac_cdc03 reconvergence CAUTION.
// Expected (--top unused_module_flops): 1 crossing, INFO two_ff, exit 0.

module unused_module_flops (
    input  logic clk_a,
    input  logic clk_b,
    input  logic d,
    output logic q
);
    logic a_q, s1, s2;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b) begin
        s1 <= a_q;
        s2 <= s1;
    end
    assign q = s2;
endmodule

module unused_module_flops_spare (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clk_x,
    input  logic d,
    output logic q
);
    logic a_q, b_q, x_q;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b) b_q <= a_q;
    always_ff @(posedge clk_x) x_q <= b_q;
    assign q = x_q;
endmodule
