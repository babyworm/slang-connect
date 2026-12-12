// Stage-transfer assertion of a chain whose last stage has a synchronous
// clear. A 2-FF chain is followed by a third stage that a clear sets to a
// constant. A clear does not stop the chain, so it counts 3 stages
// (three_ff, sync_stages 3). The clear is one 1-bit signal, so the
// assertion states it: every stage is checked on the clock edges where the
// clear is inactive (`!clr |=> ...`). It used to check stages 1-2 only.
// Its id names the chain's sync_stages (cdc_INFO_1_3ff).
// Expected: 1 crossing, INFO three_ff, sync_stages 3, SVA id cdc_INFO_1_3ff.
// SVLENS_CLEAR_SVA_MUTATE breaks the s2 -> s3 transfer (sync_clear_tail_sva_tb).

module sync_clear_tail_sva (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clr,
    input  logic d,
    output logic q
);
    logic a_q, s1, s2, s3;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b) begin
        s1 <= a_q;
        s2 <= s1;
    end
    always_ff @(posedge clk_b) begin
        if (clr) s3 <= 1'b0;
`ifdef SVLENS_CLEAR_SVA_MUTATE
        else     s3 <= ~s2;
`else
        else     s3 <= s2;
`endif
    end
    assign q = s3;
endmodule
