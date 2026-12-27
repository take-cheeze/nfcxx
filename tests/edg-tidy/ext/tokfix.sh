# tokfix: gaps in existing token checks. Expected lines are clang-tidy 23's.
# $1 check, $2 fixture, rest: extra compiler arguments
tokfix_run() {
  local check="$1" file="$2"; shift 2
  "$BIN" --checks="-*,$check" "$TMP/$file" -- "$@" 2>/dev/null |
    sed -n 's|^.*:\([0-9]*:[0-9]*\): warning: \(.*\) \[.*\]$|\1 \2|p'
}

cat > "$TMP/tokfix_uam.cc" <<'EOF'
#include <memory>
#include <string>
#include <utility>
#include <vector>
struct A { std::string s; void foo() const; void clear(); void reset(); void assign(int); int size() const; A(); explicit operator bool() const; };
void take(A); void take2(A, int); void ref(A &); void ptr(A *); bool cond(); void take3(int, A);
void f1(A a) { if (cond()) { take(std::move(a)); } a.foo(); }
void f2(A a) { if (cond()) take(std::move(a)); else a.foo(); }
void f3(A a) { if (cond()) { take(std::move(a)); return; } a.foo(); }
void f4(A a) { for (int i = 0; i < 3; ++i) { take(std::move(a)); } }
void f5(A a) { while (cond()) { a.foo(); take(std::move(a)); } }
void f6(A a) { while (cond()) { take(std::move(a)); break; } }
void f7(A a) { while (cond()) { take(std::move(a)); a = A(); } a.foo(); }
void f8(A a) { switch (1) { case 1: take(std::move(a)); break; case 2: a.foo(); break; } }
void f9(A a) { switch (1) { case 1: take(std::move(a)); case 2: a.foo(); break; } }
void f10(A a) { try { take(std::move(a)); } catch (...) { a.foo(); } }
void f11(A a) { take(std::move(a)); ref(a); }
void f12(A a) { take(std::move(a)); ptr(&a); a.foo(); }
void f13(A a) { take2(std::move(a), a.size()); }
void f14(A a) { take3(a.size(), std::move(a)); }
void f15(A a) { a = std::move(a); a.foo(); }
void f16(A a) { A b = std::move(a); b = std::move(a); }
void f17(A a) { auto l = [&] { take(std::move(a)); }; a.foo(); }
void f18(A a) { take(std::move(a)); auto l = [a] { a.foo(); }; }
void f19(A a) { auto l = [](A x) { take(std::move(x)); x.foo(); }; }
void f20(std::unique_ptr<A> p) { auto q = std::move(p); if (p) {} p.get(); p.reset(); p->foo(); }
void f21(std::unique_ptr<A> p) { auto q = std::move(p); p->foo(); }
void f22(std::shared_ptr<A> p) { auto q = std::move(p); *p; }
void f23(A a) { take(std::move(a)); a.clear(); a.foo(); }
void f24(A a) { take(std::move(a)); a.s = "x"; }
void f25(std::vector<int> v) { auto w = std::move(v); v.empty(); }
void f26(A a) { take(std::move(a)); take(std::move(a)); }
void f27(std::vector<A> v) { for (auto &e : v) { take(std::move(e)); } }
void f28(A a) { do { take(std::move(a)); } while (cond()); }
void f29(A a) { do { take(std::move(a)); } while (false); }
void f30(A a) { if (cond()) { take(std::move(a)); } else if (cond()) { a.foo(); } }
void f31(A a) { cond() ? take(std::move(a)) : a.foo(); }
void f32(A a) { if (cond() && (take(std::move(a)), true)) {} a.foo(); }
void f33(A a) { take(std::move(a)); sizeof(a); decltype(a) z; }
void f34(A a) { take(std::move(a)); { A a; a.foo(); } a.foo(); }
void f35(int i) { take3(std::move(i), A()); i++; }
void f36(A a) { for (;;) { if (cond()) { take(std::move(a)); return; } a.foo(); } }
void f37(A a) { for (;;) { if (cond()) { take(std::move(a)); continue; } a.foo(); } }
void f38(A a) { throw (take(std::move(a)), 1); }
void f39(A a) { if (cond()) { take(std::move(a)); throw 1; } a.foo(); }
void f40(A a) { take(std::move(a)); std::swap(a, a); }
void f41() { A a; for (int i = 0; i < 2; ++i) { A b; take(std::move(b)); } a.foo(); }
void f42(A a) { take(std::forward<A>(a)); a.foo(); }
void f43(A a) { take(std::move(a)); A &r = a; }
void f44(A a) { std::move(a).foo(); a.foo(); }
void f45(A a) { a.s = std::move(a.s); a.s.size(); }
struct M { A m; void g() { take(std::move(m)); m.foo(); } };
void f46(A a) { A b{std::move(a)}; a.foo(); }
void f47(A a) { auto t = std::make_pair(std::move(a), 1); a.foo(); }
void f48(A a) { if (cond()) { take(std::move(a)); } else { take(std::move(a)); } }
void f49(A a) { take(std::move(a)); if (a) {} }
EOF
assert_eq "tokfix bugprone-use-after-move uam.cc" "$(tokfix_run bugprone-use-after-move tokfix_uam.cc -std=c++17)" "$(cat <<'EOF'
7:52 'a' used after it was moved
10:61 'a' used after it was moved
11:33 'a' used after it was moved
15:65 'a' used after it was moved
19:37 'a' used after it was moved
20:23 'a' used after it was moved
22:51 'a' used after it was moved
24:47 'a' used after it was moved
25:56 'x' used after it was moved
27:57 'p' used after it was moved
28:58 'p' used after it was moved
29:37 'a' used after it was moved
30:37 'a' used after it was moved
31:55 'v' used after it was moved
32:52 'a' used after it was moved
34:37 'a' used after it was moved
38:62 'a' used after it was moved
40:55 'a' used after it was moved
41:45 'i' used after it was moved
43:57 'a' used after it was moved
48:43 'a' used after it was forwarded
49:44 'a' used after it was moved
50:37 'a' used after it was moved
53:36 'a' used after it was moved
54:59 'a' used after it was moved
56:41 'a' used after it was moved
EOF
)"

