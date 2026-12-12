// Positive for module-scope variables written inside generate blocks: loop
// g_ch writes q[i] and if-generate g_if writes p, all on clk_a, and clk_b
// flops in the module read q and p. Three unsynchronized crossings, one
// from each written flop (g_ch[0].q, g_ch[1].q, g_if.p).
// A flop is named by the scope that writes it (g_ch[0].q), and a read of q
// in the module looked only for generate_written_var_xdom.q, so all three
// crossings were missed (exit 0).
// Expected: 3 violations, 3 crossings.

module generate_written_var_xdom (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic [1:0] d,
    input  logic       e,
    output logic [1:0] z,
    output logic       y
);
    logic [1:0] q;
    logic       p;

    for (genvar i = 0; i < 2; i++) begin : g_ch
        always_ff @(posedge clk_a) q[i] <= d[i];
    end

    if (1) begin : g_if
        always_ff @(posedge clk_a) p <= e;
    end

    always_ff @(posedge clk_b) z <= q;
    always_ff @(posedge clk_b) y <= p;
endmodule
