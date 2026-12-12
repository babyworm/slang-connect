// A function variable that a branch leaves alone keeps what the path
// already assigned to those bits: through the whole variable or through
// other parts of it. Only bits that no write on the path reaches hold a
// value from an earlier call (see function_hold.sv).
//
// Expected (test_metrics_extraction.sh, --emit-raw-graph): exact, no
// unsupported[] event, no raw-graph signal named after the function
// variable, and source_inputs:
//   hold_default  f = x; if (en) f[0] = 0                          2
//   hold_decoder  dec = '0, then a full case sets one bit           1
//   hold_field    mk = '0; mk.data = dd; if (en) mk.valid = 1        2
//   hold_merge    byte-enable merge: merge = o; for ... if (e[i])
//                 merge[i*8 +: 8] = n[i*8 +: 8]                      3
//   hold_formal   if (en) x[0] = 0 on a formal argument, return x   2
//   hold_init     logic [7:0] t = x; if (en) t[3:0] = 0             2
//   hold_whole    k[3:0] and k[7:4] assigned, then if (en) k = z    3
//   hold_split    if (en) k = z; else both halves of k by parts     3
//   hold_range    the same with logic [8:1]: [4:1] and [8:5]        3
//   hold_elems    logic [3:0][7:0]: all four elements, then if (en)
//                 m = z                                              3
//   hold_cover    f[7:0] = x (a part covering f); if (en) f[3:0] = 0 2
// Bits that some path never assigns still hold an earlier call's value:
//   hold_bit      h[7:1] assigned, h[0] only if en: y approximate,
//                 source_inputs 2, function_call event "function h
//                 inlined approximately: it reads h.h before writing it"
//   hold_elems3   three of four elements, then if (en) m = z: y
//                 approximate, source_inputs 3, "it reads m.m before
//                 writing it"

module hold_default (input logic [7:0] a, input logic c, output logic [7:0] y);
    function automatic logic [7:0] f(input logic [7:0] x, input logic en);
        f = x;
        if (en) f[0] = 1'b0;
    endfunction
    assign y = f(a, c);
endmodule

module hold_decoder (input logic [1:0] s, output logic [3:0] y);
    function automatic logic [3:0] dec(input logic [1:0] sel);
        dec = '0;
        case (sel)
            2'd0: dec[0] = 1'b1;
            2'd1: dec[1] = 1'b1;
            2'd2: dec[2] = 1'b1;
            2'd3: dec[3] = 1'b1;
        endcase
    endfunction
    assign y = dec(s);
endmodule

typedef struct packed { logic valid; logic [6:0] data; } hold_pkt_t;
module hold_field (input logic [6:0] d, input logic c, output hold_pkt_t y);
    function automatic hold_pkt_t mk(input logic [6:0] dd, input logic en);
        mk = '0;
        mk.data = dd;
        if (en) mk.valid = 1'b1;
    endfunction
    assign y = mk(d, c);
endmodule

module hold_merge (input logic [31:0] old_d, new_d, input logic [3:0] be,
                   output logic [31:0] y);
    function automatic logic [31:0] merge(input logic [31:0] o, input logic [31:0] n,
                                          input logic [3:0] e);
        merge = o;
        for (int i = 0; i < 4; i++)
            if (e[i]) merge[i*8 +: 8] = n[i*8 +: 8];
    endfunction
    assign y = merge(old_d, new_d, be);
endmodule

module hold_formal (input logic [7:0] a, input logic c, output logic [7:0] y);
    function automatic logic [7:0] f(input logic [7:0] x, input logic en);
        if (en) x[0] = 1'b0;
        return x;
    endfunction
    assign y = f(a, c);
endmodule

module hold_init (input logic [7:0] a, input logic c, output logic [7:0] y);
    function automatic logic [7:0] g(input logic [7:0] x, input logic en);
        logic [7:0] t = x;
        if (en) t[3:0] = 4'h0;
        return t;
    endfunction
    assign y = g(a, c);
endmodule

module hold_whole (input logic [7:0] a, b, input logic c, output logic [7:0] y);
    function automatic logic [7:0] k(input logic [7:0] x, input logic [7:0] z, input logic en);
        k[3:0] = x[3:0];
        k[7:4] = x[7:4];
        if (en) k = z;
    endfunction
    assign y = k(a, b, c);
endmodule

module hold_split (input logic [7:0] a, b, input logic c, output logic [7:0] y);
    function automatic logic [7:0] k(input logic [7:0] x, input logic [7:0] z, input logic en);
        if (en) begin
            k = z;
        end else begin
            k[3:0] = x[3:0];
            k[7:4] = x[7:4];
        end
    endfunction
    assign y = k(a, b, c);
endmodule

module hold_range (input logic [7:0] a, b, input logic c, output logic [8:1] y);
    function automatic logic [8:1] k(input logic [7:0] x, input logic [7:0] z, input logic en);
        k[4:1] = x[3:0];
        k[8:5] = x[7:4];
        if (en) k = z;
    endfunction
    assign y = k(a, b, c);
endmodule

module hold_elems (input logic [31:0] a, b, input logic c, output logic [31:0] y);
    function automatic logic [3:0][7:0] m(input logic [31:0] x, input logic [31:0] z,
                                          input logic en);
        m[0] = x[7:0];
        m[1] = x[15:8];
        m[2] = x[23:16];
        m[3] = x[31:24];
        if (en) m = z;
    endfunction
    assign y = m(a, b, c);
endmodule

module hold_cover (input logic [7:0] a, input logic c, output logic [7:0] y);
    function automatic logic [7:0] f(input logic [7:0] x, input logic en);
        f[7:0] = x;
        if (en) f[3:0] = 4'h0;
    endfunction
    assign y = f(a, c);
endmodule

module hold_bit (input logic [7:0] a, input logic c, output logic [7:0] y);
    function automatic logic [7:0] h(input logic [7:0] x, input logic en);
        h[7:1] = x[7:1];
        if (en) h[0] = x[0];
    endfunction
    assign y = h(a, c);
endmodule

module hold_elems3 (input logic [31:0] a, b, input logic c, output logic [31:0] y);
    function automatic logic [3:0][7:0] m(input logic [31:0] x, input logic [31:0] z,
                                          input logic en);
        m[0] = x[7:0];
        m[1] = x[15:8];
        m[2] = x[23:16];
        if (en) m = z;
    endfunction
    assign y = m(a, b, c);
endmodule
