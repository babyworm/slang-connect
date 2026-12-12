// clk_b UART receive registers capture the XOR of two clk_a flops, with the
// XOR at a module boundary:
//   * u_rx_port: in the input port connection (.i_data(data ^ key));
//   * u_rx_assign: in a two-source assign of the parent;
//   * u_rx_out: behind the source module's output port (assign o_mix = ...);
//   * u_rx_wrap: two levels up, through a wrapper's plain port.
// None has a synchronizer, so each clk_a operand is an Ac_cdc01 VIOLATION.
// These used to be missed entirely (0 crossings, exit 0): the connectivity
// name maps follow only plain port connections and flop outputs.
// u_rx_same captures data ^ key in clk_a itself: no crossing.
// Expected: 8 crossings, all VIOLATION, exit 8.

module xor_boundary_bus (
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

module xor_boundary_mix (
    input  logic       i_clk,
    input  logic [7:0] i_d,
    output logic [7:0] o_mix
);
    logic [7:0] data_q, key_q;
    always_ff @(posedge i_clk) begin
        data_q <= i_d;
        key_q  <= ~i_d;
    end
    assign o_mix = data_q ^ key_q;
endmodule

module xor_boundary_rx (
    input  logic       i_clk_uart,
    input  logic [7:0] i_data,
    output logic [7:0] o_rx
);
    logic [7:0] data_q;
    always_ff @(posedge i_clk_uart) data_q <= i_data;
    assign o_rx = data_q;
endmodule

module xor_boundary_wrap (
    input  logic       i_clk,
    input  logic [7:0] i_data,
    output logic [7:0] o_rx
);
    xor_boundary_rx u_core (.i_clk_uart(i_clk), .i_data(i_data), .o_rx(o_rx));
endmodule

module xor_boundary_logic (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic [7:0] d,
    output logic [7:0] rx_port,
    output logic [7:0] rx_assign,
    output logic [7:0] rx_out,
    output logic [7:0] rx_wrap,
    output logic [7:0] rx_same
);
    logic [7:0] data, key, mix_assign, mix_out;
    xor_boundary_bus u_bus (.i_clk(clk_a), .i_d(d), .o_data(data), .o_key(key));
    xor_boundary_mix u_mix (.i_clk(clk_a), .i_d(d), .o_mix(mix_out));

    xor_boundary_rx u_rx_port (.i_clk_uart(clk_b), .i_data(data ^ key), .o_rx(rx_port));

    assign mix_assign = data ^ key;
    xor_boundary_rx u_rx_assign (.i_clk_uart(clk_b), .i_data(mix_assign), .o_rx(rx_assign));

    xor_boundary_rx u_rx_out (.i_clk_uart(clk_b), .i_data(mix_out), .o_rx(rx_out));

    xor_boundary_wrap u_rx_wrap (.i_clk(clk_b), .i_data(data ^ key), .o_rx(rx_wrap));

    xor_boundary_rx u_rx_same (.i_clk_uart(clk_a), .i_data(data ^ key), .o_rx(rx_same));
endmodule
