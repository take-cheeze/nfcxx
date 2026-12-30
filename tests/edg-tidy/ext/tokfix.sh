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

cat > "$TMP/tokfix_sw3.c" <<'EOF'
typedef struct { int a; } cnd_t; typedef struct { int a; } mtx_t; typedef struct { int a; } pthread_cond_t; typedef struct { int a; } pthread_mutex_t;
int cnd_wait(cnd_t *, mtx_t *); int pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *); int cnd_timedwait(cnd_t *, mtx_t *, int);
void f1(cnd_t *c, mtx_t *m, int r) { if (r) cnd_wait(c, m); }
void f2(cnd_t *c, mtx_t *m, int r) { if (r) { cnd_wait(c, m); } }
void f3(cnd_t *c, mtx_t *m, int r) { cnd_wait(c, m); }
void f4(cnd_t *c, mtx_t *m, int r) { while (r) { cnd_wait(c, m); } }
void f5(pthread_cond_t *c, pthread_mutex_t *m, int r) { if (r) pthread_cond_wait(c, m); }
void f6(cnd_t *c, mtx_t *m, int r) { if (r) { cnd_timedwait(c, m, 1); } }
EOF
assert_eq "tokfix bugprone-spuriously-wake-up-functions sw3.c" "$(tokfix_run bugprone-spuriously-wake-up-functions tokfix_sw3.c -std=c11)" "$(cat <<'EOF'
3:45 'cnd_wait' should be placed inside a while statement 
4:47 'cnd_wait' should be placed inside a while statement 
8:47 'cnd_timedwait' should be placed inside a while statement 
EOF
)"

cat > "$TMP/tokfix_sr.cc" <<'EOF'
#include <memory>
struct R { void reset(); };
struct R2 { void reset(int = 0); };
struct R3 { void reset(int); };
struct N { int x; };
void f(std::unique_ptr<R> a, std::shared_ptr<R2> b, std::unique_ptr<R3> c, std::unique_ptr<N> d, std::unique_ptr<R> *p) {
  a.reset();
  b.reset();
  c.reset();
  d.reset();
  a->reset();
  (*p)->reset();
  p->reset();
  a.reset(nullptr);
}
EOF
assert_eq "tokfix readability-ambiguous-smartptr-reset-call sr.cc" "$(tokfix_run readability-ambiguous-smartptr-reset-call tokfix_sr.cc -std=c++17)" "$(cat <<'EOF'
7:3 ambiguous call to 'reset()' on a smart pointer with pointee that also has a 'reset()' method, prefer more explicit approach
8:3 ambiguous call to 'reset()' on a smart pointer with pointee that also has a 'reset()' method, prefer more explicit approach
11:3 ambiguous call to 'reset()' on a pointee of a smart pointer, prefer more explicit approach
12:3 ambiguous call to 'reset()' on a pointee of a smart pointer, prefer more explicit approach
EOF
)"

cat > "$TMP/tokfix_cc.cc" <<'EOF'
#include <string>
struct B { B(); B(const B &); int x; };
struct E {};
struct P { int y; };
struct D : B { D(); D(const D &o) : B() {} };
struct D2 : B { D2(const D2 &o) {} };
struct D3 : B { D3(const D3 &o) : B(o) {} };
struct D4 : E { D4(const D4 &o) {} };
struct D5 : P { D5(const D5 &o) {} };
struct D6 : B, P { D6(const D6 &o) : B(), P() {} };
struct D7 : virtual B { D7(const D7 &o) {} };
struct D8 : B { D8(const D8 &) = default; };
struct D9 : B { int z; D9(const D9 &o) : z(1) {} };
template <class T> struct TD : T { TD(const TD &o) {} };
struct D10 : B { D10(const D10 &o); };
D10::D10(const D10 &o) : B{} {}

