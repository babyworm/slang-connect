// The same function written with swapped operands (metrics-10): the
// longest path is t -> u -> v -> xor whatever operand is visited first.
//
// Expected (test_metrics_extraction.sh), for both y1 and y2:
//   raw 8, depth 4, source_inputs 4, not approximate
//   with --max-depth 2 (logic levels): u's adder is cut, so both are
//   approximate with raw 7, depth 2, source_inputs 3 (metrics-22, ME-7)
module depth_operand_order (
    input  logic [7:0] a,
    input  logic [7:0] b,
    input  logic [7:0] c,
    input  logic [7:0] d,
    output logic [7:0] y1,
    output logic [7:0] y2
);
    logic [7:0] t, u, v;
    assign t  = a + b;
    assign u  = t + c;
    assign v  = u + d;
    assign y1 = t ^ v;
    assign y2 = v ^ t;
endmodule
