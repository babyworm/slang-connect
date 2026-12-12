// A 300-iteration accumulation: a chain of 300 adders (ME-7). --max-depth
// counts logic levels, the unit of logic_depth_est, so the cone is cut only
// when the limit is below 300; wiring never counts toward it.
//
// Expected (test_metrics_extraction.sh):
//   --max-depth 300: cnt depth 300, not approximate
//   --max-depth 299: cnt approximate
module acc_chain (
    input  logic [299:0] a,
    output logic [9:0]   cnt
);
    always_comb begin
        cnt = '0;
        for (int i = 0; i < 300; i++) cnt = cnt + a[i];
    end
endmodule