struct Ex1 { Ex1(); Ex1(const Ex1 &); };
struct Ex2 { Ex2(); Ex2(const Ex2 &) noexcept; };
struct Ex3 { std::string s; };
struct Ex4 { int a; };
struct Ex5 : Ex1 {};
struct Ex6 { Ex6(); Ex6(const Ex6 &) = default; };
void t(int i, Ex1 &r) {
  if (i == 1) throw Ex1();
  if (i == 2) throw Ex2();
  if (i == 3) throw Ex3();
  if (i == 4) throw Ex4{1};
  if (i == 5) throw r;
  if (i == 6) throw Ex5();
  if (i == 7) throw Ex6();
  if (i == 8) throw 1;
  if (i == 9) throw std::string("x");
}
void t2() { try {} catch (Ex1 e) {} }
void t3() { try {} catch (const Ex1 &e) {} }
void t4() { try {} catch (Ex3 e) {} }
EOF
assert_eq "tokfix bugprone-copy-constructor-init,bugprone-exception-copy-constructor-throws cc.cc" "$(tokfix_run bugprone-copy-constructor-init,bugprone-exception-copy-constructor-throws tokfix_cc.cc -std=c++17)" "$(cat <<'EOF'
5:21 calling a base constructor other than the copy constructor
6:17 calling a base constructor other than the copy constructor
9:17 calling a base constructor other than the copy constructor
10:20 calling a base constructor other than the copy constructor
11:25 calling a base constructor other than the copy constructor
13:24 calling a base constructor other than the copy constructor
16:6 calling a base constructor other than the copy constructor
29:21 thrown exception type is not nothrow copy constructible
EOF
)"

cat > "$TMP/tokfix_di.cc" <<'EOF'
#include <utility>
struct S { int i, j; };
struct One { int i; };
struct C { C(int, int); };
struct Nest { S s; int k; };
struct Base { int a; }; struct Der : Base { int b; };
S a = {1, 2};
S b{1, 2};
S c = {.i = 1, .j = 2};
S d = {};
S e{1};
One f = {1};
C g{1, 2};
Nest h = {{1, 2}, 3};
Nest h2 = {1, 2, 3};
int arr[] = {1, 2};
S arr2[] = {{1, 2}, {3, 4}};
std::pair<int,int> p = {1, 2};
S make() { return {1, 2}; }
S make2() { return S{3, 4}; }
void take(S); void u() { take({1, 2}); take(S{1, 2}); }
Der dd = {{1}, 2};
EOF
assert_eq "tokfix modernize-use-designated-initializers di.cc" "$(tokfix_run modernize-use-designated-initializers tokfix_di.cc -std=c++20)" "$(cat <<'EOF'
7:7 use designated initializer list to initialize 'S'
8:4 use designated initializer list to initialize 'S'
11:4 use designated initializer list to initialize 'S'
14:10 use designated initializer list to initialize 'Nest'
14:11 use designated initializer list to initialize 'S'
15:11 use designated initializer list to initialize 'Nest'
17:13 use designated initializer list to initialize 'S'
17:21 use designated initializer list to initialize 'S'
19:19 use designated initializer list to initialize 'S'
20:21 use designated initializer list to initialize 'S'
21:31 use designated initializer list to initialize 'S'
21:46 use designated initializer list to initialize 'S'
EOF
)"

