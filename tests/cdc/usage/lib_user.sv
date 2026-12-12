// Top for the `-v <file>` regression (inp-06): instantiates a module that
// lives only in lib_cell.sv.
module usage_lib_user (
    input  logic clk,
    input  logic d,
    output logic q
);
    usage_lib_cell u_cell (.clk(clk), .d(d), .q(q));
endmodule