cat > "$TMP/tokfix_pe.cc" <<'EOF'
#include <string>
#include <string_view>
#include <sstream>
struct W { std::string name; W &operator+=(const char *); };
void f(std::string &s, std::string_view sv, W w, const char *c, std::string *ps) {
  s += "a";
  s += "ab";
  s += 'a';
  s += "\n";
  s += "'";
  s += "\"";
  w.name += "b";
  w += "b";
  *ps += "c";
  std::string t;
  t += "d";
  s.find("x");
  sv.find("y");
  s.rfind("\t", 3);
  s.find_first_of("z");
  std::string_view q("abc");
  q.starts_with("a");
  s.append("x");
  s = s + "y";
  s.substr(0).find("u");
  t += c;
  std::string arr[2];
  arr[0] += "e";
  s.find_first_not_of(" ", 0, 1);
  s.find(" ", 2);
}
EOF
assert_eq "tokfix performance-faster-string-find pe.cc" "$(tokfix_run performance-faster-string-find tokfix_pe.cc -std=c++2a)" "$(cat <<'EOF'
6:8 'operator+=' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
9:8 'operator+=' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
10:8 'operator+=' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
11:8 'operator+=' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
12:13 'operator+=' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
14:10 'operator+=' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
16:8 'operator+=' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
17:10 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
18:11 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
19:11 'rfind' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
20:19 'find_first_of' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
22:17 'starts_with' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
25:20 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
28:13 'operator+=' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
30:10 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
EOF
)"

