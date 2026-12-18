// Each task output is written only with what reaches it in the body: the
// value of each branch that assigns it and the conditions on the way, an
// input argument read as the call's actual, a module signal read where the
// task is declared. Each s1_* is the first stage of a 2-FF synchronizer
// (s2_* the second); each q_* takes clk_b data only. Before, every output
// read everything the call reads: false a* -> q_* VIOLATIONs and s1_*
// VIOLATIONs instead of two_ff.
//   * if_c:   if (en) ox = x; else ox = 0; with en = 1'b1: INFO two_ff
//   * mod:    oy = m_b, a clk_b module signal: INFO two_ff, no a2 -> q_mod
//   * if_b:   the enable is en_b (clk_b): INFO two_ff
//   * case:   case (k) 0: ox = x; default: ox = 0; INFO two_ff
//   * guard:  if (m_c) ox = x; m_c a clk_c module signal: the guard crosses,
//             m_c -> s1_guard VIOLATION (as written inline); no m_c -> q_guard
//   * local:  a local set under the if, then copied out: INFO two_ff
//   * shadow: called in a generate block with its own m_b (clk_c): oy reads
//             the module's m_b, so no g_shadow.m_b -> g_shadow.q crossing
//   * loop:   ox written in a loop takes the whole call (logic): a8 -> s1_loop
//             VIOLATION; oy, outside the loop, still takes y alone
//   * arg:    if (en) x = y; ox = x; keeps the call's x on the else path:
//             a9 -> s1_arg VIOLATION (the whole call: a9 mixed with e)
//   * modw:   m_w = x; oy = m_w; through a module variable the task writes:
//             a10 -> q_modw VIOLATION
//   * not:    ox = ~x; oy = y; with x = e, y = a11: ox reads e only, so no
//             a11 -> q_not; s1_not takes a11 alone: INFO two_ff
//   * width:  ox [3:0] = x (1 bit): w_width takes a12 alone, VIOLATION (no
//             second stage); q_width takes e alone
//   * or:     if (c1) ox = x; else if (c2) ox = x; in an always_comb, c2 =
//             a13: both conditions stay, a13 -> q_or VIOLATION
//   * nots:   ox = ~x; oy = ~y; both computed, x = e, y = a14: a14 reaches
//             only s1_nots, CAUTION Ac_cdc02 (logic before the synchronizer)
//   * notm:   ox = ~x; oy = m_a15; ox reads e alone (no m_a15 -> q_notm),
//             s1_notm takes m_a15: INFO two_ff
// Each source has its own clock, so no two crossings share a domain pair.
// Expected: 15 crossings, 6 VIOLATION, 1 CAUTION and 8 INFO, exit 6.

