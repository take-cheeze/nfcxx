# Fix-its as clang-tidy 23 writes them, and the ones it writes that do not
# compile, which edg-tidy leaves out (`goto* t[i]` and `N<2>` in parentheses,
# `new (x)[4]`, `(T)& r`, `w->m` on an object).  Sourced by run.sh.
echo "=== more fixes agree with clang-tidy (4) ==="

ctfix4="$TMP/ctfix4"
mkdir -p "$ctfix4"

cat > "$ctfix4/macro_parentheses.cpp" <<'CPP'
#define A1 1 + 2
#define A3 -1 + x
#define A4(x, y) (x * y)
#define A6(x) (x < 3 ? x : -x)
#define A9(x) x<int>() + 1
#define B1(n) goto* table[n + 1]
#define B2(N) N<1>, N<2>
#define B3(T, v) T* v = 0;
#define B5(x) (a->x + x.y + !x)
#define B6(x) new x[4]
#define B7(T) static_cast<T*>(0)
#define C1 std::vector<int*>
#define C4(T) void f(T& r)
#define C6(x) total = x;
int main() {}
CPP
"$BIN" --semantic --fix --checks='-*,bugprone-macro-parentheses' "$ctfix4/macro_parentheses.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix macro_parentheses" "$(cat "$ctfix4/macro_parentheses.cpp")" "$(cat <<'CPP'
#define A1 (1 + 2)
#define A3 (-1 + x)
#define A4(x, y) ((x) * (y))
#define A6(x) ((x) < 3 ? (x) : -(x))
#define A9(x) x<int>() + 1
#define B1(n) goto* table[(n) + 1]
#define B2(N) N<1>, N<2>
#define B3(T, v) T* v = 0;
#define B5(x) (a->x + (x).y + !(x))
#define B6(x) new x[4]
#define B7(T) (static_cast<T*>(0))
#define C1 std::vector<int*>
#define C4(T) void f(T& r)
#define C6(x) total = x;
int main() {}
CPP
)"

cat > "$ctfix4/demorgan.cpp" <<'CPP'
#include <vector>
void g();
void f(bool a, bool b, bool c, bool d, int i, std::vector<int> v) {
  if (!(a && (i == 1))) g();
  if (!(a && (!b))) g();
  if (!(i == 1 && b && c)) g();
  if (!(i == 1 && b && c && d)) g();
  if (!(!a && b && c && d)) g();
  if (!(a && (b || i == 1))) g();
  if (!(v.begin() != v.end() && a)) g();
}
CPP
"$BIN" --semantic --fix --checks='-*,readability-simplify-boolean-expr' "$ctfix4/demorgan.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix demorgan" "$(cat "$ctfix4/demorgan.cpp")" "$(cat <<'CPP'
#include <vector>
void g();
void f(bool a, bool b, bool c, bool d, int i, std::vector<int> v) {
  if (!a || (i != 1)) g();
  if (!(a && (!b))) g();
  if (i != 1 || !b || !c) g();
  if (!(i == 1 && b && c && d)) g();
  if (a || !b || !c || !d) g();
  if (!a || (!b && i != 1)) g();
  if (!(v.begin() != v.end() && a)) g();
}
CPP
)"

cat > "$ctfix4/member_initializer.cpp" <<'CPP'
#include <functional>
#include <memory>
#include <string>
struct A {
  std::function<void(int)> f;
  std::shared_ptr<int> p, q;
  std::string s;
  int v[2];
  int n; bool m;
  A(); A(int); A(long);
};
A::A() {
  f = [](int) {};
  n = 1;
}
A::A(int) {
  p = std::make_shared<int>(1);
  q = p;
}
A::A(long) {
  for (int x : v) n = x;
  m = true;
}
struct V { int i; V() : i(0) {} };
struct B { V *s; B(); };
B::B() {
  s = new V[8];
}
CPP
"$BIN" --semantic --fix --checks='-*,cppcoreguidelines-prefer-member-initializer' "$ctfix4/member_initializer.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix member_initializer" "$(cat "$ctfix4/member_initializer.cpp")" "$(cat <<'CPP'
#include <functional>
#include <memory>
#include <string>
struct A {
  std::function<void(int)> f;
  std::shared_ptr<int> p, q;
  std::string s;
  int v[2];
  int n; bool m;
  A(); A(int); A(long);
};
A::A() : n(1) {
  f = [](int) {};
  
}
A::A(int) : q(p) {
  p = std::make_shared<int>(1);
  
}
A::A(long) : m(true) {
  for (int x : v) n = x;
  
}
struct V { int i; V() : i(0) {} };
struct B { V *s; B(); };
B::B() : s(new V[8]) {
  
}
CPP
)"

