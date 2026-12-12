// clk_b UART receive registers capture the XOR of two clk_a flops, with the
// XOR written in ways the connectivity missed:
//   * u_rx_comb: an always_comb in the UART that sets a default first
//     (`mix = '0; if (sel) mix = i_data ^ i_key;`): only the first write
//     to a net in an always_comb counted;
//   * u_rx_wire: a net declaration assignment in the UART
//     (`wire [7:0] mix = i_data ^ i_key;`), which was no driver;
//   * u_rx_parent: the same always_comb in the parent;
//   * u_rx_func: a function call in the input port connection
//     (`.i_data(mixf(data, key))`), whose arguments were not read.
// None has a synchronizer, so each clk_a operand is an Ac_cdc01 VIOLATION.
// Only u_rx_parent's 2 used to be found (none before the walk through the
// instance hierarchy).
// Expected: 8 crossings, all VIOLATION, exit 8.

module xor_more_bus (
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

module xor_more_rx (
    input  logic       i_clk_uart,
    input  logic [7:0] i_data,
    output logic [7:0] o_rx
);
    logic [7:0] data_q;
    always_ff @(posedge i_clk_uart) data_q <= i_data;
    assign o_rx = data_q;
endmodule

module xor_more_rx_comb (
    input  logic       i_clk_uart,
    input  logic       i_sel,
    input  logic [7:0] i_data,
    input  logic [7:0] i_key,
    output logic [7:0] o_rx
);
    logic [7:0] mix, data_q;
    always_comb begin
        mix = '0;
        if (i_sel) mix = i_data ^ i_key;
    end
    always_ff @(posedge i_clk_uart) data_q <= mix;
    assign o_rx = data_q;
endmodule

module xor_more_rx_wire (
    input  logic       i_clk_uart,
    input  logic [7:0] i_data,
    input  logic [7:0] i_key,
    output logic [7:0] o_rx
);
    logic [7:0] data_q;
    wire  [7:0] mix = i_data ^ i_key;
    always_ff @(posedge i_clk_uart) data_q <= mix;
    assign o_rx = data_q;
endmodule

module xor_comb_netdecl_func (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic       sel,
    input  logic [7:0] d,
    output logic [7:0] rx_comb,
    output logic [7:0] rx_wire,
    output logic [7:0] rx_parent,
    output logic [7:0] rx_func
);
    logic [7:0] data, key, mix;

    function automatic logic [7:0] mixf(input logic [7:0] x, input logic [7:0] y);
        return x ^ y;
    endfunction

    xor_more_bus u_bus (.i_clk(clk_a), .i_d(d), .o_data(data), .o_key(key));

    xor_more_rx_comb u_rx_comb (.i_clk_uart(clk_b), .i_sel(sel), .i_data(data), .i_key(key), .o_rx(rx_comb));
    xor_more_rx_wire u_rx_wire (.i_clk_uart(clk_b), .i_data(data), .i_key(key), .o_rx(rx_wire));

    always_comb begin
        mix = '0;
        if (sel) mix = data ^ key;
    end
    xor_more_rx u_rx_parent (.i_clk_uart(clk_b), .i_data(mix), .o_rx(rx_parent));

    xor_more_rx u_rx_func (.i_clk_uart(clk_b), .i_data(mixf(data, key)), .o_rx(rx_func));
endmodule
