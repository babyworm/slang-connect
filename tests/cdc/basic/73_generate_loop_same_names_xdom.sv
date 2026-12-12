// Positive for generate loops: g_src's clk_a flop `r` feeds g_dst's clk_b
// flop, also named `r`, through a module-scope net. One unsynchronized
// crossing, g_src[0].r -> g_dst[0].r.
// A loop entry used to be named genblk<slot>, which both loops share, so
// the two flops were one and the crossing was missed (exit 0).
// Expected: 1 violation, 1 crossing.

module generate_loop_same_names_xdom (
    input  logic clk_a,
    input  logic clk_b,
    input  logic d,
    output logic o
);
    logic [0:0] w;

    for (genvar i = 0; i < 1; i++) begin : g_src
        logic r;
        always_ff @(posedge clk_a) r <= d;
        assign w[i] = r;
    end

    for (genvar i = 0; i < 1; i++) begin : g_dst
        logic r;
        always_ff @(posedge clk_b) r <= w[i];
    end

    assign o = g_dst[0].r;
endmodule