cat > "$ctfix4/string_integer.cpp" <<'CPP'
#include <string>
void f(std::string &s, std::wstring &w, int x, bool b) {
  s = 5;
  s = 65;
  s += x;
  w = 7;
  w += x;
  s = b ? x : 1000;
}
CPP
"$BIN" --semantic --fix --checks='-*,bugprone-string-integer-assignment' "$ctfix4/string_integer.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix string_integer" "$(cat "$ctfix4/string_integer.cpp")" "$(cat <<'CPP'
#include <string>
void f(std::string &s, std::wstring &w, int x, bool b) {
  s = '5';
  s = "65";
  s += std::to_string(x);
  w = L'7';
  w += std::to_wstring(x);
  s = std::to_string(b ? x : 1000);
}
CPP
)"

cat > "$ctfix4/structured_binding.cpp" <<'CPP'
#include <map>
#include <string>
#include <tuple>
#include <utility>
std::pair<int, int> f();
int g(std::map<std::string, std::pair<int, int>> &m) {
  int n = 0;
  auto p = f();
  int a = p.first;
  int b = p.second;
  n += a + b;
  for (const auto &kv : m) {
    const std::string &nm = kv.first;
    const std::pair<int, int> &v = kv.second;
    n += nm.size() + v.first;
  }
  int x = 0;
  int y{};
  std::tie(x, y) = f();
  return n + x + y;
}
CPP
"$BIN" --semantic --fix --checks='-*,modernize-use-structured-binding' "$ctfix4/structured_binding.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix structured_binding" "$(cat "$ctfix4/structured_binding.cpp")" "$(cat <<'CPP'
#include <map>
#include <string>
#include <tuple>
#include <utility>
std::pair<int, int> f();
int g(std::map<std::string, std::pair<int, int>> &m) {
  int n = 0;
  auto [a, b] = f();
  
  n += a + b;
  for (const auto& [nm, v] : m) {
    
    n += nm.size() + v.first;
  }
  
  auto [x, y] = f();
  return n + x + y;
}
CPP
)"

cat > "$ctfix4/internal_linkage.cpp" <<'CPP'
#include <map>
#include <string>
#define FORCE_INLINE inline
const std::map<std::string, int> &table() {
  static std::map<std::string, int> v;
  return v;
}
FORCE_INLINE bool yes() { return true; }
CPP
"$BIN" --semantic --fix --checks='-*,misc-use-internal-linkage' "$ctfix4/internal_linkage.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix internal_linkage" "$(cat "$ctfix4/internal_linkage.cpp")" "$(cat <<'CPP'
#include <map>
#include <string>
#define FORCE_INLINE inline
static const std::map<std::string, int> &table() {
  static std::map<std::string, int> v;
  return v;
}
FORCE_INLINE bool yes() { return true; }
CPP
)"