cat > "$TMP/tokfix_emp.cc" <<'EOF'
#include <vector>
#include <string>
#include <utility>
#include <memory>
struct A { A(); A(int); A(int,int); };
struct H { std::vector<A> mv; };
void f(std::vector<A> &v, std::vector<std::string> &s, std::vector<std::pair<int,int>> &p, std::vector<int> &iv, H &h, const char *c, std::string str, int n, A a) {
  v.push_back(A(1));
  v.push_back(A{1,2});
  v.push_back({1,2});
  v.push_back(1);
  v.push_back(a);
  v.push_back(std::move(a));
  s.push_back("x");
  s.push_back(std::string("x"));
  s.push_back(std::string(3, 'x'));
  s.push_back(std::move(str));
  s.push_back(c);
  p.push_back(std::make_pair(1, 2));
  p.push_back(std::pair<int,int>(1, 2));
  p.push_back({1, 2});
  iv.push_back(int(n));
  h.mv.push_back(A(2));
  std::vector<A> local;
  local.push_back(A());
  s.insert(s.end(), std::string("y"));
}
EOF
assert_eq "tokfix modernize-use-emplace emp.cc" "$(tokfix_run modernize-use-emplace tokfix_emp.cc -std=c++17)" "$(cat <<'EOF'
8:5 use emplace_back instead of push_back
9:5 use emplace_back instead of push_back
10:5 use emplace_back instead of push_back
11:5 use emplace_back instead of push_back
14:5 use emplace_back instead of push_back
15:5 use emplace_back instead of push_back
16:5 use emplace_back instead of push_back
18:5 use emplace_back instead of push_back
19:5 use emplace_back instead of push_back
20:5 use emplace_back instead of push_back
21:5 use emplace_back instead of push_back
23:8 use emplace_back instead of push_back
25:9 use emplace_back instead of push_back
EOF
)"

cat > "$TMP/tokfix_vec.cc" <<'EOF'
#include <vector>
#include <deque>
#include <string>
void f(const std::vector<int> &src, int n) {
  std::vector<int> a;
  for (int i = 0; i < n; ++i) a.push_back(i);
  std::vector<int> b;
  for (int x : src) { b.push_back(x); }
  std::vector<int> c;
  c.reserve(n);
  for (int i = 0; i < n; ++i) c.push_back(i);
  std::vector<int> d;
  for (int i = 0; i < n; ++i) { d.push_back(i); d.push_back(i); }
  std::vector<int> e;
  for (int i = 1; i < n; ++i) e.push_back(i);
  std::vector<int> g;
  for (int i = 0; i <= n; ++i) g.push_back(i);
  std::vector<int> h(3);
  for (int i = 0; i < n; ++i) h.push_back(i);
  std::deque<int> j;
  for (int i = 0; i < n; ++i) j.push_back(i);
  std::vector<int> k;
  int zz = 0;
  for (int i = 0; i < n; i++) k.emplace_back(i);
  std::vector<int> l;
  if (n) for (int i = 0; i < n; ++i) l.push_back(i);
  std::vector<int> m{};
  for (size_t i = 0; i < src.size(); ++i) m.push_back(src[i]);
  std::vector<int> o;
  o.push_back(1);
  for (int i = 0; i < n; ++i) o.push_back(i);
  std::vector<std::string> p;
  for (const auto &s : {"a","b"}) p.push_back(s);
  std::vector<int> q;
  for (int i = 0; i != n; ++i) q.push_back(i);
  std::vector<int> r;
  unsigned u = 3;
  for (unsigned i = 0; i < u; i += 1) r.push_back(i);
  std::vector<int> t = std::vector<int>();
  for (int i = 0; i < n; ++i) t.push_back(i);
}
EOF
assert_eq "tokfix performance-inefficient-vector-operation vec.cc" "$(tokfix_run performance-inefficient-vector-operation tokfix_vec.cc -std=c++17)" "$(cat <<'EOF'
6:31 'push_back' is called inside a loop; consider pre-allocating the container capacity before the loop
8:23 'push_back' is called inside a loop; consider pre-allocating the container capacity before the loop
24:31 'emplace_back' is called inside a loop; consider pre-allocating the container capacity before the loop
28:43 'push_back' is called inside a loop; consider pre-allocating the container capacity before the loop
EOF
)"

