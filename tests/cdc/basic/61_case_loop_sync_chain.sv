// Stage count through case statements and loops. After a 2-FF chain, s3 is
// written in a case statement whose items clear it or copy s2 (with a
// default), and s4 copies s3 bit by bit in a for loop with constant bounds.
// Both are pure captures, so the chain counts 4 stages (n_ff,
// sync_stages 4). The case item that selects the copy is not a 1-bit
// signal, so the assertion checks stages 1-2 and says so. These flops used
// to be invisible: case and loop bodies were not walked, so the chain was
// two_ff. The 2-bit data path is an Ac_cdc04 wide-bus CAUTION.
// Expected: 1 crossing, CAUTION n_ff, sync_stages 4, SVA id cdc_CAUTION_1_4ff.

module case_loop_sync_chain (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic [1:0] mode,
    input  logic [1:0] d,
    output logic [1:0] q
);
    logic [1:0] a_q, s1, s2, s3, s4;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b) begin
        s1 <= a_q;
        s2 <= s1;
    end
    always_ff @(posedge clk_b) begin
        case (mode)
            2'd0:    s3 <= '0;
            default: s3 <= s2;
        endcase
    end
    always_ff @(posedge clk_b) begin
        for (int i = 0; i < 2; i++)
            s4[i] <= s3[i];
    end
    assign q = s4;
endmodule
