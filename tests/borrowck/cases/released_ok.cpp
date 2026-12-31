// Valid programs of the shapes of released_bad.cpp: nothing is reported.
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
int ok_before(int n) { std::optional<D> o; o.emplace(n); int *q = o->p; int r = *q; o.reset(); return r; }
int ok_again(int n) { std::optional<D> o; o.emplace(n); int *q = o->p; int s = *q; o.reset(); o.emplace(n + 1); q = o->p; return s + *q; }
int ok_refill(int n) { std::optional<int> o(n); int &r = *o; o.emplace(n + 1); return r; }
int ok_refill2(int n) { std::optional<int> o(n); int &r = *o; o.reset(); o.emplace(n + 1); return r; }
int ok_assign(int n) { std::optional<int> o(n); int &r = *o; o = n + 3; return r; }
int ok_other(int n) { std::optional<D> o, o2; o.emplace(n); o2.emplace(n); int *q = o->p; o2.reset(); return *q; }
int ok_steal(int n) { std::optional<D> o; o.emplace(n); int *q = std::exchange(o->p, nullptr); o.reset(); int r = *q; delete q; return r; }
int ok_cond(int n) { std::optional<D> o; o.emplace(n); int *q = o->p; if (n > 1) { o.reset(); return 0; } return *q; }
int ok_uptr(int n) { std::optional<U> o; o.emplace(n); std::unique_ptr<int> k = std::move(o->p); int *q = k.get(); o.reset(); return *q; }
int ok_loop(int n) { std::optional<D> o; int s = 0; for (int i = 0; i < n; i++) { o.emplace(i); int *q = o->p; s += *q; o.reset(); } return s; }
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
int ok_range(int n) { int s = 0; B b(n); for (int x : b.r()) s += x; return s; }
int ok_ext(int n) { int s = 0; const B &b = B(n); for (int x : b.r()) s += x; return s; }
int ok_full(int n) { return *B(n).data() + B(n).at(1); }
int ok_moved(int n) { X a(n); int *q; { X b(std::move(a)); q = b.get(); n += *q; } return n; }
int ok_moved2(int n) { X *h = nullptr; int *q; { X a(n); q = a.get(); h = new X(std::move(a)); } n += *q; delete h; return n; }
int ok_moved3(int n) { X b(1); X *k = &b; int *q; { X a(n); q = a.a; std::swap(k->a, a.a); } return *q; }
int ok_noown(int n) { int v = n; int *q; { S s(&v, false); q = s.get(); } return *q; }
int ok_noown2(int n) { std::unique_ptr<int> v(new int(n)); int *q; { S s(v.get(), n > 99); q = s.get(); } return *q; }
int ok_vec(int n) { int s = 0; Q q(n); for (int x : q.r()) s += x; for (int x : q.s()) s += x; return s; }
int ok_steal(int n) { int *q; { B b(n); q = b.a; b.a = nullptr; } int r = *q; delete[] q; return r; }
int ok_loop(int n) { int s = 0; for (int i = 0; i < n; i++) { B b(i); s += *b.data(); } return s; }
int ok_null(int n) { C a(n); delete a.a; a.a = nullptr; C b = a; return n; }
int ok_two(int n) { B a(n), b(n); int *q = a.data(); b.close(); return *q; }
}
namespace adv {
struct X { int *a; X(int n) : a(new int(n)) {} X(X &&o) noexcept : a(std::exchange(o.a, nullptr)) {} X &operator=(X &&o) noexcept { std::swap(a, o.a); return *this; }
  X(const X &o) : a(new int(*o.a)) {} ~X() { delete a; } int *get() const { return a; } void set(int n) { delete a; a = new int(n); } void swap(X &o) { int *t = a; a = o.a; o.a = t; } };
struct RC { int *a, *c; RC(int n) : a(new int(n)), c(new int(1)) {} RC(const RC &o) : a(o.a), c(o.c) { ++*c; } ~RC() { if (--*c == 0) { delete a; delete c; } } int *get() const { return a; } };
struct Lazy { int *a = nullptr; int *get(int n) { if (!a) a = new int(n); return a; } ~Lazy() { delete a; } };
struct Node { int v; Node *next; };
struct List { Node *h = nullptr; void push(int v) { h = new Node{v, h}; } Node *pop() { Node *n = h; h = n->next; n->next = nullptr; return n; } ~List() { while (h) { Node *n = h->next; delete h; h = n; } } Node *head() const { return h; } };
struct Buf { char in[8]; char *p; Buf(int n) : p(n > 8 ? (char *)malloc(n) : in) { p[0] = 'a'; } ~Buf() { if (p != in) free(p); } char *data() { return p; } };
struct Null { int *p = nullptr; ~Null() { delete p; } };
struct Two { X x, y; Two(int n) : x(n), y(n + 1) {} int *l() const { return x.get(); } int *r() const { return y.get(); } };
int gi = 5; struct Ref { int *p; Ref(int n, bool g) : p(g ? &gi : new int(n)) {} ~Ref() { if (p != &gi) delete p; } int *get() { return p; } };
X pass(X x) { return x; }
std::unique_ptr<int> passu(std::unique_ptr<int> x) { return x; }
int *pick(int *a, int *b, bool c) { return c ? a : b; }
void put(int **o, int *v) { *o = v; }
struct VH { std::vector<int> v; VH(int n) : v(3, n) {} std::vector<int> take() { return std::move(v); } int *data() { return v.data(); } };
struct Cur { const std::vector<int> *v; size_t i; Cur(const std::vector<int> &w) : v(&w), i(0) {} int next() { return (*v)[i++]; } };
struct G { int &r; int old; G(int &x) : r(x), old(x) {} ~G() { r = old; } };
int ok_assign(int n) { X a(n); int *q; { X b(n + 1); q = b.get(); a = std::move(b); } return *q; }
int ok_swap(int n) { X a(n); int *q; { X b(n + 1); q = b.get(); a.swap(b); } return *q; }
int ok_pass(int n) { X a(n); int *q = a.get(); X b = pass(std::move(a)); return *q + *b.get(); }
int ok_passu(int n) { std::unique_ptr<int> b; int *q; { std::unique_ptr<int> a(new int(n)); q = a.get(); b = passu(std::move(a)); } return *q + *b; }
int ok_rc(int n) { RC a(n); int *q; { RC b(a); q = b.get(); } return *q; }
int ok_lazy(int n) { Lazy l; int *q = l.get(n); int *r = l.get(n + 1); return *q + *r; }
int ok_list(int n) { Node *k; { List l; l.push(n); l.push(2); k = l.pop(); } int r = k->v; delete k; return r; }
int ok_buf(int n) { int s = 0; for (int i = 0; i < n; i++) { Buf b(i * 5); s += b.data()[0]; } return s; }
int ok_null(int n) { Null a; Null b = a; Null c = b; return n; }
int ok_two(int n) { int r; { Two t(n); r = *t.l() + *t.r(); } return r; }
int ok_two2(int n) { Two t(n); int *q; { X z(std::move(t.y)); q = t.l(); } return *q; }
int ok_ref(int n) { int *q; { Ref r(n, true); q = r.get(); } return *q; }
int ok_setget(int n) { X a(n); int *q = a.get(); n += *q; a.set(n); q = a.get(); return *q; }
int ok_copy(int n) { X a(n); int *q = a.get(); { X b = a; n += *b.get(); } return *q + n; }
int ok_round(int n) { int *p = new int(n); int s = *p; delete p; int a[4] = {1, 2, 3, 4}; for (int i = 0; i < 4; i++) { if (i > 0) s += *p; p = &a[i]; } return s; }
int ok_round2(int n) { int *p = new int(n); int s = *p, i = 0; delete p; for (;;) { if (i == 0) { i++; p = &s; continue; } n += *p; break; } return n; }
int ok_round3(int n) { int *p = new int(n); int s = *p; delete p; bool have = false; while (n-- > 0) { if (!have) { p = &s; have = true; } s += *p; } return s; }
int ok_round4(int n) { X *p = new X(n); int s = 0; delete p; p = nullptr; for (int i = 0; i < n; i++) { if (!p) p = new X(i); s += *p->get(); } delete p; return s; }
int ok_scope(int n) { int *p = nullptr; int s = 0; for (int i = 0; i < n; i++) { int k = i; if (p == nullptr) s++; p = &k; s += *p; p = nullptr; } return s; }
int ok_goto(int n) { int *p = &n; int i = 0; again: { int k = n; p = &k; i += *p; } if (i < 5 && n) goto again; p = &n; return *p; }
int ok_pick(int n) { int a = n; int *p; { int b = 2; p = pick(&a, &b, true); n += *pick(&a, &b, false); } return n + a; }
int ok_put(int n) { int *p; int b = n; { int a = n; put(&p, &a); n += *p; put(&p, &b); } return n + *p; }
int ok_placement(int n) { alignas(X) char m[sizeof(X)]; int s = 0; for (int i = 0; i < n; i++) { X *x = new (m) X(i); int *q = x->get(); s += *q; x->~X(); } return s; }
int ok_optlam(int n) { std::optional<int> o(n); int &r = *o; auto f = [&] { o.emplace(2); }; o.reset(); f(); return r + *o; }
int ok_optptr(int n) { std::optional<X> o; std::optional<X> *p = &o; p->emplace(n); int *q = o->get(); n += *q; p->reset(); if (!o) o.emplace(3); return n + *o->get(); }
int ok_optmove(int n) { std::optional<X> b; int *q; { std::optional<X> a; a.emplace(n); q = a->get(); b = std::move(a); } return *q; }
int ok_optmove2(int n) { std::optional<X> a; a.emplace(n); int *q = a->get(); X b(std::move(*a)); a.reset(); return *q + *b.get(); }
int ok_optswap(int n) { std::optional<X> a, b; a.emplace(n); int *q = a->get(); std::swap(a, b); a.reset(); return *q; }
int ok_optcond(int n) { std::optional<int> o; int s = 0; for (int i = 0; i < n; i++) { if (o) { s += *o; o.reset(); } else { o = i; int &r = *o; s += r; } } return s; }
int ok_uptrtake(int n) { struct H { std::unique_ptr<int> p; std::unique_ptr<int> take() { return std::move(p); } } h{std::unique_ptr<int>(new int(n))}; int *q = h.p.get(); std::unique_ptr<int> k = h.take(); h.p.reset(); return *q; }
int ok_fn(int n) { std::function<int()> f; { int k = n; f = [k] { return k; }; } return f(); }
int ok_tupref(int n) { int a = n, b = 2; std::tuple<int &, int &> t(a, b); { int c = 7; std::tuple<int &, int &> u(c, c); t = u; } return std::get<0>(t); }
int ok_map(int n) { std::map<int, X> m; m.emplace(1, X(n)); int *q = m.at(1).get(); n += *q; m.erase(1); return n; }
int ok_throw(int n) { try { X a(n); int *q = a.get(); if (n > 2) throw *q; n += *q; } catch (int e) { n = e; } return n; }
int ok_arr(int n) { X a[2] = {X(n), X(2)}; int *q = a[1].get(); a[0].set(4); return *q; }
int ok_steal(int n) { int *q; { X a(n); q = a.get(); a.a = nullptr; } int r = *q; delete q; return r; }
int ok_cmp(int n) { X a(n); int *q = a.get(); a.set(3); return q == a.get() ? n : 2; }
int ok_cur(int n) { std::vector<int> v(3, n); Cur c(v); { std::vector<int> w(2, 1); Cur d(w); n += d.next(); } return n + c.next(); }
int ok_guard(int n) { int v = n; { G g(v); v = 9; n += v; } return v + n; }
}
// The shape of kept::bad_set of released_bad.cpp, with an object whose destructor puts another pointer where the kept one was, and
// with a use before the unique_ptr ends.
namespace kept {
struct W;
struct H { int x; W *back; H *next; ~H(); };
struct W { H *o; };
H::~H() { if (back) back->o = next; }
void set(W &w, H *h) { w.o = h; }
int ok_set(int n) { H last{n, nullptr, nullptr}; W w; { std::unique_ptr<H> a(new H{n + 1, &w, &last}); set(w, a.get()); } return w.o->x - n; }
struct G { int x; };
struct V { G *o; };
void setg(V &v, G *g) { v.o = g; }
int ok_alive(int n) { V v; std::unique_ptr<G> a(new G{n}); setg(v, a.get()); int r = v.o->x; a.reset(new G{n}); setg(v, a.get()); return r - v.o->x; }
}
int main() {
  int sum = 0;
  for (int i = 0; i < 4; i++) sum += 0 + opt::ok_before(i) + opt::ok_again(i) + opt::ok_refill(i) + opt::ok_refill2(i) + opt::ok_assign(i) + opt::ok_other(i)
      + opt::ok_steal(i) + opt::ok_cond(i) + opt::ok_uptr(i) + opt::ok_loop(i) + range::ok_range(i) + range::ok_ext(i)
      + range::ok_full(i) + range::ok_moved(i) + range::ok_moved2(i) + range::ok_moved3(i) + range::ok_noown(i) + range::ok_noown2(i)
      + range::ok_vec(i) + range::ok_steal(i) + range::ok_loop(i) + range::ok_null(i) + range::ok_two(i) + adv::ok_assign(i)
      + adv::ok_swap(i) + adv::ok_pass(i) + adv::ok_passu(i) + adv::ok_rc(i) + adv::ok_lazy(i) + adv::ok_list(i)
      + adv::ok_buf(i) + adv::ok_null(i) + adv::ok_two(i) + adv::ok_two2(i) + adv::ok_ref(i) + adv::ok_setget(i)
      + adv::ok_copy(i) + adv::ok_round(i) + adv::ok_round2(i) + adv::ok_round3(i) + adv::ok_round4(i) + adv::ok_scope(i)
      + adv::ok_goto(i) + adv::ok_pick(i) + adv::ok_put(i) + adv::ok_placement(i) + adv::ok_optlam(i) + adv::ok_optptr(i)
      + adv::ok_optmove(i) + adv::ok_optmove2(i) + adv::ok_optswap(i) + adv::ok_optcond(i) + adv::ok_uptrtake(i) + adv::ok_fn(i)
      + adv::ok_tupref(i) + adv::ok_map(i) + adv::ok_throw(i) + adv::ok_arr(i) + adv::ok_steal(i) + adv::ok_cmp(i)
      + adv::ok_cur(i) + adv::ok_guard(i) + kept::ok_set(i) + kept::ok_alive(i);
  return sum == 0;
}
