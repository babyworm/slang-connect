// A case whose items are distinct constants is one N-input mux on the
// selector (ME-3): as deep and as costly as the balanced tree of 2:1 muxes
// that implements it, not a priority chain as long as the item list.
//
// Expected (test_metrics_extraction.sh):
//   case16     y: raw 2, depth 4 (ceil(log2 16)), gate 360 (15 x 2:1 x 8 bits)
//   mux4_case  y: depth 2, gate 72 -- the same as mux4_tern
//   mux4_tern  y: depth 2, gate 72
//   casez_prio y: casez items overlap, so they stay a priority chain:
//              raw 5 (2 compares, 2 muxes, assign), depth 3

module case16 (
    input  logic [3:0] sel,
    input  logic [7:0] d0, d1, d2, d3, d4, d5, d6, d7,
    input  logic [7:0] d8, d9, d10, d11, d12, d13, d14, d15,
    output logic [7:0] y
);
    always_comb begin
        case (sel)
            4'd0: y = d0;   4'd1: y = d1;   4'd2: y = d2;   4'd3: y = d3;
            4'd4: y = d4;   4'd5: y = d5;   4'd6: y = d6;   4'd7: y = d7;
            4'd8: y = d8;   4'd9: y = d9;   4'd10: y = d10; 4'd11: y = d11;
            4'd12: y = d12; 4'd13: y = d13; 4'd14: y = d14; 4'd15: y = d15;
        endcase
    end
endmodule

module mux4_case (
    input  logic [1:0] sel,
    input  logic [7:0] a, b, c, d,
    output logic [7:0] y
);
    always_comb
        case (sel)
            2'd0: y = a;
            2'd1: y = b;
            2'd2: y = c;
            2'd3: y = d;
        endcase
endmodule

module mux4_tern (
    input  logic [1:0] sel,
    input  logic [7:0] a, b, c, d,
    output logic [7:0] y
);
    assign y = sel[1] ? (sel[0] ? d : c) : (sel[0] ? b : a);
endmodule

module casez_prio (
    input  logic [1:0] req,
    input  logic [7:0] a, b, c,
    output logic [7:0] y
);
    always_comb
        casez (req)
            2'b1?:   y = a;
            2'b?1:   y = b;
            default: y = c;
        endcase
endmodule
