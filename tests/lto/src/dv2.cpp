#include "dv.h"
struct Lin : Fn { long k; Lin(long k) : k(k) {} long at(long x) const override { return x * k + 1; } };
struct E : V { E() { a = 9; } };
struct Tn : Tm<short> { };
Fn *make_fn(long k) { return new Lin(k); }
A *make_a(int i) { return i == 0 ? new A : i == 1 ? static_cast<A *>(new D) : static_cast<A *>(new E); }
B *make_b(int i) { return i ? new D : new B; }
D *make_d() { return new D; }
V *make_v() { return new E; }
Tm<short> *make_t() { return new Tn; }
Boom *make_boom() { return new Boom; }
