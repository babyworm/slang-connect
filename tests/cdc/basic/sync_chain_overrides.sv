// Stage-transfer assertions on flop chains with overrides and synchronous
// resets (test_cdc_runner.cpp, one --top per module).

// The second stage copies s1 and a later write ties bit 0 off: no assertion
// may claim s2 == $past(s1).
module override_second (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic [1:0] d,
    output logic [1:0] q
);
    logic [1:0] a_q, s1, s2;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b) begin
        s1    <= a_q;
        s2    <= s1;
        s2[0] <= 1'b0;
    end
    assign q = s2;
endmodule

// The last write clears s3 only when clr is set: a synchronous clear.
module override_clear (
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
        s3 <= s2;
        if (clr) s3 <= 1'b0;
    end
    assign q = s3;
endmodule

// An asynchronous reset and an active-low synchronous reset on one chain.
module async_and_sync_reset (
    input  logic clk_a,
    input  logic clk_b,
    input  logic rst_n,
    input  logic srst_n,
    input  logic d,
    output logic q
);
    logic a_q, s1, s2, s3;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) begin
            s1 <= 1'b0;
            s2 <= 1'b0;
            s3 <= 1'b0;
        end else if (!srst_n) begin
            s1 <= 1'b0;
            s2 <= 1'b0;
            s3 <= 1'b0;
        end else begin
            s1 <= a_q;
            s2 <= s1;
            s3 <= s2;
        end
    end
    assign q = s3;
endmodule
