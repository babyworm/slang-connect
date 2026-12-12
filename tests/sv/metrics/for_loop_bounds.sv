// Bounded for loops (metrics-06). Loops whose bounds are elaboration-time
// constants are unrolled up to --max-for-unroll iterations (default 1024).
//
// Expected (test_metrics_extraction.sh), default --max-for-unroll:
//   output y_small  4 iterations unrolled: raw 9 (4 bit selects, 4 xors,
//                   final assign), depth 4, not approximate
//   output y_big    2000 iterations > 1024: one for_loop_too_large event,
//                   body analyzed once, approximate
//   with --max-for-unroll 2000 --max-depth 5000 unsupported is empty and
//   y_big is exact: raw 4001 (2000 selects, 2000 xors, assign), depth 2000.
module for_loop_bounds (
    input  logic [1999:0] a,
    input  logic [3:0]    b,
    output logic          y_big,
    output logic          y_small
);
    always_comb begin
        y_big = 1'b0;
        for (int i = 0; i < 2000; i++) y_big ^= a[i];
    end

    always_comb begin
        y_small = 1'b0;
        for (int j = 0; j < 4; j++) y_small = y_small ^ b[j];
    end
endmodule
