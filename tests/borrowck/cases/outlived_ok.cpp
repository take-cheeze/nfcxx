// Valid programs of the shapes of outlived_bad.cpp: nothing is reported.
#include <functional>
#include <string>
#include <tuple>
#include <utility>
namespace tup {
struct A { const int &r; }; struct A2 { const int &r; A2(const A &a) : r(a.r) {} };
struct K { const int *p; K(const int *q) : p(q) {} }; struct K2 { const int *p; K2(const K &k) : p(k.p) {} int get() const { return *p; } };
int ok_fwd(int n) { int k = n + 1; std::tuple<const int &, int> t = std::forward_as_tuple(k, 2); return std::get<0>(t); }
int ok_val(int n) { std::tuple<int, int> t = std::forward_as_tuple(n + 1, 2); return std::get<0>(t); }
int ok_second(int n) { std::tuple<const int &, int> t = std::forward_as_tuple(n, 2); return std::get<1>(t) + std::get<0>(t); }
int ok_unused(int n) { std::tuple<const int &, int> t = std::forward_as_tuple(n + 1, 2); return std::get<1>(t); }
int ok_tie(int n) { int a, b; std::tie(a, b) = std::make_tuple(n, n + 1); return a + b; }
int ok_full(int n) { return std::get<0>(std::tuple<const int &, int>(std::forward_as_tuple(n + 1, 2))); }
int ok_pair(int n) { int k = n; std::pair<const int &, long> t(std::pair<const int &, int>(k, 2)); return t.first; }
int ok_a2(int n) { A a{n + 1}; A2 b(a); return b.r; }
int ok_reset(int n) { K b(&n); K2 c(b); { int k = n; K a(&k); c = K2(a); n += c.get(); } c = K2(b); return c.get(); }
int ok_loop(int n) { int s = 0; const int *p = &n; for (int i = 0; i < n; i++) { int k = i; K a(p); K2 b(a); s += b.get(); if (i == 0) p = &n; s += k; } return s; }
}
namespace lit {
struct P { int a, b; };
struct S { int *p; const int *q; };
int *g;
int use(const int *p) { return *p; }
int ok_same(int n) { int *p; p = (int[]){n, 2}; return *p; }
int ok_inner(int n) { int *p; int r; { p = (int[]){n, 2}; r = *p; } return r; }
int ok_inner2(int n) { int *p; int r; { p = (int[]){n, 2}; { r = *p; } r += p[1]; } return r; }
int ok_struct(int n) { P *p = &(P){n, 2}; { p->a += 1; } return p->b + p->a; }
int ok_member(int n) { S s; s.p = (int[]){n, 2}; s.q = (int[]){n, 3}; return s.p[1] + s.q[0]; }
int ok_global(int n) { g = (int[]){n, 2}; return g[0] + use(g); }
int ok_again(int n) { int *p; { p = (int[]){n, 2}; n += *p; } p = &n; return *p; }
int ok_loop(int n) { int s = 0; for (int i = 0; i < n; i++) { int *p = (int[]){i, 2}; if (i == 2) continue; s += p[0]; if (s > 90) break; } return s; }
int ok_loop2(int n) { int s = 0; int *p = &n; for (int i = 0; i < n; i++) { s += *p; p = (int[]){i, 2}; s += *p; p = &n; } return s; }
int ok_if(int n) { int *p = &n; if (n > 1) { p = (int[]){n, 2}; n = *p; p = &n; } return *p; }
int ok_cond(int n) { int *p = n ? (int[]){n, 1} : (int[]){2, n}; return *p + p[1]; }
int ok_switch(int n) { int *p = &n; int r = 0; switch (n) { case 1: p = (int[]){n, 1}; r = *p; break; case 2: r = 3; break; default: r = *p; } return r; }
}
int main() {
  int sum = 0;
  for (int i = 0; i < 4; i++) sum += 0 + tup::ok_fwd(i) + tup::ok_val(i) + tup::ok_second(i) + tup::ok_unused(i) + tup::ok_tie(i) + tup::ok_full(i)
      + tup::ok_pair(i) + tup::ok_a2(i) + tup::ok_reset(i) + tup::ok_loop(i) + lit::ok_same(i) + lit::ok_inner(i)
      + lit::ok_inner2(i) + lit::ok_struct(i) + lit::ok_member(i) + lit::ok_global(i) + lit::ok_again(i) + lit::ok_loop(i)
      + lit::ok_loop2(i) + lit::ok_if(i) + lit::ok_cond(i) + lit::ok_switch(i);
  return sum == 0;
}
