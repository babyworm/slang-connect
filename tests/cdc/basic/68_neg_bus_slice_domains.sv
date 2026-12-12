// Negative for bit slices: bit 0 of a net comes from a clk_a flop, bit 1
// from a clk_b flop, and every clk_b reader reads only bit 1 (or only the
// clk_b member of a packed struct). Each reader is fed by the drivers of the
// bits it reads, so nothing crosses:
//   * u_rd_child, q_child: child outputs on the two bits of `bus`;
//   * u_rd_assign, q_assign: assigns to the two bits of `abus`;
//   * u_rd_concat: an LHS concatenation `{cat[1], cat[0]} = {b_q, a_q}`;
//   * u_rd_member, q_member: child outputs on the two members of `pair`;
//   * q_whole, q_comb, q_decl: an assign, an always_comb write and a net
//     declaration assignment of a whole net, `{b_q, a_q}`, read in the module.
// The walk through the instance hierarchy used to merge the drivers of every
// bit of a net, and the module's own assigns gave a reader of some bits every
// operand: 7 false Ac_cdc01 VIOLATIONs from the clk_a flops (the member and
// net declaration readers were not resolved at all). Before the walk existed,
// q_whole and q_comb were 2 false Ac_cdc02 CAUTIONs.
// Expected: 0 crossings, exit 0.

typedef struct packed {
    logic hi;
    logic lo;
} slice_pair_t;

module slice_reg (
    input  logic i_clk,
    input  logic i_d,
    output logic o_q
);
    always_ff @(posedge i_clk) o_q <= i_d;
endmodule

module bus_slice_domains (
    input  logic clk_a,
    input  logic clk_b,
    input  logic da,
    input  logic db,
    output logic q_child,
    output logic q_assign,
    output logic q_member,
    output logic q_whole,
    output logic q_comb,
    output logic q_decl,
    output logic p_child,
    output logic p_assign,
    output logic p_concat,
    output logic p_member
);
    logic [1:0] bus, abus, cat;
    slice_pair_t pair;
    logic a_q, b_q;

    always_ff @(posedge clk_a) a_q <= da;
    always_ff @(posedge clk_b) b_q <= db;

    slice_reg u_bus_a (.i_clk(clk_a), .i_d(da), .o_q(bus[0]));
    slice_reg u_bus_b (.i_clk(clk_b), .i_d(db), .o_q(bus[1]));
    always_ff @(posedge clk_b) q_child <= bus[1];
    slice_reg u_rd_child (.i_clk(clk_b), .i_d(bus[1]), .o_q(p_child));

    assign abus[0] = a_q;
    assign abus[1] = b_q;
    always_ff @(posedge clk_b) q_assign <= abus[1];
    slice_reg u_rd_assign (.i_clk(clk_b), .i_d(abus[1]), .o_q(p_assign));

    assign {cat[1], cat[0]} = {b_q, a_q};
    slice_reg u_rd_concat (.i_clk(clk_b), .i_d(cat[1]), .o_q(p_concat));

    slice_reg u_pair_hi (.i_clk(clk_a), .i_d(da), .o_q(pair.hi));
    slice_reg u_pair_lo (.i_clk(clk_b), .i_d(db), .o_q(pair.lo));
    always_ff @(posedge clk_b) q_member <= pair.lo;
    slice_reg u_rd_member (.i_clk(clk_b), .i_d(pair.lo), .o_q(p_member));

    logic [1:0] whole, comb;
    wire  [1:0] decl = {b_q, a_q};
    assign whole = {b_q, a_q};
    always_comb comb = {b_q, a_q};
    always_ff @(posedge clk_b) q_whole <= whole[1];
    always_ff @(posedge clk_b) q_comb <= comb[1];
    always_ff @(posedge clk_b) q_decl <= decl[1];
endmodule
