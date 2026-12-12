// Negative: a functional register after a 2-FF synchronizer is not a third
// stage. data_q captures the synchronized bit only when load is high and
// holds it otherwise (an enable is a mux in front of its D input).
// Expected: 1 crossing, INFO two_ff, sync_stages 2 (was three_ff with 3).

module neg_enabled_reg_after_sync (
    input  logic clk_a,
    input  logic clk_b,
    input  logic load,
    input  logic d,
    output logic q
);
    logic a_q, s1, s2, data_q;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b) begin
        s1 <= a_q;
        s2 <= s1;
    end
    always_ff @(posedge clk_b) begin
        if (load) data_q <= s2;
    end
    assign q = data_q;
endmodule
