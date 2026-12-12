// Function and task calls (ME-6). A function with only input arguments
// that returns at its end and assigns only its own variables is inlined:
// the cone holds its logic and is exact. Every other call leaves an
// approximate value linked to an unsupported[] event (function_call or
// task_call) that names the file:line and the affected roots.
//
// Expected (test_metrics_extraction.sh):
//   func_inline:  y = a + b through f(): raw 2, depth 1, exact, no events
//   func_early:   early return -> function_call event, y approximate
//   task_out:     task output argument -> task_call event, y approximate
//   sys_count:    $countones -> function_call event, y approximate
//   func_stale:   static local read before written -> function_call event

module func_inline (input logic [7:0] a, b, output logic [7:0] y);
    function automatic logic [7:0] f(input logic [7:0] x, input logic [7:0] z);
        return x + z;
    endfunction
    assign y = f(a, b);
endmodule

module func_early (input logic [7:0] a, b, output logic [7:0] y);
    function automatic logic [7:0] pick(input logic [7:0] x, input logic [7:0] z);
        if (x > z)
            return x;
        return z;
    endfunction
    assign y = pick(a, b);
endmodule

module task_out (input logic [7:0] a, b, output logic [7:0] y);
    task automatic add_t(input logic [7:0] p, input logic [7:0] q, output logic [7:0] r);
        r = p + q;
    endtask
    always_comb add_t(a, b, y);
endmodule

module sys_count (input logic [7:0] a, output logic [3:0] y);
    assign y = $countones(a);
endmodule

module func_stale (input logic [7:0] a, output logic [7:0] y);
    function logic [7:0] acc(input logic [7:0] x);
        logic [7:0] total;
        total = total + x;
        return total;
    endfunction
    assign y = acc(a);
endmodule
