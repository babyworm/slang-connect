// Inlining is capped per outermost call: each fN calls f(N-1) twice, so
// inlining f16 in full would run 2^16 copies of f0's body (the call tree
// doubles with every level). Once one outermost call has produced 65536
// nodes and calls, nested calls are not inlined.
//
// Expected (test_metrics_extraction.sh):
//   inline_budget  y approximate; every function_call event reads
//                  "function fN is not inlined: inlining budget exceeded
//                  (65536 nodes and calls for one outermost call)"
//   inline_small   y = f6(a): 64 inverters inlined, raw 65 (with the
//                  assign), depth 64, exact

module inline_budget (input logic [7:0] a, output logic [7:0] y);
    function automatic logic [7:0] f0(input logic [7:0] x);
        return ~x;
    endfunction
    function automatic logic [7:0] f1(input logic [7:0] x);
        return f0(f0(x));
    endfunction
    function automatic logic [7:0] f2(input logic [7:0] x);
        return f1(f1(x));
    endfunction
    function automatic logic [7:0] f3(input logic [7:0] x);
        return f2(f2(x));
    endfunction
    function automatic logic [7:0] f4(input logic [7:0] x);
        return f3(f3(x));
    endfunction
    function automatic logic [7:0] f5(input logic [7:0] x);
        return f4(f4(x));
    endfunction
    function automatic logic [7:0] f6(input logic [7:0] x);
        return f5(f5(x));
    endfunction
    function automatic logic [7:0] f7(input logic [7:0] x);
        return f6(f6(x));
    endfunction
    function automatic logic [7:0] f8(input logic [7:0] x);
        return f7(f7(x));
    endfunction
    function automatic logic [7:0] f9(input logic [7:0] x);
        return f8(f8(x));
    endfunction
    function automatic logic [7:0] f10(input logic [7:0] x);
        return f9(f9(x));
    endfunction
    function automatic logic [7:0] f11(input logic [7:0] x);
        return f10(f10(x));
    endfunction
    function automatic logic [7:0] f12(input logic [7:0] x);
        return f11(f11(x));
    endfunction
    function automatic logic [7:0] f13(input logic [7:0] x);
        return f12(f12(x));
    endfunction
    function automatic logic [7:0] f14(input logic [7:0] x);
        return f13(f13(x));
    endfunction
    function automatic logic [7:0] f15(input logic [7:0] x);
        return f14(f14(x));
    endfunction
    function automatic logic [7:0] f16(input logic [7:0] x);
        return f15(f15(x));
    endfunction
    assign y = f16(a);
endmodule

module inline_small (input logic [7:0] a, output logic [7:0] y);
    function automatic logic [7:0] f0(input logic [7:0] x);
        return ~x;
    endfunction
    function automatic logic [7:0] f1(input logic [7:0] x);
        return f0(f0(x));
    endfunction
    function automatic logic [7:0] f2(input logic [7:0] x);
        return f1(f1(x));
    endfunction
    function automatic logic [7:0] f3(input logic [7:0] x);
        return f2(f2(x));
    endfunction
    function automatic logic [7:0] f4(input logic [7:0] x);
        return f3(f3(x));
    endfunction
    function automatic logic [7:0] f5(input logic [7:0] x);
        return f4(f4(x));
    endfunction
    function automatic logic [7:0] f6(input logic [7:0] x);
        return f5(f5(x));
    endfunction
    assign y = f6(a);
endmodule
