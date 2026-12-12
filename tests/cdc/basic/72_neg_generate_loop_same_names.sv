// Negative for generate loops: two loops each declare their own flop `r`,
// g_a's on clk_a and g_b's on clk_b, and each feeds a flop of its own
// domain. Nothing crosses.
// A loop entry used to be named genblk<slot>, which both loops share, so
// g_a[0].r and g_b[0].r were one flop: oa read a clk_b flop (a false
// Ac_cdc01 VIOLATION).
// Expected: 0 crossings, exit 0.

module generate_loop_same_names (
    input  logic clk_a,
    input  logic clk_b,
    input  logic da,
    input  logic db,
    output logic oa,
    output logic ob
);
    logic [0:0] wa, wb;

    for (genvar i = 0; i < 1; i++) begin : g_a
        logic r;
        always_ff @(posedge clk_a) r <= da;
        assign wa[i] = r;
    end

    for (genvar i = 0; i < 1; i++) begin : g_b
        logic r;
        always_ff @(posedge clk_b) r <= db;
        assign wb[i] = r;
    end

    always_ff @(posedge clk_a) oa <= wa[0];
    always_ff @(posedge clk_b) ob <= wb[0];
endmodule
