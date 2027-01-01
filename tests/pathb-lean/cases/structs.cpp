// Structs, by value, nested and through references.
struct P { int a; int b; };
struct Q { P p; long n; };
P make(int a) { P r{a, a + 1}; return r; }
int sum(P p) { return p.a + p.b; }
int &pick(bool c, Q &q, int &z) { if (c) return q.p.b; return z; }
int use(bool c) { Q q{{1,2},3}; int z = 9; P t = make(4); int &r = pick(c, q, z); r += sum(t); Q w = q; return w.p.b * 1000 + z; }
