// A net (or a cast) narrower than both ports it joins passes only its low
// bits: an ERROR truncation, not a full-width alias. The other tops are the
// neighbouring cases that keep their verdict.
module narrow_net_src8(output logic [7:0] o_data);
    assign o_data = 8'hAB;
endmodule

module narrow_net_src4(output logic [3:0] o_data);
    assign o_data = 4'hA;
endmodule

module narrow_net_snk8(input logic [7:0] i_data);
endmodule

module narrow_net_snk16(input logic [15:0] i_data);
endmodule

// 8-bit output -> 4-bit net -> 8-bit input: bits [7:4] are lost.
module narrow_net_top;
    logic [3:0] n;
    narrow_net_src8 u_s(.o_data(n));
    narrow_net_snk8 u_k(.i_data(n));
endmodule

// 8-bit output -> 4-bit net -> 16-bit input: still a truncation.
module narrow_net_wide_sink_top;
    logic [3:0] n;
    narrow_net_src8 u_s(.o_data(n));
    narrow_net_snk16 u_k(.i_data(n));
endmodule

// An explicit 4-bit cast of an 8-bit net into an 8-bit input.
module narrow_net_cast_top;
    logic [7:0] n;
    narrow_net_src8 u_s(.o_data(n));
    narrow_net_snk8 u_k(.i_data(4'(n)));
endmodule

// An interface member as the narrow net: named by its own path, once.
interface narrow_net_if;
    logic [3:0] d;
endinterface

module narrow_net_if_top;
    narrow_net_if u_if();
    narrow_net_src8 u_s(.o_data(u_if.d));
    narrow_net_snk8 u_k(.i_data(u_if.d));
endmodule

// One driver through a narrow net is one finding: two sinks, or both
// directions of two inouts, carry `narrowing` but report it once.
module narrow_net_io8(inout wire [7:0] io_d);
endmodule

module narrow_net_two_sinks_top;
    logic [3:0] n;
    narrow_net_src8 u_s(.o_data(n));
    narrow_net_snk8 u_k(.i_data(n));
    narrow_net_snk16 u_j(.i_data(n));
endmodule

module narrow_net_inout_top;
    wire [3:0] n;
    narrow_net_io8 u_a(.io_d(n));
    narrow_net_io8 u_b(.io_d(n));
endmodule

// Each cast is its own finding: two inputs cast the same 8-bit net to 4 bits.
module narrow_net_two_casts_top;
    logic [7:0] n;
    narrow_net_src8 u_s(.o_data(n));
    narrow_net_snk8 u_k(.i_data(4'(n)));
    narrow_net_snk8 u_j(.i_data(4'(n)));
endmodule

// Each driver's loss is its own finding: two 8-bit tri-state outputs on one
// 4-bit wire.
module narrow_net_tsrc8(input logic i_en, output wire [7:0] o_data);
    assign o_data = i_en ? 8'hAB : 'z;
endmodule

module narrow_net_two_drivers_top(input logic i_e1, input logic i_e2);
    wire [3:0] n;
    narrow_net_tsrc8 u_d1(.i_en(i_e1), .o_data(n));
    narrow_net_tsrc8 u_d2(.i_en(i_e2), .o_data(n));
    narrow_net_snk8 u_k(.i_data(n));
endmodule

// A one-bit net: "8 bits -> 1 bit".
module narrow_net_bit_top;
    logic n;
    narrow_net_src8 u_s(.o_data(n));
    narrow_net_snk8 u_k(.i_data(n));
endmodule

// Neighbours: a net as wide as both ports is a plain direct connection.
module narrow_net_equal_top;
    logic [7:0] n;
    narrow_net_src8 u_s(.o_data(n));
    narrow_net_snk8 u_k(.i_data(n));
endmodule

// 8-bit output into a 16-bit input stays a WARN zero-extension.
module narrow_net_zext_top;
    logic [7:0] n;
    narrow_net_src8 u_s(.o_data(n));
    narrow_net_snk16 u_k(.i_data(n));
endmodule

// A net as wide as the narrower (source) port is an ordinary extension.
module narrow_net_source_width_top;
    logic [3:0] n;
    narrow_net_src4 u_s(.o_data(n));
    narrow_net_snk8 u_k(.i_data(n));
endmodule
