// clk_b flops written through a task's output argument. A task called as a
// statement used to write nothing, so none of these was found:
//   * q_body: the task body reads a_body (`o = a_body;`)
//   * q_arg:  the task copies its input argument, a_arg, to its output
//   * q_comb: a task called in an always_comb drives the net q_comb captures
//   * s1:     the first stage of a 2-FF synchronizer from clk_c: a
//     recognized synchronizer, INFO, as with `s1 <= a_sync`
// The first three have no synchronizer: Ac_cdc01 VIOLATIONs.
// Expected: 4 crossings, 3 VIOLATION and 1 INFO, exit 3.

module task_output_read (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clk_c,
    input  logic d,
    output logic q_body,
    output logic q_arg,
    output logic q_comb,
    output logic q_sync
);
    logic a_body;
    logic a_arg;
    logic a_comb;
    logic a_sync;
    logic m, s1, s2;

    always_ff @(posedge clk_a) begin
        a_body <= d;
        a_arg  <= d;
        a_comb <= d;
    end
    always_ff @(posedge clk_c) a_sync <= d;

    task automatic rd_body(output logic o);
        o = a_body;
    endtask

    task automatic copy(input logic i, output logic o);
        o = i;
    endtask

    always_comb copy(a_comb, m);

    always_ff @(posedge clk_b) begin
        rd_body(q_body);
        copy(a_arg, q_arg);
        q_comb <= m;
        copy(a_sync, s1);
        s2 <= s1;
    end
    assign q_sync = s2;
endmodule
