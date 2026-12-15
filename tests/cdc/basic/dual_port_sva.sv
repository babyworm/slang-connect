module dual_port_ram(input logic clk_a, clk_b, input logic [1:0] addr_a, addr_b,
                     input logic [7:0] data, output logic [7:0] qa, qb);
    logic [7:0] mem [4];

    always @(posedge clk_a) begin
        for (int i = 0; i < 2; i++)
            mem[addr_a][4*i +: 4] <= data[4*i +: 4];
        qa <= mem[addr_a];
    end
    always @(posedge clk_b) begin
        mem[addr_b] <= data;
        qb <= mem[addr_b];
    end
endmodule

module dual_port_sva(input logic clk_a, clk_b, input logic [7:0] data,
                     output logic [7:0] qa, qb);
    dual_port_ram u_ram(clk_a, clk_b, data[1:0], data[3:2], data, qa, qb);
endmodule

module dual_port_fields(input logic clk_a, clk_b, input logic [3:0] data,
                        output logic qa, qb);
    typedef struct packed {logic value, other;} row_t;
    typedef struct packed {logic [1:0] addr;} req_t;
    row_t mem [4];
    wire req_t req = {data[1:0]};

    always @(posedge clk_a) begin
        mem[req.addr].value <= data[2];
        qa <= mem[req.addr].value;
    end
    always @(posedge clk_b) begin
        automatic logic [1:0] local_addr;
        local_addr = data[3:2];
        mem[local_addr].value <= data[0];
        qb <= mem[local_addr].value;
    end
endmodule
