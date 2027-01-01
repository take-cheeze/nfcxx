// Heap memory that the destructor of an object, or of the value of a std::optional, released: a pointer that a member function gave is dead.
// ERROR: _ZN3opt10bad_nestedEi: use-after-free: o
// ERROR: _ZN3opt11bad_emplaceEi: use-after-free: o
// ERROR: _ZN3opt7bad_getEi: use-after-free: o
// ERROR: _ZN3opt7bad_ptrEi: empty-optional: o
// ERROR: _ZN3opt7bad_refEi: empty-optional: o
// ERROR: _ZN3opt7bad_vecEi: use-after-free: o
// ERROR: _ZN3opt8bad_nullEi: use-after-free: o
// ERROR: _ZN3opt8bad_ptr2Ei: empty-optional: o
// ERROR: _ZN3opt8bad_ref2Ei: empty-optional: o
// ERROR: _ZN3opt8bad_uptrEi: use-after-free: o
// ERROR: _ZN3opt9bad_resetEi: use-after-free: o
// ERROR: _ZN3opt9bad_scopeEi: use-after-free: o
// ERROR: _ZN4kept7bad_setEi: use-after-free: a
// ERROR: _ZN5range10bad_mallocEi: use-after-free: tmp.1
// ERROR: _ZN5range10bad_nestedEi: use-after-free: tmp.1
// ERROR: _ZN5range6bad_atEi: use-after-free: tmp
// ERROR: _ZN5range7bad_vecEi: use-after-drop: tmp
// ERROR: _ZN5range8bad_copyEi: double-free: b
// ERROR: _ZN5range8bad_dataEi: use-after-free: tmp
// ERROR: _ZN5range8bad_implEi: use-after-free: p
// ERROR: _ZN5range8bad_makeEi: use-after-free: tmp.1
// ERROR: _ZN5range8bad_spanEi: use-after-free: tmp.1
// ERROR: _ZN5range8bad_vec2Ei: use-after-free: tmp.1
// ERROR: _ZN5range9bad_closeEi: use-after-free: b
// ERROR: _ZN5range9bad_movedEi: use-after-free: a
// ERROR: _ZN5range9bad_rangeEi: use-after-free: tmp.1
// ERROR: _ZN5range9bad_scopeEi: use-after-free: b
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
namespace opt {
struct D { int *p; D(int n) : p(new int(n)) {} ~D() { delete p; } };
struct G { int *p; G(int n) : p(new int(n)) {} ~G() { if (p) delete p; } int *get() const { return p; } };
struct U { std::unique_ptr<int> p; U(int n) : p(new int(n)) {} };
struct W { int k; D d; W(int n) : k(n), d(n) {} };
struct V { std::vector<int> v; V(int n) : v(3, n) {} };
int bad_reset(int n) { std::optional<D> o; o.emplace(n); int *q = o->p; o.reset(); return *q; }
int bad_null(int n) { std::optional<D> o(n); int *q = o->p; o = std::nullopt; return *q; }
int bad_emplace(int n) { std::optional<D> o(std::in_place, n); int *q = o->p; o.emplace(n + 1); return *q; }
int bad_get(int n) { std::optional<G> o; o.emplace(n); int *q = o->get(); o.reset(); return *q; }
int bad_uptr(int n) { std::optional<U> o; o.emplace(n); int *q = o->p.get(); o.reset(); return *q; }
int bad_nested(int n) { std::optional<W> o; o.emplace(n); int *q = o->d.p; o.reset(); return *q; }
int bad_vec(int n) { std::optional<V> o; o.emplace(n); int *q = o->v.data(); o.reset(); return *q; }
int bad_scope(int n) { int *q; { std::optional<D> o; o.emplace(n); q = o->p; } return *q; }
int bad_ref(int n) { std::optional<int> o(n); int &r = *o; o.reset(); return r; }
int bad_ref2(int n) { std::optional<D> o; o.emplace(n); D &r = *o; o.reset(); return *r.p; }
int bad_ptr(int n) { std::optional<int> o(n); int *q = &*o; o.reset(); return *q; }
int bad_ptr2(int n) { std::optional<int> o(n); int *q = &o.value(); o = std::nullopt; return *q; }
}
namespace range {
struct R { int *b, *e; int *begin() const { return b; } int *end() const { return e; } };
struct B { int *a; B(int n) : a(new int[2]{n, 2}) {} ~B() { delete[] a; } R r() const { return {a, a + 2}; } int *data() const { return a; } int &at(int i) { return a[i]; }
  std::span<int> sp() const { return {a, 2}; } void close() { delete[] a; a = nullptr; } };
struct M { int *a; int n; M(int n) : a((int *)malloc(4 * n)), n(n) { for (int i = 0; i < n; i++) a[i] = i; } ~M() { free(a); } R r() { R x; x.b = a; x.e = a + n; return x; } };
struct Q { std::vector<int> v; Q(int n) : v(3, n) {} const std::vector<int> &r() const { return v; } R s() { return {v.data(), v.data() + v.size()}; } };
struct P { struct I { int *d; int n; }; I *i; P(int n) : i(new I{new int[2]{n, 1}, 2}) {} ~P() { delete[] i->d; delete i; } int *data() const { return i->d; } };
struct H { B b; int k; H(int n) : b(n), k(n) {} R r() const { return b.r(); } };
struct X { int *a; X(int n) : a(new int(n)) {} X(X &&o) : a(o.a) { o.a = nullptr; } ~X() { delete a; } int *get() const { return a; } };
struct C { int *a; C(int n) : a(new int(n)) {} ~C() { delete a; } };
struct S { int *a; bool own; S(int *p, bool o) : a(p), own(o) {} ~S() { if (own) delete a; } int *get() const { return a; } };
B make(int n) { return B(n); }
int bad_range(int n) { int s = 0; for (int x : B(n).r()) s += x; return s; }
int bad_make(int n) { int s = 0; for (int x : make(n).r()) s += x; return s; }
int bad_malloc(int n) { int s = 0; for (int x : M(n).r()) s += x; return s; }
int bad_vec(int n) { int s = 0; for (int x : Q(n).r()) s += x; return s; }
int bad_vec2(int n) { int s = 0; for (int x : Q(n).s()) s += x; return s; }
int bad_span(int n) { int s = 0; for (int x : B(n).sp()) s += x; return s; }
int bad_nested(int n) { int s = 0; for (int x : H(n).r()) s += x; return s; }
int bad_data(int n) { int *q = B(n).data(); return *q; }
int bad_at(int n) { int &q = B(n).at(1); return q; }
int bad_scope(int n) { R r; { B b(n); r = b.r(); } return *r.begin(); }
int bad_close(int n) { B b(n); int *q = b.data(); b.close(); return *q; }
int bad_impl(int n) { int *q; { P p(n); q = p.data(); } return *q; }
int bad_moved(int n) { int *q; { X a(n); q = a.get(); X b(std::move(a)); } return *q; }
int bad_copy(int n) { C a(n); C b = a; return *b.a; }
}
// A pointer that a call stored in an object the caller still has, after the unique_ptr that owned it ended: the unique_ptr's
// deleter only frees (G has no destructor), so its end writes nothing in `v`.
namespace kept {
struct G { int x; };
struct V { G *o; };
void set(V &v, G *g) { v.o = g; }
int bad_set(int n) { V v; { std::unique_ptr<G> a(new G{n}); set(v, a.get()); } return v.o->x; }
}
int main() { return 0; }
