// A function call at a 2-FF synchronizer is logic when its body computes,
// and a plain copy when it only returns a signal, as the same value written
// in place would be:
//   * s1_body <= inv_a();     returns !a_body: logic before the
//     synchronizer, CAUTION Ac_cdc02 (as `s1 <= !a`)
//   * s1_arg  <= inv(a_arg);  the same through an argument (was INFO)
//   * s2_mid  <= inv_s1();    logic between the stages: no synchronizer,
//     VIOLATION (as `s2 <= !s1`; INFO while the body was read as a copy)
//   * s2_copy <= pass(s1_copy); a copy between the stages: INFO two_ff
// Each source has its own clock, so no two crossings share a domain pair.
// Expected: 4 crossings, 1 VIOLATION, 2 CAUTION, 1 INFO, exit 1.

module func_logic_sync (
    input  logic clk_a,
    input  logic clk_c,
    input  logic clk_d,
    input  logic clk_e,
    input  logic clk_b,
    input  logic d,
    output logic q_body,
    output logic q_arg,
    output logic q_mid,
    output logic q_copy
);
    logic a_body, a_arg, a_mid, a_copy;
    always_ff @(posedge clk_a) a_body <= d;
    always_ff @(posedge clk_c) a_arg <= d;
    always_ff @(posedge clk_d) a_mid <= d;
    always_ff @(posedge clk_e) a_copy <= d;

    logic s1_body, s2_body, s1_arg, s2_arg, s1_mid, s2_mid, s1_copy, s2_copy;

    function automatic logic inv_a();
        return !a_body;
    endfunction

    function automatic logic inv(input logic x);
        return !x;
    endfunction

    function automatic logic inv_s1();
        return !s1_mid;
    endfunction

    function automatic logic pass(input logic x);
        return x;
    endfunction

    always_ff @(posedge clk_b) begin
        s1_body <= inv_a();
        s2_body <= s1_body;
        s1_arg  <= inv(a_arg);
        s2_arg  <= s1_arg;
        s1_mid  <= a_mid;
        s2_mid  <= inv_s1();
        s1_copy <= a_copy;
        s2_copy <= pass(s1_copy);
    end

    assign q_body = s2_body;
    assign q_arg  = s2_arg;
    assign q_mid  = s2_mid;
    assign q_copy = s2_copy;
endmodule