module task_branch_outputs (
    input  logic       clk_a1, clk_a2, clk_a3, clk_a4, clk_a5, clk_a6, clk_a7, clk_a8,
    input  logic       clk_a9, clk_a10, clk_a11, clk_a12, clk_a13, clk_a14, clk_a15,
    input  logic       clk_b,
    input  logic       clk_c,
    input  logic       d,
    input  logic [1:0] kd,
    output logic [7:0] o,
    output logic [7:0] oq,
    output logic [5:0] ox,
    output logic [4:0] oz
);
    logic a1, a2, a3, a4, a6, a7, a8;
    always_ff @(posedge clk_a1) a1 <= d;
    always_ff @(posedge clk_a2) a2 <= d;
    always_ff @(posedge clk_a3) a3 <= d;
    always_ff @(posedge clk_a4) a4 <= d;
    always_ff @(posedge clk_a6) a6 <= d;
    always_ff @(posedge clk_a7) a7 <= d;
    always_ff @(posedge clk_a8) a8 <= d;
    logic a9, a10, a11, a12;
    always_ff @(posedge clk_a9) a9 <= d;
    always_ff @(posedge clk_a10) a10 <= d;
    always_ff @(posedge clk_a11) a11 <= d;
    always_ff @(posedge clk_a12) a12 <= d;
    logic a13, a14, m_a15;
    always_ff @(posedge clk_a13) a13 <= d;
    always_ff @(posedge clk_a14) a14 <= d;
    always_ff @(posedge clk_a15) m_a15 <= d;
    logic e, m_b, en_b, m_c;
    logic [1:0] k_b;
    always_ff @(posedge clk_b) begin
        e    <= d;
        m_b  <= d;
        en_b <= d;
        k_b  <= kd;
    end
    always_ff @(posedge clk_c) m_c <= d;

    task automatic t_if(input logic en, input logic x, input logic y, output logic ox, output logic oy);
        if (en) ox = x;
        else ox = 1'b0;
        oy = y;
    endtask

    task automatic t_mod(input logic x, output logic ox, output logic oy);
        ox = x;
        oy = m_b;
    endtask

    task automatic t_case(input logic [1:0] k, input logic x, input logic y, output logic ox, output logic oy);
        case (k)
            2'd0:    ox = x;
            default: ox = 1'b0;
        endcase
        oy = y;
    endtask

    task automatic t_guard(input logic x, input logic y, output logic ox, output logic oy);
        ox = 1'b0;
        if (m_c) ox = x;
        oy = y;
    endtask

    task automatic t_local(input logic en, input logic x, input logic y, output logic ox, output logic oy);
        logic held;
        held = 1'b0;
        if (en) held = x;
        ox = held;
        oy = y;
    endtask

    task automatic t_loop(input logic x, input logic y, output logic ox, output logic oy);
        ox = 1'b0;
        for (int i = 0; i < 1; i++) ox = x;
        oy = y;
    endtask

    task automatic t_arg(input logic en, input logic x, input logic y, output logic ox);
        if (en) x = y;
        ox = x;
    endtask

    logic m_w;
    task automatic t_modw(input logic x, output logic oy);
        m_w = x;
        oy  = m_w;
    endtask

    task automatic t_not(input logic x, input logic y, output logic ox, output logic oy);
        ox = ~x;
        oy = y;
    endtask

    task automatic t_width(input logic x, input logic y, output logic [3:0] ox, output logic oy);
        ox = x;
        oy = y;
    endtask

    task automatic t_or(input logic c1, input logic c2, input logic x, output logic ox);
        if (c1) ox = x;
        else if (c2) ox = x;
    endtask

    task automatic t_nots(input logic x, input logic y, output logic ox, output logic oy);
        ox = ~x;
        oy = ~y;
    endtask

    task automatic t_notm(input logic x, output logic ox, output logic oy);
        ox = ~x;
        oy = m_a15;
    endtask

    logic m_or, q_or, q_nots, s1_nots, s2_nots, q_notm, s1_notm, s2_notm;
    always_comb t_or(en_b, a13, e, m_or);
    always_ff @(posedge clk_b) q_or <= m_or;
    always_ff @(posedge clk_b) t_nots(e, a14, q_nots, s1_nots);
    always_ff @(posedge clk_b) t_notm(e, q_notm, s1_notm);
    always_ff @(posedge clk_b) begin
        s2_nots <= s1_nots;
        s2_notm <= s1_notm;
    end
    assign oz = {q_or, q_nots, s2_nots, q_notm, s2_notm};

    logic s1_arg, s2_arg, q_modw, q_not, s1_not, s2_not, q_width;
    logic [3:0] w_width;
    always_ff @(posedge clk_b) t_arg(en_b, a9, e, s1_arg);
    always_ff @(posedge clk_b) t_modw(a10, q_modw);
    always_ff @(posedge clk_b) t_not(e, a11, q_not, s1_not);
    always_ff @(posedge clk_b) t_width(a12, e, w_width, q_width);
    always_ff @(posedge clk_b) begin
        s2_arg <= s1_arg;
        s2_not <= s1_not;
    end
    assign ox = {s2_arg, q_modw ^ m_w, q_not, s2_not, w_width[0], q_width};

    logic s1_if, s1_mod, s1_en, s1_case, s1_guard, s1_local, s1_loop;
    logic s2_if, s2_mod, s2_en, s2_case, s2_guard, s2_local, s2_loop;
    logic q_if, q_mod, q_en, q_case, q_guard, q_local, q_loop;
    always_ff @(posedge clk_b) t_if(1'b1, a1, e, s1_if, q_if);
    always_ff @(posedge clk_b) t_mod(a2, s1_mod, q_mod);
    always_ff @(posedge clk_b) t_if(en_b, a3, e, s1_en, q_en);
    always_ff @(posedge clk_b) t_case(k_b, a4, e, s1_case, q_case);
    always_ff @(posedge clk_b) t_guard(e, e, s1_guard, q_guard);
    always_ff @(posedge clk_b) t_local(en_b, a6, e, s1_local, q_local);
    always_ff @(posedge clk_b) t_loop(a8, e, s1_loop, q_loop);
    always_ff @(posedge clk_b) begin
        s2_if    <= s1_if;
        s2_mod   <= s1_mod;
        s2_en    <= s1_en;
        s2_case  <= s1_case;
        s2_guard <= s1_guard;
        s2_local <= s1_local;
        s2_loop  <= s1_loop;
    end

    for (genvar i = 0; i < 1; i++) begin : g_shadow
        logic m_b, s1, s2, q;
        always_ff @(posedge clk_c) m_b <= d;
        always_ff @(posedge clk_b) t_mod(a7, s1, q);
        always_ff @(posedge clk_b) s2 <= s1;
        assign o[7]  = s2;
        assign oq[7] = q ^ m_b;
    end

    assign o[6:0]  = {s2_if, s2_mod, s2_en, s2_case, s2_guard, s2_local, s2_loop};
    assign oq[6:0] = {q_if, q_mod, q_en, q_case, q_guard, q_local, q_loop};
endmodule
