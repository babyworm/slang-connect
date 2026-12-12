// A whole-signal read after part writes in the same block sees the part
// writes (ME-2); a part read sees only the writes it can overlap.
//
// Expected (test_metrics_extraction.sh):
//   readback_loop y: 8 ANDs + 16 bit selects + part merge + xor + assign:
//                 raw 27, depth 2, source_inputs 3 (a, b, c)
//   readback_ff   ff_d q: add of (q with bit 0 replaced by set) and d:
//                 raw 2, source_inputs 2 (set, d), source_ffs 1; no tmp root
//   partial_read  z: raw 2, source_inputs 2 (a, b)
//   bits_apart    y1 = m[1] reads only b: source_inputs 1
//                 z  = m reads both bits: source_inputs 2
//   parts_cover   t[3:0] and t[7:4] cover t, so y = t + 1 does not read t
//                 from before the block: exact, raw 5, source_inputs 2
//                 (a, b), and @(a or b) misses nothing

module readback_loop (
    input  logic [7:0] a, b, c,
    output logic [7:0] y
);
    logic [7:0] m;
    always_comb begin
        m = '0;
        for (int i = 0; i < 8; i++) m[i] = a[i] & b[i];
        y = m ^ c;
    end
endmodule

module readback_ff (
    input  logic       clk,
    input  logic [7:0] d,
    input  logic       set,
    output logic [7:0] q
);
    logic [7:0] tmp;
    always_ff @(posedge clk) begin
        tmp = q;
        tmp[0] = set;
        q <= tmp + d;
    end
endmodule

module partial_read (
    input  logic [7:0] a,
    input  logic       b,
    output logic [7:0] z
);
    logic [7:0] t;
    always_comb begin
        t = a;
        t[0] = b;
        z = t;
    end
endmodule

module bits_apart (
    input  logic       a, b,
    output logic       y1,
    output logic [1:0] z
);
    logic [1:0] m;
    always_comb begin
        m = '0;
        m[0] = a;
        m[1] = b;
        y1 = m[1];
        z = m;
    end
endmodule

module parts_cover (
    input  logic [7:0] a, b,
    output logic [7:0] y
);
    logic [7:0] t;
    always @(a or b) begin
        t[3:0] = a[3:0];
        t[7:4] = b[7:4];
        y = t + 8'd1;
    end
endmodule
