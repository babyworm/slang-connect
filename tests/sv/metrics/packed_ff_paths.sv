// A whole-register read sees both sources. Each half sees only one.
typedef struct packed { logic [3:0] hi, lo; } pair_t;
module packed_ff_wire(input logic clk, input logic [3:0] a, b,
                      output logic [7:0] q, output logic [3:0] ql, qh);
    pair_t s;
    logic [3:0] ra, rb;
    wire [7:0] w;
    always_ff @(posedge clk) ra <= a;
    always_ff @(posedge clk) rb <= b;
    assign s.lo = ra;
    assign s.hi = rb;
    assign w = s;
    always_ff @(posedge clk) q <= w;
    always_ff @(posedge clk) ql <= w[3:0];
    always_ff @(posedge clk) qh <= w[7:4];
endmodule

// Both writes select bits of the same field.
module packed_ff_nibble(input logic clk, input logic [1:0] a, b,
                        output logic [7:0] q, output logic [1:0] ql, qh);
    pair_t s;
    logic [1:0] ra, rb;
    always_ff @(posedge clk) ra <= a;
    always_ff @(posedge clk) rb <= b;
    assign s.lo[1:0] = ra;
    assign s.lo[3:2] = rb;
    assign s.hi = '0;
    always_ff @(posedge clk) q <= s;
    always_ff @(posedge clk) ql <= s.lo[1:0];
    always_ff @(posedge clk) qh <= s.lo[3:2];
endmodule

// Unwritten bits in two partially assigned fields stay disconnected.
// Passing the struct through ports also reverses the declared indices.
module packed_ff_bridge(input pair_t s, output wire [0:7] w);
    wire [7:0] assembled = s;
    assign w = assembled;
endmodule

module packed_ff_gap(input logic clk, input logic [1:0] a, b,
                     output logic [7:0] q, output logic [1:0] ql, qh, qu);
    pair_t s;
    logic [1:0] ra, rb;
    wire [0:7] w;
    always_ff @(posedge clk) ra <= a;
    always_ff @(posedge clk) rb <= b;
    assign s.lo[1:0] = ra;
    assign s.hi[3:2] = rb;
    packed_ff_bridge u(s, w);
    always_ff @(posedge clk) q <= w;
    always_ff @(posedge clk) ql <= w[6:7];
    always_ff @(posedge clk) qh <= w[0:1];
    always_ff @(posedge clk) qu <= w[4:5];
endmodule

// The same wire feeds two paths of q. Only rb goes through logic.
module packed_ff_roundtrip(input logic clk, input logic [1:0] a, b,
                           output logic [3:0] q, output logic [1:0] ql, qh);
    pair_t s;
    logic [1:0] ra, rb;
    wire [7:4] w;
    always_ff @(posedge clk) ra <= a;
    always_ff @(posedge clk) rb <= b;
    assign w[5:4] = ra;
    assign w[7:6] = rb;
    assign s.hi = w;
    assign s.lo = '0;
    always_ff @(posedge clk) q <= {~s.hi[3:2], s.hi[1:0]};
    always_ff @(posedge clk) ql <= s.hi[1:0];
    always_ff @(posedge clk) qh <= s.hi[3:2];
endmodule