# --fix needs the types: which cast a C-style cast becomes, and what a lambda returns.
cat > "$TMP/tokfix_cast.cc" <<'SRC'
#include <cstdint>
#include <string>
struct B {}; struct D : B {};
void f(unsigned char *p, void *v, const char *cs, D *d, B *b, int i) {
  uint64_t a = (uint64_t)p;
  int *q = (int *)p;
  int *r = (int *)v;
  D *e = (D *)b;
  char *c = (char *)cs;
  int *w = (int *)&i;
  float g = (float)i;
  int64_t n = (int64_t)(p + 4);
}
int h(const std::string &s) { return (unsigned char)s[0]; }
auto l1 = [](const std::string &s) { return s; };
auto l2 = [](int x) mutable noexcept { return static_cast<std::uint64_t>(x); };
SRC
cp "$TMP/tokfix_cast.cc" "$TMP/tokfix_cast_fixed.cc"
"$BIN" --semantic --fix --checks='-*,google-readability-casting,modernize-use-trailing-return-type' \
  "$TMP/tokfix_cast_fixed.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "casts and lambda returns are written from the types" "$(cat <<'SRC'
  int *q = reinterpret_cast<int *>(p);
  int *r = static_cast<int *>(v);
  D *e = static_cast<D *>(b);
  char *c = const_cast<char *>(cs);
  int *w = &i;
  float g = static_cast<float>(i);
auto h(const std::string &s) -> int { return static_cast<unsigned char>(s[0]); }
auto l1 = [](const std::string &s) -> std::string { return s; };
auto l2 = [](int x) mutable noexcept -> std::uint64_t { return static_cast<std::uint64_t>(x); };
SRC
)" "$(diff "$TMP/tokfix_cast.cc" "$TMP/tokfix_cast_fixed.cc" | sed -n 's/^> //p' | sed 's/^auto f(/void f(/')"

# --fix of simplify-boolean-expr: De Morgan and the literal comparisons.
cat > "$TMP/tokfix_demorgan.cc" <<'SRC'
struct S { bool ok() const; bool b; };
void f(bool a, bool c, int x, int y, S s, S *p, double d) {
  bool r1 = !(x != 1 || y != 2);
  if (c || !(x != 1 || !a)) {}
  if (c && !(x == 1 || y == 2)) {}
  bool r2 = !(x <= 1 || s.ok() || !s.b);
  bool r3 = !(d < 1 || d > 2);
  bool r4 = !(!(a && c) || x == 1);
  bool r5 = !((x == 1 || y == 1) && a == c);
  bool r6 = !(x + 1 == y * 2 || (x & 1) != 0 || !p->ok());
}
bool g(bool a, bool b) { return a == true || b != false; }
SRC
cp "$TMP/tokfix_demorgan.cc" "$TMP/tokfix_demorgan_fixed.cc"
"$BIN" --semantic --fix --checks='-*,readability-simplify-boolean-expr' "$TMP/tokfix_demorgan_fixed.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "De Morgan is written out" "$(cat <<'SRC'
  bool r1 = x == 1 && y == 2;
  if (c || (x == 1 && a)) {}
  if (c && x != 1 && y != 2) {}
  bool r2 = x > 1 && !s.ok() && s.b;
  bool r3 = d >= 1 && d <= 2;
  bool r4 = (a && c) && x != 1;
  bool r5 = (x != 1 && y != 1) || a != c;
  bool r6 = x + 1 != y * 2 && (x & 1) == 0 && p->ok();
bool g(bool a, bool b) { return a || b; }
SRC
)" "$(diff "$TMP/tokfix_demorgan.cc" "$TMP/tokfix_demorgan_fixed.cc" | sed -n 's/^> //p')"

# --fix of include-cleaner: the missing header, where clang-tidy puts it.
printf '#pragma once\nstruct Widget { int n; };\n' > "$TMP/tokfix_widget.h"
printf '#pragma once\n#include <cstddef>\n#include <cstdint>\n#include <string>\n#include <utility>\n#include "tokfix_widget.h"\n' > "$TMP/tokfix_all.h"
cat > "$TMP/tokfix_inc.cc" <<'SRC'
// A leading comment.
#include <cstdio>
#include <vector>

#include "tokfix_all.h"

#ifdef __unix__
#include <unistd.h>
#endif

std::vector<std::string> names;
std::size_t n = 0;
uint8_t byte = 0;
Widget w;
void f() { std::printf("%zu\n", std::move(n)); }
SRC
"$BIN" --semantic --fix --checks='-*,misc-include-cleaner' "$TMP/tokfix_inc.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "missing includes are added in order" "$(sed -n '1,/^#endif/p' "$TMP/tokfix_inc.cc" | grep -v 'tokfix_all')" "$(cat <<'SRC'
// A leading comment.
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "tokfix_widget.h"

#ifdef __unix__
#endif
SRC
)"

