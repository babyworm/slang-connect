// A clk_b UART receive register captures the XOR of two clk_a flops that
// reach it through a module boundary (the operands enter the UART on two
// ports and are combined there, inside the always_ff), and a flop captures
// the XOR of a clk_a flop and a clk_b flop in one module. Neither capture
// has a synchronizer: each clk_a operand is an Ac_cdc01 VIOLATION, the clk_b
// operand is no crossing. svlens already reported these; the fixture guards
// them against regressions in the hierarchy walk.
// Expected: 3 crossings, all VIOLATION, exit 3.

module xor_uart_bus (
    input  logic       i_clk,
    input  logic       i_rst_n,
    input  logic [7:0] i_d,
    output logic [7:0] o_data,
    output logic [7:0] o_key
);
    always_ff @(posedge i_clk or negedge i_rst_n) begin
        if (!i_rst_n) begin
            o_data <= '0;
            o_key  <= '0;
        end else begin
            o_data <= i_d;
            o_key  <= ~i_d;
        end
    end
endmodule

module xor_uart_rx (
    input  logic       i_clk_uart,
    input  logic       i_rst_n,
    input  logic [7:0] i_data,
    input  logic [7:0] i_key,
    output logic [7:0] o_rx
);
    logic [7:0] data_q;
    always_ff @(posedge i_clk_uart or negedge i_rst_n) begin
        if (!i_rst_n) data_q <= '0;
        else          data_q <= i_data ^ i_key;
    end
    assign o_rx = data_q;
endmodule

module xor_uart_capture (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic       rst_n,
    input  logic [7:0] d,
    input  logic       da,
    input  logic       db,
    output logic [7:0] rx,
    output logic       q
);
    logic [7:0] data, key;
    xor_uart_bus u_bus (.i_clk(clk_a), .i_rst_n(rst_n), .i_d(d), .o_data(data), .o_key(key));
    xor_uart_rx  u_uart (.i_clk_uart(clk_b), .i_rst_n(rst_n), .i_data(data), .i_key(key), .o_rx(rx));

    logic a_q, b_q, r;
    always_ff @(posedge clk_a or negedge rst_n) begin
        if (!rst_n) a_q <= 1'b0;
        else        a_q <= da;
    end
    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) b_q <= 1'b0;
        else        b_q <= db;
    end
    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) r <= 1'b0;
        else        r <= a_q ^ b_q;
    end
    assign q = r;
endmodule
