// Drives 59_shared_sync_reset_sva with one-cycle synchronous reset pulses
// while data moves, so a transfer check that ignored the reset would fail
// on the reset edges; the generated `!srst |=> ...` must not.
module shared_sync_reset_sva_tb;
    logic clk_a = 1'b0;
    logic clk_b = 1'b0;
    logic srst = 1'b1;
    logic data_in = 1'b0;
    logic q;

    shared_sync_reset_sva shared_sync_reset_sva(.clk_a, .clk_b, .srst, .data_in, .q);
    svlens_cdc_assertions checks();

    always #5 clk_a = ~clk_a;
    always #7 clk_b = ~clk_b;
    always @(negedge clk_a) data_in <= ~data_in;

    initial begin
        repeat (3) @(negedge clk_b);
        srst = 1'b0;
        repeat (8) begin
            repeat (3) @(negedge clk_b);
            srst = 1'b1;
            @(negedge clk_b);
            srst = 1'b0;
        end
        #100 $finish;
    end
endmodule
