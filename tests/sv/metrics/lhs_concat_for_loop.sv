// metrics-mode fixture combining for-loop iteration with LHS
// concatenation. This is a common barrel-shift / per-lane datapath
// idiom where for-loop unrolling and concat decomposition interact:
//
//   * The for-loop body assigns to a sliced output (LHS slice); the
//     loop is unrolled, so each of the 4 iterations adds one lane.
//   * The interleaved {hi, lo} concat assignment adds a multi-LHS
//     decomposition that should expose the lane-group normalizer.
//
// Acceptance (codified in test_metrics_lhs_concat_for_loop.sh):
//   data_out  raw 24 (6 nodes per lane), depth 1 (only the xor is
//             logic), normalized 12 (4 lane groups + 8 one-bit nodes)
//   hi, lo    raw 3, depth 1
//   no unsupported events, no approximate roots
//
// If a future change to TransformExtractor changes these numbers,
// the test will fail and we will be alerted to the regression.

module lhs_concat_for_loop (
    input  logic [31:0] data_in,
    input  logic [7:0]  mask_in,
    output logic [31:0] data_out,
    output logic [7:0]  hi,
    output logic [7:0]  lo
);

    always_comb begin
        for (int i = 0; i < 4; i++) begin
            data_out[i*8 +: 8] = data_in[i*8 +: 8] ^ {8{mask_in[i]}};
        end
    end

    // LHS concat decomposition: each operand gets its own driver.
    assign {hi, lo} = {mask_in, ~mask_in};

endmodule
