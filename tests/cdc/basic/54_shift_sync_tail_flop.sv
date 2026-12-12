// A pulp-style shift-register synchronizer (common_cells sync.sv, 3 stages)
// whose output feeds a 1-bit flop. The flops in series are reg_q[0],
// reg_q[1], reg_q[2] and out_q: four stages, n_ff with sync_stages 4.
// The shift register's width is its stage count, not a bus width, so the
// 1-bit flop reading reg_q[2] is one more stage (it was dropped, giving
// three_ff/3, and --sync-stages 4 failed a 4-flop synchronizer).
// Expected: 1 crossing, INFO n_ff, sync_stages 4.

module shift_sync_tail_core #(
    parameter int STAGES = 3
) (
    input  logic clk_i,
    input  logic rst_ni,
    input  logic serial_i,
    output logic serial_o
);
    logic [STAGES-1:0] reg_q;
    always_ff @(posedge clk_i, negedge rst_ni) begin
        if (!rst_ni) reg_q <= '0;
        else         reg_q <= {reg_q[STAGES-2:0], serial_i};
    end
    assign serial_o = reg_q[STAGES-1];
endmodule

module shift_sync_tail_flop (
    input  logic clk_a,
    input  logic clk_b,
    input  logic rst_n,
    input  logic d,
    output logic q
);
    logic a_q, s, out_q;
    always_ff @(posedge clk_a or negedge rst_n) begin
        if (!rst_n) a_q <= 1'b0;
        else        a_q <= d;
    end
    shift_sync_tail_core #(.STAGES(3)) u_sync (
        .clk_i(clk_b), .rst_ni(rst_n), .serial_i(a_q), .serial_o(s)
    );
    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) out_q <= 1'b0;
        else        out_q <= s;
    end
    assign q = out_q;
endmodule
