// Lanes built from generate-array or instance-array entries collapse in
// normalization even through lane-local signals (ME-8); separately named
// instances do not.
//
// Expected (test_metrics_extraction.sh):
//   gen_local  y: raw 28, normalized 7 (one lane: 3 selects, xor, assign t,
//              and, assign y), 7 lane groups
//   inst_array y: normalized 8 (one lane), 8 lane groups
//   inst_named y: raw 32, normalized 20 (u0..u3 are not array entries)

module gen_local (
    input  logic [31:0] a, b, m,
    output logic [31:0] y
);
    for (genvar i = 0; i < 4; i++) begin : g
        logic [7:0] t;
        assign t = a[i*8 +: 8] ^ b[i*8 +: 8];
        assign y[i*8 +: 8] = t & m[i*8 +: 8];
    end
endmodule

module lane (input logic [7:0] a, b, output logic [7:0] y);
    assign y = (a ^ b) + 8'd1;
endmodule

module inst_array (
    input  logic [31:0] a, b,
    output logic [31:0] y
);
    lane u[3:0] (.a(a), .b(b), .y(y));
endmodule

module inst_named (
    input  logic [31:0] a, b,
    output logic [31:0] y
);
    lane u0 (.a(a[7:0]),   .b(b[7:0]),   .y(y[7:0]));
    lane u1 (.a(a[15:8]),  .b(b[15:8]),  .y(y[15:8]));
    lane u2 (.a(a[23:16]), .b(b[23:16]), .y(y[23:16]));
    lane u3 (.a(a[31:24]), .b(b[31:24]), .y(y[31:24]));
endmodule
