// Branches that assign different constants still select between them
// (ME-1): the condition or selector stays in the cone, like the ternary.
//
// Expected (test_metrics_extraction.sh):
//   if_const  y_proc == y_tern: raw 3, depth 2, gate 5, source_inputs 2
//             y_same (both arms 1'b0): raw 1, depth 0, source_inputs 0
//   dec_case  data: one 4-input case mux on addr + assign: raw 2, depth 2,
//             gate 72, source_inputs 1 (addr)
//   fsm_ff    ff_d state: if/else mux on go: raw 1, depth 1, source_inputs 1

module if_const (
    input  logic [7:0] a, b,
    input  logic       c,
    output logic       y_proc,
    output logic       y_tern,
    output logic       y_same
);
    always_comb begin
        if (a > b) y_proc = 1'b1;
        else       y_proc = 1'b0;
    end
    assign y_tern = (a > b) ? 1'b1 : 1'b0;

    always_comb begin
        if (c) y_same = 1'b0;
        else   y_same = 1'b0;
    end
endmodule

// Decoder / ROM: every case arm assigns a constant.
module dec_case (
    input  logic [1:0] addr,
    output logic [7:0] data
);
    always_comb begin
        case (addr)
            2'd0: data = 8'h11;
            2'd1: data = 8'h22;
            2'd2: data = 8'h33;
            default: data = 8'h44;
        endcase
    end
endmodule

// FSM next state written inline: constant encodings in every branch.
module fsm_ff (
    input  logic       clk, rst_n, go,
    output logic [1:0] state
);
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n)  state <= 2'd0;
        else if (go) state <= 2'd1;
        else         state <= 2'd2;
endmodule
