// A chain of pure renames adds no logic depth (metrics-19).
//
// Expected (test_metrics_extraction.sh):
//   output y  raw 13 (13 assigns), depth 0, gate cost 0, source_inputs 1
//   output z  raw 2 (and, assign),  depth 1
module wire_chain (
    input  logic a,
    input  logic b,
    output logic y,
    output logic z
);
    logic w0, w1, w2, w3, w4, w5, w6, w7, w8, w9, w10, w11;
    assign w0  = a;
    assign w1  = w0;
    assign w2  = w1;
    assign w3  = w2;
    assign w4  = w3;
    assign w5  = w4;
    assign w6  = w5;
    assign w7  = w6;
    assign w8  = w7;
    assign w9  = w8;
    assign w10 = w9;
    assign w11 = w10;
    assign y   = w11;
    assign z   = a & b;
endmodule
