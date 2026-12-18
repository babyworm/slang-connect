// A function reads q[k] with k its argument. q is written bit by bit on
// clk_a in one generate loop and read bit by bit on clk_b in another, with
// constant arguments (the genvar, a literal), so each call reads one bit:
//   * o[i]  <= rd(i):       q[i] only (each call used to read all of q:
//     8 x 8 crossings)
//   * p[i]  <= rd_nest(i):  the argument passed on to rd
//   * r     <= rd_pair(1):  q[3:2], a part-select its argument places
//   * s     <= rd(sel):     a run-time argument reads all of q (8)
//   * t     <= rd_inc(2):   the body changes k before the read: all of q (8)
//   * u     <= rd_rec(3):   a recursive call: all of q (8)
//   * v     <= rd_two(sel, 1): calls rd_qq(1, sel) and rd_qq(sel, 1), one
//     literal each in a different argument: all of q and of qq (16)
// k, a clk_a flop named like the index argument, is not read: no k -> o.
// None has a synchronizer: Ac_cdc01 VIOLATIONs, as `o[i] <= q[i]` gives.
// Expected: 8 + 8 + 2 + 8 + 8 + 8 + 16 = 58 crossings, all VIOLATION,
// exit 58.

module func_index_arg (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic [7:0] d,
    input  logic [2:0] sel,
    output logic [7:0] o,
    output logic [7:0] p,
    output logic [1:0] r,
    output logic       s,
    output logic       t,
    output logic       u,
    output logic       v
);
    logic [7:0] q, qq;
    for (genvar i = 0; i < 8; i++) begin : g_w
        always_ff @(posedge clk_a) begin
            q[i]  <= d[i];
            qq[i] <= d[i];
        end
    end
    int k;
    always_ff @(posedge clk_a) k <= int'(sel);

    function automatic logic rd(input int k);
        return q[k];
    endfunction

    function automatic logic rd_nest(input int k);
        return rd(k);
    endfunction

    function automatic logic [1:0] rd_pair(input int k);
        return q[k*2+:2];
    endfunction

    function automatic logic rd_inc(input int k);
        k = k + 1;
        return q[k];
    endfunction

    function automatic logic rd_rec(input int k);
        return q[k] ^ (k != 0 ? rd_rec(k - 1) : 1'b0);
    endfunction

    function automatic logic rd_qq(input int x, input int y);
        return q[x] ^ qq[y];
    endfunction

    function automatic logic rd_two(input int x, input int y);
        return rd_qq(1, x) ^ rd_qq(x, y);
    endfunction

    for (genvar i = 0; i < 8; i++) begin : g_r
        always_ff @(posedge clk_b) begin
            o[i] <= rd(i);
            p[i] <= rd_nest(i);
        end
    end
    always_ff @(posedge clk_b) begin
        r <= rd_pair(1);
        s <= rd(sel);
        t <= rd_inc(2);
        u <= rd_rec(3);
        v <= rd_two(int'(sel), 1);
    end
endmodule
