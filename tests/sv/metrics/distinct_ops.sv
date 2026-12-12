// Distinct operations that only share op, width and arity are not bit-lanes
// (metrics-11): three different multipliers, a serial adder chain, and
// unrelated same-width assigns must not be collapsed.
//
// Expected (test_metrics_extraction.sh):
//   output w  normalized_transform_count == raw_node_count, 0 lane groups
//   output s  normalized_transform_count == raw_node_count, 0 lane groups
module distinct_ops (
    input  logic [7:0]  a,
    input  logic [7:0]  b,
    output logic [15:0] w,
    output logic [7:0]  s
);
    logic [15:0] ab, aa, bb;
    assign ab = a * b;
    assign aa = a * a;
    assign bb = b * b;
    assign w  = ab + aa + bb;

    logic [7:0] sum, diff;
    assign sum  = a + b;
    assign diff = a - b;
    assign s    = sum ^ diff;
endmodule
