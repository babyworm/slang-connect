// Negative: an 8-bit deserializer (sr_q <= {sr_q[6:0], serial_i}) read in
// parallel is not an 8-stage synchronizer. Its shift has the same form as a
// shift-register synchronizer, but every bit leaves the register, so only
// the two stages any recognized flop chain has are counted.
// Expected: 1 crossing, CAUTION Ac_cdc05, two_ff, sync_stages 2.
// The parallel output exposes the first capture before synchronization.

module deserializer_stage_core (
    input  logic       clk_i,
    input  logic       serial_i,
    output logic [7:0] par_o
);
    logic [7:0] sr_q;
    always_ff @(posedge clk_i) sr_q <= {sr_q[6:0], serial_i};
    assign par_o = sr_q;
endmodule

module neg_deserializer_stage_count (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic       d,
    output logic [7:0] p
);
    logic a_q;
    always_ff @(posedge clk_a) a_q <= d;
    deserializer_stage_core u_deser (.clk_i(clk_b), .serial_i(a_q), .par_o(p));
endmodule