cat > "$TMP/tokfix_magic.cc" <<'EOF'
enum E { A = 7, B = A + 9 };
const int k = 42;
constexpr int k2 = 43 * 44;
int g = 45;
int arr[46];
struct S { int a : 5; int b = 47; int c[48]; };
template <int N> struct T {};
T<49> t;
static_assert(sizeof(int) == 4 || 50 > 1, "");
const int kt[] = {51, 52};
int f(int x, int y = 53) {
  switch (x) { case 54: return 55; }
  if (x == 3 || x == 4 || x == 5) return 100;
  double d = 100.0 + 1.0 + 2.0 + 0.5;
  const int l = x + 56;
  int const m = 57;
  const char *p = f2(58);
  char *const q = foo(59);
  const auto &r = bar(60);
  constexpr auto z = 61u;
  int w = x << 8;
  unsigned u = 0x10;
  long s = 4L + 3U;
  S s2{62, 63};
  const Type v{66, 67};
  auto lam = [](const int a) { return a + 68; };
  static const int n[] = {69, 70};
  return -5 + arr[6] + 0x0 + 00;
}
struct U { U() : a(71), b{72} {} int a, b; void m() const { int v = 73; } };
#define M 74
int use = M + f(75);
EOF
assert_eq "tokfix readability-magic-numbers magic.cc" "$(tokfix_run readability-magic-numbers tokfix_magic.cc -std=c++17)" "$(cat <<'EOF'
4:9 45 is a magic number; consider replacing it with a named constant
5:9 46 is a magic number; consider replacing it with a named constant
6:31 47 is a magic number; consider replacing it with a named constant
6:41 48 is a magic number; consider replacing it with a named constant
8:3 49 is a magic number; consider replacing it with a named constant
9:35 50 is a magic number; consider replacing it with a named constant
11:22 53 is a magic number; consider replacing it with a named constant
12:21 54 is a magic number; consider replacing it with a named constant
12:32 55 is a magic number; consider replacing it with a named constant
13:32 5 is a magic number; consider replacing it with a named constant
13:42 100 is a magic number; consider replacing it with a named constant
14:28 2.0 is a magic number; consider replacing it with a named constant
14:34 0.5 is a magic number; consider replacing it with a named constant
17:22 58 is a magic number; consider replacing it with a named constant
19:23 60 is a magic number; consider replacing it with a named constant
21:16 8 is a magic number; consider replacing it with a named constant
22:16 0x10 is a magic number; consider replacing it with a named constant
24:8 62 is a magic number; consider replacing it with a named constant
24:12 63 is a magic number; consider replacing it with a named constant
26:43 68 is a magic number; consider replacing it with a named constant
28:11 5 is a magic number; consider replacing it with a named constant
28:19 6 is a magic number; consider replacing it with a named constant
30:20 71 is a magic number; consider replacing it with a named constant
30:27 72 is a magic number; consider replacing it with a named constant
30:69 73 is a magic number; consider replacing it with a named constant
32:17 75 is a magic number; consider replacing it with a named constant
EOF
)"

