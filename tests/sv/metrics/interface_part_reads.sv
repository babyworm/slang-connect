// A constant part or field select of a signal reached through a
// hierarchical reference reads only that part, as it does for a named
// signal: the writers of the other parts stay out of the cone. The read
// stays approximate (HierarchicalValue), so the cone is a lower bound.
//
// Expected (test_metrics_extraction.sh, --emit-raw-graph): y approximate,
// one expression event "unsupported expression kind: HierarchicalValue"
// naming output:y, source_inputs 1, and the read is keyed by its part:
//   ipr_field_top  b.req.addr of a packed struct that two modules write
//                  field by field: reads bus.req[15:8] (addr only)
//   ipr_part_top   b.data[7:4] of a member written in halves: reads
//                  bus.data[7:4] (hi only)
//   ipr_down_top   u.x[7:4], a downward path into an instance: reads
//                  u.x[7:4] (p only)

typedef struct packed { logic [7:0] addr; logic [7:0] data; } ipr_req_t;

interface ipr_req_if;
    ipr_req_t req;
    modport src (output req);
    modport dst (input req);
endinterface

module ipr_addr_drv (ipr_req_if.src b, input logic [7:0] addr);
    assign b.req.addr = addr;
endmodule

module ipr_data_drv (ipr_req_if.src b, input logic [7:0] data);
    assign b.req.data = data;
endmodule

module ipr_addr_rd (ipr_req_if.dst b, output logic [7:0] y);
    assign y = b.req.addr;
endmodule

module ipr_field_top (input logic [7:0] addr, data, output logic [7:0] y);
    ipr_req_if bus ();
    ipr_addr_drv ua (.b(bus), .addr(addr));
    ipr_data_drv ud (.b(bus), .data(data));
    ipr_addr_rd ur (.b(bus), .y(y));
endmodule

interface ipr_data_if;
    logic [7:0] data;
    modport dst (input data);
endinterface

module ipr_hi_rd (ipr_data_if.dst b, output logic [3:0] y);
    assign y = b.data[7:4];
endmodule

module ipr_part_top (input logic [3:0] hi, lo, output logic [3:0] y);
    ipr_data_if bus ();
    assign bus.data[7:4] = hi;
    assign bus.data[3:0] = lo;
    ipr_hi_rd r (.b(bus), .y(y));
endmodule

module ipr_leaf (input logic [3:0] p, q);
    logic [7:0] x;
    assign x[7:4] = p;
    assign x[3:0] = q;
endmodule

module ipr_down_top (input logic [3:0] p, q, output logic [3:0] y);
    ipr_leaf u (.p(p), .q(q));
    assign y = u.x[7:4];
endmodule
