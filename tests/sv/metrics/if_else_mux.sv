// A procedural if/else and the equivalent continuous ternary must give the
// same cone (metrics-07): one compare, one mux, the final assign.
//
// Expected (test_metrics_extraction.sh), for both y_proc and y_assign:
//   raw 3, depth 2, gate_cost_proxy 26, source_inputs 3 (a, b, thr)
module if_else_mux (
    input  logic [7:0] a,
    input  logic [7:0] b,
    input  logic [7:0] thr,
    output logic [7:0] y_proc,
    output logic [7:0] y_assign
);
    always_comb begin
        if (a > thr) y_proc = b;
        else y_proc = a;
    end

    assign y_assign = (a > thr) ? b : a;
endmodule
