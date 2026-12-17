// clk_b flops capture clk_a flops through functions that read them in their
// body, not through an argument; the crossing used to be missed:
//   * q_fn:   `return a_fn;`
//   * q_nest: through a nested call, `return !rd_inner();`
//   * q_comb: an always_comb drives the net the flop captures
//   * q_init: a local's declaration initializer, `logic t = a_init;`
//   * q_bit:  a constant select keeps its bits: the function reads
//     bus[0] (clk_a); bus[1] (clk_b) is no source
//   * q_shadow: rd_shadow reads this module's a_shadow (clk_a) and is called
//     in g_shadow, which declares its own a_shadow (clk_b): the source is the
//     module's flop, found where the function is declared
// None has a synchronizer, so each is an Ac_cdc01 VIOLATION, as the same read
// written in the always block is.
// Expected: 6 crossings, all VIOLATION, exit 6.

module func_body_read (
    input  logic clk_a,
    input  logic clk_b,
    input  logic d,
    output logic q_fn,
    output logic q_nest,
    output logic q_comb,
    output logic q_init,
    output logic q_bit
);
    logic a_fn;
    logic a_nest;
    logic a_comb;
    logic a_init;
    logic [1:0] bus;
    logic m;

    always_ff @(posedge clk_a) begin
        a_fn   <= d;
        a_nest <= d;
        a_comb <= d;
        a_init <= d;
        bus[0] <= d;
    end
    always_ff @(posedge clk_b) bus[1] <= d;

    function automatic logic rd_fn();
        return a_fn;
    endfunction

    function automatic logic rd_inner();
        return a_nest;
    endfunction

    function automatic logic rd_nest();
        return !rd_inner();
    endfunction

    function automatic logic rd_comb();
        return a_comb;
    endfunction

    function automatic logic rd_init();
        logic t = a_init;
        return t;
    endfunction

    function automatic logic rd_bit();
        return bus[0];
    endfunction

    always_comb m = rd_comb();

    always_ff @(posedge clk_b) begin
        q_fn   <= rd_fn();
        q_nest <= rd_nest();
        q_comb <= m;
        q_init <= rd_init();
        q_bit  <= rd_bit();
    end

    logic a_shadow, q_shadow;
    always_ff @(posedge clk_a) a_shadow <= d;

    function automatic logic rd_shadow();
        return a_shadow;
    endfunction

    if (1) begin : g_shadow
        logic a_shadow;
        always_ff @(posedge clk_b) a_shadow <= d;
        always_ff @(posedge clk_b) q_shadow <= rd_shadow();
    end
endmodule
