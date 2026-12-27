// Helpers whose summaries are inferred: what they are given is external memory, or holds external pointers only.
#include <new>
#include <utility>
#define NI __attribute__((noinline))
struct Obj { int k; Obj *next; };
struct Value { int tag; union { Obj *o; long n; }; Value() : tag(0), o(nullptr) {} };
struct State { Value *sp; Value *base; };
struct Pair { int *p; int *q; };
// Defined elsewhere (helpers_callee.cpp): no contract.
Pair mk_pair(int n);
Obj *global_obj();
// Walks memory that its argument reaches.
NI inline int walk(const Obj *o) { int n = 0; for (; o; o = o->next) n += o->k; return n; }
// Reads through a pointer that a by-value argument holds.
NI inline bool is_kind(Value v, int k) { return v.tag == 1 && v.o && v.o->k == k; }
// Leaves an external pointer in its argument.
NI inline void rebind(Value &v) { v.tag = 1; v.o = global_obj(); }
// A guard: a reference member, and a pointer member that comes from external memory.
struct Pushed { State &s; Value *saved; Pushed(State &t) : s(t), saved(t.sp) {} ~Pushed() { s.sp = saved; } };
// `return *this`, and the pointers left in it.
struct Q { int *k; int n; Q(int *a) : k(a), n(0) {} Q(Q &&o) : k(o.k), n(o.n) {} Q &operator=(Q &&o) { k = o.k; n = o.n; return *this; } };
NI inline Q *make_q(Q *p, Q &&o) { return ::new ((void *)p) Q(std::move(o)); }
// Null arguments.
struct S { int v; int *p; };
NI inline int opt(const S *s, int d) { if (!s) return d; return s->v + *s->p; }
NI inline int *pick(S *s, int *d) { if (!s) return d; s->v++; return s->p; }
// An array member whose constructor __cxa_vec_ctor runs.
struct Cell { int t; int *p; Cell() : t(0), p(nullptr) {} };
struct Cells { int &r; Cell c[3]; Cells(int &x) : r(x) {} };
// Bit-fields.
struct Bits { unsigned a : 1; unsigned b : 4; int k; };
NI inline void set_bits(Bits *s) { s->a = 1; s->b = s->k; }
// A virtual call with one summary for each target.
struct Shape { int id; Shape(int n) : id(n) {} virtual int area(const Obj *o) const = 0; };
struct Sq : Shape { Sq() : Shape(2) {} int area(const Obj *o) const override { return o->next ? o->next->k : id; } };
struct Pt : Shape { Pt() : Shape(3) {} int area(const Obj *) const override { return id; } };
NI inline int measure(const Shape *s, const Obj *o) { return s->area(o); }
