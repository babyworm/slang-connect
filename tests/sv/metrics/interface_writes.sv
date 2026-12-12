// Writes into an interface instance through a modport port: a subroutine
// of the interface called as a statement (b.set(a)), a task of the module
// that assigns b.data, and a direct assignment. The written signal is the
// interface instance's (bus.data), never one invented under the caller
// (s.data); a read of b.data stays approximate (HierarchicalValue) but its
// cone goes on at bus.data, so each write's event names the roots it
// reaches.
//
// Expected (test_metrics_extraction.sh, --emit-raw-graph):
//   ifc_set_top     y approximate, source_inputs 1 (a); function_call event
//                   "function set called as a statement is not inlined"
//                   naming output:y; no s.data in the raw graph, and
//                   bus.data is driven
//   ifc_put_top     interface task put() calls set(): task_call event
//                   naming output:y, source_inputs 1
//   ifc_mtask_top   module task wr() assigns b.data: task_call event naming
//                   output:y, source_inputs 1 (no write was recorded before)
//   ifc_direct_top  always_comb b.data = a: no assignment_target event,
//                   y approximate only through the HierarchicalValue read,
//                   source_inputs 1

interface wr_if;
    logic [7:0] data;
    function automatic void set(input logic [7:0] v);
        data = v;
    endfunction
    task automatic put(input logic [7:0] v);
        set(v);
    endtask
    modport src (output data, import set, import put);
    modport dst (input data);
endinterface

module wr_dst (wr_if.dst b, output logic [7:0] y);
    assign y = b.data + 8'd1;
endmodule

module wr_set (wr_if.src b, input logic [7:0] a);
    always_comb b.set(a);
endmodule

module ifc_set_top (input logic [7:0] a, output logic [7:0] y);
    wr_if bus ();
    wr_set s (.b(bus), .a(a));
    wr_dst d (.b(bus), .y(y));
endmodule

module wr_put (wr_if.src b, input logic [7:0] a);
    always_comb b.put(a);
endmodule

module ifc_put_top (input logic [7:0] a, output logic [7:0] y);
    wr_if bus ();
    wr_put s (.b(bus), .a(a));
    wr_dst d (.b(bus), .y(y));
endmodule

module wr_mtask (wr_if.src b, input logic [7:0] a);
    task automatic wr(input logic [7:0] v);
        b.data = v ^ 8'h0f;
    endtask
    always_comb wr(a);
endmodule

module ifc_mtask_top (input logic [7:0] a, output logic [7:0] y);
    wr_if bus ();
    wr_mtask s (.b(bus), .a(a));
    wr_dst d (.b(bus), .y(y));
endmodule

module wr_direct (wr_if.src b, input logic [7:0] a);
    always_comb b.data = a;
endmodule

module ifc_direct_top (input logic [7:0] a, output logic [7:0] y);
    wr_if bus ();
    wr_direct s (.b(bus), .a(a));
    wr_dst d (.b(bus), .y(y));
endmodule
