// A task with two outputs, each copied from its own input: split(a, e, s1,
// q2) writes s1 with a alone and q2 with e alone.
//   * a (clk_a) -> s1 -> s2 is a recognized 2-FF synchronizer: INFO
//   * q2 takes e (clk_b): no crossing
// Each output used to read every input: a -> s1 and a -> q2 were
// VIOLATIONs.
// Expected: 1 crossing, INFO two_ff, exit 0.

module task_split_outputs (
    input  logic clk_a,
    input  logic clk_b,
    input  logic d,
    output logic o,
    output logic q2
);
    logic a, e;
    always_ff @(posedge clk_a) a <= d;
    always_ff @(posedge clk_b) e <= d;

    task automatic split(input logic x, input logic y, output logic ox, output logic oy);
        ox = x;
        oy = y;
    endtask

    logic s1, s2;
    always_ff @(posedge clk_b) split(a, e, s1, q2);
    always_ff @(posedge clk_b) s2 <= s1;
    assign o = s2;
endmodule
