typedef struct packed { logic [3:0] hi, lo; } dyn_pair_t;

module dynamic_ff_reads(input logic clk, input logic [3:0] a, b, input logic [2:0] addr,
                        output logic bit_q, field_q, output logic [3:0] packed_q, array_q,
                        output logic [1:0] up_q, down_q);
    logic [3:0] ra, rb;
    logic [2:0] ri;
    dyn_pair_t s;
    logic [1:0][3:0] lanes;
    logic [3:0] mem [2];
    always_ff @(posedge clk) begin
        ra <= a;
        rb <= b;
        ri <= addr;
    end
    assign s.lo = ra;
    assign s.hi = rb;
    assign lanes[0] = ra;
    assign lanes[1] = rb;
    assign mem[0] = ra;
    assign mem[1] = rb;
    always_ff @(posedge clk) begin
        bit_q <= s[ri];
        field_q <= s.lo[ri[1:0]];
        packed_q <= lanes[ri[0]];
        array_q <= mem[ri[0]];
        up_q <= s[ri +: 2];
        down_q <= s[ri -: 2];
    end
endmodule

module dynamic_ff_writes(input logic clk, input logic [3:0] base, input logic a, b,
                         input logic [1:0] i, j, k, output logic local_q, fixed_q,
                         output logic [3:0] whole_q);
    logic [3:0] rbase, tmp;
    logic ra, rb, selected;
    logic [1:0] ri, rj, rk;
    always_ff @(posedge clk) begin
        rbase <= base;
        ra <= a;
        rb <= b;
        ri <= i;
        rj <= j;
        rk <= k;
    end
    // All three addresses vary independently. Either write may survive.
    always_comb begin
        tmp = rbase;
        tmp[ri] = ra;
        tmp[rj] = rb;
        selected = tmp[rk];
    end
    always_ff @(posedge clk) begin
        local_q <= selected;
        fixed_q <= tmp[1];
        whole_q <= tmp;
    end
endmodule

module dynamic_ff_parts(input logic clk, input logic [3:0] x, y, a, b,
                        input logic [1:0] i, j, output logic [3:0] lo_q, hi_q, local_q,
                        output logic [3:0] packed_q, array_q);
    logic [3:0] rx, ry, ra, rb, selected;
    logic [1:0] ri, rj;
    dyn_pair_t s;
    logic [1:0][3:0] lanes;
    logic [3:0] mem [2];
    always_ff @(posedge clk) begin
        rx <= x;
        ry <= y;
        ra <= a;
        rb <= b;
        ri <= i;
        rj <= j;
    end
    always_comb begin
        s.lo = rx;
        s.hi = ry;
        s.lo[ri +: 2] = ra[1:0];
        s.lo[rj -: 2] = rb[1:0];
        selected = s.lo;
        lanes[0] = rx;
        lanes[1] = ry;
        lanes[ri[0]] = ra;
        mem[0] = rx;
        mem[1] = ry;
        mem[ri[0]] = ra;
    end
    always_ff @(posedge clk) begin
        local_q <= selected;
        lo_q <= s.lo;
        hi_q <= s.hi;
        packed_q <= lanes[0];
        array_q <= mem[0];
    end
endmodule

module dynamic_ff_targets(input logic clk, a, b, input logic [1:0] i, j,
                          output dyn_pair_t pair_q, output logic [3:0] vec_q,
                          output logic [1:0][1:0] lanes_q);
    logic ra, rb;
    logic [1:0] ri, rj;
    always_ff @(posedge clk) begin
        ra <= a;
        rb <= b;
        ri <= i;
        rj <= j;
        {pair_q.lo[ri], pair_q.hi[rj]} <= {ra, rb};
        vec_q[ri] <= ra;
        vec_q[rj] <= rb;
        lanes_q[ri[0]][rj[0]] <= ra;
    end
endmodule
