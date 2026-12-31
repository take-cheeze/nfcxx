# Real-code differences from clang-tidy 23, third round.  Sourced by run.sh.
# real3_run CHECK FILE: "LINE:COL" of every finding.
real3_run() {
  "$BIN" --semantic --checks="-*,$1" "$TMP/$2" -- -std=c++17 2>/dev/null |
    sed -n 's/^[^:]*:\([0-9]*:[0-9]*\): warning: .*/\1/p' | sort -t: -k1,1n -k2,2n | tr '\n' ' '
}

cat > "$TMP/real3_ranges.cc" <<'SRC'
#include <algorithm>
#include <memory>
#include <optional>
#include <vector>
struct S { std::vector<int> v; S &me(); };
void f1(std::optional<std::vector<int>> &b) { std::find(b->begin(), b->end(), 0); }
void f2(std::unique_ptr<S> &b) { std::find(b->v.begin(), b->v.end(), 0); }
void f3(S a[3], int i) { std::find(a[i].v.begin(), a[i].v.end(), 0); }
void f4(std::vector<std::vector<int>> &a, int i) { std::find(a[i].begin(), a[i].end(), 0); }
void f5(S &s) { std::find(s.me().v.begin(), s.me().v.end(), 0); }
void f8(std::optional<std::vector<int>> &b) { std::find((*b).begin(), (*b).end(), 0); }
void f9(std::vector<int> *b) { std::find((*b).begin(), (*b).end(), 0); }
SRC
assert_eq "use-ranges: not through a call" "$(real3_run llvm-use-ranges real3_ranges.cc)" "8:26 12:32 "

cat > "$TMP/real3_reserve.cc" <<'SRC'
#include <algorithm>
#include <map>
#include <string>
#include <vector>
typedef std::vector<int> Val;
std::vector<int> get();
void a(const std::vector<int> &s) { std::vector<int> ws; for (int c : s) ws.push_back(c); }
void b(const std::map<int, int> &s) { std::vector<int> ws; for (const auto &c : s) ws.push_back(c.second); }
void c(const std::string &s) { std::vector<char> ws; for (char c : s) ws.push_back(c); }
void d() { std::vector<int> ws; for (int c : get()) ws.push_back(c); }
void e(int n, bool bad) { std::vector<int> ws; for (int k = 0; k < n && !bad; ++k) ws.push_back(k); }
void f(const Val &v) { std::vector<int> ws; for (int c : v) ws.push_back(c); }
void g(int n) { std::vector<int> ws; for (int t = 0; t < std::min(n, 3); t++) ws.push_back(t); }
void h(const std::vector<int> &q) { const auto &v = q; std::vector<int> ws; for (int c : v) ws.push_back(c); }
SRC
assert_eq "inefficient-vector-operation: a sized range or a plain bound" \
  "$(real3_run performance-inefficient-vector-operation real3_reserve.cc)" "7:74 8:84 14:93 "

cat > "$TMP/real3_rec.cc" <<'SRC'
#include <algorithm>
#include <vector>
template <class F> void run(F f) { f(); }
struct C {
  template <class F> void for_await(F body) { body(); }
  void stmt(int d) { if (d) for_await([&] { stmt(d - 1); }); }
};
void top(int n) { run([&] { if (n) top(n - 1); }); }
struct N { std::vector<N> kids; };
bool names(const N &n) {
  return std::any_of(n.kids.begin(), n.kids.end(), [&](const N &r) { return names(r); });
}
void flat(int n) { run([&] { (void)n; }); }
SRC
assert_eq "no-recursion: through templates and lambdas" "$(real3_run misc-no-recursion real3_rec.cc)" \
  "3:25 5:27 6:8 6:39 8:6 8:23 10:6 11:52 "

cat > "$TMP/real3_sign.cc" <<'SRC'
struct S { unsigned align, value; unsigned char z; };
bool a(S s, bool r) { return s.align > (r ? 1 : 4); }
bool b(S s, int op) { return s.value == op; }
bool d(unsigned long n, unsigned long o, int big) { return n - o >= big; }
bool e(unsigned long n, int align) { return align <= n / 2; }
bool f(unsigned char z, int aligned) { return z > aligned; }
bool n2(unsigned long x, unsigned char y) { return x > y - 1; }
SRC
assert_eq "sign comparison: both sides converted or read" \
  "$("$BIN" --semantic --checks='-*,modernize-use-integer-sign-comparison' "$TMP/real3_sign.cc" -- -std=c++20 2>/dev/null |
     sed -n 's/^[^:]*:\([0-9]*:[0-9]*\): warning: .*/\1/p' | tr '\n' ' ')" "2:30 3:30 6:47 7:52 "
assert_eq "sign comparison: nothing before C++20" "$(real3_run modernize-use-integer-sign-comparison real3_sign.cc)" ""

cat > "$TMP/real3_bool.cc" <<'SRC'
template <int O> void t2(int a, int *p) { if (p) {} if (a) {} bool z = a; }
void u() { t2<1>(2, nullptr); }
template <class T> struct W { void f(int *p, int a) { if (p) {} if (a) {} } };
struct S { template <class T> void g(int *p) { if (p) {} } };
void t4(int *p) { if (p) {} }
SRC
assert_eq "implicit bool: not in a function template" "$(real3_run readability-implicit-bool-conversion real3_bool.cc)" \
  "3:59 3:69 5:23 "

cat > "$TMP/real3_member.cc" <<'SRC'
#include <algorithm>
#include <memory>
#include <vector>
struct T { std::vector<int> v, uses; };
void f(T *t) { std::vector<int> out; for (int x : t->v) out.push_back(x); }
void g(std::unique_ptr<T> &im, int k) { if (std::find(im->uses.begin(), im->uses.end(), k) == im->uses.end()) return; }
void h(std::unique_ptr<T> &t) { std::vector<int> out; for (int x : t->v) out.push_back(x); }
void use(T);
void i(std::unique_ptr<T> &im) { use(*im); std::find(im->uses.begin(), im->uses.end(), 0); }
SRC
assert_eq "inefficient-vector-operation: a member range" \
  "$(real3_run performance-inefficient-vector-operation real3_member.cc)" "5:57 "
assert_eq "use-ranges: *x as an argument is no pointer declaration" "$(real3_run llvm-use-ranges real3_member.cc)" ""

cat > "$TMP/real3_make.cc" <<'SRC'
#include <memory>
class Y { Y() {} public: static std::shared_ptr<Y> mk() { std::shared_ptr<Y> m(new Y()); return m; } };
struct X { X(); };
void f() { std::shared_ptr<X> a(new X()); }
SRC
assert_eq "make-shared: not for a constructor that is not public" "$(real3_run modernize-make-shared real3_make.cc)" "4:31 "

printf 'long g();\nvoid f(int x, long *p) { long a = (long)-x; long b = (long)::g(); long c = (x); *p = a + b + c; }\n' > "$TMP/real3_parens.cc"
assert_eq "redundant parentheses: not a cast" "$(real3_run readability-redundant-parentheses real3_parens.cc)" "2:75 "
