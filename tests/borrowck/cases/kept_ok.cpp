// Objects that keep pointers to what they are built from (a member of a by-value view, two references, a span, an optional), and calls that
// change what they name through another path: all valid, so nothing may be reported.
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
struct Two { int &a; int &b; Two(int &x, int &y) : a(x), b(y) {} int s() { return a + b; } };
struct CR { const int &a; int k; CR(int &x, int q) : a(x), k(q) {} int s() const { return a + k; } };
struct H { std::string_view v; H(std::string_view s) : v(s) {} int n() const { return v.size(); } };
struct M { int *p; int *q; M(int *x, int *y) : p(x), q(y) {} int s() const { return *p + *q; } };
int f1(int n) { int x[3] = {n, 1, 2}; std::span<const int> a(x, 3), b(x, 3); x[0] = 4; return a[0] + b[1] + a[2]; }
int f2(int n) { int x[3] = {n, 1, 2}; std::span<int> a(x), b(x); a[0] = 3; b[1] = 4; x[2] = 5; return a[0] + b[1] + a[2]; }
int f3(int n) { int m = 3; Two t(n, n), u(n, m); n = 4; m = 5; return t.s() + u.s() + t.s(); }
int f4(int n) { CR a(n, 1), b(n, 2); n++; return a.s() + b.s() + a.s(); }
int f5(int n) { std::string s(n, 'x'); H h(s), g(s); s[0] = 'y'; H i = h; h = g; return h.n() + g.n() + i.n(); }
int f6(int n) { int m = 2; M a(&n, &m), b(&n, &n); *a.p = 4; n = 5; b = a; return a.s() + b.s() + n; }
int f7(int n) { int m = 2; std::pair<int &, int &> p(n, m), q(m, n); p.first = 3; n = 4; std::swap(n, m); return p.first + q.first + p.second; }
int f8(int n) { int m = 2; std::pair<const int &, int> p(n, m); n = 7; return p.first + p.second; }
int f9(int n) { std::string s(n, 'x'); H h("abc"); if (n > 3) h = H(s); s += "z"; h = H("q"); return h.n(); }
struct L { const int *b, *e; L(std::initializer_list<int> l) : b(l.begin()), e(l.end()) {} int n() const { return e - b; } };
int g1(int n) { return L({n, 1, 2}).n(); }
int g2(int n) { H h{std::string(n, 'x')}; h = H("ab"); return h.n(); }
struct E { const char *e; E(std::string_view s) : e(s.data() + s.size()) {} };
struct Rg { const char *b, *e; Rg(const char *p, int n) : b(p), e(p + n) {} };
int g3b() { std::initializer_list<int> i = {1, 2, 3}; L l(i); return l.e[-1] + l.b[2]; }
int g4(int n) { char a[4] = {1, 2, 3, 4}; E e{std::string_view(a, 4)}; return e.e[-1]; }
int g5(int n) { char a[4] = {1, 2, 3, 4}; Rg e(a, 4); return e.e[-1] + e.b[3]; }
static int sum(std::span<const int> s) { int t = 0; for (int x : s) t += x; return t; }
int a1(int n) { std::vector<int> v(n, 1); std::span<int> s(v), t(v); s[0] = 2; t[1] = 3; v[2] = 4; return sum(s) + sum(v) + sum(t.subspan(1, 2)) + sum(t.first(2)) + sum(std::vector<int>(n, 2)); }
int a2(int n) { std::vector<int> v(n, 1); std::span<const int> s; for (int i = 0; i < n; i++) { s = v; v[i] = s[0]; } v.push_back(1); s = v; return s[0]; }
int a3(int n) { std::optional<int> o; if (n) o = n; int &r = *o; r = 3; o = 4; return *o + r + o.value(); }
int a4(int n) { std::optional<std::string> o; o.emplace(n, 'x'); const std::string &r = *o; auto &q = o.value(); q += "a"; int k = r[0]; o.reset(); o = std::string("b"); return k + o->size() + (*o)[0]; }
static std::optional<std::string> mk(int n) { return std::string(n, 'x'); }
int a5(int n) { std::string s = *mk(n); auto t = mk(n)->size(); std::string u = mk(n).value(); return s[0] + t + u[0]; }
int a6(int n) { std::string s(n, 'a'); std::span<const char> c(s); std::span<char> d(s); d[0] = 'b'; return c[0] + sum(std::span<const int>()); }
int a7(int n) { const std::vector<int> v(n, 1); std::span<const int> s(v); auto it = s.begin(); ++it; { auto u = s.subspan(1, 1); it = u.begin(); } return *it + (s.end() - s.begin()) + s.end()[-1]; }
int a8(int n) { const std::optional<std::string> o(mk(n)); const std::string &r = *o; return o->size() + r[0] + o.value()[0]; }
int o1(int n) { int k = n; int *p = &k; std::optional<int*> a(&k), b(p), c = a, d; d = p; d = &k; d = a; *a = &n; k = 5; return **a + **b + **c + **d + *a.value_or(p) + (a == b); }
int o2(int n) { std::string s(n, 'x'); std::optional<std::string> a(s), b(std::string("q")), c = a, d, e(std::nullopt); d = s; d = std::string("z"); d = std::move(a); e = c; c.reset(); c = std::nullopt; d.emplace("abc"); d.swap(e); if (d) return d->size() + b.value().size() + s.size(); return 1; }
int o3(int n) { std::string s(n, 'x'); std::optional<std::string_view> a(s), b; b = a; b = std::string_view(s); s[0] = 'c'; return (*a)[0] + b->size(); }
struct Pt { int a, b; }; int o4(int n) { std::optional<Pt> a, b(Pt{n, 2}); a = b; a = Pt{1, 2}; a->a = 4; auto [x, y] = *a; return x + y + b->b; }
int o5(int n) { auto p = std::make_optional<std::string>("abc"); return p->size(); }
int main() {
  int t = 0;
  t += f1(6);
  t += f2(6);
  t += f3(6);
  t += f4(6);
  t += f5(6);
  t += f6(6);
  t += f7(6);
  t += f8(6);
  t += f9(6);
  t += g1(6);
  t += g2(6);
  t += g3b();
  t += g4(6);
  t += g5(6);
  t += a1(6);
  t += a2(6);
  t += a3(6);
  t += a4(6);
  t += a5(6);
  t += a6(6);
  t += a7(6);
  t += a8(6);
  t += o1(6);
  t += o2(6);
  t += o3(6);
  t += o5(6);
  return t != 0 ? 0 : 1;
}
