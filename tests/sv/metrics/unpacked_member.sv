// Members of an unpacked struct are tracked as separate signals ("s.a"),
// not linked to whole-struct reads and writes: the cone is approximate and
// each member reference is an unpacked_member event naming its roots.
//
// Expected (test_metrics_extraction.sh): y approximate, z exact, and the
// unpacked_member events name output:y only.
module unpacked_member (
    input  logic [7:0] x, w,
    output logic [7:0] y,
    output logic [7:0] z
);
    typedef struct { logic [7:0] a; logic [7:0] b; } s_t;
    s_t s;
    assign s.a = x;
    assign s.b = w;
    assign y = s.a + s.b;
    assign z = x ^ w;
endmodule
