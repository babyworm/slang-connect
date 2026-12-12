// Each bit of a clk_a bus is synchronized on its own into clk_b: u_s0 takes
// bus[0] (from u_a0), u_s1 takes bus[1] (from u_a1). Each synchronizer is
// fed by the flop driving the bit it reads: 2 crossings, two_ff/2, the
// Ac_cdc03 CAUTION of two bits crossing between the same two domains.
// The walk through the instance hierarchy used to merge the drivers of both
// bits: 4 crossings, each synchronizer from both flops (0 before the walk).
// Expected: 2 crossings, CAUTION two_ff, sync_stages 2.

module slice_sync_reg (
    input  logic i_clk,
    input  logic i_d,
    output logic o_q
);
    always_ff @(posedge i_clk) o_q <= i_d;
endmodule

module slice_sync_2ff (
    input  logic i_clk,
    input  logic i_d,
    output logic o_q
);
    logic s1;
    always_ff @(posedge i_clk) begin
        s1  <= i_d;
        o_q <= s1;
    end
endmodule

module bus_slice_sync (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic       da0,
    input  logic       da1,
    output logic [1:0] q
);
    logic [1:0] bus;
    slice_sync_reg u_a0 (.i_clk(clk_a), .i_d(da0), .o_q(bus[0]));
    slice_sync_reg u_a1 (.i_clk(clk_a), .i_d(da1), .o_q(bus[1]));
    slice_sync_2ff u_s0 (.i_clk(clk_b), .i_d(bus[0]), .o_q(q[0]));
    slice_sync_2ff u_s1 (.i_clk(clk_b), .i_d(bus[1]), .o_q(q[1]));
endmodule
