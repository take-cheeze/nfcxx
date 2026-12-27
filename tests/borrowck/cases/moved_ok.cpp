// Right programs: placement new after a destructor, buffers that move with their vector, tests that go together, state across rounds.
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

namespace fa {
struct X { int *a; X(int n) : a(new int(n)) {} X(X &&o) noexcept : a(std::exchange(o.a, nullptr)) {} X &operator=(X &&o) noexcept { std::swap(a, o.a); return *this; } ~X() { delete a; } int *get() const { return a; } };
struct T { std::string s; int n; T(int k) : s("t"), n(k) {} };
int ok_new1(int n) { T x(n); int r = x.n; x.~T(); new (&x) T(n + 1); return r + x.n; }
int ok_new2(int n) { X x(n); int r = *x.get(); x.~X(); new (&x) X(n); return r + *x.get(); }
int ok_new3(int n) { X x(n); std::destroy_at(&x); std::construct_at(&x, n + 1); return *x.get(); }
struct H { T t; int k; H(int n) : t(n), k(n) {} void redo(int n) { t.~T(); new (&t) T(n); } };
int ok_new4(int n) { H h(n); h.redo(3); h.t.~T(); new (&h.t) T(4); return h.t.n; }
int ok_new5(int n) { T a[3] = {T(n), T(2), T(3)}; a[1].~T(); new (&a[1]) T(5); return a[1].n; }
int ok_new6(int n) { T a[3] = {T(n), T(2), T(3)}; for (int i = 0; i < 3; i++) { a[i].~T(); new (&a[i]) T(i); } return a[2].n; }
int ok_new7(int n) { T x(n); if (n > 2) { x.~T(); new (&x) T(9); } return x.n; }
int ok_new8(int n) { T x(n); for (int i = 0; i < n; i++) { x.~T(); new (&x) T(i); } return x.n; }
union U { int i; T t; U() : i(0) {} ~U() {} };
int ok_new9(int n) { U u; new (&u.t) T(n); int r = u.t.n; u.t.~T(); u.i = 3; return r + u.i; }
int ok_new10(int n) { U u; new (&u.t) T(n); u.t.~T(); new (&u.t) T(4); int r = u.t.n; u.t.~T(); return r; }
struct V { bool big; union { int i; std::string s; }; V(int n) : big(n > 2) { if (big) new (&s) std::string("big"); else i = n; } ~V() { if (big) s.~basic_string(); } int size() const { return big ? s.size() : i; } void set(int n) { if (big) { s.~basic_string(); big = false; } i = n; } };
int ok_new11(int n) { V v(n); int r = v.size(); v.set(2); return r + v.size(); }
int ok_new12(int n) { alignas(T) unsigned char b[sizeof(T)]; T *t = new (b) T(n); int r = t->n; t->~T(); t = new (b) T(4); r += t->n; t->~T(); return r; }
int ok_new13(int n) { T x(n); T *p = &x; p->~T(); new (p) T(4); return p->n + x.n; }
int ok_new14(int n) { std::vector<int> v(3, n); v.~vector(); new (&v) std::vector<int>(2, n); return v[0]; }
struct A { T *m; int n = 0; A() : m((T *)std::malloc(4 * sizeof(T))) {} void add(int k) { new (m + n) T(k); n++; } ~A() { for (int i = 0; i < n; i++) m[i].~T(); std::free(m); } A(const A &) = delete; };
int ok_new15(int n) { A a; a.add(n); a.add(2); return a.m[1].n; }
struct AsgN { T t; AsgN(int n) : t(n) {} AsgN(const AsgN &) = default; AsgN &operator=(const AsgN &o) { if (this != &o) { this->~AsgN(); new (this) AsgN(o); } return *this; } };
int ok_new16(int n) { AsgN a(n), b(2); a = b; return a.t.n; }
int ok_mv1(int n) { std::vector<int> k; int *q; { std::vector<int> v(3, n); q = v.data(); k = std::move(v); } return *q; }
int ok_mv2(int n) { std::vector<int> v(3, n); int *q = v.data(); std::vector<int> k(std::move(v)); return *q; }
int ok_mv3(int n) { std::vector<int> v(3, n); int &q = v[1]; std::vector<int> k = std::move(v); return q; }
int ok_mv4(int n) { std::vector<int> v(3, n); auto it = v.begin(); std::vector<int> k = std::move(v); return *it + k[0]; }
int ok_mv5(int n) { std::vector<int> k; int *q; { std::vector<int> v(3, n); q = v.data(); k.swap(v); } return *q; }
int ok_mv6(int n) { std::vector<int> k; int *q; { std::vector<int> v(3, n); q = &v.front(); std::swap(k, v); } return *q; }
struct VH { std::vector<int> v; VH(int n) : v(3, n) {} std::vector<int> take() { return std::move(v); } int *data() { return v.data(); } };
int ok_mv7(int n) { std::vector<int> k; int *q; { VH h(n); q = h.data(); k = h.take(); } return *q; }
int ok_mv8(int n) { VH h(n); int *q = h.data(); VH g(std::move(h)); return *q + g.v[0]; }
int ok_mv9(int n) { std::vector<std::vector<int>> all; std::vector<int> v(3, n); int *q = v.data(); all.push_back(std::move(v)); return *q + all[0][1]; }
int ok_mv10(int n) { std::vector<T> v; v.emplace_back(n); T &t = v.back(); std::vector<T> k = std::move(v); return t.n; }
int ok_mv11(int n) { std::unique_ptr<T> p = std::make_unique<T>(n); T *q = p.get(); std::unique_ptr<T> r = std::move(p); return q->n + r->n; }
int ok_mv12(int n) { std::vector<std::unique_ptr<T>> v; auto p = std::make_unique<T>(n); T *q = p.get(); v.push_back(std::move(p)); v.push_back(std::make_unique<T>(2)); return q->n; }
int ok_mv13(int n) { std::map<int, T> m, k; m.emplace(1, n); T &t = m.at(1); k = std::move(m); return t.n; }
int ok_mv14(int n) { std::list<int> l{n, 2}, k; int &r = l.front(); k.splice(k.begin(), l); return r; }
int ok_mv15(int n) { std::vector<int> v(3, n); int s = 0; for (int i = 0; i < 3; i++) { int *q = v.data(); std::vector<int> t = std::move(v); s += *q; v = std::move(t); s += *q; } return s; }
int ok_mv16(int n) { std::vector<int> v(3, n); v = std::vector<int>(4, n); int *q = v.data(); std::vector<int> w; w = std::move(v); v = {1, 2}; return *q + v[0]; }
std::vector<int> mk(int n) { std::vector<int> r; r.reserve(n); for (int i = 0; i < n; i++) r.push_back(i); return r; }
int ok_mv17(int n) { auto v = mk(n + 1); int *q = v.data(); auto k = [w = std::move(v)] { return w[0]; }; return *q + k(); }
}  // namespace fa
namespace fb {
struct T { std::string s; int n; T(int k) : s("t"), n(k) {} };
int ok_c1(int n) { int *p = nullptr; int k = 1; bool c = n > 2; if (c) p = &k; int r = 0; if (c) r = *p; return r; }
int ok_c2(int n) { bool c = n > 2; std::vector<int> v; int *p = nullptr; if (c) { v.push_back(1); p = &v[0]; } if (c) return *p; return 0; }
int ok_c3(int n) { const bool c = n > 2; std::string s; const char *p = ""; if (c) { s = "abc"; p = s.c_str(); } printf("%s", ""); return c ? p[0] : 0; }
int ok_c4(int n) { int r = 0; for (int i = 0; i < 4; i++) { int k = i; int *p; bool c = i > n; if (c) p = &k; if (c) r += *p; } return r; }
int ok_c5(int n) { T *p = nullptr; std::optional<T> o; if (n > 2) { o.emplace(n); p = &*o; } if (n > 2) return p->n; return 0; }
int ok_c6(int n) { std::unique_ptr<T> o; T *p = nullptr; if (n) { o = std::make_unique<T>(n); p = o.get(); } if (p) return p->n; return 0; }
int ok_c7(int n) { std::vector<int> v(3, n); int *p = &v[0]; if (n > 2) { v.push_back(1); p = &v[0]; } return *p; }
int ok_c8(int n) { std::vector<int> v(3, n); int *p = &v[0]; bool grew = false; if (n > 2) { v.push_back(1); grew = true; } if (grew) p = &v[0]; return *p; }
int ok_c9(int n) { std::vector<int> v(3, n); int *p = &v[0]; bool grew = false; if (n > 2) { v.push_back(1); grew = true; } if (!grew) return *p; return v[0]; }
int ok_c10(int n) { int *p = new int(n); bool own = true; if (n > 2) { delete p; own = false; } int r = own ? *p : 0; if (own) delete p; return r; }
int ok_c11(int n) { int a = 1, b = 2; int *p = &a; { int c = 3; if (n) p = &c; b += *p; if (n) p = &b; } return *p; }
int ok_s1(int n) { const int *p; { int k = n; p = &k; n += *p; } int s = 0; for (int i = 0; i < n; i++) { switch (i) { case 0: p = &n; break; default: s += *p; } } return s; }
int ok_s2(int n) { const int *p = nullptr; int s = 0; int state = 0; for (int i = 0; i < n; i++) { if (state == 0) { p = &n; state = 1; } else s += *p; } return s; }
int ok_s3(int n) { std::vector<int> v(4, n); int *p = v.data(); v.push_back(3); int s = 0; for (int i = 0; i < n; i++) { if (i == 0) p = v.data(); s += *p; } return s; }
int ok_s4(int n) { std::string cur; std::string_view last; int s = 0; for (int i = 0; i < n; i++) { cur = std::to_string(i); last = cur; s += last.size(); } return s; }
int ok_s5(int n) { std::vector<int> v(4, n); int *end = v.data() + v.size(); int s = 0; for (int *p = v.data(); p != end; ++p) { s += *p; if (s > 100) { v.clear(); break; } } return s; }
int ok_s6(int n) { std::vector<int> v(4, n); for (size_t i = 0; i < v.size(); i++) { int &x = v[i]; if (x < 3 && v.size() < 10) { int y = x; v.push_back(y + 1); } } return v.size(); }
int ok_s7(int n) { std::vector<int> v; int *last = nullptr; int s = 0; for (int i = 0; i < n; i++) { v.push_back(i); last = &v.back(); s += *last; } return s; }
int ok_e1(int n) { std::vector<int> v(5, n); for (auto it = v.begin(); it != v.end();) { if (*it > 2) it = v.erase(it); else ++it; } return v.size(); }
int ok_e2(int n) { std::map<int, T> m; for (int i = 0; i < n; i++) m.emplace(i, i); for (auto it = m.begin(); it != m.end();) { if (it->second.n % 2) it = m.erase(it); else ++it; } return m.size(); }
int ok_e3(int n) { std::map<int, int> m{{1, n}, {2, 3}}; for (auto it = m.begin(); it != m.end();) { auto cur = it++; if (cur->second > 2) m.erase(cur); } return m.size(); }
int ok_e4(int n) { std::list<int> l{1, n, 3}; for (auto it = l.begin(); it != l.end();) if (*it == n) l.erase(it++); else ++it; return l.size(); }
int ok_e5(int n) { std::vector<int> v(5, n); v.erase(std::remove_if(v.begin(), v.end(), [&](int x) { return x == n; }), v.end()); return v.size(); }
int ok_e6(int n) { std::unordered_map<std::string, int> m; m["a"] = n; auto it = m.find("a"); if (it != m.end()) { int r = it->second; m.erase(it); return r; } return 0; }
int ok_e7(int n) { std::vector<int> v(5, n); auto it = std::find(v.begin(), v.end(), n); if (it != v.end()) { it = v.insert(it, 3); return *it; } return 0; }
int ok_e8(int n) { std::set<int> s{1, 2, n}; auto it = s.begin(); while (it != s.end()) { if (*it == 2) { it = s.erase(it); continue; } ++it; } return s.size(); }
int ok_e9(int n) { std::deque<int> q{n}; int s = 0; while (!q.empty()) { int x = q.front(); q.pop_front(); s += x; if (x > 0) q.push_back(x - 1); } return s; }
int ok_e10(int n) { std::vector<int> v{3, n}; while (!v.empty()) { int x = v.back(); v.pop_back(); if (x > 0) { v.push_back(x - 1); } } return v.size(); }
int ok_e11(int n) { std::vector<std::unique_ptr<T>> v; for (int i = 0; i < n; i++) v.push_back(std::make_unique<T>(i)); for (size_t i = 0; i < v.size();) { if (v[i]->n % 2) { std::swap(v[i], v.back()); v.pop_back(); } else i++; } int s = 0; for (auto &p : v) s += p->n; return s; }
}  // namespace fb
namespace fd {
struct Node { int v; std::unique_ptr<Node> next; Node(int k) : v(k) {} };
struct Tok { std::string text; int kind = 0; };
struct Buf { std::vector<char> d; size_t at = 0; bool more() const { return at < d.size(); } char get() { return d[at++]; } };
struct Pool { std::vector<std::unique_ptr<Node>> all; Node *make(int k) { all.push_back(std::make_unique<Node>(k)); return all.back().get(); } };
struct Guard { int &r; int old; Guard(int &x) : r(x), old(x) {} ~Guard() { r = old; } };
struct Slot { alignas(std::string) unsigned char mem[sizeof(std::string)]; bool on = false;
  template <class... A> std::string &set(A &&...a) { reset(); auto *p = new (mem) std::string(std::forward<A>(a)...); on = true; return *p; }
  void reset() { if (on) { reinterpret_cast<std::string *>(mem)->~basic_string(); on = false; } } ~Slot() { reset(); } };
struct St { std::vector<int> v; int *cur = nullptr; bool has = false; };
struct Mv { std::vector<int> v; Mv(int n) : v(3, n) {} Mv(Mv &&) = default; Mv &operator=(Mv &&) = default; int *p() { return v.data(); } };
int ok_d1(int n) { Mv a(n); int *p = a.p(); Mv b = std::move(a); return *p + b.v[0]; }
int ok_d2(int n) { Mv a(n), b(1); int *p = a.p(); b = std::move(a); return *p; }
int ok_d3(int n) { Mv a(n), b(1); int *p = a.p(); std::swap(a, b); return *p; }
int ok_d4(int n) { std::map<int, std::vector<int>> m; std::vector<int> v(3, n); int *p = v.data(); m[1] = std::move(v); return *p; }
int ok_d5(int n) { std::map<int, std::vector<int>> m; std::vector<int> v(3, n); int *p = v.data(); m.emplace(1, std::move(v)); return *p; }
int ok_d6(int n) { std::optional<std::vector<int>> o; std::vector<int> v(3, n); int *p = v.data(); o = std::move(v); return *p; }
int ok_d7(int n) { std::unique_ptr<Mv> u; Mv a(n); int *p = a.p(); u = std::make_unique<Mv>(std::move(a)); return *p; }
int ok_d8(int n) { std::vector<int> v(3, n); int *p = v.data(); auto t = std::make_pair(1, std::move(v)); return *p + t.first; }
int ok_d9(int n) { std::vector<int> v(3, n); int *p = v.data(); auto f = [w = std::move(v)] { return w[0]; }; return *p + f(); }
int ok_d10(int n) { std::map<int, int> a{{1, n}}, b; int &r = a[1]; b = std::move(a); return r; }
int ok_d11(int n) { std::list<int> a{1, n}, b; int &r = a.back(); b = std::move(a); return r; }
int ok_d12(int n) { std::list<int> a{1, n}, b; int &r = a.back(); b.splice(b.end(), a); return r; }
int ok_d13(int n) { std::deque<int> a{1, n}; int &r = a.back(); a.push_back(2); a.push_front(3); return r; }
int ok_d14(int n) { std::map<int, int> a; int &r = a[1]; for (int i = 2; i < n; i++) a[i] = i; r = 3; return a[1]; }
int ok_d15(int n) { std::set<int> s{1, 2, n}; auto it = s.find(2); s.insert(9); s.erase(1); return *it; }
int ok_d16(int n) { std::map<int, std::vector<int>> m; auto &a = m[1]; auto &b = m[2]; a.push_back(n); b.push_back(a[0]); return b[0]; }
int ok_e1(int n) { Pool p; Node *a = p.make(n); Node *b = p.make(2); return a->v + b->v; }
int ok_e2(int n) { auto h = std::make_unique<Node>(n); Node *t = h.get(); for (int i = 0; i < 3; i++) { t->next = std::make_unique<Node>(i); t = t->next.get(); } return t->v + h->v; }
int ok_e3(int n) { std::unique_ptr<Node> h; for (int i = 0; i < 3; i++) { auto k = std::make_unique<Node>(i + n); k->next = std::move(h); h = std::move(k); } int s = 0; while (h) { s += h->v; h = std::move(h->next); } return s; }
int ok_e4(int n) { std::vector<std::unique_ptr<Node>> v; v.push_back(std::make_unique<Node>(n)); Node *a = v[0].get(); for (int i = 0; i < 9; i++) v.push_back(std::make_unique<Node>(i)); return a->v; }
int ok_e5(int n) { std::vector<std::shared_ptr<Node>> v; { auto s = std::make_shared<Node>(n); v.push_back(s); } auto k = v[0]; v.clear(); return k->v; }
int ok_e6(int n) { std::shared_ptr<Node> s = std::make_shared<Node>(n); std::weak_ptr<Node> w = s; if (auto l = w.lock()) n += l->v; s.reset(); return w.expired() ? n : 0; }
int ok_e7(int n) { Node *raw = new Node(n); std::unique_ptr<Node> u(raw); raw->v++; Node *r = u.release(); int k = r->v; delete r; return k; }
int ok_e8(int n) { std::unique_ptr<Node> a(new Node(n)), b; Node *p = a.get(); b = std::move(a); a = std::make_unique<Node>(1); return p->v + a->v; }
int ok_e9(int n) { std::unique_ptr<int[]> a(new int[4]{n}); int *p = a.get(); auto b = std::move(a); return p[0] + b[1]; }
int ok_f1(int n) { Slot s; s.set("abc"); s.set(3, 'x'); return s.on ? n : 0; }
int ok_f2(int n) { alignas(Tok) char m[sizeof(Tok)]; Tok *t = new (m) Tok; t->text = "a"; t->~Tok(); t = new (m) Tok; t->kind = n; int k = t->kind; t->~Tok(); return k; }
int ok_f3(int n) { Tok t; t.text = "abc"; Tok u = std::move(t); t = Tok(); t.text = "z"; return u.text.size() + t.text.size() + n; }
int ok_f4(int n) { std::string s = "a"; for (int i = 0; i < n; i++) { std::string t = std::move(s); t += 'b'; s = std::move(t); } return s.size(); }
int ok_f5(int n) { std::vector<int> cur{n}, nxt; for (int i = 0; i < 3; i++) { nxt.clear(); for (int x : cur) { nxt.push_back(x); nxt.push_back(x + 1); } cur.swap(nxt); } return cur.size(); }
int ok_f6(int n) { std::vector<int> v{1, 2, n}; const int *best = nullptr; for (auto &x : v) if (!best || x > *best) best = &x; return best ? *best : 0; }
int ok_f7(int n) { Guard g(n); n = 9; if (n > 3) return n; return 1; }
int ok_f8(int n) { St s; s.v.assign(3, n); s.cur = s.v.data(); s.has = true; if (s.has) n = *s.cur; s.v.push_back(1); s.cur = nullptr; s.has = false; if (s.has) n += *s.cur; return n; }
int ok_f9(int n) { St s; { int k = n; if (n > 3) { s.cur = &k; s.has = true; } if (s.has) n += *s.cur; s.has = false; } if (s.has) return *s.cur; return n; }
int ok_g1(int n) { std::function<int()> f; { int k = n; f = [k] { return k; }; } return f(); }
int ok_g2(int n) { std::vector<std::function<int()>> fs; for (int i = 0; i < 3; i++) fs.push_back([i, n] { return i + n; }); int s = 0; for (auto &f : fs) s += f(); return s; }
int ok_g3(int n) { std::variant<int, std::string> v = n; v = std::string("abc"); if (auto *s = std::get_if<std::string>(&v)) n += s->size(); v = 2; return n + std::get<int>(v); }
int ok_g4(int n) { std::optional<std::string> o; if (n > 1) o.emplace("x"); if (n > 1) return o->size(); o.reset(); o = "yy"; return o->size(); }
int ok_g5(int n) { std::string s = "a,b,c"; std::vector<std::string_view> p; size_t b = 0; for (size_t i = 0; i <= s.size(); i++) if (i == s.size() || s[i] == ',') { p.push_back(std::string_view(s).substr(b, i - b)); b = i + 1; } int k = n; for (auto x : p) k += x.size(); return k; }
int ok_g6(int n) { Buf b; b.d.assign(3, 'a'); int s = n; while (b.more()) { char c = b.get(); if (c == 'b') break; s += c; } return s; }
int ok_g7(int n) { std::map<std::string, int> m; m["a"] = n; auto it = m.find("a"); if (it == m.end()) return 0; int k = it->second; m.erase(it); it = m.find("b"); return it == m.end() ? k : it->second; }
int ok_g8(int n) { std::vector<int> st{n}; int s = 0; while (!st.empty()) { int t = st.back(); st.pop_back(); s += t; if (t > 1 && t < 6) { st.push_back(t - 1); st.push_back(t - 2); } } return s; }
int ok_g9(int n) { std::vector<int> v; v.reserve(8); v.push_back(n); int *p = &v[0]; v.push_back(1); v.push_back(2); return *p; }
}  // namespace fd
namespace fe {
struct Mv { std::vector<int> v; Mv(int n) : v(3, n) {} int *p() { return v.data(); } };
struct Res { int *h = nullptr; Res() = default; explicit Res(int n) : h(new int(n)) {} Res(Res &&o) noexcept { std::swap(h, o.h); } Res &operator=(Res &&o) noexcept { if (this != &o) { delete h; h = o.h; o.h = nullptr; } return *this; } ~Res() { delete h; } explicit operator bool() const { return h != nullptr; } int &operator*() const { return *h; } };
struct Arr { int *d = nullptr; size_t n = 0, cap = 0; ~Arr() { delete[] d; } void push(int v) { if (n == cap) { size_t c = cap ? cap * 2 : 2; int *e = new int[c]; for (size_t i = 0; i < n; i++) e[i] = d[i]; delete[] d; d = e; cap = c; } d[n++] = v; } };
struct Lst { struct N { int v; N *nx; }; N *h = nullptr; void add(int v) { h = new N{v, h}; } ~Lst() { while (h) { N *t = h->nx; delete h; h = t; } } void drop(int v) { for (N **p = &h; *p;) if ((*p)->v == v) { N *t = *p; *p = t->nx; delete t; } else p = &(*p)->nx; } };
template <class F> struct Defer { F f; ~Defer() { f(); } };
template <class F> Defer(F) -> Defer<F>;
struct Any { union { int i; std::string s; }; bool str = false; Any(int k) : i(k) {} ~Any() { if (str) s.~basic_string(); } void set(const char *p) { if (!str) { new (&s) std::string(p); str = true; } else s = p; } void set(int k) { if (str) { s.~basic_string(); str = false; } i = k; } };
int look(const std::map<int, std::string> &m, int k) { auto it = m.find(k); if (it == m.end()) return -1; const std::string &s = it->second; return s.size(); }
int ok_i1(int n) { Res a(n), b; b = std::move(a); if (a) return 0; int &r = *b; return r; }
int ok_i2(int n) { Res a; for (int i = 0; i < 3; i++) a = Res(i + n); return *a; }
int ok_i3(int n) { Arr a; for (int i = 0; i < 5; i++) a.push(n + i); return a.d[4]; }
int ok_i4(int n) { Lst l; for (int i = 0; i < 5; i++) l.add(i); l.drop(n); int s = 0; for (auto *p = l.h; p; p = p->nx) s += p->v; return s; }
int ok_i5(int n) { int *p = new int(n); Defer d{[&] { delete p; }}; if (n > 3) return *p; *p += 1; return *p; }
int ok_i6(int n) { Any a(n); a.set("abc"); a.set("defg"); a.set(4); a.set("x"); return a.s.size(); }
int ok_i7(int n) { std::map<int, std::string> m{{1, "a"}}; m[n] = "bb"; return look(m, n) + look(m, 7); }
int ok_i8(int n) { std::string buf; const char *p = nullptr; for (int i = 0; i < 3; i++) { buf += char('a' + i); p = buf.c_str(); n += p[i]; } return n; }
int ok_i9(int n) { std::vector<std::string> v{"a", "bb"}; std::string s = std::move(v.back()); v.pop_back(); v.push_back(std::move(s)); return v.back().size() + n; }
int ok_i10(int n) { std::vector<int> v{3, 1, n}; std::sort(v.begin(), v.end()); auto it = std::lower_bound(v.begin(), v.end(), 2); if (it != v.end()) n = *it; v.erase(std::unique(v.begin(), v.end()), v.end()); return n + v.size(); }
int ok_i11(int n) { int x = 1, *p = nullptr; bool own = false; if (n > 2) { p = new int(n); own = true; } else p = &x; int r = *p; if (own) delete p; return r; }
int ok_i12(int n) { char *b = nullptr; if (n > 2) b = (char *)std::malloc(4); if (!b) return 0; b[0] = 1; int r = b[0]; std::free(b); return r; }
int ok_i13(int n) { int *p = new int(n); int r = 0; do { if (n == 3) break; r = *p; } while (false); delete p; p = nullptr; if (p) r = *p; return r; }
int ok_i14(int n) { enum { A, B, C } st = A; int *p = nullptr; int r = 0; for (int i = 0; i < 6; i++) { switch (st) { case A: p = new int(n); st = B; break; case B: r += *p; delete p; st = C; break; case C: st = A; break; } } if (st == B) delete p; return r; }
int ok_i15(int n) { std::vector<int> v(3, n); int *p = v.data(); std::vector<int> &r = v; r[0] = 2; Mv m(n); m.v = std::move(v); v = {1, 2}; return *p + v[1]; }
int ok_i16(int n) { std::vector<int> a(3, n), b(3, 1); int *pa = a.data(), *pb = b.data(); if (n > 2) std::swap(a, b); return *pa + *pb; }
int ok_i17(int n) { std::unique_ptr<Mv> u; if (n > 2) u.reset(new Mv(n)); int *p = u ? u->p() : nullptr; if (p) n += *p; u.reset(); return n; }
int ok_i18(int n) { std::string_view w; std::string s; if (n > 2) { s = "abc"; w = s; } else w = "zz"; return w.size() + w[0]; }
int ok_i19(int n) { std::vector<int> v{1, 2, 3}; const int *e = v.data() + v.size(); int s = n; for (const int *p = v.data(); p != e; ++p) s += *p; v.clear(); return s; }
int ok_i20(int n) { auto mk = [](int k) { std::vector<int> t(k + 1, k); return t; }; std::vector<int> v = mk(n); int *p = &v.front(); v = mk(2); p = &v.front(); return *p; }
int ok_i21(int n) { std::list<int> l{1, 2, n}; for (auto it = l.begin(); it != l.end();) { auto c = it++; if (*c == 2) l.erase(c); } return l.size(); }
int ok_i22(int n) { std::unordered_map<int, std::unique_ptr<Mv>> c; auto get = [&](int k) -> Mv & { auto &s = c[k]; if (!s) s = std::make_unique<Mv>(k); return *s; }; Mv &a = get(n); Mv &b = get(n + 1); return *a.p() + *b.p(); }
}  // namespace fe
int main() {
  int s = 0;
  for (int i = 0; i < 5; i++) {
    s += fa::ok_new1(i);
    s += fa::ok_new2(i);
    s += fa::ok_new3(i);
    s += fa::ok_new4(i);
    s += fa::ok_new5(i);
    s += fa::ok_new6(i);
    s += fa::ok_new7(i);
    s += fa::ok_new8(i);
    s += fa::ok_new9(i);
    s += fa::ok_new10(i);
    s += fa::ok_new11(i);
    s += fa::ok_new12(i);
    s += fa::ok_new13(i);
    s += fa::ok_new14(i);
    s += fa::ok_new15(i);
    s += fa::ok_new16(i);
    s += fa::ok_mv1(i);
    s += fa::ok_mv2(i);
    s += fa::ok_mv3(i);
    s += fa::ok_mv4(i);
    s += fa::ok_mv5(i);
    s += fa::ok_mv6(i);
    s += fa::ok_mv7(i);
    s += fa::ok_mv8(i);
    s += fa::ok_mv9(i);
    s += fa::ok_mv10(i);
    s += fa::ok_mv11(i);
    s += fa::ok_mv12(i);
    s += fa::ok_mv13(i);
    s += fa::ok_mv14(i);
    s += fa::ok_mv15(i);
    s += fa::ok_mv16(i);
    s += fa::ok_mv17(i);
    s += fb::ok_c1(i);
    s += fb::ok_c2(i);
    s += fb::ok_c3(i);
    s += fb::ok_c4(i);
    s += fb::ok_c5(i);
    s += fb::ok_c6(i);
    s += fb::ok_c7(i);
    s += fb::ok_c8(i);
    s += fb::ok_c9(i);
    s += fb::ok_c10(i);
    s += fb::ok_c11(i);
    s += fb::ok_s1(i);
    s += fb::ok_s2(i);
    s += fb::ok_s3(i);
    s += fb::ok_s4(i);
    s += fb::ok_s5(i);
    s += fb::ok_s6(i);
    s += fb::ok_s7(i);
    s += fb::ok_e1(i);
    s += fb::ok_e2(i);
    s += fb::ok_e3(i);
    s += fb::ok_e4(i);
    s += fb::ok_e5(i);
    s += fb::ok_e6(i);
    s += fb::ok_e7(i);
    s += fb::ok_e8(i);
    s += fb::ok_e9(i);
    s += fb::ok_e10(i);
    s += fb::ok_e11(i);
    s += fd::ok_d1(i);
    s += fd::ok_d2(i);
    s += fd::ok_d3(i);
    s += fd::ok_d4(i);
    s += fd::ok_d5(i);
    s += fd::ok_d6(i);
    s += fd::ok_d7(i);
    s += fd::ok_d8(i);
    s += fd::ok_d9(i);
    s += fd::ok_d10(i);
    s += fd::ok_d11(i);
    s += fd::ok_d12(i);
    s += fd::ok_d13(i);
    s += fd::ok_d14(i);
    s += fd::ok_d15(i);
    s += fd::ok_d16(i);
    s += fd::ok_e1(i);
    s += fd::ok_e2(i);
    s += fd::ok_e3(i);
    s += fd::ok_e4(i);
    s += fd::ok_e5(i);
    s += fd::ok_e6(i);
    s += fd::ok_e7(i);
    s += fd::ok_e8(i);
    s += fd::ok_e9(i);
    s += fd::ok_f1(i);
    s += fd::ok_f2(i);
    s += fd::ok_f3(i);
    s += fd::ok_f4(i);
    s += fd::ok_f5(i);
    s += fd::ok_f6(i);
    s += fd::ok_f7(i);
    s += fd::ok_f8(i);
    s += fd::ok_f9(i);
    s += fd::ok_g1(i);
    s += fd::ok_g2(i);
    s += fd::ok_g3(i);
    s += fd::ok_g4(i);
    s += fd::ok_g5(i);
    s += fd::ok_g6(i);
    s += fd::ok_g7(i);
    s += fd::ok_g8(i);
    s += fd::ok_g9(i);
    s += fe::ok_i1(i);
    s += fe::ok_i2(i);
    s += fe::ok_i3(i);
    s += fe::ok_i4(i);
    s += fe::ok_i5(i);
    s += fe::ok_i6(i);
    s += fe::ok_i7(i);
    s += fe::ok_i8(i);
    s += fe::ok_i9(i);
    s += fe::ok_i10(i);
    s += fe::ok_i11(i);
    s += fe::ok_i12(i);
    s += fe::ok_i13(i);
    s += fe::ok_i14(i);
    s += fe::ok_i15(i);
    s += fe::ok_i16(i);
    s += fe::ok_i17(i);
    s += fe::ok_i18(i);
    s += fe::ok_i19(i);
    s += fe::ok_i20(i);
    s += fe::ok_i21(i);
    s += fe::ok_i22(i);
  }
  return s == 0;
}
