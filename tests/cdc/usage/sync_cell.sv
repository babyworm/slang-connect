// Usage regression (cdc-01): the destination flop sits inside an opaque,
// user-registered synchronizer cell (single visible flop, so no structural
// 2-FF pattern). Without --sync-cell my_sync_cell the crossing is a
// VIOLATION; with it (or cdc-config sync_cells) it is INFO / sync_cell.

module my_sync_cell (
    input  logic clk_i,
    input  logic d_i,
    output logic q_o
);
    always_ff @(posedge clk_i) q_o <= d_i;
endmodule

module sync_cell_top (
    input  logic clk_a,
    input  logic clk_b,
    input  logic d,
    output logic s
);
    logic q_a;
    always_ff @(posedge clk_a) q_a <= d;
    my_sync_cell u_sync (.clk_i(clk_b), .d_i(q_a), .q_o(s));
endmodule
