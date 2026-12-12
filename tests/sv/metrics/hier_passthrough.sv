// An output driven through six levels of pass-through instances
// (metrics-04). The cone crosses every port connection back to the
// primary input; port links and assigns are wiring, so depth stays 0.
//
// Expected (test_metrics_extraction.sh):
//   output y  raw 13 (6 input links, 1 assign, 6 output links)
//             depth 0, gate cost 0, source_inputs 1 (x), not approximate
module hier_pass1 (input logic [7:0] i, output logic [7:0] o);
    assign o = i;
endmodule
module hier_pass2 (input logic [7:0] i, output logic [7:0] o);
    hier_pass1 u (.i(i), .o(o));
endmodule
module hier_pass3 (input logic [7:0] i, output logic [7:0] o);
    hier_pass2 u (.i(i), .o(o));
endmodule
module hier_pass4 (input logic [7:0] i, output logic [7:0] o);
    hier_pass3 u (.i(i), .o(o));
endmodule
module hier_pass5 (input logic [7:0] i, output logic [7:0] o);
    hier_pass4 u (.i(i), .o(o));
endmodule
module hier_pass6 (input logic [7:0] i, output logic [7:0] o);
    hier_pass5 u (.i(i), .o(o));
endmodule

module hier_passthrough (
    input  logic [7:0] x,
    output logic [7:0] y
);
    hier_pass6 u (.i(x), .o(y));
endmodule

// An instance array: slang slices the connections per element, and each
// element is linked like a single instance named u[<index>].
// Expected, top hier_inst_array: output y raw 10 (2 x {input slice, port
// link in, not, assign, port link out}), depth 1, source_inputs 1 (x).
module hier_inst_array (
    input  logic [15:0] x,
    output logic [15:0] y
);
    hier_inv u[1:0] (.i(x), .o(y));
endmodule

module hier_inv (input logic [7:0] i, output logic [7:0] o);
    assign o = ~i;
endmodule
