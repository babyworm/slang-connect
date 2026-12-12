// Drives 57_sync_clear_tail_sva with one-cycle synchronous clear pulses
// while data moves, so a transfer check that ignored the clear would fail
// on the clear edges; the generated `!clr |=> ...` must not.
module sync_clear_tail_sva_tb;
    logic clk_a = 1'b0;
    logic clk_b = 1'b0;
    logic clr = 1'b1;
    logic d = 1'b0;
    logic q;

    sync_clear_tail_sva sync_clear_tail_sva(.clk_a, .clk_b, .clr, .d, .q);
    svlens_cdc_assertions checks();

    always #5 clk_a = ~clk_a;
    always #7 clk_b = ~clk_b;
    always @(negedge clk_a) d <= ~d;

    initial begin
        repeat (3) @(negedge clk_b);
        clr = 1'b0;
        repeat (8) begin
            repeat (3) @(negedge clk_b);
            clr = 1'b1;
            @(negedge clk_b);
            clr = 1'b0;
        end
        #100 $finish;
    end
endmodule