# --fix: the one-token rewrites.
cat > "$TMP/tokfix_small.cc" <<'SRC'
#include <mutex>
#include <string>
namespace a {
namespace b {
struct B { virtual ~B() = default; };
struct D : B {};
struct P {};
struct Q : P {};
}  // namespace b
}  // namespace a
namespace {
static int counter = 0;
}
#if defined(__linux__)
#endif
#if !defined LATER
#endif
using Lock = std::lock_guard<std::mutex>;
std::mutex m;
void f(a::b::B* p, a::b::P* q, const std::string& def = "") {
  std::lock_guard<std::mutex> g(m);
  auto l = []() { return 1; };
  std::string s = "";
  auto* d = static_cast<a::b::D*>(p);
  auto* e = static_cast<a::b::Q*>(q);
}
SRC
cp "$TMP/tokfix_small.cc" "$TMP/tokfix_small_fixed.cc"
tokfix_small_checks='readability-redundant-lambda-parameter-list,readability-static-definition-in-anonymous-namespace'
tokfix_small_checks="$tokfix_small_checks,cppcoreguidelines-pro-type-static-cast-downcast,readability-redundant-string-init"
tokfix_small_checks="$tokfix_small_checks,modernize-use-scoped-lock,modernize-concat-nested-namespaces"
tokfix_small_checks="$tokfix_small_checks,readability-use-concise-preprocessor-directives"
"$BIN" --semantic --fix --checks="-*,$tokfix_small_checks" "$TMP/tokfix_small_fixed.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "small rewrites" "$(diff "$TMP/tokfix_small.cc" "$TMP/tokfix_small_fixed.cc" | sed -n 's/^> //p' | grep .)" "$(cat <<'SRC'
namespace a::b {
} // namespace a::b
int counter = 0;
#ifdef __linux__
#ifndef LATER
using Lock = std::scoped_lock<std::mutex>;
  std::scoped_lock g(m);
  auto l = [] { return 1; };
  std::string s;
  auto* d = dynamic_cast<a::b::D*>(p);
SRC
)"

# --fix of boost-use-ranges: the range call and its header.
cat > "$TMP/tokfix_boost.cc" <<'SRC'
#include <algorithm>
#include <numeric>
#include <vector>
struct S { std::vector<int> v; };
void f(std::vector<int> &v, S *p, int x) {
  auto a = std::find(v.begin(), v.end(), x);
  std::sort(p->v.begin(), p->v.end());
  bool b = std::any_of(v.cbegin(), v.cend(), [](int l) { return l > 0; });
  int t = std::accumulate(v.begin(), v.end(), 0);
}
SRC
cp "$TMP/tokfix_boost.cc" "$TMP/tokfix_boost_fixed.cc"
"$BIN" --semantic --fix --checks='-*,boost-use-ranges' "$TMP/tokfix_boost_fixed.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "boost range calls" "$(sed 's/^  //' "$TMP/tokfix_boost_fixed.cc" | grep 'boost')" "$(cat <<'SRC'
#include <boost/range/algorithm/find.hpp>
#include <boost/range/algorithm/sort.hpp>
#include <boost/algorithm/cxx11/any_of.hpp>
#include <boost/range/numeric.hpp>
auto a = boost::range::find(v, x);
boost::range::sort(p->v);
bool b = boost::algorithm::any_of(v, [](int l) { return l > 0; });
int t = boost::accumulate(v, 0);
SRC
)"