cat > "$TMP/tokfix_cast.cc" <<'EOF'
typedef unsigned long size_type;
struct S { int v; };
struct B { virtual ~B(); }; struct D : B {};
enum E { A };
int f(double d, const char *cp, void *vp, S *sp, B *bp, const int *ci, E e, long l) {
  int a = (int)d;
  long q = (long)sp;
  int b = (int)e;
  E g = (E)1;
  size_type z = (size_type)l;
  b += (unsigned char)*cp;
  (void)a;
  a = (int)(d + 1);
  return a;
}
#define CAST(x) ((int)(x))
int g2(double d) { return CAST(d); }
template <typename T> T h(int i) { return (T)i; }
long use = h<long>(1);
EOF
assert_eq "tokfix google-readability-casting cast.cc" "$(tokfix_run google-readability-casting tokfix_cast.cc -std=c++17)" "$(cat <<'EOF'
6:11 C-style casts are discouraged; use static_cast
7:12 C-style casts are discouraged; use static_cast/const_cast/reinterpret_cast
8:11 C-style casts are discouraged; use static_cast
9:9 C-style casts are discouraged; use static_cast
10:17 C-style casts are discouraged; use static_cast
11:8 C-style casts are discouraged; use static_cast
13:7 C-style casts are discouraged; use static_cast
18:43 C-style casts are discouraged; use static_cast/const_cast/reinterpret_cast
EOF
)"

cat > "$TMP/tokfix_nest.cc" <<'EOF'
void g(); struct P { bool operator==(int) const; } ;
void f(int a, int b, const char *p, P x) {
  if (a) {
    /* comment */
    if (b) g();
  }
  if (a) { // c
    if (b) g();
  }
  if (a) {
    if (b) g();
    // after
  }
  if (a) if (b) g();
  if (a) if (b) g(); else g();
  if (a)
    if (b) { g(); }
  if (a && b) {
    if (a == 1 || b == 2) { g(); }
  }
  if (a) {
    // x
    if (b) g();
    else g();
  }
  if (int q = a) { if (q) g(); }
  if (a) { if (int q = b) g(); }
  if (a) { if constexpr (true) g(); }
  if (a) { if (b) g(); }
}
EOF
assert_eq "tokfix readability-redundant-nested-if nest.cc" "$(tokfix_run readability-redundant-nested-if tokfix_nest.cc -std=c++17)" "$(cat <<'EOF'
3:3 nested 'if' statements can be merged together
7:3 nested 'if' statements can be merged together
10:3 nested 'if' statements can be merged together
14:3 nested 'if' statements can be merged together
16:3 nested 'if' statements can be merged together
18:3 nested 'if' statements can be merged together
26:3 nested 'if' statements can be merged together
29:3 nested 'if' statements can be merged together
EOF
)"

