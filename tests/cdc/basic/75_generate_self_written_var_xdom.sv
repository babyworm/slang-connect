// Positive for a generate scope that reads a variable it also writes: loop
// g_w writes q[0] and q[1] on clk_a, and if-generate g_rw writes q[2] on
// clk_b and reads q[0] into z and q[2] into zs on clk_b. One unsynchronized
// crossing, g_w[0].q -> g_rw.z; zs reads g_rw's own bit, same domain.
// g_rw's flop is g_rw.q, and the read of q[0] in g_rw found it by name, so
// the crossing was missed (exit 0).
// Expected: 1 violation, 1 crossing.

module generate_self_written_var_xdom (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic [2:0] d,
    output logic       z,
    output logic       zs
);
    logic [2:0] q;

    for (genvar i = 0; i < 2; i++) begin : g_w
        always_ff @(posedge clk_a) q[i] <= d[i];
    end

    if (1) begin : g_rw
        always_ff @(posedge clk_b) begin
            q[2] <= d[2];
            z    <= q[0];
            zs   <= q[2];
        end
    end
endmodule
