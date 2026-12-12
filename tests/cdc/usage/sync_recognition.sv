// Synchronizer recognition from structure, not names
// (tests/test_cdc_cli_usage.sh).

// A binary counter synchronized bit by bit: every bit can change on one
// clock, so each crossing is an Ac_cdc04 wide-bus CAUTION, as when it is
// synchronized as a vector; neither a gray code nor a Johnson counter.
module cnt_bitwise (input logic clk_a, clk_b, output logic [7:0] q);
    logic [7:0] wr_count, s1, s2;
    always_ff @(posedge clk_a) wr_count <= wr_count + 8'd1;
    for (genvar i = 0; i < 8; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= wr_count[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

// A gray-coded FIFO write pointer synchronized bit by bit: INFO async_fifo.
module gray_ptr_bitwise (input logic clk_a, clk_b, rst_n, inc, output logic [3:0] q);
    logic [3:0] wbin, wbin_next, wptr_q, s1, s2;
    assign wbin_next = wbin + inc;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin wbin <= '0; wptr_q <= '0; end
        else begin wbin <= wbin_next; wptr_q <= wbin_next ^ (wbin_next >> 1); end
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= wptr_q[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

// Data captured under an enable synchronized from the data's own domain:
// INFO mux_sync, and the enable crossing is not a reconvergence finding.
module en_capture_if (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a, v_s1, v_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; end
    always_ff @(posedge clk_b) if (v_s2) dout <= data_a;
endmodule

module en_capture_ternary (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a, v_s1, v_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; end
    always_ff @(posedge clk_b) dout <= v_s2 ? data_a : dout;
endmodule

// Bundled data with a toggle req/ack handshake.
module en_capture_reqack (input logic clk_a, clk_b, rst_n, send, input logic [7:0] d_in,
                          output logic [7:0] dout);
    logic req_a, req_s1, req_s2, ack_b, ack_s1, ack_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; end
        else if (send && req_a == ack_s2) begin req_a <= ~req_a; data_a <= d_in; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin req_s1 <= 1'b0; req_s2 <= 1'b0; end
        else begin req_s1 <= req_a; req_s2 <= req_s1; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack_b <= 1'b0; dout <= '0; end
        else if (req_s2 != ack_b) begin ack_b <= req_s2; dout <= data_a; end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin ack_s1 <= 1'b0; ack_s2 <= 1'b0; end
        else begin ack_s1 <= ack_b; ack_s2 <= ack_s1; end
endmodule

// The enable is not synchronized: still an Ac_cdc01 VIOLATION.
module en_capture_unsynced (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) if (v_a) dout <= data_a;
endmodule

// The enable is synchronized from a third domain: still a VIOLATION.
module en_capture_other_domain (input logic clk_a, clk_b, clk_c, v_in, input logic [7:0] d_in,
                                output logic [7:0] dout);
    logic v_c, v_s1, v_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_c) v_c <= v_in;
    always_ff @(posedge clk_a) data_a <= d_in;
    always_ff @(posedge clk_b) begin v_s1 <= v_c; v_s2 <= v_s1; end
    always_ff @(posedge clk_b) if (v_s2) dout <= data_a;
endmodule

// A synchronized clear is not a load enable: data_a loads on every clock
// the clear is low, so the crossing stays a VIOLATION.
module en_capture_clear (input logic clk_a, clk_b, c_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic clr_a, clr_s1, clr_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin clr_a <= c_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin clr_s1 <= clr_a; clr_s2 <= clr_s1; end
    always_ff @(posedge clk_b) if (clr_s2) dout <= '0; else dout <= data_a;
endmodule

// The enable must gate every load: OR-ed with an input port or a local
// free-running flop, active low, or a select whose two arms both load the
// data, it does not, and the crossing stays a VIOLATION.
module en_or_port (input logic clk_a, clk_b, v_in, force_ld, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a, v_s1, v_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; end
    always_ff @(posedge clk_b) if (v_s2 || force_ld) dout <= data_a;
endmodule

module en_or_tick (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a, v_s1, v_s2, tick;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; tick <= ~tick; end
    always_ff @(posedge clk_b) if (v_s2 || tick) dout <= data_a;
endmodule

module en_active_low (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a, v_s1, v_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; end
    always_ff @(posedge clk_b) if (!v_s2) dout <= data_a;
endmodule

module en_select_both (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a, v_s1, v_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; end
    always_ff @(posedge clk_b) dout <= v_s2 ? data_a : data_a + 8'd1;
endmodule

// An edge-detected enable (v_s2 & ~v_s3) gates every load: INFO mux_sync.
module en_pulse (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a, v_s1, v_s2, v_s3;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; v_s3 <= v_s2; end
    always_ff @(posedge clk_b) if (v_s2 & ~v_s3) dout <= data_a;
endmodule

// A third-domain term reaching the enable through a net is not a
// destination-domain flop: the crossing stays a VIOLATION.
module en_net_third_domain (input logic clk_a, clk_b, clk_c, v_in, e_in, input logic [7:0] d_in,
                            output logic [7:0] dout);
    logic v_a, v_s1, v_s2, en_c, en_x;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_c) en_c <= e_in;
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; end
    assign en_x = en_c;
    always_ff @(posedge clk_b) if (v_s2 && en_x) dout <= data_a;
endmodule

// The enable a generate block reads is the one it declares (a raw copy of
// v_a), not the module's synchronized v_s2 of the same name.
module en_shadowed (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout,
                    output logic vo);
    logic v_a, v_s1, v_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; end
    assign vo = v_s2;
    if (1) begin : g
        logic v_s2;
        assign v_s2 = v_a;
        always_ff @(posedge clk_b) if (v_s2) dout <= data_a;
    end
endmodule

// A generate block reading the module's synchronized v_s2: INFO mux_sync.
module en_in_generate (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a, v_s1, v_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; end
    if (1) begin : g
        always_ff @(posedge clk_b) if (v_s2) dout <= data_a;
    end
endmodule

// The enable is the 2nd stage of a 3-stage chain: enough for the default
// --sync-stages 2, not for --sync-stages 3.
module en_mid_stage (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout,
                     output logic vo);
    logic v_a, v_s1, v_s2, v_s3;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; v_s3 <= v_s2; end
    always_ff @(posedge clk_b) if (v_s2) dout <= data_a;
    assign vo = v_s3;
endmodule

// A gray conversion only gives one-bit steps of a counter stepping by one:
// the gray code of a data register, of a counter stepping by two, or of an
// input port is a plain wide bus (Ac_cdc04).
module gray_of_data (input logic clk_a, clk_b, rst_n, input logic [3:0] din, output logic [3:0] q);
    logic [3:0] x, g, s1, s2;
    always_ff @(posedge clk_a) x <= din;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= '0; else g <= x ^ (x >> 1);
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= g[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

module gray_step2 (input logic clk_a, clk_b, rst_n, output logic [3:0] q);
    logic [3:0] b, g, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) b <= '0; else b <= b + 4'd2;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= '0; else g <= b ^ (b >> 1);
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= g[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

module gray_of_port (input logic clk_a, clk_b, input logic [3:0] din, output logic [3:0] q);
    logic [3:0] g, s1, s2;
    always_ff @(posedge clk_a) g <= din ^ (din >> 1);
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= g[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

// The gray code of a counter stepping by one, reset to the gray code of the
// counter's reset (0101 -> 0111): INFO gray_code.
module gray_of_counter (input logic clk_a, clk_b, rst_n, output logic [3:0] q);
    logic [3:0] b, g, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) b <= 4'b0101; else b <= b + 1'b1;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= 4'b0111; else g <= b ^ (b >> 1);
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= g[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

// A load condition that also reads the first (possibly metastable) stage of
// a synchronizer, of another chain from the same domain, of its own chain,
// or of a chain from a third domain, may load some bits and not others: the
// crossing stays a VIOLATION.
module en_and_first_stage (input logic clk_a, clk_b, v_in, w_in, input logic [7:0] d_in,
                           output logic [7:0] dout, output logic wo);
    logic v_a, w_a, v_s1, v_s2, w_s1, w_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; w_a <= w_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; w_s1 <= w_a; w_s2 <= w_s1; end
    always_ff @(posedge clk_b) if (v_s2 && w_s1) dout <= data_a;
    assign wo = w_s2;
endmodule

module en_and_own_first_stage (input logic clk_a, clk_b, v_in, input logic [7:0] d_in, output logic [7:0] dout);
    logic v_a, v_s1, v_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; end
    always_ff @(posedge clk_b) if (v_s2 && v_s1) dout <= data_a;
endmodule

module en_and_third_first_stage (input logic clk_a, clk_b, clk_c, v_in, w_in, input logic [7:0] d_in,
                                 output logic [7:0] dout, output logic wo);
    logic v_a, w_c, v_s1, v_s2, w_s1, w_s2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin v_a <= v_in; data_a <= d_in; end
    always_ff @(posedge clk_c) w_c <= w_in;
    always_ff @(posedge clk_b) begin v_s1 <= v_a; v_s2 <= v_s1; w_s1 <= w_c; w_s2 <= w_s1; end
    always_ff @(posedge clk_b) if (v_s2 && w_s1) dout <= data_a;
    assign wo = w_s2;
endmodule

// A gray register that samples a free-running counter only now and then
// skips counts: a wide bus (Ac_cdc04), bit by bit or as a vector.
module gray_sampled (input logic clk_a, clk_b, rst_n, smp, output logic [3:0] q);
    logic [3:0] b, g, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) b <= '0; else b <= b + 1'b1;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= '0; else if (smp) g <= b ^ (b >> 1);
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= g[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

module gray_sampled_vec (input logic clk_a, clk_b, rst_n, smp, output logic [3:0] q);
    logic [3:0] b, g, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) b <= '0; else b <= b + 1'b1;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= '0; else if (smp) g <= b ^ (b >> 1);
    always_ff @(posedge clk_b) begin s1 <= g; s2 <= s1; end
    assign q = s2;
endmodule

// The gray register updates under the same enable as its counter: INFO gray_code.
module gray_same_enable (input logic clk_a, clk_b, rst_n, en, output logic [3:0] q);
    logic [3:0] b, g, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin b <= '0; g <= '0; end
        else if (en) begin b <= b + 1'b1; g <= b ^ (b >> 1); end
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= g[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

// The gray conversion reads a next-value net with a different step than the
// counter takes (b + inc2 against b + inc): a wide bus (Ac_cdc04).
module gray_other_step (input logic clk_a, clk_b, rst_n, inc, inc2, output logic [3:0] q);
    logic [3:0] b, bn, g, s1, s2;
    assign bn = b + inc2;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) b <= '0; else b <= b + inc;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= '0; else g <= bn ^ (bn >> 1);
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= g[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

// The gray register resets to 0110 while its counter resets to 0, so its
// first update changes several bits: a wide bus (Ac_cdc04).
module gray_reset_mismatch (input logic clk_a, clk_b, rst_n, output logic [3:0] q);
    logic [3:0] b, g, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) b <= '0; else b <= b + 1'b1;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= 4'b0110; else g <= b ^ (b >> 1);
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= g[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule
