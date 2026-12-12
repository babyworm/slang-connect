// Missing synchronizers into flops written in a case statement and in a
// for loop. Each captures clk_a data directly in the clk_b domain, so each is
// an Ac_cdc01 VIOLATION. They used to be missed entirely (0 crossings,
// exit 0): the flops were not found because case and loop bodies were not
// walked.
// Expected: 2 crossings, both VIOLATION, exit 2.

module case_loop_missing_sync (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic [1:0] mode,
    input  logic       d,
    input  logic [3:0] bus,
    output logic       q,
    output logic [3:0] q_bus
);
    logic a_q;
    logic [3:0] bus_q;
    logic r;
    logic [3:0] r_bus;
    always_ff @(posedge clk_a) begin
        a_q   <= d;
        bus_q <= bus;
    end
    always_ff @(posedge clk_b) begin
        case (mode)
            2'd0:    r <= 1'b0;
            default: r <= a_q;
        endcase
    end
    always_ff @(posedge clk_b) begin
        for (int i = 0; i < 4; i++)
            r_bus[i] <= bus_q[i];
    end
    assign q = r;
    assign q_bus = r_bus;
endmodule
