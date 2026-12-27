// Callers of helpers.h that use a pointer after the end of what it names.
// ERROR: _Z9b_releasev use-after-free 18
// ERROR: _Z6b_walkv use-after-scope 19
// ERROR: _Z6b_kind5Value use-after-scope 20
// ERROR: _Z8b_rebindv use-after-scope 21
// ERROR: _Z6b_movei inactive-loan 22
// ERROR: _Z7b_placev inactive-loan 23
// ERROR: _Z6b_nullv inactive-loan 24
// ERROR: _Z7b_arrayv use-after-scope 25
// ERROR: _Z6b_bitsP4Bits use-after-scope 26
// ERROR: _Z6b_pairi use-after-scope 27
// ERROR: _Z7b_pair2i use-after-scope 28
// ERROR: _Z7b_shapePK5Shape use-after-scope 29
#include "helpers.h"
struct T { int x; };
// The destructor releases what its raw pointer names: its summary must not say that this is external memory.
struct Own { T *p; Own() : p(new T{1}) {} NI ~Own() { delete p; } T *get() const { return p; } };
int b_release() { T *q; { Own u; q = u.get(); } return q->x; }
int b_walk() { int *p; { int z = 1; p = &z; } return walk(global_obj()) + *p; }
int b_kind(Value v) { int *p; { int z = 1; p = &z; } return is_kind(v, *p); }
int b_rebind() { Value v; int *p; { int z = 1; p = &z; rebind(v); } return v.o->k + *p; }
int b_move(int n) { Q a(&n); { int z = 2; Q b(&z); a = std::move(b); } return *a.k; }
int b_place() { alignas(Q) char buf[sizeof(Q)]; Q *q; { int z = 1; Q t(&z); q = make_q((Q *)buf, std::move(t)); } return *q->k; }
int b_null() { int *q; { int z = 1; q = pick(nullptr, &z); } return *q; }
int b_array() { int k = 1; Cells h(k); { int z = 3; h.c[1].p = &z; } return *h.c[1].p; }
int b_bits(Bits *s) { int *p; { int z = 1; p = &z; set_bits(s); } return s->b + *p; }
int b_pair(int n) { Pair a = mk_pair(n); { int z = 1; a.p = &z; } return *a.p; }
int b_pair2(int n) { Pair *a; { Pair b = mk_pair(n); a = &b; } return *a->p; }
int b_shape(const Shape *s) { int *p; { int z = 1; p = &z; } return measure(s, global_obj()) + *p; }
