// Stage-transfer assertion of a 3-FF chain written in one block with a
// shared synchronous reset. Every stage is reset to a constant or copies its
// prior stage, so the chain counts 3 stages (three_ff, sync_stages 3). The
// assertion checks every stage on the clock edges where the synchronous
// reset is inactive (`!srst |=> ...`, sampled like the RTL's `if (srst)`).
// It used to have no assertion at all (sva_assertion_id null): the stage
// walk stopped at the first stage's reset guard.
// Expected: 1 crossing, INFO three_ff, sync_stages 3, SVA id cdc_INFO_1_3ff.
// SVLENS_SRST_SVA_MUTATE breaks the s2 -> s3 transfer (shared_sync_reset_sva_tb).

module shared_sync_reset_sva (
    input  logic clk_a,
    input  logic clk_b,
    input  logic srst,
    input  logic data_in,
    output logic q
);
    logic a_q, s1, s2, s3;
    always_ff @(posedge clk_a) a_q <= data_in;
    always_ff @(posedge clk_b) begin
        if (srst) begin
            s1 <= 1'b0;
            s2 <= 1'b0;
            s3 <= 1'b0;
        end else begin
            s1 <= a_q;
            s2 <= s1;
`ifdef SVLENS_SRST_SVA_MUTATE
            s3 <= ~s2;
`else
            s3 <= s2;
`endif
        end
    end
    assign q = s3;
endmodule
