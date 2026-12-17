// Negative pair of func_body_read: function bodies that read no clk_a flop,
// or read one through a recognized synchronizer.
//   * x, t and i are clk_a flops, but in rd_local and rd_mem they are a
//     formal, a local and a formal index: no source.
//   * rd_bit reads bus[1] (clk_b); bus[0] (clk_a) is no source.
//   * rd_rec calls itself and reads only clk_b flops.
//   * pf reads its package's pv, not this module's clk_a flop pv.
//   * rd_s2 reads the last stage of a 2-FF synchronizer: the a -> s1 crossing
//     stays INFO and q_s2 adds none.
//   * rd_s1b is the second stage's input: b (clk_c) -> s1b is a recognized
//     2-FF synchronizer, as with `s2b <= s1b` (it was a VIOLATION while the
//     function body went unread).
//   * rd_far reads this module's a_far (clk_b) and is called in g_far, which
//     declares its own a_far (clk_a): that one is no source (it was taken
//     for the function's, a false VIOLATION).
// Expected: 2 crossings, both INFO two_ff, exit 0.

package neg_func_body_read_pkg;
    logic pv;
    function automatic logic pf();
        return pv;
    endfunction
endpackage

module neg_func_body_read (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic       clk_c,
    input  logic       d,
    input  logic [1:0] k,
    output logic       q_local,
    output logic       q_mem,
    output logic       q_bit,
    output logic       q_rec,
    output logic       q_pkg,
    output logic       q_s2,
    output logic       q_s2b
);
    logic x, t, pv, a, b;
    logic [1:0] i;
    always_ff @(posedge clk_a) begin
        x  <= d;
        t  <= d;
        i  <= k;
        pv <= d;
        a  <= d;
    end
    always_ff @(posedge clk_c) b <= d;

    logic e;
    logic [3:0] mem;
    logic [1:0] bus;
    always_ff @(posedge clk_a) bus[0] <= d;
    always_ff @(posedge clk_b) begin
        e      <= d;
        mem    <= {4{d}};
        bus[1] <= d;
    end

    function automatic logic rd_local(input logic x);
        logic t;
        t = x;
        return t;
    endfunction

    function automatic logic rd_mem(input logic [1:0] i);
        return mem[i];
    endfunction

    function automatic logic rd_bit();
        return bus[1];
    endfunction

    function automatic logic rd_rec(input int n);
        if (n == 0)
            return e;
        return rd_rec(n - 1);
    endfunction

    logic s1, s2, s1b, s2b;
    function automatic logic rd_s2();
        return s2;
    endfunction

    function automatic logic rd_s1b();
        return s1b;
    endfunction

    always_ff @(posedge clk_b) begin
        s1  <= a;
        s2  <= s1;
        s1b <= b;
        s2b <= rd_s1b();
    end

    always_ff @(posedge clk_b) begin
        q_local <= rd_local(e);
        q_mem   <= rd_mem(2'd1);
        q_bit   <= rd_bit();
        q_rec   <= rd_rec(2);
        q_pkg   <= neg_func_body_read_pkg::pf();
        q_s2    <= rd_s2();
    end
    assign q_s2b = s2b;

    logic a_far, q_far;
    always_ff @(posedge clk_b) a_far <= d;

    function automatic logic rd_far();
        return a_far;
    endfunction

    if (1) begin : g_far
        logic a_far;
        always_ff @(posedge clk_a) a_far <= d;
        always_ff @(posedge clk_b) q_far <= rd_far();
    end
endmodule
