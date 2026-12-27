// The wrong twins of moved_ok.cpp.
// ERROR: _ZN2ba6bad_c1Ei: use-after-scope: k
// ERROR: _ZN2ba6bad_c2Ei: loan-conflict: v
// ERROR: _ZN2ba6bad_c3Ei: loan-conflict: v
// ERROR: _ZN2ba6bad_c4Ei: loan-conflict: v
// ERROR: _ZN2ba6bad_c5Ei: use-after-scope: k
// ERROR: _ZN2ba6bad_c6Ei: use-after-scope: k
// ERROR: _ZN2ba6bad_s1Ei: use-after-scope: k
// ERROR: _ZN2ba6bad_s2Ei: loan-conflict: v
// ERROR: _ZN2ba6bad_s3Ei: loan-conflict: v
// ERROR: _ZN2ba6bad_s4Ei: loan-conflict: v
// ERROR: _ZN2ba7bad_mv1Ei: inactive-loan: &_ZNSt6vectorIiSaIiEE4dataEv#1
// ERROR: _ZN2ba7bad_mv1Ei: use-after-free: v
// ERROR: _ZN2ba7bad_mv2Ei: inactive-loan: &_ZNSt6vectorIiSaIiEE4dataEv#1
// ERROR: _ZN2ba7bad_mv3Ei: loan-conflict: k
// ERROR: _ZN2ba7bad_mv4Ei: inactive-loan: &_ZNSt6vectorIiSaIiEE4dataEv#1
// ERROR: _ZN2ba7bad_mv4Ei: use-after-free: v
// ERROR: _ZN2ba7bad_mv5Ei: inactive-loan: &_ZNSt6vectorIiSaIiEEixEm#1
// ERROR: _ZN2ba7bad_mv6Ei: inactive-loan: &_ZN2ba2VH4dataEv#1
// ERROR: _ZN2ba7bad_mv6Ei: use-after-free: h
// ERROR: _ZN2ba7bad_mv8Ei: use-after-free: h
// ERROR: _ZN2ba7bad_mv9Ei: inactive-loan: &_ZNSt6vectorIiSaIiEEixEm#1
// ERROR: _ZN2ba7bad_mv9Ei: use-after-free: v
// ERROR: _ZN2ba8bad_mv11Ei: inactive-loan: &_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5c_strEv#1
// ERROR: _ZN2ba8bad_mv12Ei: inactive-loan: &_ZNSt6vectorIiSaIiEE5beginEv#1
// ERROR: _ZN2ba8bad_mv13Ei: loan-conflict: v
// ERROR: _ZN2ba8bad_mv14Ei: inactive-loan: &_ZNSt6vectorIiSaIiEE4dataEv#1
// ERROR: _ZN2ba8bad_mv15Ei: use-after-scope: v
// ERROR: _ZN2ba8bad_mv16Ei: inactive-loan: &_ZNSt6vectorIiSaIiEE4dataEv#1
// ERROR: _ZN2ba8bad_mv17Ei: loan-conflict: v
// ERROR: _ZN2ba8bad_new1Ei: double-drop: x
// ERROR: _ZN2ba8bad_new1Ei: use-after-drop: x
// ERROR: _ZN2ba8bad_new2Ei: double-drop: x
// ERROR: _ZN2ba8bad_new2Ei: use-after-drop: x
// ERROR: _ZN2ba8bad_new3Ei: use-after-drop: x[0..32]
// ERROR: _ZN2ba8bad_new4Ei: loan-conflict: v
// ERROR: _ZN2ba8bad_new5Ei: use-after-free: x
// ERROR: _ZN2ba8bad_new6Ei: double-drop: v
// ERROR: _ZN2ba8bad_new6Ei: use-after-drop: v
// ERROR: _ZN2bb6bad_h1Ei: use-after-scope: k
// ERROR: _ZN2bb6bad_h2Ei: use-after-scope: k
// ERROR: _ZN2bb6bad_h3Ei: use-after-scope: k
// ERROR: _ZN2bb6bad_h4Ei: use-after-scope: k
// ERROR: _ZN2bb6bad_h5Ei: use-after-scope: k
// ERROR: _ZN2bb6bad_h6Ei: use-after-scope: k
// ERROR: _ZN2bb6bad_h7Ei: use-after-scope: k
// ERROR: _ZN2bb6bad_h8Ei: use-after-scope: k
// ERROR: _ZN2bb6bad_h9Ei: use-after-scope: k
// ERROR: _ZN2bb7bad_h10Ei: use-after-scope: k
// ERROR: _ZN2bb7bad_h11Ei: use-after-scope: k
// ERROR: _ZN2bb7bad_h12Ei: use-after-scope: k
// ERROR: _ZN2bb7bad_h13Ei: use-after-scope: k
// ERROR: _ZN2bb7bad_h14Ei: use-after-scope: k
// ERROR: _ZN2bb7bad_h15Ei: use-after-scope: k
// ERROR: _ZN2bb7bad_h16Ei: use-after-scope: k
// ERROR: _ZN2bb7bad_h17Ei: loan-conflict: v
// ERROR: _ZN2bb7bad_h18Ei: use-after-free: a
// ERROR: _ZN2bb7bad_h20Ei: inactive-loan: &_ZNSt3mapIiiSt4lessIiESaISt4pairIKiiEEEixEOi#2
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace ba {
struct T { std::string s; int n; T(int k) : s("t"), n(k) {} };
struct X { int *a; X(int n) : a(new int(n)) {} X(X &&o) noexcept : a(std::exchange(o.a, nullptr)) {} ~X() { delete a; } int *get() const { return a; } };
struct VH { std::vector<int> v; VH(int n) : v(3, n) {} std::vector<int> take() { return std::move(v); } int *data() { return v.data(); } void add(int k) { v.push_back(k); } };
void log(const T &t);
int bad_new1(int n) { T x(n); x.~T(); return n; }
int bad_new2(int n) { T x(n), y(2); x.~T(); new (&y) T(n); return y.n; }
int bad_new3(int n) { T x(n); x.~T(); int r = x.s.size(); new (&x) T(n); return r; }
int bad_new4(int n) { std::vector<int> v(3, n); int *q = v.data(); v.~vector(); new (&v) std::vector<int>(2, n); return *q; }
int bad_new5(int n) { X x(n); int *q = x.get(); x.~X(); new (&x) X(n); return *q; }
int bad_new6(int n) { std::vector<int> v(3, n); v.~vector(); return n; }
int bad_mv1(int n) { int *q; { std::vector<int> k; { std::vector<int> v(3, n); q = v.data(); k = std::move(v); } } return *q; }
int bad_mv2(int n) { std::vector<int> v(3, n), k; int *q = v.data(); k = std::move(v); k.push_back(2); return *q; }
int bad_mv3(int n) { std::vector<int> v(3, n), k(2, n); int *q = k.data(); k = std::move(v); return *q; }
int bad_mv4(int n) { std::vector<int> v(3, n); int *q; { std::vector<int> k(2, n); q = v.data(); v.swap(k); } return *q; }
int bad_mv5(int n) { std::vector<int> v(3, n), k; int *q = &v[0]; std::swap(v, k); k.clear(); k.shrink_to_fit(); return *q; }
int bad_mv6(int n) { int *q; { VH h(n); q = h.data(); } return *q; }
int bad_mv8(int n) { int *q; { VH h(n); q = h.data(); std::vector<int> k = h.take(); } return *q; }
int bad_mv9(int n) { std::vector<int> v(3, n); int &r = v[0]; { auto k = std::move(v); n += r; } return r; }
int bad_mv11(int n) { const char *p; std::string t; { std::string s = "ab"; p = s.c_str(); t = std::move(s); } return p[0] + n; }
int bad_mv12(int n) { std::vector<int> v(3, n); auto it = v.begin(); std::vector<int> k = std::move(v); k.push_back(1); return *it; }
int bad_mv13(int n) { std::vector<int> v(3, n), k(9, 1); int *q = v.data(); k = v; v.push_back(1); return *q; }
int bad_mv14(int n) { std::vector<std::vector<int>> all; int *q; { std::vector<int> v(3, n); q = v.data(); all.push_back(v); } return *q; }
int bad_mv15(int n) { std::vector<int> *p; std::vector<int> k; { std::vector<int> v(3, n); p = &v; k = std::move(v); } return p->size(); }
int bad_mv16(int n) { std::vector<int> v(3, n); for (int i = 0; i < 3; i++) { int *q = v.data(); std::vector<int> t = std::move(v); v = std::move(t); v.push_back(1); n += *q; } return n; }
int bad_mv17(int n) { std::vector<VH> v; v.emplace_back(n); VH &h = v[0]; v.emplace_back(2); return *h.data(); }
int bad_c1(int n) { int *p = &n; bool c = n > 2; { int k = 1; if (c) p = &k; } int r = 0; if (c) r = *p; return r; }
int bad_c2(int n) { std::vector<int> v(3, n); int *p = &v[0]; bool grew = false; if (n > 2) { v.push_back(1); grew = true; } if (grew) return *p; return v[0]; }
int bad_c3(int n) { std::vector<int> v(3, n); int *p = &v[0]; if (n > 2) v.push_back(1); if (n > 2) n = *p; return n; }
int bad_c4(int n) { std::vector<int> v(3, n); int *p = &v[0]; if (n > 2) v.push_back(1); n--; if (n <= 2) p = nullptr; return p ? *p : 0; }
int bad_c5(int n) { int *p = &n; { int k = 1; if (n > 2) p = &k; } n = 1; if (n > 2) p = &n; return *p; }
int bad_c6(int n) { const int *p = &n; { int k = 1; if (n) p = &k; } auto f = [&] { n = 0; }; f(); if (n) p = &n; return *p; }
int bad_s1(int n) { const int *p = &n; { int k = n; p = &k; n += *p; } int s = 0; for (int i = 0; i < n; i++) { switch (i) { case 1: p = &n; break; default: s += *p; } } return s; }
int bad_s2(int n) { std::vector<int> v(4, n); int *p = v.data(); v.push_back(3); int s = 0; for (int i = 0; i < n; i++) { if (i == 1) p = v.data(); s += *p; } return s; }
int bad_s3(int n) { std::vector<int> v(4, n); int *p = nullptr; int s = 0; for (int i = 0; i < n; i++) { if (i == 0) p = v.data(); s += *p; v.push_back(i); } return s; }
int bad_s4(int n) { std::vector<int> v(4, n); int *p = nullptr; int s = 0; for (int i = 0; i < n; i++) { if (i % 7 == 0) p = v.data(); s += *p; if (i == 5) v.push_back(i); } return s; }
}  // namespace ba
namespace bb {
struct Guard { int &r; Guard(int &x) : r(x) {} ~Guard() { r = 9; } };
struct Keep { int *r; Keep(int &x) : r(&x) {} void set(int k) { *r = k; } };
struct St { std::vector<int> v; int *cur = nullptr; bool has = false; };
struct Pl { int *cur = nullptr; bool has = false; int n = 0; void on() { has = true; } };
struct Mv { std::vector<int> v; Mv(int n) : v(3, n) {} Mv(Mv &&) = default; Mv &operator=(Mv &&) = default; int *p() { return v.data(); } };
union U { bool b; char c; };
int &id(int &x) { return x; }
bool &flag(Pl &p) { return p.has; }
int bad_h1(int n) { St s; { int k = n; if (n > 3) { s.cur = &k; s.has = true; } } if (s.has) return *s.cur; return n; }
int bad_h2(int n) { Pl s; { int k = n; s.cur = &k; if (n > 3) s.has = true; n += *s.cur; } if (!s.has) return *s.cur; return n; }
int bad_h3(int n) { Pl s; { int k = n; s.cur = &k; n += *s.cur; } s.on(); if (s.has) return *s.cur; return n; }
int bad_h4(int n) { Pl s; { int k = n; s.cur = &k; n += *s.cur; } bool &f = s.has; f = true; if (s.has) return *s.cur; return n; }
int bad_h5(int n) { Pl s; { int k = n; s.cur = &k; n += *s.cur; } flag(s) = true; if (s.has) return *s.cur; return n; }
int bad_h6(int n) { Pl s, t; t.has = true; int *q; { int k = n; q = &k; n += *q; } s = t; if (s.has) return *q; return n; }
int bad_h7(int n) { int f = 0; int *q; { int k = n; q = &k; n += *q; } { Guard g(f); } if (f) return *q; return n; }
int bad_h8(int n) { int f = 0; int *q; Keep c(f); { int k = n; q = &k; n += *q; } c.set(2); if (f) return *q; return n; }
int bad_h9(int n) { int f = 0; int *q; { int k = n; q = &k; n += *q; } id(f) = 3; if (f) return *q; return n; }
int bad_h10(int n) { U u; u.b = false; int *q; { int k = n; q = &k; n += *q; } u.c = 1; if (u.b) return *q; return n; }
int bad_h11(int n) { Pl a[2]; int *q; { int k = n; q = &k; n += *q; } a[n & 1].has = true; if (a[1].has) return *q; return n; }
int bad_h12(int n) { Pl s; int *q; { int k = n; q = &k; n += *q; } auto f = [&] { s.has = true; }; f(); if (s.has) return *q; return n; }
int bad_h13(int n) { Pl s; int *q; { int k = n; q = &k; n += *q; } std::function<void()> f = [&s] { s.has = true; }; f(); if (s.has) return *q; return n; }
int bad_h14(int n) { Pl s; int *q; { int k = n; q = &k; n += *q; } std::memset(&s, 1, sizeof(bool) * 9); if (s.has) return *q; return n; }
int bad_h15(int n) { Pl s; int *q = &n; for (int i = 0; i < 3; i++) { if (s.has) n += *q; int k = i; q = &k; s.has = true; } return n; }
int bad_h16(int n) { Pl s; int *q = &n; { int k = n; q = &k; n += *q; } int *z = &s.n; *z = 5; if (s.n == 5) return *q; return n; }
int bad_h17(int n) { std::map<int, std::vector<int>> m; std::vector<int> v(3, n); int *p = v.data(); m[1] = v; v.push_back(1); return *p; }
int bad_h18(int n) { int *p; { Mv b(1); { Mv a(n); p = a.p(); b = std::move(a); } } return *p; }
int bad_h20(int n) { std::map<int, int> a{{1, n}}; int *r = &a[1]; { std::map<int, int> b; b = std::move(a); } return *r; }
}  // namespace bb