cat > "$ctfix4/std_print.cpp" <<'CPP'
#include <cstdio>
#include <inttypes.h>
#include <string>
void f(int i, const char *p, std::string s, double d, unsigned u, void *v, uint64_t q, char c, bool b) {
  printf("x=%5d|%-5s|%05.2f\n", i, p, d);
  fprintf(stderr, "%s: %u\n", s.c_str(), u);
  printf("{%x} %#o", u, u);
  printf("%p %" PRIu64 "\n", v, q);
  printf("%c %c %d %d", c, i, b, c);
  printf("%+d %*d %.*s|%-8c|%10.4s", i, 3, i, 2, p, c, p);
  printf("100%%\n");
  printf("\n");
}
CPP
"$BIN" --semantic --fix --checks='-*,modernize-use-std-print' "$ctfix4/std_print.cpp" -- -std=c++23 > /dev/null 2>&1 || true
assert_eq "ct fix std_print" "$(cat "$ctfix4/std_print.cpp")" "$(cat <<'CPP'
#include <cstdio>
#include <inttypes.h>
#include <print>
#include <string>
void f(int i, const char *p, std::string s, double d, unsigned u, void *v, uint64_t q, char c, bool b) {
  std::println("x={:5}|{:5}|{:05.2f}", i, p, d);
  std::println(stderr, "{}: {}", s, u);
  std::print("{{{:x}}} {:#o}", u, u);
  std::println("{} {}", v, q);
  std::print("{} {:c} {:d} {:d}", c, i, b, c);
  std::print("{:+} {:{}} {:.{}}|{:<8}|{:>10.4}", i, i, 3, p, 2, c, p);
  std::println("100%");
  std::println("");
}
CPP
)"

cat > "$ctfix4/integer_sign.cpp" <<'CPP'
#include <vector>
void g(int a, unsigned b, std::vector<int> v) {
  bool r;
  r = a == b;
  r = a < v.size();
  r = static_cast<int>(v.size()) > b;
  r = a < static_cast<unsigned>(a);
  r = -a != b;
  r = *&a <= b;
}
CPP
"$BIN" --semantic --fix --checks='-*,modernize-use-integer-sign-comparison' "$ctfix4/integer_sign.cpp" -- -std=c++20 > /dev/null 2>&1 || true
assert_eq "ct fix integer_sign" "$(cat "$ctfix4/integer_sign.cpp")" "$(cat <<'CPP'
#include <utility>
#include <vector>
void g(int a, unsigned b, std::vector<int> v) {
  bool r;
  r = std::cmp_equal(a , b);
  r = a < v.size();
  r = std::cmp_greater(v.size(), b);
  r = a < static_cast<unsigned>(a);
  r = std::cmp_not_equal(-a , b);
  r = std::cmp_less_equal(*&a , b);
}
CPP
)"

cat > "$ctfix4/avoid_bind.cpp" <<'CPP'
#include <functional>
int add(int a, int b) { return a + b; }
struct W { int m(int x) const { return x; } };
void g(W w, W *p, int v) {
  auto a = std::bind(add, 1, 2);
  auto b = std::bind(add, std::placeholders::_1, 2);
  auto c = std::bind(&add, v, std::placeholders::_1);
  auto d = std::bind(&W::m, w, std::placeholders::_1);
  auto e = std::bind(&W::m, p, v);
  auto f = std::bind(add, std::placeholders::_2, std::placeholders::_1);
  auto h = std::bind(add, v + 1, add(1, 2));
  auto j = std::bind(std::plus<int>(), std::placeholders::_1, 1);
  auto k = std::bind(add, std::ref(v), 2);
}
CPP
"$BIN" --semantic --fix --checks='-*,modernize-avoid-bind' "$ctfix4/avoid_bind.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix avoid_bind" "$(cat "$ctfix4/avoid_bind.cpp")" "$(cat <<'CPP'
#include <functional>
int add(int a, int b) { return a + b; }
struct W { int m(int x) const { return x; } };
void g(W w, W *p, int v) {
  auto a = [] { return add(1, 2); };
  auto b = [](auto && PH1) { return add(std::forward<decltype(PH1)>(PH1), 2); };
  auto c = [v](auto && PH1) { return add(v, std::forward<decltype(PH1)>(PH1)); };
  auto d = std::bind(&W::m, w, std::placeholders::_1);
  auto e = [p, v] { return p->m(v); };
  auto f = [](auto && PH1, auto && PH2) { return add(std::forward<decltype(PH2)>(PH2), std::forward<decltype(PH1)>(PH1)); };
  auto h = [capture0 = v + 1, capture1 = add(1, 2)] { return add(capture0, capture1); };
  auto j = [](auto && PH1) { return std::plus<int>()(std::forward<decltype(PH1)>(PH1), 1); };
  auto k = [&v] { return add(v, 2); };
}
CPP
)"
