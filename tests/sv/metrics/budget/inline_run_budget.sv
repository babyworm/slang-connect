// Inlining shares one budget across the whole design: each fN calls f(N-1)
// twice, so every call of f16 alone reaches the 65536 nodes-and-calls
// budget of one outermost call (about 80 MB). Called from 64 places, the
// design stops inlining once 524288 nodes and calls are spent; the rest of
// the calls become approximate values with an inline_budget event.
// Kept out of tests/sv/metrics/*.sv so the fixture sweep does not run it
// twice: tests/test_metrics_inline_budget.sh checks it.
//
// Expected (test_metrics_inline_budget.sh):
//   run_budget  y approximate; an inline_budget event "function fN is not
//               inlined: inlining budget exceeded (524288 nodes and calls
//               for the whole design)" naming output:y; peak RSS under
//               1 GiB
//   crc_many    64 calls of a 64-step CRC function stay inlined in full:
//               exact, no unsupported[] entry

module run_budget (input logic [7:0] a, output logic [64*8-1:0] y);
    function automatic logic [7:0] f0(input logic [7:0] x);
        return x + 8'd1;
    endfunction
    function automatic logic [7:0] f1(input logic [7:0] x);
        return f0(x) ^ f0(x + 8'd1);
    endfunction
    function automatic logic [7:0] f2(input logic [7:0] x);
        return f1(x) ^ f1(x + 8'd1);
    endfunction
    function automatic logic [7:0] f3(input logic [7:0] x);
        return f2(x) ^ f2(x + 8'd1);
    endfunction
    function automatic logic [7:0] f4(input logic [7:0] x);
        return f3(x) ^ f3(x + 8'd1);
    endfunction
    function automatic logic [7:0] f5(input logic [7:0] x);
        return f4(x) ^ f4(x + 8'd1);
    endfunction
    function automatic logic [7:0] f6(input logic [7:0] x);
        return f5(x) ^ f5(x + 8'd1);
    endfunction
    function automatic logic [7:0] f7(input logic [7:0] x);
        return f6(x) ^ f6(x + 8'd1);
    endfunction
    function automatic logic [7:0] f8(input logic [7:0] x);
        return f7(x) ^ f7(x + 8'd1);
    endfunction
    function automatic logic [7:0] f9(input logic [7:0] x);
        return f8(x) ^ f8(x + 8'd1);
    endfunction
    function automatic logic [7:0] f10(input logic [7:0] x);
        return f9(x) ^ f9(x + 8'd1);
    endfunction
    function automatic logic [7:0] f11(input logic [7:0] x);
        return f10(x) ^ f10(x + 8'd1);
    endfunction
    function automatic logic [7:0] f12(input logic [7:0] x);
        return f11(x) ^ f11(x + 8'd1);
    endfunction
    function automatic logic [7:0] f13(input logic [7:0] x);
        return f12(x) ^ f12(x + 8'd1);
    endfunction
    function automatic logic [7:0] f14(input logic [7:0] x);
        return f13(x) ^ f13(x + 8'd1);
    endfunction
    function automatic logic [7:0] f15(input logic [7:0] x);
        return f14(x) ^ f14(x + 8'd1);
    endfunction
    function automatic logic [7:0] f16(input logic [7:0] x);
        return f15(x) ^ f15(x + 8'd1);
    endfunction
    for (genvar k = 0; k < 64; k++) begin : g
        assign y[k*8 +: 8] = f16(a ^ 8'(k));
    end
endmodule

module crc_many (input logic [64*64-1:0] d, input logic [31:0] c,
                 output logic [32*64-1:0] y);
    function automatic logic [31:0] crc32_d64(input logic [63:0] data, input logic [31:0] crc);
        logic [31:0] n;
        n = crc;
        for (int i = 63; i >= 0; i--) begin
            if (n[31] ^ data[i])
                n = {n[30:0], 1'b0} ^ 32'h04C11DB7;
            else
                n = {n[30:0], 1'b0};
        end
        return n;
    endfunction
    always_comb
        for (int k = 0; k < 64; k++) y[k*32 +: 32] = crc32_d64(d[k*64 +: 64], c);
endmodule
