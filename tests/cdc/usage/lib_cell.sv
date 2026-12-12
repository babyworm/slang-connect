// Library file for the `-v <file>` regression (inp-06): only resolved when
// slang receives it as a library file.
module usage_lib_cell (
    input  logic clk,
    input  logic d,
    output logic q
);
    always_ff @(posedge clk) q <= d;
endmodule
