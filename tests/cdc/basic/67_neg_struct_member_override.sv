// Negative for the stage count (pairs with 60_neg_last_write_override): a
// write to a packed struct member after the copy overrides the member's
// bits, as a bit select does. The third flop copies s2 and then ties member
// `a` to a constant, so `a` never follows s2 and s3 is not a pure capture of
// the previous stage. The chain is the two flops before it (two_ff,
// sync_stages 2), and no assertion claims `s3 == $past(s2)`. It used to
// count three_ff/3 and assert that. The 2-bit data path is an Ac_cdc04
// wide-bus CAUTION.
// Expected: 1 crossing, CAUTION two_ff, sync_stages 2, SVA id cdc_CAUTION_1_2ff.

typedef struct packed {
    logic a;
    logic b;
} override_pair_t;

module struct_member_override (
    input  logic           clk_a,
    input  logic           clk_b,
    input  override_pair_t d,
    output override_pair_t q
);
    override_pair_t a_q, s1, s2, s3;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b) begin
        s1   <= a_q;
        s2   <= s1;
        s3   <= s2;
        s3.a <= 1'b0;
    end
    assign q = s3;
endmodule
