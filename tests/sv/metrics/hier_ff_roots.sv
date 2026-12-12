// Two instances of different stage modules, each with a register 'dout'
// fed from a local 'nxt'. Roots must be told apart by hierarchical name
// (metrics-02): the ff_d roots are 'u0.dout' and 'u1.dout', never two
// roots called 'nxt'. Define GROW_U0 to make u0's next-state logic bigger
// for the baseline regression check.
//
// Expected (test_metrics_extraction.sh):
//   ff_d u0.dout   raw 3 (assign nxt, add, port link din)  depth 1  inputs 1 (a)
//   ff_d u1.dout   raw 6                                   depth 3  inputs 1 (b)
//   with GROW_U0: u0.dout raw 5, depth 2 -> one regression against the
//   plain baseline; an unchanged design diffs to all zeros.
module hier_ff_stage (
    input  logic       clk,
    input  logic [7:0] din,
    output logic [7:0] dout
);
    logic [7:0] nxt;
`ifdef GROW_U0
    assign nxt = (din + 8'd1) ^ (din << 1);
`else
    assign nxt = din + 8'd1;
`endif
    always_ff @(posedge clk) dout <= nxt;
endmodule

module hier_ff_stage_heavy (
    input  logic       clk,
    input  logic [7:0] din,
    output logic [7:0] dout
);
    logic [7:0] nxt;
    assign nxt = din * din + (din ^ 8'h5a) - din;
    always_ff @(posedge clk) dout <= nxt;
endmodule

module hier_ff_roots (
    input  logic       clk,
    input  logic [7:0] a,
    input  logic [7:0] b,
    output logic [7:0] y0,
    output logic [7:0] y1
);
    hier_ff_stage       u0 (.clk(clk), .din(a), .dout(y0));
    hier_ff_stage_heavy u1 (.clk(clk), .din(b), .dout(y1));
endmodule