cat > "$TMP/tokfix_il.cc" <<'EOF'
#include <vector>
#include <string>
struct R { R(); };
struct P { int a; };
void decl(int a, int bb, int n, int xyz);
struct C { void m(int q); C(int w); virtual void v(int z) = 0; void def(int d) {} static void s(const char *s); C &operator=(const C &o); };
template <class T> void td(T t);
using Fn = void (*)(int k);
void f(std::vector<int> &xs) {
  R r; P p; std::string s; std::vector<int> v;
  for (const auto &c : xs) { (void)c; }
  for (int i = 0; i < 3; ++i) {}
  for (int e = 0; e < 3; ++e) {}
  int it; int x = 0, y = 1;
  auto l = [](int u) { return u; };
  auto l2 = [z = 1] { return z; };
  if (int q = 1) {}
  try {} catch (const R &e) {} 
  try {} catch (const R &ex) {}
  struct Q { int first; int second; }; auto [g, h] = Q{1, 2};
}
extern int ab;
int gl; 
struct D { int m; static int sm; };
void (*fp)(int w);
void decl2(int *, int &r, void (*cb)(int j));
EOF
assert_eq "tokfix readability-identifier-length il.cc" "$(tokfix_run readability-identifier-length tokfix_il.cc -std=c++17)" "$(cat <<'EOF'
5:15 parameter name 'a' is too short, expected at least 3 characters
5:22 parameter name 'bb' is too short, expected at least 3 characters
6:23 parameter name 'q' is too short, expected at least 3 characters
6:33 parameter name 'w' is too short, expected at least 3 characters
6:56 parameter name 'z' is too short, expected at least 3 characters
6:77 parameter name 'd' is too short, expected at least 3 characters
6:109 parameter name 's' is too short, expected at least 3 characters
6:135 parameter name 'o' is too short, expected at least 3 characters
7:30 parameter name 't' is too short, expected at least 3 characters
8:25 parameter name 'k' is too short, expected at least 3 characters
9:26 parameter name 'xs' is too short, expected at least 3 characters
10:5 variable name 'r' is too short, expected at least 3 characters
10:10 variable name 'p' is too short, expected at least 3 characters
10:25 variable name 's' is too short, expected at least 3 characters
10:45 variable name 'v' is too short, expected at least 3 characters
11:20 variable name 'c' is too short, expected at least 3 characters
13:12 loop variable name 'e' is too short, expected at least 2 characters
14:7 variable name 'it' is too short, expected at least 3 characters
14:15 variable name 'x' is too short, expected at least 3 characters
14:22 variable name 'y' is too short, expected at least 3 characters
15:8 variable name 'l' is too short, expected at least 3 characters
15:19 parameter name 'u' is too short, expected at least 3 characters
16:8 variable name 'l2' is too short, expected at least 3 characters
16:14 variable name 'z' is too short, expected at least 3 characters
17:11 variable name 'q' is too short, expected at least 3 characters
20:46 binding variable name 'g' is too short, expected at least 2 characters
20:49 binding variable name 'h' is too short, expected at least 2 characters
22:12 variable name 'ab' is too short, expected at least 3 characters
23:5 variable name 'gl' is too short, expected at least 3 characters
24:30 variable name 'sm' is too short, expected at least 3 characters
25:8 variable name 'fp' is too short, expected at least 3 characters
25:16 parameter name 'w' is too short, expected at least 3 characters
26:24 parameter name 'r' is too short, expected at least 3 characters
26:34 parameter name 'cb' is too short, expected at least 3 characters
26:42 parameter name 'j' is too short, expected at least 3 characters
EOF
)"

cat > "$TMP/tokfix_tr.cc" <<'EOF'
#define DECL int
struct S { S(); ~S(); operator int() const; void v(); auto a() -> int; static int s; int (*fp())(int); decltype(s) d(); };
int f(); 
extern "C" int ext(void);
template <class T> T t(T x);
void g(int n) {
  auto l1 = [] { return 1; };
  auto l2 = [](int x) {};
  auto l3 = [&]() -> int { return n; };
  auto l4 = [n]() mutable { return n; };
  auto l5 = [=](auto v) noexcept { return v; };
  l1(); [] {}();
}
const char *h();
auto k() { return 1; }
DECL mm() { return 0; }
static inline constexpr unsigned long long big() noexcept { return 0; }
bool operator==(const S &, const S &);
auto glob = [](int q) { return q; };
int main() { return 0; }
EOF
assert_eq "tokfix modernize-use-trailing-return-type tr.cc" "$(tokfix_run modernize-use-trailing-return-type tokfix_tr.cc -std=c++2a)" "$(cat <<'EOF'
2:92 use a trailing return type for this function
2:116 use a trailing return type for this function
3:5 use a trailing return type for this function
4:16 use a trailing return type for this function
5:22 use a trailing return type for this function
7:13 use a trailing return type for this lambda
8:13 use a trailing return type for this lambda
10:13 use a trailing return type for this lambda
11:13 use a trailing return type for this lambda
12:9 use a trailing return type for this lambda
14:13 use a trailing return type for this function
16:6 use a trailing return type for this function
17:44 use a trailing return type for this function
18:6 use a trailing return type for this function
19:13 use a trailing return type for this lambda
20:5 use a trailing return type for this function
EOF
)"

cat > "$TMP/tokfix_lc.cc" <<'EOF'
#include <vector>
int sum_all(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i) s += v[i];
  return s;
}
EOF
assert_eq "tokfix modernize-loop-convert lc.cc" "$(tokfix_run modernize-loop-convert tokfix_lc.cc -std=c++17)" "$(cat <<'EOF'
4:3 use range-based for loop instead
EOF
)"
