// References and pointers that went from one object into another by calls (std::tuple, constructors), and compound literals, after the end of what they name.
// ERROR: _ZN3lit10bad_globalEi: use-after-scope: tmp
// ERROR: _ZN3lit10bad_memberEi: use-after-scope: tmp
// ERROR: _ZN3lit10bad_structEi: use-after-scope: tmp
// ERROR: _ZN3lit6bad_ifEi: use-after-scope: tmp
// ERROR: _ZN3lit6bad_ifEi: use-after-scope: tmp.1
// ERROR: _ZN3lit7bad_twoEi: use-after-scope: tmp
// ERROR: _ZN3lit8bad_callEi: use-after-scope: tmp
// ERROR: _ZN3lit9bad_constEi: use-after-scope: tmp
// ERROR: _ZN3lit9bad_outerEi: use-after-scope: tmp
// ERROR: _ZN3tup10bad_memberEi: inactive-loan: &_ZN3tup1KC1EPKi#2
// ERROR: _ZN3tup6bad_a2Ei: use-after-scope: tmp
// ERROR: _ZN3tup7bad_fwdEi: use-after-scope: tmp
// ERROR: _ZN3tup7bad_tieEi: use-after-scope: k
// ERROR: _ZN3tup8bad_copyEi: use-after-scope: a
// ERROR: _ZN3tup8bad_fwd2Ei: use-after-scope: tmp
// ERROR: _ZN3tup8bad_fwd3Ei: use-after-scope: tmp.2
// ERROR: _ZN3tup8bad_pairEi: inactive-loan: &_ZNSt4pairIRKiiEC1IiiEEOT_OT0_#1
// ERROR: _ZN3tup8bad_sameEi: use-after-scope: tmp
// ERROR: _ZN3tup8bad_wrapEi: use-after-scope: tmp.1
// ERROR: _ZN3tup9bad_pair2Ei: use-after-scope: tmp.1
#include <functional>
#include <string>
#include <tuple>
#include <utility>
namespace tup {
struct A { const int &r; }; struct A2 { const int &r; A2(const A &a) : r(a.r) {} };
struct K { const int *p; K(const int *q) : p(q) {} }; struct K2 { const int *p; K2(const K &k) : p(k.p) {} int get() const { return *p; } };
int bad_fwd(int n) { std::tuple<const int &, int> t = std::forward_as_tuple(n + 1, 2); return std::get<0>(t); }
int bad_fwd2(int n) { std::tuple<int, const int &> t = std::forward_as_tuple(n, n + 2); return std::get<1>(t); }
int bad_fwd3(int n) { std::tuple<const int &, const int &, const int &> t = std::forward_as_tuple(n, n + 1, n + 2); return std::get<2>(t); }
int bad_same(int n) { auto t = std::forward_as_tuple(n + 1, 2); return std::get<0>(t); }
int bad_pair(int n) { std::pair<const int &, int> t = std::pair<const int &, int>(n + 1, 2); return t.first; }
int bad_pair2(int n) { std::pair<const int &, long> t(std::pair<const int &, int>(n + 1, 2)); return t.first; }
int bad_tie(int n) { std::tuple<int &> t = [&] { int k = n; return std::tuple<int &>(k); }(); return std::get<0>(t); }
int bad_copy(int n) { const K *z; int s; { K a(&n); s = *a.p; z = &a; } return s + *z->p; }
int bad_member(int n) { K b(&n); K2 c(b); { int k = n; K a(&k); c = K2(a); } return c.get(); }
int bad_wrap(int n) { std::tuple<const std::string &, int> t = std::forward_as_tuple(std::string(n, 'x'), 2); return std::get<0>(t).size(); }
int bad_a2(int n) { A2 b(A{n + 1}); return b.r; }
}
namespace lit {
struct P { int a, b; };
struct S { int *p; const int *q; };
int *g;
int use(const int *p) { return *p; }
int bad_outer(int n) { int *p; { p = (int[]){n, 2}; } return *p; }
int bad_const(int n) { const int *p; { p = (int[]){n, 2}; } return p[1]; }
int bad_struct(int n) { P *p; { p = &(P){n, 2}; } return p->b; }
int bad_two(int n) { int *p, *q; { p = (int[]){n, 2}; q = p + 1; } return *q; }
int bad_member(int n) { S s; { s.p = (int[]){n, 2}; } return *s.p; }
int bad_global(int n) { { g = (int[]){n, 2}; } return *g; }
int bad_call(int n) { const int *p; { p = (int[]){n, 2}; } return use(p); }
int bad_if(int n) { int *p = &n; if (n) { p = (int[]){n, 2}; n = 3; } else { p = (int[]){n, 1}; } return *p; }
}
int main() { return 0; }
