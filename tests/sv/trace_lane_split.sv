typedef struct packed {logic [3:0] hi, lo;} trace_pair_t;

module trace_src(output wire [3:0] d);
    assign d = '1;
endmodule

module trace_split(input trace_pair_t i, output wire [3:0] hi, lo);
    assign hi = i.hi;
    assign lo = i.lo;
endmodule

module trace_sink(input wire [3:0] d);
endmodule

module trace_lane_split;
    wire [7:0] a;
    trace_pair_t s;
    wire [3:0] x, z;
    trace_src u(a[3:0]);
    trace_src h(a[7:4]);
    assign s = a;
    trace_split m(s, x, z);
    trace_sink kh(x);
    trace_sink kl(z);
endmodule

module trace_copy(input trace_pair_t i, output trace_pair_t o);
    assign o = i;
endmodule

module trace_comb_split(input wire [7:0] i, output logic [3:0] hi, lo);
    trace_pair_t pair;
    wire [7:0] data = i;
    assign pair = data;
    always_comb begin
        hi = pair.hi;
        lo = pair.lo;
    end
endmodule

module trace_copy_chain;
    trace_pair_t s, t;
    wire [3:0] x, z;
    trace_src u(s.lo);
    trace_src h(s.hi);
    trace_copy p(s, t);
    trace_comb_split m(t, x, z);
    trace_sink kh(x);
    trace_sink kl(z);
endmodule
