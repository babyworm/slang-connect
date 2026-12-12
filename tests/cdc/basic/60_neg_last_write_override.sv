// Negative for the stage count (pairs with 04_three_ff_sync): the last write
// wins. The third flop copies s2 and then a later write in the same block
// ties bit 0 to a constant, so bit 0 never follows s2 and s3 is not a pure
// capture of the previous stage. The chain is the two flops before it
// (two_ff, sync_stages 2), and no assertion claims `s3 == $past(s2)`, which
// fails whenever s2[0] is 1. It used to count three_ff/3 and assert that.
// The 2-bit data path is an Ac_cdc04 wide-bus CAUTION.
// Expected: 1 crossing, CAUTION two_ff, sync_stages 2, SVA id cdc_CAUTION_1_2ff.

module last_write_override (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic [1:0] d,
    output logic [1:0] q
);
    logic [1:0] a_q, s1, s2, s3;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b) begin
        s1    <= a_q;
        s2    <= s1;
        s3    <= s2;
        s3[0] <= 1'b0;
    end
    assign q = s3;
endmodule
