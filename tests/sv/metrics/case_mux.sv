// Case statement test: always_comb with 3-item case + default.
// The items are distinct constants, so y is one 4-input mux on sel plus the
// assign: raw 2, depth 2, gate_cost_proxy 72, source_inputs 4.
module case_mux (
    input  logic [1:0] sel,
    input  logic [7:0] a,
    input  logic [7:0] b,
    input  logic [7:0] c,
    output logic [7:0] y
);

    always_comb begin
        case (sel)
            2'b00:   y = a;
            2'b01:   y = b;
            2'b10:   y = c;
            default: y = 8'h0;
        endcase
    end

endmodule
