// Two synchronized crossings ahead of one unsynchronized crossing. The
// detector numbers all three VIOLATION-1..3 and sync verification
// renumbers the two it recognizes, so the only violation used to read
// VIOLATION-3.
module id_series(input logic clk_a, clk_b, d1, d2, d3, output logic o1, o2, o3);
    logic a1, a2, a3, s1, s2;
    always_ff @(posedge clk_a) begin
        a1 <= d1;
        a2 <= d2;
        a3 <= d3;
    end
    always_ff @(posedge clk_b) begin
        s1 <= a1;
        o1 <= s1;
        s2 <= a2;
        o2 <= s2;
        o3 <= a3;
    end
endmodule
