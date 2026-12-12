// '=' targets of edge-triggered blocks (ME-4): a variable whose held value
// is read (by other logic, a port, or the block before writing it) is a
// register; one written before every read is a temporary wire.
//
// Expected (test_metrics_extraction.sh):
//   blk_ff    ff_d q: add of a and b: raw 1, source_inputs 2
//             output q: the register: raw 0, source_ffs 1
//   blk_shift q2 = q1 reads q1 before it is written, so both are registers:
//             ff_d q1 (source_inputs 1) and ff_d q2 (source_ffs 1)
//   blk_temp  tmp is written before it is read: no ff_d tmp root;
//             ff_d q: raw 2 (xor, add), source_inputs 3 (a, b, c)

module blk_ff (
    input  wire       clk,
    input  wire [7:0] a, b,
    output reg  [7:0] q
);
    always @(posedge clk) q = a + b;
endmodule

module blk_shift (
    input  wire       clk,
    input  wire [7:0] d,
    output reg  [7:0] q2
);
    reg [7:0] q1;
    always @(posedge clk) begin
        q2 = q1;
        q1 = d;
    end
endmodule

module blk_temp (
    input  wire       clk,
    input  wire [7:0] a, b, c,
    output reg  [7:0] q
);
    reg [7:0] tmp;
    always @(posedge clk) begin
        tmp = a ^ b;
        q <= tmp + c;
    end
endmodule
