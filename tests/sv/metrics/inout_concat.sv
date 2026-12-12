// Inout ports connected to a concatenation of two top inouts (ME-5). The
// inout net u0.p is {pa[1:0], pb[1:0]}: linking it as a whole both ways
// would put pb in pa's cone and pa in pb's. Each operand is linked to its
// own slice, also through io_mid, which passes its port to a leaf whole.
// When a slice cannot be linked (io_split_mid selects p[2:1], across the
// pa/pb boundary), the link is a whole-signal one and an inout_concat
// event names the roots it makes approximate.
//
// Expected (test_metrics_extraction.sh):
//   io_cat_top:   pa and pb raw 18 each, exact, neither reads the other
//   io_cat_split: pa and pb approximate, one inout_concat event

module io_leaf (inout wire [3:0] p, input wire [3:0] d, input wire oe);
    assign p = oe ? d : 4'bz;
endmodule

module io_mid (inout wire [3:0] p, input wire [3:0] d, input wire oe);
    io_leaf l (.p(p), .d(d), .oe(oe));
endmodule

module io_cat_top (inout wire [3:0] pa, inout wire [3:0] pb, input wire [7:0] d, input wire oe);
    io_leaf u0 (.p({pa[1:0], pb[1:0]}), .d(d[3:0]), .oe(oe));
    io_mid  u1 (.p({pa[3:2], pb[3:2]}), .d(d[7:4]), .oe(oe));
endmodule

module io_leaf2 (inout wire [1:0] p, input wire [1:0] d, input wire oe);
    assign p = oe ? d : 2'bz;
endmodule

module io_split_mid (inout wire [3:0] p, input wire [1:0] d, input wire oe);
    io_leaf2 l (.p(p[2:1]), .d(d), .oe(oe));
endmodule

module io_cat_split (inout wire [1:0] pa, inout wire [1:0] pb, input wire [1:0] d,
                     input wire oe);
    io_split_mid u (.p({pa, pb}), .d(d), .oe(oe));
endmodule
