module lane_src #(parameter int W = 8) (output logic [W-1:0] o_data);
    assign o_data = '1;
endmodule

module lane_sink #(parameter int W = 8) (input logic [W-1:0] i_data);
endmodule

module output_slice;
    logic [7:0] n;
    lane_src u_s(.o_data(n[7:4]));
    lane_sink u_k(.i_data(n));
endmodule

module input_slice;
    logic [7:0] n;
    lane_src u_s(.o_data(n));
    lane_sink u_k(.i_data(n[7:4]));
endmodule

module ascending_slice;
    logic [0:7] n;
    lane_src u_s(.o_data(n));
    lane_sink u_k(.i_data(n[0:3]));
endmodule

module assign_slice;
    logic [7:0] n;
    logic [3:0] m;
    lane_src u_s(.o_data(n));
    assign m = n[3:0];
    lane_sink u_k(.i_data(m));
endmodule

module narrow_copy;
    logic [3:0] n, m;
    lane_src u_s(.o_data(n));
    always_comb m = n;
    lane_sink u_k(.i_data(m));
endmodule

module matching_slice;
    logic [7:0] n;
    lane_src u_s(.o_data(n));
    lane_sink #(.W(4)) u_k(.i_data(n[7:4]));
endmodule

module low_only;
    logic [7:0] n;
    lane_src #(.W(4)) u_s(.o_data(n[3:0]));
    lane_sink u_k(.i_data(n));
endmodule

module high_tied;
    logic [7:0] n;
    lane_src #(.W(4)) u_s(.o_data(n[3:0]));
    assign n[7:4] = '0;
    lane_sink u_k(.i_data(n));
endmodule

module high_reg(input logic clk);
    logic [7:0] n;
    lane_src #(.W(4)) u_s(.o_data(n[3:0]));
    always_ff @(posedge clk) n[7:4] <= 4'hf;
    lane_sink u_k(.i_data(n));
endmodule

module split_ok;
    wire [7:0] n;
    lane_src #(.W(4)) u_s(.o_data(n[3:0]));
    lane_src #(.W(4)) u_t(.o_data(n[7:4]));
    lane_sink u_k(.i_data(n));
endmodule

module split_gap;
    wire [7:0] n;
    lane_src #(.W(4)) u_s(.o_data(n[3:0]));
    lane_src #(.W(4)) u_t(.o_data(n[5:2]));
    lane_sink u_k(.i_data(n));
endmodule

module no_driver;
    wire [7:0] n;
    lane_sink u_k(.i_data(n));
endmodule

module padded_slice;
    logic [7:0] n;
    lane_src u_s(.o_data(n));
    lane_sink u_k(.i_data({4'b0, n[7:4]}));
endmodule

module sized_slice;
    logic [7:0] n;
    lane_src u_s(.o_data(n));
    lane_sink u_k(.i_data(8'(n[7:4])));
endmodule

module signed_copy;
    logic signed [3:0] n, m;
    lane_src #(.W(4)) u_s(.o_data(n));
    always_comb m = n;
    lane_sink u_k(.i_data(m));
endmodule

module indexed_gap;
    logic [0:7] n;
    assign n[0 +: 2] = 2'b00;
    assign n[4 +: 2] = 2'b11;
    lane_sink u_k(.i_data(n));
endmodule

module dynamic_write(input logic [2:0] idx);
    logic [7:0] n;
    always_comb n[idx] = 1'b0;
    lane_sink u_k(.i_data(n));
endmodule

module offset_bit;
    logic [15:8] n;
    lane_src u_s(.o_data(n));
    lane_sink u_k(.i_data(n[11]));
endmodule

module sized_gap;
    logic [7:0] n;
    assign n[7:6] = '1;
    lane_sink u_k(.i_data(8'(n[7:4])));
endmodule

module padded_gap;
    logic [7:0] n;
    assign n[1:0] = '0;
    lane_sink u_k(.i_data({n[3:0], 4'h0}));
endmodule

module signed_gap;
    logic signed [3:0] n;
    assign n[1:0] = '0;
    lane_sink u_k(.i_data(n));
endmodule

module indirect_writes;
    logic [7:0] n, m;
    task automatic fill(ref logic [7:0] data);
        data = '0;
    endtask
    initial fill(n);
    always_comb {>>{m}} = 8'hff;
    lane_sink u_n(.i_data(n));
    lane_sink u_m(.i_data(m));
endmodule

module wide_slice;
    logic [15:0] n;
    lane_src #(.W(16)) u_s(.o_data(n));
    lane_sink u_k(.i_data(n[7:4]));
endmodule
