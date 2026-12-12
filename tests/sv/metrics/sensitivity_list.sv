// Explicit sensitivity lists (ME-6): a list naming every signal the block
// reads is the same as always @*; one that misses a signal is approximate
// and reported in unsupported[] with its location and roots.
//
// Expected (test_metrics_extraction.sh):
//   sens_full     y: raw 4 (2 ops, mux, assign), not approximate, no events
//   sens_missing  y: approximate; one sensitivity_list event naming b,
//                 at line 30, affecting output:y; z (always @*) is exact
//   delay_always  y: approximate; one procedural_block event (no @* or edge
//                 event control) at line 39, affecting output:y

module sens_full (
    input  wire [7:0] a, b,
    input  wire       sel,
    output reg  [7:0] y
);
    always @(a or b or sel)
        if (sel) y = a + b;
        else     y = a - b;
endmodule

module sens_missing (
    input  wire [7:0] a, b,
    input  wire       sel,
    output reg  [7:0] y,
    output reg  [7:0] z
);
    always @* z = a & b;

    always @(a or sel)
        if (sel) y = a + b;
        else     y = a - b;
endmodule

module delay_always (
    input  wire [7:0] a,
    output reg  [7:0] y
);
    always #1 y = a + 8'd1;
endmodule