# --fix of use-emplace: the temporary's arguments are forwarded.
cat > "$TMP/tokfix_emplace.cc" <<'SRC'
#include <string>
#include <utility>
#include <vector>
struct T { int a, b; T(int a, int b) : a(a), b(b) {} };
int make(int);
void f(std::vector<T> &v, std::vector<std::pair<int, int>> &p, std::vector<std::string> &s) {
  v.push_back(T(1, 2));
  v.push_back({3, 4});
  v.push_back(T{5, 6});
  p.push_back(std::make_pair(1, 2));
  s.push_back("abc");
}
SRC
cp "$TMP/tokfix_emplace.cc" "$TMP/tokfix_emplace_fixed.cc"
"$BIN" --semantic --fix --checks='-*,modernize-use-emplace' "$TMP/tokfix_emplace_fixed.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "emplace forwards the arguments" "$(diff "$TMP/tokfix_emplace.cc" "$TMP/tokfix_emplace_fixed.cc" | sed -n 's/^> //p')" "$(cat <<'SRC'
  v.emplace_back(1, 2);
  v.emplace_back(3, 4);
  v.emplace_back(5, 6);
  p.emplace_back(1, 2);
  s.emplace_back("abc");
SRC
)"

# --fix of the member-function checks, braced returns and NAN.
cat > "$TMP/tokfix_member.cc" <<'SRC'
#include <string>
#include <vector>
class C {
  int n;
 public:
  int get(int k);
  [[nodiscard]] int twice(int k) const;
};
int C::get(int k) { return n + k; }
int C::twice(int k) const { return 2 * k; }
std::string g() { return std::string("x"); }
std::vector<int> h() { return std::vector<int>(10, 0); }
auto l = [](int) { return std::string("a"); };
void i() { double d; d = 1; }
SRC
cp "$TMP/tokfix_member.cc" "$TMP/tokfix_member_fixed.cc"
"$BIN" --semantic --fix --checks='-*,readability-make-member-function-const,readability-convert-member-functions-to-static,modernize-return-braced-init-list,cppcoreguidelines-init-variables' "$TMP/tokfix_member_fixed.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "member const and static, braced return, NAN" "$(diff "$TMP/tokfix_member.cc" "$TMP/tokfix_member_fixed.cc" | sed -n 's/^> //p')" "$(cat <<'SRC'
#include <math.h>

  int get(int k) const;
  static [[nodiscard]] int twice(int k) ;
int C::get(int k) const { return n + k; }
int C::twice(int k) { return 2 * k; }
std::string g() { return {"x"}; }
void i() { double d = NAN; d = 1; }
SRC
)"

# --fix of implicit-bool-conversion: an operand of `&&` before `?:` alone.
cat > "$TMP/tokfix_cond.cc" <<'SRC'
#include <string>
struct D { int op; };
D *f(D *d) { return d && d->op == 1 ? d : nullptr; }
std::string g(int n, std::string a) { return {n && static_cast<long>(n) ? a : a}; }
SRC
cp "$TMP/tokfix_cond.cc" "$TMP/tokfix_cond_fixed.cc"
"$BIN" --semantic --fix --checks='-*,readability-implicit-bool-conversion' "$TMP/tokfix_cond_fixed.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "the converted operand alone" "$(diff "$TMP/tokfix_cond.cc" "$TMP/tokfix_cond_fixed.cc" | sed -n 's/^> //p')" "$(cat <<'SRC'
D *f(D *d) { return (d != nullptr) && d->op == 1 ? d : nullptr; }
std::string g(int n, std::string a) { return {(n != 0) && (static_cast<long>(n) != 0) ? a : a}; }
SRC
)"

