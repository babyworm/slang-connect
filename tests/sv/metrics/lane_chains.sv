// Lane normalization needs independent lanes. A generate loop whose
// iterations feed each other (s[i] -> s[i+1]) or cascaded instances is a
// serial chain: its adders/multipliers are not repeated lanes. Only the
// parallel operand selects (a[i*8 +: 8], k[i*8 +: 8]) collapse.
//
// Expected (test_metrics_extraction.sh):
//   gen_chain:     raw 23, normalized 20, 1 group (the a[] selects)
//   inst_chain:    raw 31, normalized 25, 2 groups (k[] selects, k port links)
//   inst_parallel: raw 28, normalized 7, 7 groups (every node is a lane)

module gen_chain (
    input  logic [31:0] a,
    output logic [7:0]  y
);
    logic [7:0] s [0:4];
    assign s[0] = '0;
    for (genvar i = 0; i < 4; i++) begin : g
        logic [7:0] t;
        assign t = s[i] + a[i*8 +: 8];
        assign s[i+1] = t;
    end
    assign y = s[4];
endmodule

module chain_stage (input logic [7:0] x, input logic [7:0] k, output logic [7:0] o);
    assign o = x * k;
endmodule

module inst_chain (
    input  logic [7:0]  x,
    input  logic [31:0] k,
    output logic [7:0]  y
);
    logic [7:0] w [0:4];
    assign w[0] = x;
    for (genvar i = 0; i < 4; i++) begin : g
        chain_stage u (.x(w[i]), .k(k[i*8 +: 8]), .o(w[i+1]));
    end
    assign y = w[4];
endmodule

// The same stages side by side: four independent lanes.
module inst_parallel (
    input  logic [31:0] x,
    input  logic [31:0] k,
    output logic [31:0] y
);
    for (genvar i = 0; i < 4; i++) begin : g
        chain_stage u (.x(x[i*8 +: 8]), .k(k[i*8 +: 8]), .o(y[i*8 +: 8]));
    end
endmodule
