// clk_b flops written through a task's inout argument. slang wraps an
// inout actual in an lvalue argument assignment, which read nothing, so a
// call taking the whole value lost the inout's incoming value:
//   * q_tmp: t = a_tmp; inv(t); a block-local temporary carries a_tmp in
//   * q_out: pass(t2, q_out) copies the inout's incoming value to an output
//   * q_clr: clr(t3) overwrites t3 with a constant: a_clr does not reach it
// The first two have no synchronizer: Ac_cdc01 VIOLATIONs.
// Expected: 2 crossings, 2 VIOLATION, exit 2.

module task_inout_read (
    input  logic clk_a,
    input  logic clk_b,
    input  logic d,
    output logic q_tmp,
    output logic q_out,
    output logic q_clr
);
    logic a_tmp, a_out, a_clr;
    always_ff @(posedge clk_a) begin
        a_tmp <= d;
        a_out <= d;
        a_clr <= d;
    end

    task automatic inv(inout logic v);
        v = ~v;
    endtask

    task automatic pass(inout logic v, output logic o);
        o = v;
    endtask

    task automatic clr(inout logic v);
        v = 1'b0;
    endtask

    always_ff @(posedge clk_b) begin
        logic t, t2, t3;
        t = a_tmp;
        inv(t);
        q_tmp <= t;
        t2 = a_out;
        pass(t2, q_out);
        t3 = a_clr;
        clr(t3);
        q_clr <= t3;
    end
endmodule
