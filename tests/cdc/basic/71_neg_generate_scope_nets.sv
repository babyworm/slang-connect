// Negative for generate scopes: two generate blocks each declare their own
// net `t`. g0's t comes from a clk_a flop and nothing in clk_b reads it;
// g1's t comes from a clk_b flop and g1's clk_b flop reads it. The two are
// two nets, so nothing crosses.
// The walk through the instance hierarchy used to key nets by name: g1.r
// crossed from the clk_a flop behind g0.t (a false Ac_cdc01 VIOLATION).
// Expected: 0 crossings, exit 0.

module generate_scope_nets (
    input  logic clk_a,
    input  logic clk_b,
    input  logic da,
    input  logic db,
    output logic q,
    output logic p
);
    logic a_q, b_q;
    always_ff @(posedge clk_a) a_q <= da;
    always_ff @(posedge clk_b) b_q <= db;

    if (1) begin : g0
        logic t;
        assign t = a_q;
    end

    if (1) begin : g1
        logic t, r;
        assign t = b_q;
        always_ff @(posedge clk_b) r <= t;
    end

    assign q = g1.r;
    assign p = g0.t;
endmodule
