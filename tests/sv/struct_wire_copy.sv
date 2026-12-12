typedef struct packed {
    logic [3:0] hi;
    logic [3:0] lo;
} pair_t;

module nibble_source(output wire [3:0] data);
    assign data = '1;
endmodule

module byte_sink(input wire [7:0] data);
endmodule

module split_struct;
    wire [7:0] a, y;
    wire pair_t s;
    nibble_source lower(a[3:0]);
    nibble_source upper(a[7:4]);
    assign s = a;
    assign y = s;
    byte_sink sink(y);
endmodule

module split_wire;
    wire [7:0] a, y;
    nibble_source lower(a[3:0]);
    nibble_source upper(a[7:4]);
    assign y = a;
    byte_sink sink(y);
endmodule

module missing_input;
    wire [7:0] a, y;
    pair_t s;
    nibble_source lower(a[3:0]);
    assign s = a;
    assign y = s;
    byte_sink sink(y);
endmodule

module missing_field;
    wire [7:0] a, y;
    pair_t s;
    nibble_source lower(a[3:0]);
    assign s.lo = a[3:0];
    assign y = s;
    byte_sink sink(y);
endmodule

module missing_swapped;
    wire [7:0] a, y;
    pair_t s;
    nibble_source lower(a[3:0]);
    always_comb s = a;
    assign y = {s.lo, s.hi};
    byte_sink sink(y);
endmodule

module tied_field;
    wire [7:0] a, y;
    pair_t s;
    nibble_source lower(a[3:0]);
    assign s.lo = a[3:0];
    assign s.hi = '0;
    assign y = s;
    byte_sink sink(y);
endmodule

module other_writer;
    wire [7:0] a, y;
    wire pair_t s;
    nibble_source lower(a[3:0]);
    assign s = a;
    assign y = s;
    assign y[7:4] = 4'hf;
    byte_sink sink(y);
endmodule

module byte_source(output wire [7:0] data);
    assign data = '1;
endmodule

module nibble_sink(input wire [3:0] data);
endmodule

module field_reader(input pair_t bus);
    nibble_sink sink(bus.hi);
endmodule

module selected_load;
    wire [7:0] a;
    pair_t s;
    byte_source source(a);
    assign s = a;
    field_reader reader(s);
endmodule
