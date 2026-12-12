// n_ff stage-transfer assertion: a 3-FF synchronizer, a pipeline flop and an
// enabled register. The enable on p2 ends the chain, so svlens counts four
// stages (sync_type n_ff, sync_stages 4) and asserts the transfer over
// s1 -> s2 -> s3 -> p1 (cdc_<id>_4ff). SVLENS_NFF_SVA_MUTATE breaks the
// s2 -> s3 transfer.

module nff_sva_top (
    input logic clk_a,
    input logic clk_b,
    input logic rst_n,
    input logic data_in,
    input logic en
);

    logic q_a;
    logic s1, s2, s3, p1, p2;

    always_ff @(posedge clk_a or negedge rst_n) begin
        if (!rst_n)
            q_a <= 1'b0;
        else
            q_a <= data_in;
    end

    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) begin
            s1 <= 1'b0;
            s2 <= 1'b0;
            s3 <= 1'b0;
            p1 <= 1'b0;
        end else begin
            s1 <= q_a;
            s2 <= s1;
`ifdef SVLENS_NFF_SVA_MUTATE
            s3 <= ~s2;
`else
            s3 <= s2;
`endif
            p1 <= s3;
        end
    end

    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n)
            p2 <= 1'b0;
        else if (en)
            p2 <= p1;
    end

endmodule
