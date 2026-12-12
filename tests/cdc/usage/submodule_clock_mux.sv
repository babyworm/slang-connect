// Usage regression (cdc-14): a raw combinational clock mux inside a child
// module drives a top-level flop clock. Ac_cdc05 must flag it (exit 1)
// unless raw_clk_mux is registered with --glitch-free-mux-cell.

module raw_clk_mux (
    input  logic a,
    input  logic b,
    input  logic s,
    output logic o
);
    assign o = s ? a : b;
endmodule

module submodule_clock_mux (
    input  logic clk_a,
    input  logic clk_b,
    input  logic sel,
    input  logic rst_n,
    input  logic d
);
    logic clk_m;
    raw_clk_mux u_mux (.a(clk_a), .b(clk_b), .s(sel), .o(clk_m));

    logic q;
    always_ff @(posedge clk_m or negedge rst_n)
        if (!rst_n) q <= 1'b0;
        else        q <= d;
endmodule