# Fixes that did not compile: a const that could not be, a finding the types refute.
cat > "$TMP/tokfix_constw.cc" <<'SRC'
#include <memory>
#include <string>
#include <utility>
#include <vector>
struct N { int k; };
N *get();
struct A { explicit A(N *f); };
void statics() {
  static std::string written;
  auto f = [] { written = "x"; };
  static std::string read;
  auto g = [] { return read.size(); };
  static std::string inner;
  static int once = [] { inner = "y"; return 0; }();
  f(); g(); (void)once;
}
void forwards() {
  N *a = get(); (void)std::make_unique<A>(a);
  std::vector<std::pair<N *, int>> v; N *b = get(); v.push_back({b, 1});
  N *c = get(); v.emplace_back(c, 2);
}
long long casts() {
  void *d = get(); long long x = *(long long *)d;
  void *e = get(); long long y = *reinterpret_cast<long long *>(e);
  void *f = get(); long long z = *(const long long *)f;
  void *g = get(); long w = (long)g;
  return x + y + z + w;
}
template <class F> void bind(F &fn) { void *h = get(); fn = reinterpret_cast<F>(h); }
int parens() { N *p = get(); if (!(p)) return 0; return p->k; }
SRC
cat > "$TMP/tokfix_nofix.h" <<'SRC'
#include <cstddef>
struct In { std::size_t at; };
SRC
cat > "$TMP/tokfix_nofix.cc" <<'SRC'
#include <vector>
#include "tokfix_nofix.h"
struct E { const char *at; };
struct Dim { std::size_t size() const; };
struct S { std::size_t size() const; bool empty() const; };
void f(In &in, E &e, const Dim &k, S s, bool first) {
  if (first) in.at = 0;
  if (in.at == 0) return;
  e.at = 0;
  if (k.size() < 1) return;
  if (s.size() == 0) return;
}
std::vector<long> g(std::size_t n, long v) { return std::vector<long>(n, v); }
using V = std::vector<long>;
V h(std::size_t n, long v) { return V(n, v); }
std::vector<int> i() { auto l = [] { return std::vector<int>(); }; return l(); }
SRC
cat > "$TMP/tokfix_move.cc" <<'SRC'
#include <memory>
#include <string>
#include <vector>
struct Src { std::string s; };
struct V { std::shared_ptr<int> p; };
void set(V &to, V from) { to = from; }
std::vector<Src> all(Src a, Src b) { std::vector<Src> v{a, b}; return v; }
SRC
assert_eq "const: statics a lambda writes, forwarded and cast pointers" "$(tokfix_run misc-const-correctness tokfix_constw.cc -std=c++17)" "$(cat <<SRC
10:3 variable 'f' of type '(lambda at $(realpath "$TMP")/tokfix_constw.cc:10:12)' can be declared 'const'
11:3 variable 'read' of type 'std::string' (aka 'basic_string<char>') can be declared 'const'
12:3 variable 'g' of type '(lambda at $(realpath "$TMP")/tokfix_constw.cc:12:12)' can be declared 'const'
14:3 variable 'once' of type 'int' can be declared 'const'
23:20 variable 'x' of type 'long long' can be declared 'const'
24:20 variable 'y' of type 'long long' can be declared 'const'
25:3 pointee of variable 'f' of type 'void *' can be declared 'const'
25:20 variable 'z' of type 'long long' can be declared 'const'
26:3 pointee of variable 'g' of type 'void *' can be declared 'const'
26:20 variable 'w' of type 'long' can be declared 'const'
30:16 pointee of variable 'p' of type 'N *' can be declared 'const'
SRC
)"
assert_eq "use-nullptr: a member another header holds as a number" "$(tokfix_run modernize-use-nullptr tokfix_nofix.cc -std=c++17)" "$(cat <<SRC
9:10 use nullptr
SRC
)"
assert_eq "size-empty: a class without empty()" "$(tokfix_run readability-container-size-empty tokfix_nofix.cc -std=c++17)" "$(cat <<SRC
11:7 the 'empty' method should be used to check for emptiness instead of 'size'
SRC
)"
assert_eq "braced return: a sized container, a deduced lambda" "$(tokfix_run modernize-return-braced-init-list tokfix_nofix.cc -std=c++17)" "$(cat <<SRC
15:37 avoid repeating the return type from the declaration; use a braced initializer list instead
SRC
)"
"$BIN" --semantic --fix --checks='-*,performance-unnecessary-value-param' "$TMP/tokfix_move.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "a parameter copied once is moved" "$(sed -n '3p;7,$p' "$TMP/tokfix_move.cc")" "$(cat <<'SRC'
#include <utility>
void set(V &to, V from) { to = std::move(from); }
std::vector<Src> all(Src a, Src b) { std::vector<Src> v{std::move(a), std::move(b)}; return v; }
SRC
)"
