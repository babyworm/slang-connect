// Where a function is declared decides whether it can be inlined: its body
// names signals of the scope that declares it.
//
// Expected (test_metrics_extraction.sh):
//   ifc_fn_two     b0.masked() and b1.masked() run in interface instances,
//                  not in u0 / u1: not inlined, y0 and y1 approximate, one
//                  function_call event each ("it is declared in interface
//                  bus2_if"); each call reads its instance's data and valid
//                  (source_inputs 2); no invented u0.data / u0.valid signals
//   pkg_fn_user    a package function is inlined: raw 2, exact
//   gen_fn_user    a function of a generate block of the caller is inlined:
//                  raw 2, exact

interface bus2_if;
    logic [7:0] data;
    logic       valid;
    function automatic logic [7:0] masked();
        return data & {8{valid}};
    endfunction
    modport dst (input data, input valid, import masked);
endinterface

module ifc_fn_user (bus2_if.dst b, output logic [7:0] y);
    assign y = b.masked();
endmodule

module ifc_fn_two (
    input  logic [7:0] d0, d1,
    input  logic       v0, v1,
    output logic [7:0] y0, y1
);
    bus2_if b0 ();
    bus2_if b1 ();
    assign b0.data = d0;
    assign b0.valid = v0;
    assign b1.data = d1;
    assign b1.valid = v1;
    ifc_fn_user u0 (.b(b0), .y(y0));
    ifc_fn_user u1 (.b(b1), .y(y1));
endmodule

package sub_pkg;
    function automatic logic [7:0] inc(input logic [7:0] x);
        return x + 8'd1;
    endfunction
endpackage

module pkg_fn_user (input logic [7:0] a, output logic [7:0] y);
    assign y = sub_pkg::inc(a);
endmodule

module gen_fn_user (input logic [7:0] a, output logic [7:0] y);
    if (1) begin : g
        function automatic logic [7:0] dbl(input logic [7:0] x);
            return x + x;
        endfunction
        assign y = dbl(a);
    end
endmodule
