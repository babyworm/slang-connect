// FF-to-FF paths without logic in between. A register loaded straight
// from another register has an ff_d cone of 0 nodes: its D root is the
// source register's Q, which still makes an ff path.
//
// Expected (test_metrics_extraction.sh) ff_paths:
//   q1 -> q2  direct         (q2 <= q1)
//   q1 -> q4  combinational  (q4 <= ~q1, one logic level)
//   q2 -> q3  direct         (q3 = q2, a blocking register)
// ff_mix (below): q1 -> q3 direct, q2 -> q3 combinational, although both
// feed the same D cone of 5 nodes and depth 1.
module ff_direct (
    input  logic       clk,
    input  logic [7:0] d,
    output logic [7:0] q2,
    output logic [7:0] q3,
    output logic [7:0] q4
);
    logic [7:0] q1;
    always_ff @(posedge clk) q1 <= d;
    always_ff @(posedge clk) q2 <= q1;
    always_ff @(posedge clk) q3 = q2;
    always_ff @(posedge clk) q4 <= ~q1;
endmodule

// has_comb_logic is per source register: q1 reaches q3 through wiring only,
// q2 through an AND.
module ff_mix (
    input  logic       clk,
    input  logic [7:0] a, b,
    output logic [7:0] q3
);
    logic [7:0] q1, q2;
    always_ff @(posedge clk) q1 <= a;
    always_ff @(posedge clk) q2 <= b;
    always_ff @(posedge clk) q3 <= {q1[7:4], q2[3:0] & a[3:0]};
endmodule
