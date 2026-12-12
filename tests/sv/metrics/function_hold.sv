// A function variable kept on a branch that does not assign it holds a
// value from an earlier call (static) or none ('x, automatic): it is not a
// signal of the design and never a primary input named after the variable.
//
// Expected (test_metrics_extraction.sh):
//   hold_part      pick[7:4] is assigned only when c is set: y approximate,
//                  source_inputs 2 (a, s), function_call event "function
//                  pick inlined approximately: it reads pick.pick before
//                  writing it" naming output:y
//   hold_noelse    if (en) f = x; with no else: y approximate,
//                  source_inputs 2, "it reads f.f before writing it"
//   hold_local     local t assigned only under if, then returned: y
//                  approximate, source_inputs 2, "it reads g.t before
//                  writing it"
//   hold_case      case without default assigning the return variable: y
//                  approximate, source_inputs 3 (s, a, b)
//   hold_full      every branch assigns the return variable: exact, no
//                  event, source_inputs 2
//   hold_overwrite a held local that is overwritten before it is returned:
//                  exact, no event, source_inputs 1 (a; the held value
//                  and so c are never returned)

module hold_part (input logic [7:0] a, input logic s, output logic [7:0] y);
    function automatic logic [7:0] pick(input logic [7:0] x, input logic c);
        if (c) begin
            pick[3:0] = x[7:4];
            pick[7:4] = x[3:0];
        end else begin
            pick[3:0] = x[3:0];
        end
    endfunction
    assign y = pick(a, s);
endmodule

module hold_noelse (input logic [7:0] a, input logic c, output logic [7:0] y);
    function automatic logic [7:0] f(input logic [7:0] x, input logic en);
        if (en) f = x;
    endfunction
    assign y = f(a, c);
endmodule

module hold_local (input logic [7:0] a, input logic c, output logic [7:0] y);
    function automatic logic [7:0] g(input logic [7:0] x, input logic en);
        logic [7:0] t;
        if (en) t = x;
        return t;
    endfunction
    assign y = g(a, c);
endmodule

module hold_case (input logic [1:0] s, input logic [7:0] a, b, output logic [7:0] y);
    function automatic logic [7:0] pick(input logic [1:0] sel, input logic [7:0] p, q);
        case (sel)
            2'd0: pick = p;
            2'd1: pick = q;
        endcase
    endfunction
    assign y = pick(s, a, b);
endmodule

module hold_full (input logic [7:0] a, input logic c, output logic [7:0] y);
    function automatic logic [7:0] f(input logic [7:0] x, input logic en);
        if (en) f = x;
        else f = ~x;
    endfunction
    assign y = f(a, c);
endmodule

module hold_overwrite (input logic [7:0] a, input logic c, output logic [7:0] y);
    function automatic logic [7:0] g(input logic [7:0] x, input logic en);
        logic [7:0] t;
        if (en) t = x;
        t = x + 8'd1;
        return t;
    endfunction
    assign y = g(a, c);
endmodule
