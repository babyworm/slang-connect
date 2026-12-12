// Registers whose next state is written inline in the always_ff block
// (metrics-03). Every ff_d root is named after its register, never
// '__unknown', and its cone holds the inline logic.
//
// Expected (test_metrics_extraction.sh), top ff_inline_next:
//   ff_d q1, q2  raw 1 (add)  depth 1  inputs 2 (a, b)
//   ff_d q3      raw 0                 inputs 1 (a)
module ff_inline_next (
    input  logic       clk,
    input  logic [7:0] a,
    input  logic [7:0] b,
    output logic [7:0] q1,
    output logic [7:0] q2,
    output logic [7:0] q3
);
    always_ff @(posedge clk) begin
        q1 <= a + b;
        q2 <= a + b;
        q3 <= a;
    end
endmodule

// Asynchronous reset plus enable. The reset branch is not D-side logic;
// the enable is a mux select whose other input holds the register.
// Expected, top ff_async_reset_enable:
//   ff_d acc  raw 3 (mul, add, enable mux)  depth 3  inputs 2 (en, a)
//   source_ffs 1 (acc itself) and an ff path acc -> acc
module ff_async_reset_enable (
    input  logic       clk,
    input  logic       rst_n,
    input  logic       en,
    input  logic [7:0] a,
    output logic [7:0] acc
);
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) acc <= '0;
        else if (en) acc <= acc + (a * a);
endmodule

// Synchronous reset plus enable: the reset is a mux select as well.
// Expected, top ff_sync_reset_enable:
//   ff_d acc  raw 4 (mul, add, enable mux, reset mux)  depth 4
//   inputs 3 (rst, en, a)
module ff_sync_reset_enable (
    input  logic       clk,
    input  logic       rst,
    input  logic       en,
    input  logic [7:0] a,
    output logic [7:0] acc
);
    always_ff @(posedge clk)
        if (rst) acc <= '0;
        else if (en) acc <= acc + (a * a);
endmodule

// A register read through part selects still links its ff path.
// Expected, top ff_part_select: ff_d s2 raw 3 (two selects, xor),
// source_ffs 1, and exactly one ff path s1 -> s2.
module ff_part_select (
    input  logic       clk,
    input  logic [7:0] a,
    output logic [3:0] y
);
    logic [7:0] s1;
    logic [3:0] s2;
    always_ff @(posedge clk) s1 <= a;
    always_ff @(posedge clk) s2 <= s1[3:0] ^ s1[7:4];
    assign y = s2;
endmodule
