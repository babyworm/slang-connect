// Registers declared in unnamed begin/end blocks of different always_ff
// blocks are different registers (ME-9): each gets its own ff_d root,
// named unnamedblk<N>.<var> after its block.
//
// Expected (test_metrics_extraction.sh):
//   ff_d unnamedblk1.r: the adder only (gate 40)
//   ff_d unnamedblk2.r: the multiplier only (gate 128)

module unnamed_block_regs (
    input  logic       clk,
    input  logic [7:0] a, b,
    output logic [7:0] y0, y1
);
    always_ff @(posedge clk) begin
        logic [7:0] r;
        r <= a + b;
        y0 <= r;
    end
    always_ff @(posedge clk) begin
        logic [7:0] r;
        r <= a * b;
        y1 <= r;
    end
endmodule
