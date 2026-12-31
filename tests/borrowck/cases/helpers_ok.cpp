// Valid callers of helpers.h: nothing is reported, and every function is checked whole.
#include "helpers.h"
#include <cstdio>
#include <string>
// A string's characters for a wrapper that only passes its pointer on, `(passed 0 shared)`.
NI void say(const char *m) { fprintf(stderr, m); }
int f_say() { std::string s(""); say(s.c_str()); return 1; }
int f_walk() { return walk(global_obj()); }
int f_kind() { Value v; rebind(v); return is_kind(v, 1); }
int f_local() { Value v; int z = 3; { int *p = &z; z += is_kind(v, *p); } return z; }
int f_guard(State &s) { Pushed p(s); s.sp = nullptr; return 1; }
int f_move(int n) { Q a(&n); int z = 2; { Q b(&z); (a = std::move(b)).n = 3; } return *a.k + a.n; }
int f_place(int n) { alignas(Q) char buf[sizeof(Q)]; Q t(&n); Q *q = make_q((Q *)buf, std::move(t)); return *q->k; }
int f_null() { int z = 1; int *q = pick(nullptr, &z); return opt(nullptr, 2) + *q; }
int f_array() { int z = 1; Cells h(z); h.c[1].p = &z; return *h.c[1].p + h.r + h.c[0].t; }
int f_bits(Bits *s) { set_bits(s); return s->b; }
int f_pair() { Pair a = mk_pair(4); int z = 1; int *q = a.p; a.p = &z; return *a.p + *q + *a.q; }
int f_shape(const Shape *s) { return measure(s, global_obj()); }
Value stack[2];
Bits bits;
Sq sq;
Pt pt;
int main() {
	State s{stack + 1, stack};
	bits.k = 5;
	bool ok = f_walk() == 3 && f_kind() == 1 && f_local() == 3 && f_guard(s) == 1 && s.sp == stack + 1 && f_move(7) == 5 && f_place(7) == 7 &&
	          f_null() == 3 && f_array() == 2 && f_bits(&bits) == 5 && f_pair() == 10 && f_shape(&sq) == 2 && f_shape(&pt) == 3 && f_say() == 1;
	return ok ? 0 : 1;
}
