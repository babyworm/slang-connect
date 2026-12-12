// A call that is not inlined depends on its arguments and on the signals
// its body reads, named in the instance that declares the subroutine. An
// interface subroutine called through a port reads the interface
// instance's signals, so what writes them reaches the caller's roots, and
// the writer's event names those roots.
//
// Expected (test_metrics_extraction.sh, --emit-raw-graph):
//   icr_fn_top    put() writes bus.data and y = b.low() reads it: y
//                 approximate, source_inputs 1 (a); the task_call event of
//                 put() and the function_call event of low() both name
//                 output:y; the call:low node reads bus.data
//   icr_task_top  copy(), an interface task called from an always_comb,
//                 writes q from data, which the top drives from c: y = b.q
//                 approximate, source_inputs 1 (c); the unknown value
//                 copy() writes reads bus.data

interface icr_if;
    logic [7:0] data;
    logic [7:0] q;
    task automatic put(input logic [7:0] v);
        data = v;
    endtask
    function automatic logic [7:0] low();
        return data & 8'h0f;
    endfunction
    task automatic copy();
        q = data;
    endtask
    modport src (output data, import put);
    modport dst (input data, import low);
    modport cp (input data, output q, import copy);
    modport rd (input q);
endinterface

module icr_put (icr_if.src b, input logic [7:0] a);
    always_comb b.put(a);
endmodule

module icr_low (icr_if.dst b, output logic [7:0] y);
    assign y = b.low();
endmodule

module icr_fn_top (input logic [7:0] a, output logic [7:0] y);
    icr_if bus ();
    icr_put w (.b(bus), .a(a));
    icr_low r (.b(bus), .y(y));
endmodule

module icr_copy (icr_if.cp b);
    always_comb b.copy();
endmodule

module icr_q (icr_if.rd b, output logic [7:0] y);
    assign y = b.q;
endmodule

module icr_task_top (input logic [7:0] c, output logic [7:0] y);
    icr_if bus ();
    assign bus.data = c;
    icr_copy k (.b(bus));
    icr_q r (.b(bus), .y(y));
endmodule
