// Subroutine calls and the signals they write.
//
// Expected (test_metrics_extraction.sh):
//   task_nested    outer() calls inner(), which writes x from a: x is an
//                  unknown value of a, so y is approximate, source_inputs
//                  1, and the task_call event of outer() names output:y
//   func_side      f() calls setx(), which writes x: f is not inlined
//                  ("its call of setx assigns x"), y and z are approximate
//                  and the one function_call event names both
//   call_no_write  a $display-only void function, void'(g(a)) and a void
//                  function that writes only its own variable: no event,
//                  y exact
//   func_parts     return value built by part selects that cover it: exact,
//                  one source input (swap -> y, rev -> z); a part that
//                  covers half of it reads the rest before writing it:
//                  w approximate, one source input (lo)
//   func_unused_stale  a static counter read before written that the
//                  return value does not use: no event, y exact, raw 1

module task_nested (input logic [7:0] a, output logic [7:0] y);
    logic [7:0] x;
    task automatic inner;
        x = a + 8'd2;
    endtask
    task automatic outer;
        inner();
    endtask
    always_comb outer();
    assign y = x;
endmodule

module func_side (input logic [7:0] a, output logic [7:0] y, output logic [7:0] z);
    logic [7:0] x;
    function automatic void setx(input logic [7:0] v);
        x = v;
    endfunction
    function automatic logic [7:0] f(input logic [7:0] v);
        setx(v);
        return v + 8'd1;
    endfunction
    always_comb y = f(a);
    assign z = x;
endmodule

module call_no_write (input logic [7:0] a, output logic [7:0] y);
    function automatic void show(input logic [7:0] v);
        $display("%h", v);
    endfunction
    function automatic logic [7:0] g(input logic [7:0] v);
        return v + 8'd1;
    endfunction
    function automatic void keep(input logic [7:0] v);
        logic [7:0] t;
        t = v;
    endfunction
    always_comb begin
        show(a);
        void'(g(a));
        keep(a);
        y = a;
    end
endmodule

module func_parts (input logic [7:0] a, output logic [7:0] y, z, w);
    function automatic logic [7:0] swap(input logic [7:0] x);
        swap[3:0] = x[7:4];
        swap[7:4] = x[3:0];
    endfunction
    function automatic logic [7:0] rev(input logic [7:0] x);
        for (int i = 0; i < 8; i++)
            rev[i] = x[7-i];
    endfunction
    function automatic logic [7:0] lo(input logic [7:0] x);
        lo[3:0] = x[3:0];
    endfunction
    assign y = swap(a);
    assign z = rev(a);
    assign w = lo(a);
endmodule

module func_unused_stale (input logic [7:0] a, output logic [7:0] y);
    function logic [7:0] pass(input logic [7:0] v);
        logic [7:0] cnt;
        cnt = cnt + 8'd1;
        return v;
    endfunction
    assign y = pass(a);
endmodule
