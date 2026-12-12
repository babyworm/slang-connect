// A 2-FF synchronizer in clk_b whose input port is connected to the XOR of
// two clk_a flops (.i_bit(a_q ^ b_q)). The crossing used to be missed
// entirely (0 crossings) because the port connection is an expression; it
// is a synchronized crossing with logic before the synchronizer: an
// Ac_cdc02 CAUTION per clk_a operand.
// Expected: 2 crossings, both CAUTION two_ff with 2 stages, exit 0.

module xor_sync_src (
    input  logic i_clk,
    input  logic i_a,
    input  logic i_b,
    output logic o_a,
    output logic o_b
);
    always_ff @(posedge i_clk) begin
        o_a <= i_a;
        o_b <= i_b;
    end
endmodule

module xor_sync_2ff (
    input  logic i_clk,
    input  logic i_bit,
    output logic o_bit
);
    logic s1, s2;
    always_ff @(posedge i_clk) begin
        s1 <= i_bit;
        s2 <= s1;
    end
    assign o_bit = s2;
endmodule

module xor_port_expr_sync (
    input  logic clk_a,
    input  logic clk_b,
    input  logic a,
    input  logic b,
    output logic q
);
    logic a_q, b_q;
    xor_sync_src u_src  (.i_clk(clk_a), .i_a(a), .i_b(b), .o_a(a_q), .o_b(b_q));
    xor_sync_2ff u_sync (.i_clk(clk_b), .i_bit(a_q ^ b_q), .o_bit(q));
endmodule
