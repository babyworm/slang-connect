// inout port connections are linked both ways (ME-5), so an inout top
// port's cone reaches the child's driver.
//
// Expected (test_metrics_extraction.sh):
//   io_top pad: port_inout_out <- u.p <- ternary(oe, d, 'z) with d and oe
//          linked in, plus the inward link: raw 6, depth 1, source_inputs 2

module io_child (inout wire [7:0] p, input wire [7:0] d, input wire oe);
    assign p = oe ? d : 8'bz;
endmodule

module io_top (inout wire [7:0] pad, input wire [7:0] d, input wire oe);
    io_child u (.p(pad), .d(d), .oe(oe));
endmodule
