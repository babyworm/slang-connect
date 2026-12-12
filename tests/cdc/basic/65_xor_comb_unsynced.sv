// clk_b UART receive registers capture the XOR of two clk_a flops computed
// inside the UART, in an assign (u_rx_assign) and in an always_comb
// (u_rx_comb), with no synchronizer. The logic adds a glitch hazard to the
// missing synchronizer; it does not replace it. These used to be reported
// as Ac_cdc02 CAUTIONs (exit 0 without --strict); each clk_a operand is now
// an Ac_cdc01 VIOLATION whose recommendation also names the logic.
// Expected: 4 crossings, all VIOLATION, exit 4.

module xor_comb_bus (
    input  logic       i_clk,
    input  logic [7:0] i_d,
    output logic [7:0] o_data,
    output logic [7:0] o_key
);
    always_ff @(posedge i_clk) begin
        o_data <= i_d;
        o_key  <= ~i_d;
    end
endmodule

module xor_comb_rx_assign (
    input  logic       i_clk_uart,
    input  logic [7:0] i_data,
    input  logic [7:0] i_key,
    output logic [7:0] o_rx
);
    logic [7:0] mix, data_q;
    assign mix = i_data ^ i_key;
    always_ff @(posedge i_clk_uart) data_q <= mix;
    assign o_rx = data_q;
endmodule

module xor_comb_rx_comb (
    input  logic       i_clk_uart,
    input  logic [7:0] i_data,
    input  logic [7:0] i_key,
    output logic [7:0] o_rx
);
    logic [7:0] mix, data_q;
    always_comb mix = i_data ^ i_key;
    always_ff @(posedge i_clk_uart) data_q <= mix;
    assign o_rx = data_q;
endmodule

module xor_comb_unsynced (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic [7:0] d,
    output logic [7:0] rx_assign,
    output logic [7:0] rx_comb
);
    logic [7:0] data, key;
    xor_comb_bus       u_bus (.i_clk(clk_a), .i_d(d), .o_data(data), .o_key(key));
    xor_comb_rx_assign u_rx_assign (.i_clk_uart(clk_b), .i_data(data), .i_key(key), .o_rx(rx_assign));
    xor_comb_rx_comb   u_rx_comb (.i_clk_uart(clk_b), .i_data(data), .i_key(key), .o_rx(rx_comb));
endmodule
