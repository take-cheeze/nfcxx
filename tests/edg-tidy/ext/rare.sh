# Checks that seldom fire on real code, a fixture each.  The expected findings
# are clang-tidy 23's.
mkdir -p "$TMP/rare"

rare_case() {
  local check="$1" std="$2" got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$check" "$TMP/rare/$check.cpp" -- -std="$std" | sed -n "s#^.*/$check.cpp:##p" |
    grep ': warning: ' | sed "s/: warning: / /; s/ \[[^][]*\]\$//" | LC_ALL=C sort)" || true
  assert_eq "rare $check" "$got" "$(LC_ALL=C sort <<<"$want")"
}

cat > "$TMP/rare/bugprone-argument-comment.cpp" <<'EOF'
void f(int width, int height);
struct S { S(int count, bool flag); void m(int value_); };
void g(S s) {
  f(/*width=*/1, /*height=*/2);
  f(/*height=*/1, /*width=*/2);
  f(/* widht = */1, 2);
  f(/*Width=*/1, /*HEIGHT_=*/2);
  S a(/*cnt=*/1, /*flag=*/true);
  s.m(/*value=*/3);
  s.m(/*val=*/3);
}
template <class... A> void v(A... args);
void h() { v(/*x=*/1); }
EOF
rare_case bugprone-argument-comment c++17 <<'EOF'
5:5 argument name 'height' in comment does not match parameter name 'width'
5:19 argument name 'width' in comment does not match parameter name 'height'
6:5 argument name 'widht' in comment does not match parameter name 'width'
8:7 argument name 'cnt' in comment does not match parameter name 'count'
10:7 argument name 'val' in comment does not match parameter name 'value_'
EOF

cat > "$TMP/rare/bugprone-assignment-in-selection-statement.cpp" <<'EOF'
int g();
void f(int x, int y, bool b) {
  if (x = g()) {}
  if ((x = g())) {}
  if ((x = g()) != 0) {}
  while (b && (y = 1)) {}
  for (; x = y;) {}
  do {} while (x = 0);
  int z = (x = 1) ? 2 : 3;
  if (x += 1) {}
  switch (x = g()) {}
}
EOF
rare_case bugprone-assignment-in-selection-statement c++17 <<'EOF'
3:9 assignment within condition of 'if' statement may indicate programmer error
6:18 assignment within operand of a logical operator may indicate programmer error
7:12 assignment within condition of a loop may indicate programmer error
8:18 assignment within condition of a loop may indicate programmer error
9:14 assignment within condition of a ternary operator may indicate programmer error
EOF

cat > "$TMP/rare/bugprone-bad-signal-to-kill-thread.cpp" <<'EOF'
#include <signal.h>
#include <pthread.h>
#define KILLSIG SIGTERM
void f(pthread_t t) {
  pthread_kill(t, SIGTERM);
  pthread_kill(t, KILLSIG);
  pthread_kill(t, SIGINT);
  pthread_kill(t, 15);
  ::pthread_kill(t, (SIGTERM));
  int s = SIGTERM; pthread_kill(t, s);
}
EOF
rare_case bugprone-bad-signal-to-kill-thread c++17 <<'EOF'
5:3 thread should not be terminated by raising the 'SIGTERM' signal
6:3 thread should not be terminated by raising the 'SIGTERM' signal
8:3 thread should not be terminated by raising the 'SIGTERM' signal
9:3 thread should not be terminated by raising the 'SIGTERM' signal
EOF

cat > "$TMP/rare/bugprone-capturing-this-in-member-variable.cpp" <<'EOF'
#include <functional>
struct A {
  int x;
  std::function<void()> f = [this] { x++; };
  std::function<void()> g;
  A() : g([&] { x++; }) {}
};
struct B { int x; std::function<void()> f = [this] { x++; }; B(const B&) = delete; B(B&&) = delete; };
struct C { int x; std::function<void()> f; C() { f = [this]{ x = 1; }; } };
struct D { int x; int y = [this] { return x; }(); };
class E { int x; std::function<void()> f = [=] { x = 2; }; };
EOF
rare_case bugprone-capturing-this-in-member-variable c++17 <<'EOF'
6:11 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
11:44 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
EOF

cat > "$TMP/rare/bugprone-casting-through-void.cpp" <<'EOF'
struct A {}; struct B {};
void f(A* a) {
  auto* b = static_cast<B*>(static_cast<void*>(a));
  auto* c = reinterpret_cast<B*>(static_cast<void*>(a));
  auto* d = (B*)(void*)a;
  auto* e = static_cast<B*>((void*)a);
  void* v = a;
  auto* g = static_cast<B*>(v);
  auto* h = static_cast<const B*>(static_cast<const void*>(a));
  typedef void V;
  auto* i = static_cast<B*>(static_cast<V*>(a));
}
EOF
rare_case bugprone-casting-through-void c++17 <<'EOF'
3:29 do not cast 'A *' to 'B *' through 'void *'; use reinterpret_cast instead
4:34 do not cast 'A *' to 'B *' through 'void *'; use reinterpret_cast instead
5:17 do not cast 'A *' to 'B *' through 'void *'; use reinterpret_cast instead
6:29 do not cast 'A *' to 'B *' through 'void *'; use reinterpret_cast instead
9:35 do not cast 'A *' to 'const B *' through 'const void *'; use reinterpret_cast instead
11:29 do not cast 'A *' to 'B *' through 'V *' (aka 'void *'); use reinterpret_cast instead
EOF

cat > "$TMP/rare/bugprone-chained-comparison.cpp" <<'EOF'
struct S { bool operator<(S) const; };
void f(int a, int b, int c) {
  if (a < b < c) {}
  if (a == b == c) {}
  if (a <= b >= c) {}
  if ((a < b) < c) {}
  if (a < b && b < c) {}
  bool d = a != b != 0;
  if (a < b < c < a) {}
}
#define LT(x, y) x < y
void g(int a) { if (LT(a, 1) < 2) {} }
template <class T> bool t(T a) { return a < a < a; }
EOF
rare_case bugprone-chained-comparison c++17 <<'EOF'
3:7 chained comparison 'v0 < v1 < v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions
4:7 chained comparison 'v0 == v1 == v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions
5:7 chained comparison 'v0 <= v1 >= v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions
8:12 chained comparison 'v0 != v1 != v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions
9:7 chained comparison 'v0 < v1 < v2 < v3' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions
12:24 chained comparison 'v0 < v1 < v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions
13:41 chained comparison 'v0 < v1 < v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions
EOF

cat > "$TMP/rare/bugprone-command-processor.cpp" <<'EOF'
#include <cstdlib>
#include <cstdio>
void f(const char* s) {
  system(s);
  std::system(s);
  system(nullptr);
  system(0);
  popen(s, "r");
  ::system("ls");
  auto p = &system;
}
EOF
rare_case bugprone-command-processor c++17 <<'EOF'
4:3 calling 'system' uses a command processor
5:3 calling 'system' uses a command processor
8:3 calling 'popen' uses a command processor
9:3 calling 'system' uses a command processor
EOF

cat > "$TMP/rare/bugprone-copy-constructor-init.cpp" <<'EOF'
struct C { C(); C(const C&); int x; };
struct E {};
struct B : C { B(const B& o) {} };
struct D : C { D(const D& o) : C(o) {} };
struct F : C { F(const F& o) : C() {} };
struct G : E { G(const G& o) {} };
struct H : C { H(const H& o) = default; };
template <class T> struct I : T { I(const I& o) {} };
I<C> i(*(I<C>*)0);
struct J : C, E { J(const J&) : E() {} };
class K : public virtual C { K(const K&) {} };
EOF
rare_case bugprone-copy-constructor-init c++17 <<'EOF'
3:16 calling a base constructor other than the copy constructor
5:16 calling a base constructor other than the copy constructor
10:19 calling a base constructor other than the copy constructor
11:30 calling a base constructor other than the copy constructor
EOF

cat > "$TMP/rare/bugprone-default-operator-new-on-overaligned-type.cpp" <<'EOF'
#include <new>
struct alignas(64) A { int x; };
struct alignas(16) B { int x; };
struct alignas(64) C { static void* operator new(decltype(sizeof 0)); static void operator delete(void*); };
struct D { A a; };
void f() {
  A* a = new A;
  A* arr = new A[3];
  B* b = new B;
  C* c = new C;
  D* d = new D();
  alignas(64) static char buf[64];
  A* e = new (buf) A;
}
template <class T> T* mk() { return new T; }
A* g() { return mk<A>(); }
EOF
rare_case bugprone-default-operator-new-on-overaligned-type c++17 <<'EOF'
EOF

cat > "$TMP/rare/bugprone-derived-method-shadowing-base-method.cpp" <<'EOF'
struct B { void f(); void g(int); virtual void h(); void k() const; static void s(); private: void p(); };
struct D : B { void f(); void g(long); void h(); void k(); void s(); void p(); };
struct E : private B { void f(); };
struct F : D { void f(); ~F(); };
template <class T> struct G : T { void f(); };
G<B> gb;
struct H : B { template <class T> void f(); using B::g; void g(int); };
EOF
rare_case bugprone-derived-method-shadowing-base-method c++17 <<'EOF'
2:16 'D::f' shadows method with the same name in class 'B'
2:60 'D::s' shadows method with the same name in class 'B'
2:70 'D::p' shadows method with the same name in class 'B'
4:16 'F::f' shadows method with the same name in class 'D'
7:57 'H::g' shadows method with the same name in class 'B'
EOF

cat > "$TMP/rare/bugprone-empty-catch.cpp" <<'EOF'
void g();
void f() {
  try { g(); } catch (int) {}
  try { g(); } catch (...) { }
  try { g(); } catch (int) { /* ignored */ }
  try { g(); } catch (int) {
    // ignored
  }
  try { g(); } catch (int) { ; }
  try { g(); } catch (const char*) {} catch (long) { g(); }
}
#define SWALLOW catch (...) {}
void h() { try { g(); } SWALLOW }
EOF
rare_case bugprone-empty-catch c++17 <<'EOF'
3:16 empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether
4:16 empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether
5:16 empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether
6:16 empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether
10:16 empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether
EOF

cat > "$TMP/rare/bugprone-exception-copy-constructor-throws.cpp" <<'EOF'
struct A { A(); A(const A&) noexcept(false); };
struct B { B(); B(const B&) noexcept; };
struct C { C(); C(const C&); };
void f() { throw A(); }
void g() { throw B(); }
void h() { throw C(); }
void i(A& a) { try {} catch (A x) {} }
EOF
rare_case bugprone-exception-copy-constructor-throws c++17 <<'EOF'
EOF

cat > "$TMP/rare/bugprone-float-loop-counter.cpp" <<'EOF'
void f(int n) {
  for (float x = 0.1f; x < 1.0f; x += 0.1f) {}
  for (double d = 0; d < n; ++d) {}
  for (int i = 0; i < 3; ++i) {}
  float y;
  for (y = 0; y < 1; y++) {}
  for (int i = 0; i < 2.5; ++i) {}
  typedef float F;
  for (F z = 0; z < 1; ++z) {}
}
EOF
rare_case bugprone-float-loop-counter c++17 <<'EOF'
2:34 loop induction expression should not have floating-point type
3:29 loop induction expression should not have floating-point type
6:22 loop induction expression should not have floating-point type
9:24 loop induction expression should not have floating-point type
EOF

cat > "$TMP/rare/bugprone-fold-init-type.cpp" <<'EOF'
#include <numeric>
#include <vector>
#include <cstdint>
void f(std::vector<float>& v, std::vector<uint64_t>& u, std::vector<double>& d) {
  std::accumulate(v.begin(), v.end(), 0);
  std::accumulate(v.begin(), v.end(), 0.0f);
  std::accumulate(u.begin(), u.end(), 0);
  std::accumulate(u.begin(), u.end(), uint64_t(0));
  std::accumulate(d.begin(), d.end(), 0.0f);
  std::reduce(d.begin(), d.end(), 0);
  std::inner_product(v.begin(), v.end(), v.begin(), 0);
  std::accumulate(v.begin(), v.end(), 0, [](int a, float b) { return a; });
}
EOF
rare_case bugprone-fold-init-type c++17 <<'EOF'
5:3 folding type 'float' into type 'int' might result in loss of precision
7:3 folding type 'unsigned long' into type 'int' might result in loss of precision
9:3 folding type 'double' into type 'float' might result in loss of precision
10:3 folding type 'double' into type 'int' might result in loss of precision
11:3 folding type 'float' into type 'int' might result in loss of precision
EOF

cat > "$TMP/rare/bugprone-forward-declaration-namespace.cpp" <<'EOF'
namespace a { struct S; class T {}; }
namespace b { struct S {}; class T; }
namespace c { struct U; }
struct V;
namespace d { struct V {}; }
namespace e { struct W; struct W {}; }
namespace g { struct W; }
EOF
rare_case bugprone-forward-declaration-namespace c++17 <<'EOF'
1:22 no definition found for 'S', but a definition with the same name 'S' found in another namespace 'b'
2:34 no definition found for 'T', but a definition with the same name 'T' found in another namespace 'a'
4:8 no definition found for 'V', but a definition with the same name 'V' found in another namespace 'd'
7:22 declaration 'W' is never referenced, but a declaration with the same name found in another namespace 'e'
7:22 no definition found for 'W', but a definition with the same name 'W' found in another namespace 'e'
EOF

cat > "$TMP/rare/bugprone-forwarding-reference-overload.cpp" <<'EOF'
#include <type_traits>
#include <utility>
struct A { template <class T> A(T&& t); };
struct B { template <class T> B(T&& t); B(const B&) = delete; B(B&&) = delete; };
struct C { template <class T, class U = int> C(T&& t, int n = 0); };
struct D { template <class T, std::enable_if_t<true, int> = 0> D(T&& t); };
struct E { template <class T> explicit E(T&& t); E(const E&); };
class F { template <class T> F(T&&); };
struct G { template <class T> G(const T&& t); };
struct H { template <class T> H(T&& t, int n); };
template <class X> struct I { template <class T> I(T&&); };
EOF
rare_case bugprone-forwarding-reference-overload c++17 <<'EOF'
3:31 constructor accepting a forwarding reference can hide the copy and move constructors
5:46 constructor accepting a forwarding reference can hide the copy and move constructors
7:40 constructor accepting a forwarding reference can hide the copy and move constructors
8:30 constructor accepting a forwarding reference can hide the copy and move constructors
11:50 constructor accepting a forwarding reference can hide the copy and move constructors
EOF

cat > "$TMP/rare/bugprone-inaccurate-erase.cpp" <<'EOF'
#include <algorithm>
#include <vector>
#include <deque>
#include <string>
void f(std::vector<int>& v, std::deque<int>& d, std::string& s, std::vector<int>* p) {
  v.erase(std::remove(v.begin(), v.end(), 1));
  v.erase(std::unique(v.begin(), v.end()));
  d.erase(std::remove_if(d.begin(), d.end(), [](int x){return x>0;}));
  v.erase(std::remove(v.begin(), v.end(), 1), v.end());
  s.erase(std::remove(s.begin(), s.end(), 'a'));
  p->erase(std::remove(p->begin(), p->end(), 1));
}
template <class T> void g(T& v) { v.erase(std::remove(v.begin(), v.end(), 1)); }
void h(std::vector<int>& v) { g(v); }
#define ERASE(v) v.erase(std::remove(v.begin(), v.end(), 1))
void i(std::vector<int>& v) { ERASE(v); }
EOF
rare_case bugprone-inaccurate-erase c++17 <<'EOF'
6:3 this call will remove at most one item even when multiple items should be removed
7:3 this call will remove at most one item even when multiple items should be removed
8:3 this call will remove at most one item even when multiple items should be removed
10:3 this call will remove at most one item even when multiple items should be removed
11:3 this call will remove at most one item even when multiple items should be removed
16:37 this call will remove at most one item even when multiple items should be removed
EOF

cat > "$TMP/rare/bugprone-inc-dec-in-conditions.cpp" <<'EOF'
int g(int);
void f(int i, int j) {
  if (i++ < 5 && i > 0) {}
  if (i++ < 5 && j > 0) {}
  if (++i != 0 || i == 3) {}
  while (i-- > 0 && i < 10) {}
  bool b = i++ == 0 && i == 1;
  int k = (j++ > 0) ? j : 0;
  if (g(i++) && i) {}
}
EOF
rare_case bugprone-inc-dec-in-conditions c++17 <<'EOF'
3:8 incrementing and referencing a variable in a complex condition can cause unintended side-effects due to C++'s order of evaluation, consider moving the modification outside of the condition to avoid misunderstandings
5:7 incrementing and referencing a variable in a complex condition can cause unintended side-effects due to C++'s order of evaluation, consider moving the modification outside of the condition to avoid misunderstandings
6:11 decrementing and referencing a variable in a complex condition can cause unintended side-effects due to C++'s order of evaluation, consider moving the modification outside of the condition to avoid misunderstandings
7:13 incrementing and referencing a variable in a complex condition can cause unintended side-effects due to C++'s order of evaluation, consider moving the modification outside of the condition to avoid misunderstandings
9:10 incrementing and referencing a variable in a complex condition can cause unintended side-effects due to C++'s order of evaluation, consider moving the modification outside of the condition to avoid misunderstandings
EOF

cat > "$TMP/rare/bugprone-incorrect-enable-if.cpp" <<'EOF'
#include <type_traits>
template <class T, typename = std::enable_if<std::is_integral<T>::value>> void a(T);
template <class T, typename = typename std::enable_if<std::is_integral<T>::value>::type> void b(T);
template <class T, typename = std::enable_if_t<std::is_integral<T>::value>> void c(T);
template <class T, class = std::enable_if<std::is_integral_v<T>, int>> struct S {};
template <typename T, std::enable_if<true, int>* = nullptr> void d(T);
template <class T, typename U = std::enable_if<true>::type> void e(T);
template <class T, typename = std::enable_if<true>> struct W;
EOF
rare_case bugprone-incorrect-enable-if c++17 <<'EOF'
2:20 incorrect std::enable_if usage detected; use 'typename std::enable_if<...>::type'
5:20 incorrect std::enable_if usage detected; use 'typename std::enable_if<...>::type'
8:20 incorrect std::enable_if usage detected; use 'typename std::enable_if<...>::type'
EOF

cat > "$TMP/rare/bugprone-incorrect-roundings.cpp" <<'EOF'
void f(double d, float x, long double l) {
  int a = (int)(d + 0.5);
  int b = static_cast<int>(x + 0.5f);
  long c = (long)(0.5 + d);
  int e = int(d + 0.5);
  int g = (int)(d - 0.5);
  int h = (int)(d + 0.4);
  int i = d + 0.5;
  int j = (int)((d) + (0.5));
  unsigned k = (unsigned)(l + 0.5L);
  double m = (int)(d + 0.5);
}
EOF
rare_case bugprone-incorrect-roundings c++17 <<'EOF'
2:16 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
3:28 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
4:18 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
5:15 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
8:11 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
9:16 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
10:26 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
11:19 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
EOF

cat > "$TMP/rare/bugprone-infinite-loop.cpp" <<'EOF'
int g();
void h(int&);
void f(int n, int* p) {
  int i = 0;
  while (i < 10) {}
  int j = 0;
  while (j < 10) { ++i; }
  for (int k = 0; k < 10; ++i) {}
  int a = 0;
  do { } while (a < 1);
  int b = 0;
  while (b < 10) { h(b); }
  int c = 0;
  while (c < n) { n--; }
  volatile int v = 0;
  while (v < 1) {}
  static int s;
  while (s < 1) {}
  while (*p) {}
  int d = 0;
  while (d < 10) { if (g()) break; }
  int e = 0;
  while (e < 10) { if (g()) return; }
  const int lim = 5; int m = 0;
  while (m < lim) {}
}
EOF
rare_case bugprone-infinite-loop c++17 <<'EOF'
5:3 this loop is infinite; none of its condition variables (i) are updated in the loop body
7:3 this loop is infinite; none of its condition variables (j) are updated in the loop body
8:3 this loop is infinite; none of its condition variables (k) are updated in the loop body
10:3 this loop is infinite; none of its condition variables (a) are updated in the loop body
18:3 this loop is infinite; none of its condition variables (s) are updated in the loop body
25:3 this loop is infinite; none of its condition variables (m, lim) are updated in the loop body
EOF

cat > "$TMP/rare/bugprone-integer-division.cpp" <<'EOF'
#include <cmath>
void take(double);
void f(int a, int b, unsigned u, char c) {
  double x = a / b;
  float y = 1.0f * (a / b);
  double z = sin(a / b);
  int w = a / b;
  take(a / b);
  double q = (double)(a / b);
  double r = a / b + 1.5;
  double s = std::pow(a / b, 2);
  double t = a * (b / 2) * 0.5;
  double v = c / 2;
  double m = sqrt(u / 3u);
  if (a / b > 0.5) {}
  double n = (a / b) % 3;
  double o = (a / b) << 1;
}
double g(int a) { return a / 2; }
EOF
rare_case bugprone-integer-division c++17 <<'EOF'
4:14 result of integer division used in a floating point context; possible loss of precision
5:21 result of integer division used in a floating point context; possible loss of precision
6:18 result of integer division used in a floating point context; possible loss of precision
8:8 result of integer division used in a floating point context; possible loss of precision
9:23 result of integer division used in a floating point context; possible loss of precision
10:14 result of integer division used in a floating point context; possible loss of precision
12:19 result of integer division used in a floating point context; possible loss of precision
13:14 result of integer division used in a floating point context; possible loss of precision
14:19 result of integer division used in a floating point context; possible loss of precision
15:7 result of integer division used in a floating point context; possible loss of precision
19:26 result of integer division used in a floating point context; possible loss of precision
EOF

cat > "$TMP/rare/bugprone-lambda-function-name.cpp" <<'EOF'
void log(const char*);
#define LOG() log(__func__)
#define LOG2 log(__FUNCTION__)
void f() {
  auto a = [] { log(__func__); };
  auto b = [] { log(__FUNCTION__); };
  auto c = [] { LOG(); };
  auto d = [] { LOG2; };
  log(__func__);
  auto e = [] { log(__PRETTY_FUNCTION__); };
  auto g = [] { struct S { void m() { log(__func__); } }; };
  auto h = [n = __func__] {};
}
EOF
rare_case bugprone-lambda-function-name c++17 <<'EOF'
5:21 inside a lambda, '__func__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly
6:21 inside a lambda, '__FUNCTION__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly
7:17 inside a lambda, '__func__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly
8:17 inside a lambda, '__FUNCTION__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly
EOF

cat > "$TMP/rare/bugprone-misleading-setter-of-reference.cpp" <<'EOF'
struct A { int& r; int m; int* p;
  A(int& x) : r(x), m(0), p(nullptr) {}
  void setR(int* v) { r = *v; }
  void set_m(int* v) { m = *v; }
  void set_p(int* v) { p = v; }
  void update(int* v) { r = *v; }
  void setR2(const int* v) { r = *v; }
  void setR3(int* v) { if (v) r = *v; }
  private: void setR4(int* v) { r = *v; }
};
EOF
rare_case bugprone-misleading-setter-of-reference c++17 <<'EOF'
3:3 function 'setR' can be mistakenly used in order to change the reference 'r' instead of the value of it; consider not using a pointer as argument
6:3 function 'update' can be mistakenly used in order to change the reference 'r' instead of the value of it; consider not using a pointer as argument
9:12 function 'setR4' can be mistakenly used in order to change the reference 'r' instead of the value of it; consider not using a pointer as argument
EOF

cat > "$TMP/rare/bugprone-misplaced-operator-in-strlen-in-alloc.cpp" <<'EOF'
#include <cstdlib>
#include <cstring>
#include <new>
void f(const char* s, char* q) {
  char* a = (char*)malloc(strlen(s + 1));
  char* b = (char*)malloc(strlen(s) + 1);
  char* c = (char*)calloc(1, strlen(s + 1));
  char* d = (char*)realloc(q, strlen(s + 1));
  char* e = new char[strlen(s + 1)];
  char* g = (char*)malloc(strnlen(s + 1, 10));
  char* h = (char*)alloca(strlen(s + 1));
  char* i = (char*)malloc(strlen((s + 1)));
}
EOF
rare_case bugprone-misplaced-operator-in-strlen-in-alloc c++17 <<'EOF'
5:20 addition operator is applied to the argument of strlen instead of its result
7:20 addition operator is applied to the argument of strlen instead of its result
8:20 addition operator is applied to the argument of strlen instead of its result
9:13 addition operator is applied to the argument of strlen instead of its result
10:20 addition operator is applied to the argument of strnlen instead of its result
EOF

cat > "$TMP/rare/bugprone-misplaced-pointer-arithmetic-in-alloc.cpp" <<'EOF'
#include <cstdlib>

void f(int n) {
  char* a = (char*)malloc(n) + 10;
  char* b = (char*)malloc(n + 10);
  char* c = (char*)calloc(1, n) + 1;
  int* d = new int[n] + 2;
  char* e = static_cast<char*>(std::malloc(n)) - 1;
}
EOF
rare_case bugprone-misplaced-pointer-arithmetic-in-alloc c++17 <<'EOF'
4:13 arithmetic operation is applied to the result of malloc() instead of its size-like argument
6:13 arithmetic operation is applied to the result of calloc() instead of its size-like argument
7:12 arithmetic operation is applied to the result of operator new[]() instead of its size-like argument
8:13 arithmetic operation is applied to the result of malloc() instead of its size-like argument
EOF

cat > "$TMP/rare/bugprone-misplaced-widening-cast.cpp" <<'EOF'
void take(long);
void f(int a, int b, short s, unsigned u) {
  long x = (long)(a * b);
  long y = static_cast<long>(a + 10);
  long z = long(a << 8);
  take((long)(a * b));
  long w = (long)a * b;
  long long q = (long long)(a * b);
  unsigned long r = (unsigned long)(u * u);
  long t = (long)(a / b);
  long v = (long)(s + s);
  long m = (long)(a * b) + 1;
  int n = (long)(a * b);
  if ((long)(a * b) == x) {}
}
long g(int a) { return (long)(a * 1000); }
EOF
rare_case bugprone-misplaced-widening-cast c++17 <<'EOF'
3:12 either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion
4:12 either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion
5:12 either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion
6:8 either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion
8:17 either cast from 'int' to 'long long' is ineffective, or there is loss of precision before the conversion
9:21 either cast from 'unsigned int' to 'unsigned long' is ineffective, or there is loss of precision before the conversion
14:7 either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion
16:24 either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion
EOF

cat > "$TMP/rare/bugprone-missing-end-comparison.cpp" <<'EOF'
#include <algorithm>
#include <vector>
void f(std::vector<int>& v) {
  auto it = std::find(v.begin(), v.end(), 1);
  if (std::find(v.begin(), v.end(), 1) != v.end()) {}
  int a[3];
  if (std::find(a, a + 3, 1)) {}
  if (!std::find_if(a, a + 3, [](int){return true;})) {}
  while (std::lower_bound(a, a + 3, 1)) {}
  bool b = std::search(a, a+3, a, a+1);
  int* p = std::find(a, a + 3, 2);
  if (p != nullptr) {}
  if (p == a + 3) {}
  if (std::max_element(a, a+3)) {}
}
EOF
rare_case bugprone-missing-end-comparison c++17 <<'EOF'
7:7 result of standard algorithm used as 'bool'; did you mean to compare with the end iterator?
8:8 result of standard algorithm used as 'bool'; did you mean to compare with the end iterator?
9:10 result of standard algorithm used as 'bool'; did you mean to compare with the end iterator?
10:12 result of standard algorithm used as 'bool'; did you mean to compare with the end iterator?
14:7 result of standard algorithm used as 'bool'; did you mean to compare with the end iterator?
EOF

cat > "$TMP/rare/bugprone-move-forwarding-reference.cpp" <<'EOF'
#include <utility>
template <class T> void g(T&&);
template <class T> void a(T&& t) { g(std::move(t)); }
template <class T> void b(T&& t) { g(std::forward<T>(t)); }
template <class T> void c(T& t) { g(std::move(t)); }
void d(int&& t) { g(std::move(t)); }
template <class... T> void e(T&&... t) { g(std::move(t)...); }
auto l = [](auto&& x) { g(std::move(x)); };
template <class T> struct S { void m(T&& t) { g(std::move(t)); } template <class U> void n(U&& u) { using std::move; g(move(u)); } };
void use() { int i = 0; a(i); }
EOF
rare_case bugprone-move-forwarding-reference c++17 <<'EOF'
3:38 forwarding reference passed to std::move(), which may unexpectedly cause lvalues to be moved; use std::forward() instead
8:27 forwarding reference passed to std::move(), which may unexpectedly cause lvalues to be moved; use std::forward() instead
9:120 forwarding reference passed to std::move(), which may unexpectedly cause lvalues to be moved; use std::forward() instead
EOF

cat > "$TMP/rare/bugprone-multi-level-implicit-pointer-conversion.cpp" <<'EOF'
#include <cstdlib>
void v(void*);
void f(char** p, int*** q, void** w) {
  void* a = p;
  v(q);
  free(p);
  void* b = (void*)p;
  void* c = static_cast<void*>(p);
  void* d = w;
  int x = 0; int* ip = &x;
  v(ip);
  v(&ip);
  delete p;
  a = q;
}
void* r(char** p) { return p; }
EOF
rare_case bugprone-multi-level-implicit-pointer-conversion c++17 <<'EOF'
4:13 multilevel pointer conversion from 'char **' to 'void *', please use explicit cast
5:5 multilevel pointer conversion from 'int ***' to 'void *', please use explicit cast
6:8 multilevel pointer conversion from 'char **' to 'void *', please use explicit cast
9:13 multilevel pointer conversion from 'void **' to 'void *', please use explicit cast
12:5 multilevel pointer conversion from 'int **' to 'void *', please use explicit cast
14:7 multilevel pointer conversion from 'int ***' to 'void *', please use explicit cast
16:28 multilevel pointer conversion from 'char **' to 'void *', please use explicit cast
EOF

cat > "$TMP/rare/bugprone-multiple-new-in-one-expression.cpp" <<'EOF'
#include <utility>
#include <new>
#include <memory>
struct A { A(); ~A(); };
struct B { B(A*, A*); };
void g(A*, A*);
void g2(int*, int*);
void f() {
  g(new A, new A);
  g2(new int, new int);
  B b(new A, new A);
  B c{new A, new A};
  auto p = std::make_pair(new A, new A);
  A* x = new A, *y = new A;
  g(new (std::nothrow) A, new (std::nothrow) A);
  try { g(new A, new A); } catch (std::bad_alloc&) {}
  try { g(new A, new A); } catch (...) {}
  try { B d(new A, new A); } catch (std::exception&) {}
  A* arr[2] = {new A, new A};
  std::pair<A*, A*> q(new A, new A);
}
EOF
rare_case bugprone-multiple-new-in-one-expression c++17 <<'EOF'
16:11 memory allocation may leak if an other allocation is sequenced after it and throws an exception; order of these allocations is undefined
17:11 memory allocation may leak if an other allocation is sequenced after it and throws an exception; order of these allocations is undefined
18:13 memory allocation may leak if an other allocation is sequenced after it and throws an exception; order of these allocations is undefined
EOF

cat > "$TMP/rare/bugprone-multiple-statement-macro.cpp" <<'EOF'
void g();
#define TWO g(); g()
#define WRAP do { g(); g(); } while (0)
#define BR { g(); g(); }
#define CALL(x) x++; g()
void f(bool b, int i) {
  if (b) TWO;
  if (b) { TWO; }
  if (b) g(); else TWO;
  while (b) TWO;
  for (;b;) CALL(i);
  if (b) WRAP;
  if (b) BR
  if (b)
    TWO;
}
EOF
rare_case bugprone-multiple-statement-macro c++17 <<'EOF'
7:10 multiple statement macro used without braces; some statements will be unconditionally executed
9:20 multiple statement macro used without braces; some statements will be unconditionally executed
10:13 multiple statement macro used without braces; some statements will be unconditionally executed
11:13 multiple statement macro used without braces; some statements will be unconditionally executed
15:5 multiple statement macro used without braces; some statements will be unconditionally executed
EOF

cat > "$TMP/rare/bugprone-non-zero-enum-to-bool-conversion.cpp" <<'EOF'
enum A { a1 = 1, a2 = 2 };
enum B { b0, b1 };
enum class C { c1 = 1 };
enum D { d1 = 1, d2 = 2, d4 = 4 };
A get();
void f(A a, B b, D d) {
  if (a) {}
  if (!a) {}
  if (b) {}
  bool x = a;
  bool y = static_cast<bool>(a);
  while (get()) {}
  if (d & d1) {}
  if (d | d2) {}
  bool z = a == a1;
  int i = a ? 1 : 2;
  if (a && b) {}
}
EOF
rare_case bugprone-non-zero-enum-to-bool-conversion c++17 <<'EOF'
7:7 conversion of 'A' into 'bool' will always return 'true', enum doesn't have a zero-value enumerator
8:8 conversion of 'A' into 'bool' will always return 'true', enum doesn't have a zero-value enumerator
10:12 conversion of 'A' into 'bool' will always return 'true', enum doesn't have a zero-value enumerator
11:30 conversion of 'A' into 'bool' will always return 'true', enum doesn't have a zero-value enumerator
12:10 conversion of 'A' into 'bool' will always return 'true', enum doesn't have a zero-value enumerator
16:11 conversion of 'A' into 'bool' will always return 'true', enum doesn't have a zero-value enumerator
17:7 conversion of 'A' into 'bool' will always return 'true', enum doesn't have a zero-value enumerator
EOF

cat > "$TMP/rare/bugprone-nondeterministic-pointer-iteration-order.cpp" <<'EOF'
#include <unordered_set>
#include <unordered_map>
#include <set>
#include <algorithm>
#include <vector>
void f(std::unordered_set<int*>& s, std::unordered_map<int*,int>& m, std::set<int*>& o, std::vector<int*>& v) {
  for (auto* p : s) {}
  for (auto& kv : m) {}
  for (auto* p : o) {}
  std::sort(v.begin(), v.end());
  std::stable_sort(v.begin(), v.end());
  std::sort(v.begin(), v.end(), [](int* a, int* b){return *a<*b;});
  std::partial_sort(v.begin(), v.begin()+1, v.end());
  std::unordered_set<int> t; for (int x : t) {}
}
EOF
rare_case bugprone-nondeterministic-pointer-iteration-order c++17 <<'EOF'
EOF

cat > "$TMP/rare/bugprone-not-null-terminated-result.cpp" <<'EOF'
#include <cstring>
#include <cstdlib>
void f(const char* s, char* d) {
  char* a = (char*)malloc(strlen(s));
  memcpy(a, s, strlen(s));
  char* b = (char*)malloc(strlen(s) + 1);
  memcpy(b, s, strlen(s));
  strncpy(d, s, strlen(s));
  memmove(d, s, strlen(s));
  memcpy(d, s, strlen(s) + 1);
  memchr(s, 0, strlen(s));
  strncmp(d, s, strlen(s) + 1);
  memset(d, 0, strlen(s));
}
EOF
rare_case bugprone-not-null-terminated-result c++17 <<'EOF'
5:3 the result from calling 'memcpy' is not null-terminated
7:3 the result from calling 'memcpy' is not null-terminated
9:3 the result from calling 'memmove' is not null-terminated
11:16 the length is too short to include the null terminator
12:17 comparison length is too long and might lead to a buffer overflow
EOF

cat > "$TMP/rare/bugprone-optional-value-conversion.cpp" <<'EOF'
#include <optional>
void take(std::optional<int>);
void take2(int);
void f(std::optional<int> o, std::optional<long> p) {
  take(o.value());
  take(*o);
  take(o.value_or(0));
  std::optional<int> a = *o;
  std::optional<int> b{o.value()};
  a = *o;
  take2(*o);
  std::optional<long> c = *o;
  take(*p);
  if (o) take(std::move(*o));
}
std::optional<int> g(std::optional<int> o) { return *o; }
EOF
rare_case bugprone-optional-value-conversion c++17 <<'EOF'
5:8 conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference
6:8 conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference
8:26 conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference
9:22 conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference
10:7 conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference
14:15 conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference
16:53 conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference
EOF

cat > "$TMP/rare/bugprone-pointer-arithmetic-on-polymorphic-object.cpp" <<'EOF'
struct B { virtual ~B(); int x; };
struct D : B { };
struct F final : B { };
struct P { int y; };
void f(B* b, D* d, F* f, P* p, B** bb) {
  b += 1;
  b = b + 1;
  b = 1 + b;
  d[1].x = 0;
  d++;
  --d;
  f++;
  p++;
  bb++;
  (*(b + 2)).x = 1;
  long n = b - b;
  b -= 2;
  B arr[3]; arr[1].x = 2;
}
EOF
rare_case bugprone-pointer-arithmetic-on-polymorphic-object c++17 <<'EOF'
6:3 pointer arithmetic on polymorphic object of type 'B' can result in undefined behavior if the dynamic type differs from the pointer type
7:7 pointer arithmetic on polymorphic object of type 'B' can result in undefined behavior if the dynamic type differs from the pointer type
8:11 pointer arithmetic on polymorphic object of type 'B' can result in undefined behavior if the dynamic type differs from the pointer type
9:3 pointer arithmetic on polymorphic object of type 'D' can result in undefined behavior if the dynamic type differs from the pointer type
10:3 pointer arithmetic on polymorphic object of type 'D' can result in undefined behavior if the dynamic type differs from the pointer type
11:5 pointer arithmetic on polymorphic object of type 'D' can result in undefined behavior if the dynamic type differs from the pointer type
15:6 pointer arithmetic on polymorphic object of type 'B' can result in undefined behavior if the dynamic type differs from the pointer type
16:12 pointer arithmetic on polymorphic object of type 'B' can result in undefined behavior if the dynamic type differs from the pointer type
17:3 pointer arithmetic on polymorphic object of type 'B' can result in undefined behavior if the dynamic type differs from the pointer type
EOF

cat > "$TMP/rare/bugprone-posix-return.cpp" <<'EOF'
#include <pthread.h>
#include <spawn.h>
#include <fcntl.h>
void f(pthread_mutex_t* m) {
  if (pthread_mutex_lock(m) < 0) {}
  if (pthread_mutex_lock(m) >= 0) {}
  if (pthread_mutex_lock(m) == -1) {}
  if (pthread_mutex_lock(m) != -1) {}
  if (pthread_mutex_lock(m) == -22) {}
  if (0 > pthread_mutex_lock(m)) {}
  if (posix_fadvise(0, 0, 0, 0) <= -1) {}
  if (pthread_mutex_lock(m) > 0) {}
}
EOF
rare_case bugprone-posix-return c++17 <<'EOF'
5:29 the comparison always evaluates to false because pthread_mutex_lock always returns non-negative values
6:29 the comparison always evaluates to true because pthread_mutex_lock always returns non-negative values
7:29 pthread_mutex_lock only returns non-negative values
8:29 pthread_mutex_lock only returns non-negative values
9:29 pthread_mutex_lock only returns non-negative values
10:9 the comparison always evaluates to false because pthread_mutex_lock always returns non-negative values
11:33 posix_fadvise only returns non-negative values
EOF

cat > "$TMP/rare/bugprone-random-generator-seed.cpp" <<'EOF'
#include <random>
#include <cstdlib>
#include <ctime>
void f() {
  std::mt19937 a;
  std::mt19937 b(1);
  std::mt19937 c(time(nullptr));
  std::default_random_engine d{};
  std::mt19937_64 e(std::time(0));
  srand(1);
  std::srand(time(nullptr));
  const int k = 5;
  std::mt19937 g(k);
  g.seed(10);
  g.seed();
  std::random_device rd;
  std::mt19937 h(rd());
  std::minstd_rand i(static_cast<unsigned>(3));
  auto x = std::mt19937();
}
EOF
rare_case bugprone-random-generator-seed c++17 <<'EOF'
5:16 random number generator seeded with a default argument will generate a predictable sequence of values
6:16 random number generator seeded with a constant value will generate a predictable sequence of values
7:16 random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values
8:30 random number generator seeded with a default argument will generate a predictable sequence of values
9:19 random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values
10:3 random number generator seeded with a constant value will generate a predictable sequence of values
11:3 random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values
13:16 random number generator seeded with a constant value will generate a predictable sequence of values
14:5 random number generator seeded with a constant value will generate a predictable sequence of values
15:5 random number generator seeded with a default argument will generate a predictable sequence of values
18:20 random number generator seeded with a constant value will generate a predictable sequence of values
19:12 random number generator seeded with a default argument will generate a predictable sequence of values
EOF

cat > "$TMP/rare/bugprone-raw-memory-call-on-non-trivial-type.cpp" <<'EOF'
#include <cstring>
#include <string>
struct T { int x; };
struct N { std::string s; };
struct V { virtual void f(); };
void f(T* t, N* n, V* v, void* p) {
  std::memset(t, 0, sizeof(*t));
  std::memset(n, 0, sizeof(*n));
  memcpy(n, p, 4);
  memcpy(p, v, 4);
  memmove(n, n, 4);
  memcmp(n, n, 4);
  N arr[2];
  memset(arr, 0, sizeof arr);
  memset((void*)n, 0, sizeof(*n));
}
EOF
rare_case bugprone-raw-memory-call-on-non-trivial-type c++17 <<'EOF'
EOF

cat > "$TMP/rare/bugprone-redundant-branch-condition.cpp" <<'EOF'
extern bool g;
void act(); void act2();
void f(bool a, bool b, int n) {
  if (a) { if (a) act(); }
  if (a) { if (a && b) act(); }
  if (a) { if (b || a) act(); }
  if (a) { act(); if (a) act2(); }
  if (a) { a = b; if (a) act2(); }
  if (a) if (a) act();
  if (a && b) { if (a) act(); }
  if (g) { if (g) act(); }
  if (n > 0) { if (n > 0) act(); }
  if (a) { if (a) { act(); } else { act2(); } }
  if (a) { act2(); } else { if (a) act(); }
}
EOF
rare_case bugprone-redundant-branch-condition c++17 <<'EOF'
4:12 redundant condition 'a'
5:12 redundant condition 'a'
6:12 redundant condition 'a'
7:19 redundant condition 'a'
10:17 redundant condition 'a'
13:12 redundant condition 'a'
EOF

cat > "$TMP/rare/bugprone-shared-ptr-array-mismatch.cpp" <<'EOF'
#include <memory>
struct A { int x; };
std::shared_ptr<int> m() { return std::shared_ptr<int>(new int[10]); }
void f(int n) {
  std::shared_ptr<int> a(new int[n]);
  std::shared_ptr<A> b{new A[2]};
  std::shared_ptr<int[]> c(new int[n]);
  std::shared_ptr<int> d(new int[n], [](int* p){ delete[] p; });
  std::shared_ptr<int> e, g(new int[2]);
  auto h = std::shared_ptr<int>(new int[3]);
  std::shared_ptr<int> i = std::shared_ptr<int>(new int[3]);
}
struct S { std::shared_ptr<int> p; S() : p(new int[4]) {} };
EOF
rare_case bugprone-shared-ptr-array-mismatch c++17 <<'EOF'
3:56 shared pointer to non-array is initialized with array
5:26 shared pointer to non-array is initialized with array
6:24 shared pointer to non-array is initialized with array
9:29 shared pointer to non-array is initialized with array
10:33 shared pointer to non-array is initialized with array
11:49 shared pointer to non-array is initialized with array
13:44 shared pointer to non-array is initialized with array
EOF

cat > "$TMP/rare/bugprone-signed-char-misuse.cpp" <<'EOF'
void f(signed char s, char c, unsigned char u) {
  int a = s;
  int b = c;
  int x; x = s;
  if (s == u) {}
  int d = static_cast<unsigned char>(s);
  int e = u;
  int t[10]; t[s] = 1;
  long g = s + 1;
  int h{s};
}
EOF
rare_case bugprone-signed-char-misuse c++17 <<'EOF'
2:11 'signed char' to 'int' conversion; consider casting to 'unsigned char' first.
3:11 'signed char' to 'int' conversion; consider casting to 'unsigned char' first.
4:14 'signed char' to 'int' conversion; consider casting to 'unsigned char' first.
5:7 comparison between 'signed char' and 'unsigned char'
EOF

cat > "$TMP/rare/bugprone-sizeof-container.cpp" <<'EOF'

EOF
rare_case bugprone-sizeof-container c++17 <<'EOF'
EOF

cat > "$TMP/rare/bugprone-sizeof-expression.cpp" <<'EOF'
#define N 10
struct S { int a[4]; S* p; void m() { (void)sizeof(this); } };
void f(int* p, S s, int n) {
  int a = sizeof(N);
  int b = sizeof(p);
  int c = sizeof(sizeof(int));
  int d = sizeof(s);
  int e = sizeof(&s);
  int g = sizeof(s.a) / sizeof(s.a[0]);
  int h = sizeof(int) * sizeof(int);
  int i = sizeof(n == 1);
  int j = sizeof("abc");
  int k = p + sizeof(int) - p;
  int l = sizeof(s) / sizeof(int*);
  int m = sizeof 42;
}
EOF
rare_case bugprone-sizeof-expression c++17 <<'EOF'
2:45 suspicious usage of 'sizeof(this)'; did you mean 'sizeof(*this)'
4:11 suspicious usage of 'sizeof(K)'; did you mean 'K'?
6:11 suspicious usage of 'sizeof(sizeof(...))'
8:11 suspicious usage of 'sizeof()' on an expression of pointer type
10:23 suspicious 'sizeof' by 'sizeof' multiplication
13:13 suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator
15:11 suspicious usage of 'sizeof(K)'; did you mean 'K'?
EOF

cat > "$TMP/rare/bugprone-standalone-empty.cpp" <<'EOF'
#include <vector>
#include <string>
#include <array>
struct C { bool empty() const; void clear(); };
struct N { bool empty() const; };
void f(std::vector<int>& v, std::string s, C c, N n, std::array<int,2> a) {
  v.empty();
  s.empty();
  c.empty();
  n.empty();
  a.empty();
  std::empty(v);
  bool b = v.empty();
  (void)v.empty();
  if (v.empty()) {}
  v.empty(), s.clear();
  for (;; v.empty()) {}
}
namespace q { struct V { bool empty(int) const; void clear(); }; bool empty(V); void g(V v) { empty(v); v.empty(1); } }
EOF
rare_case bugprone-standalone-empty c++17 <<'EOF'
7:3 ignoring the result of 'empty()'
8:3 ignoring the result of 'empty()'
9:3 ignoring the result of 'empty()'
10:3 ignoring the result of 'empty()'
11:3 ignoring the result of 'empty()'
12:3 ignoring the result of 'std::empty'
17:11 ignoring the result of 'empty()'
19:95 ignoring the result of 'q::empty'; did you mean 'clear()'?
19:105 ignoring the result of 'empty()'
EOF

cat > "$TMP/rare/bugprone-string-constructor.cpp" <<'EOF'
#include <string>
#include <string_view>
void f(const char* p, int n) {
  std::string a(10, 'x');
  std::string b('x', 10);
  std::string c(0, 'x');
  std::string d(-1, 'x');
  std::string e(1000000, 'x');
  std::string g("abc", 0);
  std::string h("abc", -4);
  std::string i("abc", 10);
  std::string j("abc", 3);
  std::string k(p, 0);
  std::string_view l(p, 0);
  std::string_view m("abc", -1);
  std::string_view o("abc", 100);
  std::string q(n, 'x');
  std::string r(40, '\0');
  const char* z = nullptr;
  std::string s(z);
  std::string t(nullptr);
  std::string u(0);
  std::string v(5, 5);
}
std::string ret() { return nullptr; }
EOF
rare_case bugprone-string-constructor c++17 <<'EOF'
5:15 string constructor parameters are probably swapped; expecting string(count, character)
6:15 constructor creating an empty string
7:15 negative value used as length parameter
9:15 constructor creating an empty string
10:15 negative value used as length parameter
11:15 length is bigger than string literal size
13:15 constructor creating an empty string
14:20 constructor creating an empty string
15:20 negative value used as length parameter
16:20 length is bigger than string literal size
21:15 constructing string from nullptr is undefined behaviour
22:15 constructing string from nullptr is undefined behaviour
25:28 constructing string from nullptr is undefined behaviour
EOF

cat > "$TMP/rare/bugprone-string-integer-assignment.cpp" <<'EOF'
#include <string>
#include <cctype>
void f(std::string& s, std::wstring& w, int x, char c) {
  s = x;
  s += x;
  s = 'a' + 1;
  s += c;
  s = 65;
  w = x;
  s = x > 0 ? 'a' : 'b';
  s += std::tolower(x);
  s += static_cast<char>(x);
  s = x % 26 + 'a';
  s += s[0] + 1;
  s = sizeof(int);
}
EOF
rare_case bugprone-string-integer-assignment c++17 <<'EOF'
4:7 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
5:8 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
6:7 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
8:7 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
9:7 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
14:8 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
15:7 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
EOF

cat > "$TMP/rare/bugprone-stringview-nullptr.cpp" <<'EOF'
#include <string_view>
#include <string>
void g(std::string_view);
struct S { std::string_view v; S() : v(nullptr) {} };
std::string_view h() { return nullptr; }
std::string_view h2() { return {nullptr}; }
void f(std::string_view p) {
  std::string_view a = nullptr;
  std::string_view b{nullptr};
  std::string_view c(nullptr);
  std::string_view d = {};
  a = nullptr;
  g(nullptr);
  if (p == nullptr) {}
  if (p != nullptr) {}
  bool x = nullptr < p;
  auto y = static_cast<std::string_view>(nullptr);
  auto z = std::string_view(nullptr);
  std::string_view arr[] = {nullptr, ""};
  g({nullptr});
}
EOF
rare_case bugprone-stringview-nullptr c++17 <<'EOF'
4:40 constructing basic_string_view from null is undefined; replace with the default constructor
5:31 constructing basic_string_view from null is undefined; replace with the default constructor
6:32 constructing basic_string_view from null is undefined; replace with the default constructor
8:24 constructing basic_string_view from null is undefined; replace with the default constructor
9:22 constructing basic_string_view from null is undefined; replace with the default constructor
10:20 constructing basic_string_view from null is undefined; replace with the default constructor
12:7 assignment to basic_string_view from null is undefined; replace with the default constructor
13:5 passing null as basic_string_view is undefined; replace with the empty string
14:7 comparing basic_string_view to null is undefined; replace with the emptiness query
15:7 comparing basic_string_view to null is undefined; replace with the emptiness query
16:12 comparing basic_string_view to null is undefined; replace with the empty string
17:42 casting to basic_string_view from null is undefined; replace with the empty string
18:29 constructing basic_string_view from null is undefined; replace with the default constructor
20:5 passing null as basic_string_view is undefined; replace with the empty string
EOF

cat > "$TMP/rare/bugprone-suspicious-enum-usage.cpp" <<'EOF'
enum A { a1 = 1, a2 = 2, a4 = 4 };
enum B { b1 = 1, b2 = 2, b3 = 3 };
enum C { c0, c1, c2 };
enum D { d1 = 1, d2 = 2, d4 = 4 };
void f() {
  int x = a1 | a2;
  int y = a1 | d1;
  int z = b1 | c1;
  int w = a1 + d2;
}
EOF
rare_case bugprone-suspicious-enum-usage c++17 <<'EOF'
7:14 enum values are from different enum types
8:14 enum values are from different enum types
EOF

cat > "$TMP/rare/bugprone-suspicious-memory-comparison.cpp" <<'EOF'
#include <cstring>
struct P { char c; int i; };
struct F { float f; };
struct G { int a, b; };
void f(P* p, F* q, G* g) {
  memcmp(p, p, sizeof(P));
  memcmp(q, q, sizeof(F));
  memcmp(g, g, sizeof(G));
  std::memcmp(p, p, sizeof(*p));
}
EOF
rare_case bugprone-suspicious-memory-comparison c++17 <<'EOF'
6:3 comparing object representation of type 'P' which does not have a unique object representation; consider comparing the members of the object manually
7:3 comparing object representation of type 'F' which does not have a unique object representation; consider comparing the members of the object manually
9:3 comparing object representation of type 'P' which does not have a unique object representation; consider comparing the members of the object manually
EOF

cat > "$TMP/rare/bugprone-suspicious-memset-usage.cpp" <<'EOF'
#include <cstring>
void f(char* p, int n, int* q) {
  memset(p, '0', n);
  memset(p, 0x100, n);
  memset(p, sizeof(int), 0);
  memset(p, n, 0);
  memset(p, 0, 0);
  memset(q, -1, n);
  memset(p, -200, n);
  std::memset(p, '0', 1);
}
EOF
rare_case bugprone-suspicious-memset-usage c++17 <<'EOF'
4:13 memset fill value is out of unsigned character range, gets truncated
5:3 memset of size zero, potentially swapped arguments
6:3 memset of size zero, potentially swapped arguments
EOF

cat > "$TMP/rare/bugprone-suspicious-missing-comma.cpp" <<'EOF'
const char* a[] = {"one", "two", "three", "four", "five" "six", "seven"};
const char* b[] = {"a", "b" "c"};
const char* c[] = {"one", "two", "three", "four", "five", "six",
  "seven" "eight", "nine"};
EOF
rare_case bugprone-suspicious-missing-comma c++17 <<'EOF'
1:51 suspicious string literal, probably missing a comma
4:3 suspicious string literal, probably missing a comma
EOF

cat > "$TMP/rare/bugprone-suspicious-semicolon.cpp" <<'EOF'
void g();
void f(int x) {
  if (x); 
  g();
  if (x > 0);
    g();
  while (x--);
  for (int i = 0; i < 3; ++i);
    g();
  if (x)
    ;
  if (x) g(); else;
  do ; while (x);
  if constexpr (true);
}
EOF
rare_case bugprone-suspicious-semicolon c++17 <<'EOF'
3:9 potentially unintended semicolon
5:13 potentially unintended semicolon
8:30 potentially unintended semicolon
11:5 potentially unintended semicolon
EOF

cat > "$TMP/rare/bugprone-terminating-continue.cpp" <<'EOF'
void g();
void f(int x) {
  do { g(); continue; } while (false);
  do { if (x) continue; } while (0);
  do { continue; } while (x);
  do { for (;;) continue; } while (false);
  do { switch (x) { case 1: continue; } } while (false);
  while (false) { continue; }
  do { if (x) { continue; } } while (nullptr);
  do { continue; } while (1 > 2);
  const bool k = false;
  do { continue; } while (k);
}
EOF
rare_case bugprone-terminating-continue c++17 <<'EOF'
3:13 'continue' in loop with false condition is equivalent to 'break'
4:15 'continue' in loop with false condition is equivalent to 'break'
9:17 'continue' in loop with false condition is equivalent to 'break'
EOF

cat > "$TMP/rare/bugprone-too-small-loop-variable.cpp" <<'EOF'
void f(int n, long m, unsigned long u) {
  for (short i = 0; i < n; ++i) {}
  for (int i = 0; i < m; ++i) {}
  for (int i = 0; i < n; ++i) {}
  for (unsigned i = 0; i < u; i++) {}
  for (char c = 0; c < 100; ++c) {}
  for (short s = 0; s < sizeof(int); ++s) {}
  for (short i = 10; i >= -n; --i) {}
}
EOF
rare_case bugprone-too-small-loop-variable c++17 <<'EOF'
2:21 loop variable has narrower type 'short' than iteration's upper bound 'int'
7:21 loop variable has narrower type 'short' than iteration's upper bound '__size_t'
EOF

cat > "$TMP/rare/bugprone-undelegated-constructor.cpp" <<'EOF'
struct A { A(); A(int); int x;
  void init() { A(); }
  };
A::A() { A(1); }
A::A(int v) { x = v; A a(); }
struct B { B(); B(int) { B(); } void f() { B(2); B b = B(); } static B make() { B(); return B(); } };
struct C : B { C() { B(1); } };
EOF
rare_case bugprone-undelegated-constructor c++17 <<'EOF'
4:10 did you intend to call a delegated constructor? A temporary object is created here instead
6:26 did you intend to call a delegated constructor? A temporary object is created here instead
7:22 did you intend to call a delegated constructor? A temporary object is created here instead
EOF

cat > "$TMP/rare/bugprone-unhandled-exception-at-new.cpp" <<'EOF'
#include <new>
void f() noexcept { int* p = new int; }
void g() noexcept { try { int* p = new int; } catch (const std::bad_alloc&) {} }
void h() { int* p = new int; }
void i() noexcept { int* p = new (std::nothrow) int; }
void j() noexcept { try { int* p = new int; } catch (...) {} }
void k() noexcept { int* a = new int[3]; }
struct S { ~S() { int* p = new int; } };
void l() noexcept(false) { int* p = new int; }
void m() throw() { new int; }
EOF
rare_case bugprone-unhandled-exception-at-new c++17 <<'EOF'
2:30 missing exception handler for allocation failure at 'new'
7:30 missing exception handler for allocation failure at 'new'
8:28 missing exception handler for allocation failure at 'new'
10:20 missing exception handler for allocation failure at 'new'
EOF

cat > "$TMP/rare/bugprone-unhandled-self-assignment.cpp" <<'EOF'
struct A { int* p; A& operator=(const A& o) { delete p; p = new int(*o.p); return *this; } };
struct B { int* p; B& operator=(const B& o) { if (this != &o) { delete p; p = new int; } return *this; } };
struct C { int* p; C& operator=(const C& o) { C tmp(o); swap(tmp); return *this; } void swap(C&); };
struct D { int x; D& operator=(const D& o) { x = o.x; return *this; } };
template <class T> struct E { T* p; E& operator=(const E& o) { delete p; p = new T(*o.p); return *this; } };
struct F { int* p; F& operator=(const F&); };
F& F::operator=(const F& o) { p = new int; return *this; }
struct G { int* p; G& operator=(G o) { p = new int; return *this; } };
EOF
rare_case bugprone-unhandled-self-assignment c++17 <<'EOF'
1:23 operator=() does not handle self-assignment properly
5:40 operator=() does not handle self-assignment properly
7:7 operator=() does not handle self-assignment properly
EOF

cat > "$TMP/rare/bugprone-unintended-char-ostream-output.cpp" <<'EOF'
#include <iostream>
#include <cstdint>
void f(uint8_t a, int8_t b, char c, unsigned char d, signed char e) {
  std::cout << a;
  std::cout << b;
  std::cout << c;
  std::cout << d;
  std::cout << e << static_cast<uint8_t>(1);
  std::cout << static_cast<int>(a);
}
EOF
rare_case bugprone-unintended-char-ostream-output c++17 <<'EOF'
4:13 'uint8_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character
5:13 'int8_t' (aka 'signed char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character
8:18 'uint8_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character
EOF

cat > "$TMP/rare/bugprone-unused-local-non-trivial-variable.cpp" <<'EOF'
#include <string>
#include <vector>
#include <mutex>
void f() {
  std::string a;
  std::string b = "x";
  std::vector<int> v;
  std::mutex m;
  std::string c; c = "y";
  [[maybe_unused]] std::string d;
}
EOF
rare_case bugprone-unused-local-non-trivial-variable c++17 <<'EOF'
5:15 unused local variable 'a' of type 'std::string' (aka 'basic_string<char>')
6:15 unused local variable 'b' of type 'std::string' (aka 'basic_string<char>')
EOF

cat > "$TMP/rare/bugprone-unused-raii.cpp" <<'EOF'
#include <mutex>
#include <memory>
struct A { A(int); ~A(); };
struct B { B(int); };
std::mutex m;
void f() {
  A(1);
  A{2};
  B(1);
  std::lock_guard<std::mutex>{m};
  A a(1);
  (void)A(1);
}
A g() { A(1); return A(2); }
EOF
rare_case bugprone-unused-raii c++17 <<'EOF'
7:3 object destroyed immediately after creation; did you mean to name the object?
8:3 object destroyed immediately after creation; did you mean to name the object?
10:3 object destroyed immediately after creation; did you mean to name the object?
14:9 object destroyed immediately after creation; did you mean to name the object?
EOF

cat > "$TMP/rare/bugprone-unused-return-value.cpp" <<'EOF'
#include <algorithm>
#include <vector>
#include <future>
#include <memory>
#include <string>
void f(std::vector<int>& v, std::unique_ptr<int> p, std::string s) {
  std::remove(v.begin(), v.end(), 1);
  std::unique(v.begin(), v.end());
  std::async([]{});
  p.release();
  v.empty();
  std::find(v.begin(), v.end(), 1);
  (void)std::remove(v.begin(), v.end(), 1);
  std::launder(&v);
  s.empty();
}
EOF
rare_case bugprone-unused-return-value c++17 <<'EOF'
7:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
8:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
9:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
10:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
11:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
12:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
13:9 the value returned by this function should not be disregarded; neglecting it may lead to errors
14:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
15:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
EOF

cat > "$TMP/rare/bugprone-use-after-move.cpp" <<'EOF'
#include <utility>
#include <string>
#include <memory>
#include <vector>
void use(const std::string&); void take(std::string);
void a(std::string s) { take(std::move(s)); use(s); }
void b(std::string s) { take(std::move(s)); s = "x"; use(s); }
void c(std::string s) { take(std::move(s)); s.clear(); use(s); }
void d(std::string s, bool x) { if (x) take(std::move(s)); use(s); }
void e(std::string s) { for (int i = 0; i < 3; ++i) take(std::move(s)); }
void g(std::unique_ptr<int> p) { auto q = std::move(p); if (p) {} *p = 1; }
void h(std::vector<int> v) { auto w = std::move(v); v.size(); }
void i(std::string s) { take(std::move(s)); decltype(s) t; }
void j(std::string s) { auto l = [s = std::move(s)] { use(s); }; }
void k(std::string s, bool x) { if (x) { take(std::move(s)); return; } use(s); }
EOF
rare_case bugprone-use-after-move c++17 <<'EOF'
6:49 's' used after it was moved
9:64 's' used after it was moved
10:68 's' used after it was moved
11:68 'p' used after it was moved
12:53 'v' used after it was moved
EOF

cat > "$TMP/rare/bugprone-virtual-near-miss.cpp" <<'EOF'
struct B { virtual void func(); virtual void func(int); virtual void compute() const; };
struct D : B { void funk(); void fun(); void compute(); void Func(); };
struct E : B { virtual void funk(int); };
EOF
rare_case bugprone-virtual-near-miss c++17 <<'EOF'
2:16 method 'D::funk' has a similar name and the same signature as virtual method 'B::func'; did you mean to override it?
2:29 method 'D::fun' has a similar name and the same signature as virtual method 'B::func'; did you mean to override it?
2:57 method 'D::Func' has a similar name and the same signature as virtual method 'B::func'; did you mean to override it?
3:16 method 'E::funk' has a similar name and the same signature as virtual method 'B::func'; did you mean to override it?
EOF

cat > "$TMP/rare/cert-err33-c.cpp" <<'EOF'
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <clocale>
void f(FILE* fp, char* b) {
  fopen("a", "r");
  fclose(fp);
  (void)fclose(fp);
  fread(b, 1, 1, fp);
  malloc(1);
  std::realloc(b, 2);
  setlocale(LC_ALL, "");
  time(0);
  strtol(b, 0, 10);
  if (fopen("a", "r")) {}
  printf("x");
  fputs("x", stdout);
  fseek(fp, 0, 0);
  snprintf(b, 1, "x");
  auto q = getenv("X");
  getenv("X");
  remove("a"), rename("a", "b");
}
EOF
rare_case cert-err33-c c++17 <<'EOF'
7:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
8:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
10:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
11:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
12:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
13:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
14:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
15:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
18:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
19:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
20:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
22:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
EOF

cat > "$TMP/rare/cert-err34-c.cpp" <<'EOF'
#include <cstdlib>
#include <cstdio>
void f(const char* s, FILE* fp) {
  int a = atoi(s);
  long b = std::atol(s);
  double c = atof(s);
  long long d = atoll(s);
  int x; sscanf(s, "%d", &x);
  float y; scanf("%f", &y);
  char buf[8]; sscanf(s, "%7s", buf);
  fscanf(fp, "%*d %u", &x);
  long e = strtol(s, 0, 10);
  sscanf(s, "%c %d", buf, &x);
}
EOF
rare_case cert-err34-c c++17 <<'EOF'
4:11 'atoi' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtol' instead
5:12 'atol' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtol' instead
6:14 'atof' used to convert a string to a floating-point value, but function will not report conversion errors; consider using 'strtod' instead
7:17 'atoll' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtoll' instead
8:10 'sscanf' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtol' instead
9:12 'scanf' used to convert a string to a floating-point value, but function will not report conversion errors; consider using 'strtof' instead
11:3 'fscanf' used to convert a string to an unsigned integer value, but function will not report conversion errors; consider using 'strtoul' instead
13:3 'sscanf' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtol' instead
EOF

cat > "$TMP/rare/cert-err58-cpp.cpp" <<'EOF'
#include <string>
#include <vector>
struct A { A(); };
struct B { B() noexcept; };
struct C { C() = default; int x; };
std::string s1;
std::string s2 = "abc";
std::vector<int> v{1,2};
A a;
B b;
C c;
static A a2;
thread_local A a3;
namespace n { A a4; const std::string k = "x"; }
int g();
int i = g();
int j = 1;
void f() { static A local; static std::string t = "x"; }
struct D { static std::string m; };
std::string D::m = "q";
std::string* p = new std::string;
auto l = []{};
constexpr int z = 3;
EOF
rare_case cert-err58-cpp c++17 <<'EOF'
7:13 initialization of 's2' with static storage duration may throw an exception that cannot be caught
8:18 initialization of 'v' with static storage duration may throw an exception that cannot be caught
9:3 initialization of 'a' with static storage duration may throw an exception that cannot be caught
12:10 initialization of 'a2' with static storage duration may throw an exception that cannot be caught
13:16 initialization of 'a3' with thread_local storage duration may throw an exception that cannot be caught
14:17 initialization of 'a4' with static storage duration may throw an exception that cannot be caught
14:39 initialization of 'k' with static storage duration may throw an exception that cannot be caught
16:5 initialization of 'i' with static storage duration may throw an exception that cannot be caught
20:16 initialization of 'm' with static storage duration may throw an exception that cannot be caught
21:14 initialization of 'p' with static storage duration may throw an exception that cannot be caught
EOF

cat > "$TMP/rare/cert-err60-cpp.cpp" <<'EOF'
#include <string>
#include <stdexcept>
struct A { std::string s; };
struct B { B(); B(const B&) noexcept(false); };
void f() { throw A(); }
void g() { throw B(); }
void h() { throw std::runtime_error("x"); }
void i() { throw 1; }
EOF
rare_case cert-err60-cpp c++17 <<'EOF'
EOF

cat > "$TMP/rare/cert-int09-c.cpp" <<'EOF'
enum A { a1, a2 = 0 };
enum B { b1 = 1, b2, b3 = 3, b4 };
enum C { c1, c2, c3 = 1 };
enum D { d1 = 1, d2 = 2, d3 = 2 };
enum class E { e1 = 5, e2, e3 = 6 };
EOF
rare_case cert-int09-c c++17 <<'EOF'
1:1 initial values in enum 'A' are not consistent, consider explicit initialization of all, none or only the first enumerator
2:1 initial values in enum 'B' are not consistent, consider explicit initialization of all, none or only the first enumerator
3:1 initial values in enum 'C' are not consistent, consider explicit initialization of all, none or only the first enumerator
5:1 initial values in enum 'E' are not consistent, consider explicit initialization of all, none or only the first enumerator
EOF

cat > "$TMP/rare/cert-msc32-c.cpp" <<'EOF'
#include <random>
#include <cstdlib>
void f() {
  std::mt19937 a(1);
  srand(1);
  std::default_random_engine b;
}
EOF
rare_case cert-msc32-c c++17 <<'EOF'
4:16 random number generator seeded with a constant value will generate a predictable sequence of values
5:3 random number generator seeded with a constant value will generate a predictable sequence of values
6:30 random number generator seeded with a default argument will generate a predictable sequence of values
EOF

cat > "$TMP/rare/cert-msc54-cpp.cpp" <<'EOF'
#include <csignal>
#include <cstdio>
#include <cstdlib>
extern "C" void h(int) { printf("x"); }
void g(int) {}
static void k(int) { std::abort(); }
void helper() { printf("y"); }
extern "C" void m(int) { helper(); }
extern "C" void n(int s) { std::signal(s, SIG_DFL); _Exit(0); }
void f() {
  std::signal(SIGINT, h);
  std::signal(SIGINT, g);
  std::signal(SIGINT, &k);
  std::signal(SIGINT, m);
  std::signal(SIGINT, n);
  std::signal(SIGINT, [](int){});
}
EOF
rare_case cert-msc54-cpp c++17 <<'EOF'
EOF

cat > "$TMP/rare/cert-oop57-cpp.cpp" <<'EOF'
#include <cstring>
struct A { A(); A(const A&); A& operator=(const A&); int x; };
struct V { virtual void f(); };
struct P { int x; };
void f(A* a, A* b, V* v, P* p) {
  std::memset(a, 0, sizeof(A));
  std::memcpy(a, b, sizeof(A));
  std::memcmp(a, b, sizeof(A));
  memmove(v, v, sizeof(V));
  memset(p, 0, sizeof(P));
}
EOF
rare_case cert-oop57-cpp c++17 <<'EOF'
EOF

cat > "$TMP/rare/cert-oop58-cpp.cpp" <<'EOF'
struct A { int x; int* p;
  A(const A& o) : x(o.x), p(o.p) { const_cast<A&>(o).x = 0; }
  A& operator=(const A& o) { const_cast<A&>(o).p = nullptr; return *this; }
};
struct B { int x; B(B& o) : x(o.x) { o.x = 0; } B& operator=(B& o) { o.x++; return *this; } };
struct C { mutable int m; int x; C(const C& o) { o.m = 1; } };
struct D { int x; D(D& o) { ++o.x; o.reset(); } void reset(); };
EOF
rare_case cert-oop58-cpp c++17 <<'EOF'
5:38 mutating copied object
6:50 mutating copied object
EOF

cat > "$TMP/rare/cert-str34-c.cpp" <<'EOF'
void f(signed char s, char c, unsigned char u) {
  int a = s;
  int b = c;
  int x; x = s;
  if (s == u) {}
  int d = static_cast<unsigned char>(s);
  int e = u;
  int t[10]; t[s] = 1;
  long g = s + 1;
  int h{s};
}
EOF
rare_case cert-str34-c c++17 <<'EOF'
2:11 'signed char' to 'int' conversion; consider casting to 'unsigned char' first.
3:11 'signed char' to 'int' conversion; consider casting to 'unsigned char' first.
4:14 'signed char' to 'int' conversion; consider casting to 'unsigned char' first.
EOF

cat > "$TMP/rare/concurrency-mt-unsafe.cpp" <<'EOF'
#include <cstdlib>
#include <ctime>
#include <cstring>
struct S { char* getenv(const char*); int rand(); };
void f(S s, char* p) {
  getenv("X");
  std::getenv("X");
  ::exit(1);
  s.getenv("X");
  s.rand();
  int r = rand();
  strtok(p, ",");
  time_t t = 0; localtime(&t);
  auto fp = &std::rand;
  strerror(1);
}
namespace n { int rand(); void g() { rand(); } }
EOF
rare_case concurrency-mt-unsafe c++17 <<'EOF'
6:3 function is not thread safe
7:3 function is not thread safe
8:3 function is not thread safe
11:11 function is not thread safe
12:3 function is not thread safe
13:17 function is not thread safe
15:3 function is not thread safe
EOF

cat > "$TMP/rare/concurrency-thread-canceltype-asynchronous.cpp" <<'EOF'
#include <pthread.h>
void f() {
  pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, 0);
  pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, 0);
  ::pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, nullptr);
  int old; pthread_setcanceltype((PTHREAD_CANCEL_ASYNCHRONOUS), &old);
}
EOF
rare_case concurrency-thread-canceltype-asynchronous c++17 <<'EOF'
3:3 the cancel type for a pthread should not be 'PTHREAD_CANCEL_ASYNCHRONOUS'
5:3 the cancel type for a pthread should not be 'PTHREAD_CANCEL_ASYNCHRONOUS'
6:12 the cancel type for a pthread should not be 'PTHREAD_CANCEL_ASYNCHRONOUS'
EOF

cat > "$TMP/rare/modernize-avoid-bind.cpp" <<'EOF'
#include <functional>
int add(int a, int b);
struct S { int m(int); };
void f(S s, int x) {
  auto a = std::bind(add, 1, 2);
  auto b = std::bind(add, x, std::placeholders::_1);
  auto c = std::bind(&S::m, s, 1);
  auto d = std::bind(add, std::placeholders::_1, std::placeholders::_1);
  using namespace std;
  auto e = bind(add, 1, 2);
}
EOF
rare_case modernize-avoid-bind c++17 <<'EOF'
5:12 prefer a lambda to std::bind
6:12 prefer a lambda to std::bind
7:12 prefer a lambda to std::bind
8:12 prefer a lambda to std::bind
10:12 prefer a lambda to std::bind
EOF

cat > "$TMP/rare/modernize-deprecated-headers.cpp" <<'EOF'
#include <assert.h>
#include <complex.h>
#include <ctype.h>
#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <inttypes.h>
#include <iso646.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tgmath.h>
#include <time.h>
#include <uchar.h>
#include <wchar.h>
#include <wctype.h>
#include <pthread.h>
extern "C" {
#include <stdio.h>
}
EOF
rare_case modernize-deprecated-headers c++17 <<'EOF'
1:10 inclusion of deprecated C++ header 'assert.h'; consider using 'cassert' instead
2:10 inclusion of deprecated C++ header 'complex.h'; consider using 'complex' instead
3:10 inclusion of deprecated C++ header 'ctype.h'; consider using 'cctype' instead
4:10 inclusion of deprecated C++ header 'errno.h'; consider using 'cerrno' instead
5:10 inclusion of deprecated C++ header 'fenv.h'; consider using 'cfenv' instead
6:10 inclusion of deprecated C++ header 'float.h'; consider using 'cfloat' instead
7:10 inclusion of deprecated C++ header 'inttypes.h'; consider using 'cinttypes' instead
8:10 including 'iso646.h' has no effect in C++; consider removing it
9:10 inclusion of deprecated C++ header 'limits.h'; consider using 'climits' instead
10:10 inclusion of deprecated C++ header 'locale.h'; consider using 'clocale' instead
11:10 inclusion of deprecated C++ header 'math.h'; consider using 'cmath' instead
12:10 inclusion of deprecated C++ header 'setjmp.h'; consider using 'csetjmp' instead
13:10 inclusion of deprecated C++ header 'signal.h'; consider using 'csignal' instead
14:10 including 'stdalign.h' has no effect in C++; consider removing it
15:10 inclusion of deprecated C++ header 'stdarg.h'; consider using 'cstdarg' instead
16:10 including 'stdbool.h' has no effect in C++; consider removing it
17:10 inclusion of deprecated C++ header 'stddef.h'; consider using 'cstddef' instead
18:10 inclusion of deprecated C++ header 'stdint.h'; consider using 'cstdint' instead
19:10 inclusion of deprecated C++ header 'stdio.h'; consider using 'cstdio' instead
20:10 inclusion of deprecated C++ header 'stdlib.h'; consider using 'cstdlib' instead
21:10 inclusion of deprecated C++ header 'string.h'; consider using 'cstring' instead
22:10 inclusion of deprecated C++ header 'tgmath.h'; consider using 'ctgmath' instead
23:10 inclusion of deprecated C++ header 'time.h'; consider using 'ctime' instead
24:10 inclusion of deprecated C++ header 'uchar.h'; consider using 'cuchar' instead
25:10 inclusion of deprecated C++ header 'wchar.h'; consider using 'cwchar' instead
26:10 inclusion of deprecated C++ header 'wctype.h'; consider using 'cwctype' instead
EOF

cat > "$TMP/rare/modernize-macro-to-enum.cpp" <<'EOF'
#define A 1
#define B 2
#define C 3

#define D (4)
#define E (-5)

#define STR "x"

#define F 0x10
#define G 1.5
#define H 'c'
#ifdef Z
#define I 1
#endif
#define J(x) x
#define K (A + B)

#define L 1
#define M 2
int x = A + B + L + M;
EOF
rare_case modernize-macro-to-enum c++17 <<'EOF'
1:1 replace macro with enum
1:9 macro 'A' defines an integral constant; prefer an enum instead
2:9 macro 'B' defines an integral constant; prefer an enum instead
3:9 macro 'C' defines an integral constant; prefer an enum instead
5:1 replace macro with enum
5:9 macro 'D' defines an integral constant; prefer an enum instead
6:9 macro 'E' defines an integral constant; prefer an enum instead
10:1 replace macro with enum
10:9 macro 'F' defines an integral constant; prefer an enum instead
19:1 replace macro with enum
19:9 macro 'L' defines an integral constant; prefer an enum instead
20:9 macro 'M' defines an integral constant; prefer an enum instead
EOF

cat > "$TMP/rare/modernize-make-shared.cpp" <<'EOF'
#include <memory>
struct A { A(); A(int, int); };
struct P { int x; };
void f(std::shared_ptr<A>& r) {
  std::shared_ptr<A> a(new A);
  std::shared_ptr<A> b(new A(1, 2));
  auto c = std::shared_ptr<A>(new A());
  auto d = std::shared_ptr<A>{new A{1, 2}};
  r.reset(new A);
  r = std::shared_ptr<A>(new A);
  std::shared_ptr<A> e(new A, [](A* p){ delete p; });
  std::shared_ptr<P> g(new P{1});
  std::shared_ptr<A> h(std::move(a));
}
EOF
rare_case modernize-make-shared c++17 <<'EOF'
5:22 use std::make_shared instead
6:22 use std::make_shared instead
7:12 use std::make_shared instead
8:12 use std::make_shared instead
9:5 use std::make_shared instead
10:7 use std::make_shared instead
12:22 use std::make_shared instead
EOF

cat > "$TMP/rare/modernize-make-unique.cpp" <<'EOF'
#include <memory>
struct A { A(); A(int, int); };
void f(std::unique_ptr<A>& r, int n) {
  std::unique_ptr<A> a(new A);
  auto c = std::unique_ptr<A>(new A(1, 2));
  r.reset(new A);
  r = std::unique_ptr<A>(new A);
  std::unique_ptr<int[]> d(new int[n]);
  std::unique_ptr<int> e(new int);
  std::unique_ptr<int> g(new int(5));
  r.reset();
}
struct S { std::unique_ptr<A> p; S() : p(new A) {} };
std::unique_ptr<A> h() { return std::unique_ptr<A>(new A); }
EOF
rare_case modernize-make-unique c++17 <<'EOF'
4:22 use std::make_unique instead
5:12 use std::make_unique instead
6:5 use std::make_unique instead
7:7 use std::make_unique instead
10:24 use std::make_unique instead
14:33 use std::make_unique instead
EOF

cat > "$TMP/rare/modernize-min-max-use-initializer-list.cpp" <<'EOF'
#include <algorithm>
void f(int a, int b, int c, int d, long e) {
  int x = std::max(a, std::max(b, c));
  int y = std::min(std::min(a, b), std::min(c, d));
  int z = std::max({a, std::max(b, c)});
  int w = std::max(a, std::min(b, c));
  long v = std::max<long>(a, std::max<long>(b, e));
  int u = std::max(a, b);
  auto t = std::max(a, std::max(b, c, [](int, int){return true;}));
}
EOF
rare_case modernize-min-max-use-initializer-list c++17 <<'EOF'
3:11 do not use nested 'std::max' calls, use an initializer list instead
4:11 do not use nested 'std::min' calls, use an initializer list instead
5:11 do not use nested 'std::max' calls, use an initializer list instead
7:12 do not use nested 'std::max' calls, use an initializer list instead
EOF

cat > "$TMP/rare/modernize-pass-by-value.cpp" <<'EOF'
#include <string>
#include <utility>
struct A { std::string s; A(const std::string& v) : s(v) {} };
struct B { std::string s; B(const std::string& v) : s(v) { (void)v; } };
struct P { int x; };
struct C { P p; C(const P& v) : p(v) {} };
struct D { std::string s; D(const std::string& v); };
D::D(const std::string& v) : s(v) {}
struct E { std::string s; E(std::string v) : s(v) {} };
struct F { std::string s, t; F(const std::string& v) : s(v), t(v) {} };
struct G { const std::string& r; G(const std::string& v) : r(v) {} };
EOF
rare_case modernize-pass-by-value c++17 <<'EOF'
3:29 pass by value and use std::move
8:6 pass by value and use std::move
9:29 pass by value and use std::move
EOF

cat > "$TMP/rare/modernize-raw-string-literal.cpp" <<'EOF'
const char* a = "a\\b";
const char* b = "a\nb";
const char* c = "\"quoted\"";
const char* d = "C:\\path\\to";
const char* e = "plain";
const char* f = "tab\there\\";
const char* g = R"(a\b)";
const char* h = "\x41\\";
const wchar_t* i = L"a\\b";
const char* j = "a\'b";
const char* k = ")\"";
EOF
rare_case modernize-raw-string-literal c++17 <<'EOF'
8:17 escaped string literal can be written as a raw string literal
EOF

cat > "$TMP/rare/modernize-redundant-void-arg.cpp" <<'EOF'
int a(void);
int b(void) { return 0; }
int (*p)(void);
typedef void (*F)(void);
using G = int(void);
struct S { S(void); ~S(void); void m(void) const; };
void c(void*);
auto l = [](void) {};
extern "C" { int d(void); }
extern "C" int e(void);
void g() { int x = (int)(*p)(); static_cast<int(*)(void)>(p); }
template <class T = void(void)> struct T_ {};
EOF
rare_case modernize-redundant-void-arg c++17 <<'EOF'
1:7 redundant void argument list
2:7 redundant void argument list
3:10 redundant void argument list
4:19 redundant void argument list
5:15 redundant void argument list
6:14 redundant void argument list
6:24 redundant void argument list
6:38 redundant void argument list
8:13 redundant void argument list
11:52 redundant void argument list
12:26 redundant void argument list
EOF

cat > "$TMP/rare/modernize-replace-auto-ptr.cpp" <<'EOF'
// std=c++14
#include <memory>
#include <utility>
void take(std::auto_ptr<int>);
std::auto_ptr<int> make();
void f(std::auto_ptr<int> a) {
  std::auto_ptr<int> b = a;
  b = a;
  take(a);
  typedef std::auto_ptr<int> T;
  std::auto_ptr<int> c(make());
  using std::auto_ptr;
  auto_ptr<int> d;
}
EOF
rare_case modernize-replace-auto-ptr c++14 <<'EOF'
4:16 auto_ptr is deprecated, use unique_ptr instead
5:6 auto_ptr is deprecated, use unique_ptr instead
6:13 auto_ptr is deprecated, use unique_ptr instead
7:8 auto_ptr is deprecated, use unique_ptr instead
7:26 use std::move to transfer ownership
8:7 use std::move to transfer ownership
9:8 use std::move to transfer ownership
10:16 auto_ptr is deprecated, use unique_ptr instead
11:8 auto_ptr is deprecated, use unique_ptr instead
12:14 auto_ptr is deprecated, use unique_ptr instead
13:3 auto_ptr is deprecated, use unique_ptr instead
EOF

cat > "$TMP/rare/modernize-replace-random-shuffle.cpp" <<'EOF'
// std=c++14
#include <algorithm>
#include <vector>
int r(int);
void f(std::vector<int>& v) {
  std::random_shuffle(v.begin(), v.end());
  std::random_shuffle(v.begin(), v.end(), r);
  using std::random_shuffle;
  random_shuffle(v.begin(), v.end());
}
EOF
rare_case modernize-replace-random-shuffle c++14 <<'EOF'
6:3 'std::random_shuffle' has been removed in C++17; use 'std::shuffle' instead
7:3 'std::random_shuffle' has been removed in C++17; use 'std::shuffle' and an alternative random mechanism instead
9:3 'std::random_shuffle' has been removed in C++17; use 'std::shuffle' instead
EOF

cat > "$TMP/rare/modernize-shrink-to-fit.cpp" <<'EOF'
#include <vector>
#include <string>
#include <deque>
void f(std::vector<int>& v, std::string s, std::deque<int> d, std::vector<int>* p, std::vector<int> w) {
  std::vector<int>(v).swap(v);
  std::string(s).swap(s);
  std::deque<int>(d).swap(d);
  std::vector<int>(*p).swap(*p);
  std::vector<int>(v).swap(w);
  std::vector<int>().swap(v);
  std::vector<int>(v.begin(), v.end()).swap(v);
}
EOF
rare_case modernize-shrink-to-fit c++17 <<'EOF'
5:3 the shrink_to_fit method should be used to reduce the capacity of a shrinkable container
6:3 the shrink_to_fit method should be used to reduce the capacity of a shrinkable container
7:3 the shrink_to_fit method should be used to reduce the capacity of a shrinkable container
8:3 the shrink_to_fit method should be used to reduce the capacity of a shrinkable container
EOF

cat > "$TMP/rare/modernize-unary-static-assert.cpp" <<'EOF'
static_assert(true, "");
static_assert(sizeof(int) >= 4, L"");
static_assert(true, "msg");
static_assert(true);
#define A(x) static_assert(x, "")
A(true);
struct S { static_assert(1 == 1, ""); };
void f() { static_assert(2 > 1, "" ); }
EOF
rare_case modernize-unary-static-assert c++17 <<'EOF'
1:1 use unary 'static_assert' when the string literal is an empty string
2:1 use unary 'static_assert' when the string literal is an empty string
7:12 use unary 'static_assert' when the string literal is an empty string
8:12 use unary 'static_assert' when the string literal is an empty string
EOF

cat > "$TMP/rare/modernize-use-scoped-lock.cpp" <<'EOF'
#include <mutex>
std::mutex m, n;
void f() {
  std::lock_guard<std::mutex> a(m);
}
void g() {
  std::lock(m, n);
  std::lock_guard<std::mutex> a(m, std::adopt_lock);
  std::lock_guard<std::mutex> b(n, std::adopt_lock);
}
void h() {
  std::lock_guard<std::mutex> a{m};
  int x;
  std::lock_guard<std::mutex> b{n};
}
struct S { std::lock_guard<std::mutex>* p; };
using G = std::lock_guard<std::mutex>;
EOF
rare_case modernize-use-scoped-lock c++17 <<'EOF'
4:3 use 'std::scoped_lock' instead of 'std::lock_guard'
8:3 use single 'std::scoped_lock' instead of multiple locks
12:3 use 'std::scoped_lock' instead of 'std::lock_guard'
14:3 use 'std::scoped_lock' instead of 'std::lock_guard'
17:11 use 'std::scoped_lock' instead of 'std::lock_guard'
EOF

cat > "$TMP/rare/modernize-use-starts-ends-with.cpp" <<'EOF'
// std=c++20
#include <string>
#include <string_view>
void f(std::string s, std::string_view v, std::string p) {
  if (s.find("a") == 0) {}
  if (s.rfind("a", 0) == 0) {}
  if (s.find("a") != 0) {}
  if (0 == v.find(p)) {}
  if (s.compare(0, p.size(), p) == 0) {}
  if (s.compare(s.size() - p.size(), p.size(), p) == 0) {}
  if (s.substr(0, p.size()) == p) {}
  if (s.find("a") == 1) {}
  if (s.find("a", 0) == 0) {}
  if (s.rfind("a") == s.size() - 1) {}
}
EOF
rare_case modernize-use-starts-ends-with c++20 <<'EOF'
5:9 use starts_with instead of find
6:9 use starts_with instead of rfind
7:9 use starts_with instead of find
8:14 use starts_with instead of find
9:9 use starts_with instead of compare
10:9 use ends_with instead of compare
11:9 use starts_with instead of substr
13:9 use starts_with instead of find
14:9 use ends_with instead of rfind
EOF

cat > "$TMP/rare/modernize-use-std-numbers.cpp" <<'EOF'
// std=c++20
#include <cmath>
double a = 3.14159265358979323846;
float b = 3.14159265f;
double c = 2.718281828459045;
double d = M_PI;
double e = M_E * 2;
double f = 1.41421356237;
double g = 3.14;
double h = std::sqrt(2);
double i = log2(M_E);
double j = 1 / std::sqrt(M_PI);
double k = 0.5772156649015329;
double l = 1.6180339887498949;
EOF
rare_case modernize-use-std-numbers c++20 <<'EOF'
3:12 prefer 'std::numbers::pi' to this literal, differs by '0.00e+00'
4:11 prefer 'std::numbers::pi_v<float>' to this literal, differs by '8.74e-08'
5:12 prefer 'std::numbers::e' to this literal, differs by '0.00e+00'
8:12 prefer 'std::numbers::sqrt2' to this literal, differs by '3.10e-12'
10:12 prefer 'std::numbers::sqrt2' to this formula
11:12 prefer 'std::numbers::log2e' to this formula
12:12 prefer 'std::numbers::inv_sqrtpi' to this formula
13:12 prefer 'std::numbers::egamma' to this literal, differs by '0.00e+00'
14:12 prefer 'std::numbers::phi' to this literal, differs by '0.00e+00'
EOF

cat > "$TMP/rare/modernize-use-transparent-functors.cpp" <<'EOF'
#include <functional>
#include <map>
#include <set>
#include <algorithm>
#include <vector>
std::set<int, std::less<int>> a;
std::map<int, int, std::greater<int>> b;
std::plus<int> c;
std::set<int, std::less<>> d;
struct S { std::multiset<long, std::greater<long>> m; };
void f(std::vector<int>& v) {
  std::sort(v.begin(), v.end(), std::greater<int>());
  std::sort(v.begin(), v.end(), std::greater<>());
  std::sort(v.begin(), v.end(), std::less<long>{});
}
EOF
rare_case modernize-use-transparent-functors c++17 <<'EOF'
6:15 prefer transparent functors 'less<>'
7:20 prefer transparent functors 'greater<>'
8:16 prefer transparent functors 'plus<>'
10:32 prefer transparent functors 'greater<>'
12:33 prefer transparent functors 'greater<>'
EOF

cat > "$TMP/rare/modernize-use-uncaught-exceptions.cpp" <<'EOF'
#include <exception>
namespace n { bool uncaught_exception(); }
void f() {
  bool a = std::uncaught_exception();
  bool b = n::uncaught_exception();
  auto p = &std::uncaught_exception;
  using std::uncaught_exception;
  bool c = uncaught_exception();
  bool d = !std::uncaught_exception();
}
EOF
rare_case modernize-use-uncaught-exceptions c++17 <<'EOF'
4:12 'std::uncaught_exception' is deprecated, use 'std::uncaught_exceptions' instead
6:13 'std::uncaught_exception' is deprecated, use 'std::uncaught_exceptions' instead
7:14 'std::uncaught_exception' is deprecated, use 'std::uncaught_exceptions' instead
8:12 'std::uncaught_exception' is deprecated, use 'std::uncaught_exceptions' instead
9:13 'std::uncaught_exception' is deprecated, use 'std::uncaught_exceptions' instead
EOF

cat > "$TMP/rare/performance-faster-string-find.cpp" <<'EOF'
#include <string>
#include <string_view>
struct S { int find(const char*) const; };
void f(std::string s, std::string_view v, std::wstring w, S o) {
  s.find("a");
  s.rfind("b", 2);
  s.find_first_of("c");
  s.find_last_not_of("d");
  v.find("e");
  w.find(L"f");
  s.find("ab");
  s.find("\n");
  s.find('a');
  o.find("a");
}
EOF
rare_case performance-faster-string-find c++17 <<'EOF'
5:10 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
6:11 'rfind' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
7:19 'find_first_of' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
8:22 'find_last_not_of' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
9:10 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
10:10 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
12:10 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
EOF

cat > "$TMP/rare/performance-implicit-conversion-in-loop.cpp" <<'EOF'
#include <map>
#include <string>
#include <vector>
struct A {}; struct B { B(const A&); };
void f(std::map<std::string,int>& m, std::vector<A>& v) {
  for (const std::pair<std::string,int>& p : m) {}
  for (const std::pair<const std::string,int>& p : m) {}
  for (const B& b : v) {}
  for (B b : v) {}
  for (auto& x : m) {}
}
EOF
rare_case performance-implicit-conversion-in-loop c++17 <<'EOF'
6:8 the type of the loop variable 'p' is different from the one returned by the iterator and generates an implicit conversion; you can either change the type to the matching one ('const std::pair<const std::basic_string<char>, int> &' but 'const auto&' is always a valid option) or remove the reference to make it explicit that you are creating a new value
8:8 the type of the loop variable 'b' is different from the one returned by the iterator and generates an implicit conversion; you can either change the type to the matching one ('const A &' but 'const auto&' is always a valid option) or remove the reference to make it explicit that you are creating a new value
EOF

cat > "$TMP/rare/performance-inefficient-algorithm.cpp" <<'EOF'
#include <algorithm>
#include <set>
#include <map>
#include <unordered_set>
void f(std::set<int> s, std::map<int,int> m, std::unordered_set<int> u, std::set<int>* p) {
  std::find(s.begin(), s.end(), 1);
  std::count(s.begin(), s.end(), 1);
  std::lower_bound(s.begin(), s.end(), 1);
  std::find(u.begin(), u.end(), 1);
  std::find(p->begin(), p->end(), 1);
  std::equal_range(s.begin(), s.end(), 1);
  std::binary_search(s.begin(), s.end(), 1);
}
EOF
rare_case performance-inefficient-algorithm c++17 <<'EOF'
6:3 this STL algorithm call should be replaced with a container method
7:3 this STL algorithm call should be replaced with a container method
8:3 this STL algorithm call should be replaced with a container method
9:3 this STL algorithm call should be replaced with a container method
10:3 this STL algorithm call should be replaced with a container method
11:3 this STL algorithm call should be replaced with a container method
EOF

cat > "$TMP/rare/performance-inefficient-string-concatenation.cpp" <<'EOF'
#include <string>
void f(std::string a, std::string b, int n) {
  for (int i = 0; i < n; ++i) { a = a + b; }
  while (n--) { a = a + "x" + b; }
  do { a = b + a; } while (n);
  a = a + b;
  for (int i = 0; i < n; ++i) a += b;
  for (int i = 0; i < n; ++i) a = b + "y";
}
EOF
rare_case performance-inefficient-string-concatenation c++17 <<'EOF'
3:33 string concatenation results in allocation of unnecessary temporary strings; consider using 'operator+=' or 'string::append()' instead
4:17 string concatenation results in allocation of unnecessary temporary strings; consider using 'operator+=' or 'string::append()' instead
4:29 string concatenation results in allocation of unnecessary temporary strings; consider using 'operator+=' or 'string::append()' instead
5:8 string concatenation results in allocation of unnecessary temporary strings; consider using 'operator+=' or 'string::append()' instead
EOF

cat > "$TMP/rare/performance-inefficient-vector-operation.cpp" <<'EOF'
#include <vector>
void f(int n, std::vector<int>& src) {
  std::vector<int> a;
  for (int i = 0; i < n; ++i) a.push_back(i);
  std::vector<int> b;
  b.reserve(n);
  for (int i = 0; i < n; ++i) b.push_back(i);
  std::vector<int> c;
  for (int x : src) c.push_back(x);
  std::vector<int> d;
  for (int i = 0; i < 10; i++) { d.emplace_back(i); }
  std::vector<int> e;
  for (int i = 1; i < n; ++i) e.push_back(i);
  std::vector<int> g{1,2};
  for (int i = 0; i < n; ++i) g.push_back(i);
  std::vector<int> h;
  h.clear();
  for (int i = 0; i < n; ++i) h.push_back(i);
}
EOF
rare_case performance-inefficient-vector-operation c++17 <<'EOF'
4:31 'push_back' is called inside a loop; consider pre-allocating the container capacity before the loop
9:21 'push_back' is called inside a loop; consider pre-allocating the container capacity before the loop
11:34 'emplace_back' is called inside a loop; consider pre-allocating the container capacity before the loop
EOF

cat > "$TMP/rare/performance-move-const-arg.cpp" <<'EOF'
#include <utility>
#include <string>
struct T { int x; };
void take(const std::string&);
void f(int i, const std::string s, std::string t, T a) {
  int j = std::move(i);
  take(std::move(s));
  take(std::move(t));
  T b = std::move(a);
  std::string u = std::move(t);
  auto k = std::move(std::string("x"));
}
EOF
rare_case performance-move-const-arg c++17 <<'EOF'
6:11 std::move of the variable 'i' of the trivially-copyable type 'int' has no effect; remove std::move()
7:8 std::move of the const variable 's' has no effect; remove std::move() or make the variable non-const
8:8 passing result of std::move() as a const reference argument; no move will actually happen
9:9 std::move of the variable 'a' of the trivially-copyable type 'T' has no effect; remove std::move()
EOF

cat > "$TMP/rare/performance-move-constructor-init.cpp" <<'EOF'
#include <utility>
struct B { B(); B(const B&); B(B&&); };
struct D : B { D(D&& o) : B(o) {} };
struct E { B b; E(E&& o) : b(o.b) {} };
struct F { B b; F(F&& o) : b(std::move(o.b)) {} };
struct G : B { G(G&& o) : B(std::move(o)) {} };
struct H { int x; H(H&& o) : x(o.x) {} };
EOF
rare_case performance-move-constructor-init c++17 <<'EOF'
3:27 move constructor initializes base class by calling a copy constructor
4:28 move constructor initializes class member by calling a copy constructor
EOF

cat > "$TMP/rare/performance-no-automatic-move.cpp" <<'EOF'
#include <string>
struct O { std::string s; };
std::string a() { const std::string s = "x"; return s; }
O b() { const O o; return o; }
std::string c() { std::string s; return s; }
std::string d(const std::string s) { return s; }
int e() { const int i = 0; return i; }
EOF
rare_case performance-no-automatic-move c++17 <<'EOF'
6:45 constness of 's' prevents automatic move
EOF

cat > "$TMP/rare/performance-no-int-to-ptr.cpp" <<'EOF'
#include <cstdint>
void f(uintptr_t x, int* p, long y) {
  int* a = (int*)x;
  int* b = reinterpret_cast<int*>(x);
  void* c = (void*)y;
  void* d = (void*)0;
  int* e = reinterpret_cast<int*>(0x1000);
  int* g = (int*)(reinterpret_cast<uintptr_t>(p) + 4);
}
EOF
rare_case performance-no-int-to-ptr c++17 <<'EOF'
3:12 integer to pointer cast pessimizes optimization opportunities
4:12 integer to pointer cast pessimizes optimization opportunities
5:13 integer to pointer cast pessimizes optimization opportunities
8:12 integer to pointer cast pessimizes optimization opportunities
EOF

cat > "$TMP/rare/performance-noexcept-destructor.cpp" <<'EOF'
struct A { ~A() noexcept(false); };
struct B { ~B() noexcept(true); };
struct C { ~C(); };
struct D { ~D() = default; };
template <bool b> struct E { ~E() noexcept(b); };
EOF
rare_case performance-noexcept-destructor c++17 <<'EOF'
EOF

cat > "$TMP/rare/performance-noexcept-move-constructor.cpp" <<'EOF'
struct A { A(A&&); A& operator=(A&&); };
struct B { B(B&&) noexcept; B& operator=(B&&) noexcept(false); };
struct C { C(C&&) = default; C& operator=(C&&) = delete; };
struct D { D(D&&) {} };
struct E { E(E&&) throw(); };
EOF
rare_case performance-noexcept-move-constructor c++17 <<'EOF'
1:12 move constructors should be marked noexcept
1:23 move assignment operators should be marked noexcept
4:12 move constructors should be marked noexcept
EOF

cat > "$TMP/rare/performance-noexcept-swap.cpp" <<'EOF'
struct A { void swap(A&); };
void swap(A&, A&);
struct B { void swap(B&) noexcept; friend void swap(B&, B&) noexcept(false) {} };
struct C { void swap(int); static void swap(C&, C&); };
EOF
rare_case performance-noexcept-swap c++17 <<'EOF'
1:17 swap functions should be marked noexcept
2:6 swap functions should be marked noexcept
EOF

cat > "$TMP/rare/performance-prefer-single-char-overloads.cpp" <<'EOF'
#include <string>
void f(std::string s) {
  s.find("a");
  s += "b";
  s.append("c");
  s.replace(0, 1, "d");
}
EOF
rare_case performance-prefer-single-char-overloads c++17 <<'EOF'
3:10 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
4:8 'operator+=' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character
EOF

cat > "$TMP/rare/performance-string-view-conversions.cpp" <<'EOF'
#include <string>
#include <string_view>
void take(std::string_view);
void f(std::string_view v) {
  take(std::string(v));
  take(std::string{v});
  std::string_view w = std::string(v);
  std::string s(v);
}
EOF
rare_case performance-string-view-conversions c++17 <<'EOF'
5:8 redundant conversion to 'std::string' (aka 'basic_string<char>') and then back to '__sv_type' (aka 'basic_string_view<char, std::char_traits<char>>')
6:8 redundant conversion to 'std::string' (aka 'basic_string<char>') and then back to '__sv_type' (aka 'basic_string_view<char, std::char_traits<char>>')
7:24 redundant conversion to 'std::string' (aka 'basic_string<char>') and then back to '__sv_type' (aka 'basic_string_view<char, std::char_traits<char>>')
EOF

cat > "$TMP/rare/performance-trivially-destructible.cpp" <<'EOF'
struct A { int x; ~A(); };
A::~A() = default;
struct B { ~B(); };
B::~B() {}
struct C { virtual ~C(); };
C::~C() = default;
struct E { ~E() = default; };
EOF
rare_case performance-trivially-destructible c++17 <<'EOF'
1:19 class 'A' can be made trivially destructible by defaulting the destructor on its first declaration
EOF

cat > "$TMP/rare/performance-type-promotion-in-math-fn.cpp" <<'EOF'
#include <cmath>
void f(float x, double d) {
  float a = ::sin(x);
  float b = ::sqrt(x);
  float c = std::sin(x);
  double e = ::sin(d);
  float g = ::pow(x, x);
  float h = ::pow(x, 2);
  float i = ::fmod(x, x);
  int j = ::abs(3);
  float k = ::fabs(x);
}
EOF
rare_case performance-type-promotion-in-math-fn c++17 <<'EOF'
3:13 call to 'sin' promotes float to double
4:13 call to 'sqrt' promotes float to double
7:13 call to 'pow' promotes float to double
9:13 call to 'fmod' promotes float to double
11:13 call to 'fabs' promotes float to double
EOF

cat > "$TMP/rare/performance-use-std-move.cpp" <<'EOF'
#include <string>
struct A { std::string s; void set(std::string v) { s = v; } };
void f(std::string a, std::string& b) { b = a; }
EOF
rare_case performance-use-std-move c++17 <<'EOF'
EOF

# A literal address is accepted, a computed one or a named constant is not.
cat > "$TMP/rare/int-to-ptr-constants.cpp" <<'CPP'
constexpr long K = 64;
#define ADDR 0x2000
void f(long y) {
  int* a = reinterpret_cast<int*>(0x1000);
  int* b = reinterpret_cast<int*>(0x1000 + 4);
  int* c = reinterpret_cast<int*>(K);
  int* d = (int*)ADDR;
  int* e = (int*)(16);
  int* g = (int*)sizeof(long);
  int* h = (int*)-1;
  void* z = (void*)0;
}
CPP
assert_eq "no-int-to-ptr on constant operands" "$("$BIN" --semantic --checks='-*,performance-no-int-to-ptr' "$TMP/rare/int-to-ptr-constants.cpp" -- -std=c++17 | cut -d: -f2 | tr '\n' ' ')" "5 6 8 9 10 "

cat > "$TMP/rare/bugprone-compare-pointer-to-member-virtual-function.cpp" <<'EOF'
struct A { virtual void f(); void g(); virtual ~A(); };
struct B : A { void h(); void f() override; };
struct C : A { };
using P = void (A::*)();
bool t1(P p) { return p == &A::f; }
bool t2(P p) { return &A::f != p; }
bool t3(P p) { return p == &A::g; }
bool t4() { return &A::g == &A::f; }
bool t5(void (B::*p)()) { return p == &B::f; }
bool t6(void (C::*p)()) { return p == &C::f; }
bool t7(P p) { return p == nullptr; }
template <class T> bool t8(P p) { return p == &T::f; }
bool u(P p) { return t8<A>(p); }
EOF
rare_case bugprone-compare-pointer-to-member-virtual-function c++17 <<'EOF'
5:25 comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality.
6:29 comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality.
7:25 comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality.
8:26 comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality.
9:36 comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality.
10:36 comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality.
12:44 comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality.
EOF

cat > "$TMP/rare/bugprone-incorrect-enable-shared-from-this.cpp" <<'EOF'
#include <memory>
struct A : std::enable_shared_from_this<A> {};
class B : private std::enable_shared_from_this<B> {};
class C : std::enable_shared_from_this<C> {};
struct D : protected std::enable_shared_from_this<D> {};
struct E : public B {};
template <class T> struct F : private std::enable_shared_from_this<T> {};
class G : virtual std::enable_shared_from_this<G> {};
struct H : private A {};
F<int> f;
EOF
rare_case bugprone-incorrect-enable-shared-from-this c++17 <<'EOF'
3:7 'B' is not publicly inheriting from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public
4:7 'C' is not publicly inheriting from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public
5:8 'D' is not publicly inheriting from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public
7:27 'F<int>' is not publicly inheriting from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public
8:7 'G' is not publicly inheriting from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public
9:8 'H' is not publicly inheriting from 'A' which inherits from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public
EOF

cat > "$TMP/rare/bugprone-invalid-enum-default-initialization.cpp" <<'EOF'
enum A { A1 = 1, A2 };
enum class B { X = 5 };
enum C { C0, C1 };
struct S { A a; B b{}; C c; };
void f() {
  A a{};
  B b = B();
  C c{};
  S s{};
  A arr[3] = {};
  B x = static_cast<B>(0);
  A y = A();
  B z{};
  A u;
}
struct T { A a = A(); B b; T() : b() {} };
EOF
rare_case bugprone-invalid-enum-default-initialization c++17 <<'EOF'
4:20 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
6:6 enum value of type 'A' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
7:9 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
9:6 enum value of type 'A' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
10:14 enum value of type 'A' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
12:9 enum value of type 'A' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
13:6 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
16:18 enum value of type 'A' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
16:35 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
EOF

cat > "$TMP/rare/bugprone-parent-virtual-call.cpp" <<'EOF'
struct A { virtual void f(); void g(); };
struct B : A { void f() override; };
struct C : B { void f() override { A::f(); B::f(); A::g(); this->A::f(); } };
namespace n { struct X { virtual int v(int); }; struct Y : X { int v(int) override; }; struct Z : Y { int v(int i) override { return X::v(i) + Y::v(i); } }; }


typedef A AA;
struct D : B { void h() { AA::f(); } };
EOF
rare_case bugprone-parent-virtual-call c++17 <<'EOF'
3:36 qualified name 'A::f' refers to a member overridden in subclass; did you mean 'B'?
3:66 qualified name 'this->A::f' refers to a member overridden in subclass; did you mean 'B'?
4:134 qualified name 'X::v' refers to a member overridden in subclass; did you mean 'n::Y'?
8:27 qualified name 'AA::f' refers to a member overridden in subclass; did you mean 'B'?
EOF

# Only an instantiated body is there to look at.
cat > "$TMP/rare/bugprone-parent-virtual-call.cpp" <<'EOF'
struct A { virtual void f(); };
struct B : A { void f() override; };
template <class T> struct TB : T { void g() { A::f(); this->A::f(); } };
void use(TB<B>& t) { t.g(); }
EOF
rare_case bugprone-parent-virtual-call c++17 <<'EOF'
3:47 qualified name 'A::f' refers to a member overridden in subclass; did you mean 'B'?
3:61 qualified name 'this->A::f' refers to a member overridden in subclass; did you mean 'B'?
EOF

cat > "$TMP/rare/bugprone-invalid-enum-default-initialization.cpp" <<'EOF'
enum class B { X = 5 };
struct S { B a = {}; B b{B()}; B c = B{}; B d = static_cast<B>(0); B e[2] = {}; B f = B::X; B g; };
struct T { B b; B c; T() : b{}, c(B()) {} };
struct U { B b; B c[3]; U() : b(), c{} {} };
struct V { B b; V(int) : b(B::X) {} V() : b{} {} };
template <class X> struct W { B b{}; W() : b() {} };
W<int> w;
struct P { B m; }; struct Q { P p{}; P q = P(); P r; Q() : r() {} };
EOF
rare_case bugprone-invalid-enum-default-initialization c++17 <<'EOF'
2:18 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
2:26 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
2:39 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
2:77 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
3:29 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
3:35 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
4:32 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
4:37 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
5:44 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
6:34 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
6:45 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
8:34 enum value of type 'B' initialized with invalid value of 0, enum doesn't have a zero-value enumerator
EOF

cat > "$TMP/rare/bugprone-capturing-this-in-member-variable.cpp" <<'EOF'
#include <functional>
struct A { int x; std::function<void()> f = [this] { x++; }; A() {} };
struct B { int x; std::function<void()> f = [this] { x++; }; };
struct C { int x; std::function<void()> f = [this] { x++; }; C(int) {} };
struct D { int x; std::function<void()> f = [this] { x++; }; D() = default; };
struct E { int x; std::function<void()> f{[this] { x++; }}; };
struct F { int x; std::function<void()> f = [this] { x++; }; F& operator=(const F&) = delete; };
struct G { int x; std::function<void()> f = [this] { x++; }; G(const G&) = delete; };
struct H { int x; std::function<void()> f = [=] { x++; }; std::function<void()> g = [&] { x++; }; };
struct I { int x; std::function<void()> f = std::function<void()>([this] { x++; }); };
struct J { int x; static std::function<void()> f; };
template <class T> struct K { int x; std::function<void()> f = [this] { x++; }; };
K<int> k;
struct L { int x; decltype([] {}) m; };
void g() { B b; H h; E e; }
EOF
rare_case bugprone-capturing-this-in-member-variable c++20 <<'EOF'
2:45 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
3:45 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
4:45 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
5:45 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
6:43 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
7:45 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
8:45 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
9:45 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
10:67 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
12:64 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
EOF

cat > "$TMP/rare/bugprone-capturing-this-in-member-variable.cpp" <<'EOF'
#include <functional>
struct X1 { int x; std::function<void()> f = [this] { x++; }; X1(const X1&) = delete; };
struct X2 { int x; std::function<void()> f = [this] { x++; }; X2(X2&&) = delete; };
struct X3 { int x; std::function<void()> f = [this] { x++; }; X3(const X3&); X3(X3&&); };
struct X4 { int x; std::function<void()> f = [this] { x++; }; X4(const X4&) = delete; X4(X4&&) = delete; };
struct X5 { int x; std::function<void()> f = [this] { x++; }; X5(const X5&) = default; X5(X5&&) = default; };
struct X6 { int x; std::function<void()> f = [this] { x++; }; X6(const X6&) = delete; X6(X6&&) = default; };
struct X7 { int x; std::function<void()> f = [this] { x++; }; X7& operator=(const X7&) = delete; X7& operator=(X7&&) = delete; };
struct X8 { int x; std::function<void()> f = [this] { x++; }; X8(const X8&) = delete; X8& operator=(X8&&) = delete; };
struct X9 { int x; std::function<void()> f = [this] { x++; }; X9(const X9&);  };
struct X10 { int x; std::function<void()> f = [this] { x++; }; X10(X10&&); X10(const X10&) = delete; };
EOF
rare_case bugprone-capturing-this-in-member-variable c++20 <<'EOF'
2:46 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
6:46 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
7:46 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
10:46 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
EOF

cat > "$TMP/rare/bugprone-stringview-nullptr.cpp" <<'EOF'
#include <string_view>
#include <vector>
struct S { std::string_view a; std::string_view b; };
void g(S);
void f() {
  std::string_view arr[] = {nullptr, ""};
  std::string_view arr2[2] = {std::string_view(nullptr)};
  S s{nullptr, nullptr};
  S t = {"", nullptr};
  std::vector<std::string_view> v{nullptr};
  std::string_view arr3[1][1] = {{nullptr}};
  S u[] = {{nullptr}};
  g({nullptr});
  auto* p = new std::string_view[1]{nullptr};
}
EOF
rare_case bugprone-stringview-nullptr c++17 <<'EOF'
7:48 constructing basic_string_view from null is undefined; replace with the default constructor
EOF

cat > "$TMP/rare/bugprone-too-small-loop-variable.cpp" <<'EOF'
int a[10]; long arr[5];
constexpr long K = 5; const int L = 100000; constexpr unsigned long Big = 100;
enum E { e1 = 3 };
void f(int n) {
  for (short s = 0; s < sizeof(int); ++s) {}
  for (short s = 0; s < sizeof(a) / sizeof(a[0]); ++s) {}
  for (short s = 0; s < K; ++s) {}
  for (short s = 0; s < L; ++s) {}
  for (short s = 0; s < 100L; ++s) {}
  for (short s = 0; s < 10 * 10L; ++s) {}
  for (short s = 0; s < sizeof(int) * 2; ++s) {}
  for (short s = 0; s < n + sizeof(int); ++s) {}
  for (short s = 0; s < 100000; ++s) {}
  for (short s = 0; s < alignof(long); ++s) {}
  for (short s = 0; s < (long)5; ++s) {}
  for (short s = 0; s < Big; ++s) {}
  for (short s = 0; s <= n - 1; ++s) {}
  for (short s = 0; s < e1; ++s) {}
}
EOF
rare_case bugprone-too-small-loop-variable c++17 <<'EOF'
5:21 loop variable has narrower type 'short' than iteration's upper bound '__size_t'
6:21 loop variable has narrower type 'short' than iteration's upper bound '__size_t'
11:21 loop variable has narrower type 'short' than iteration's upper bound '__size_t'
12:21 loop variable has narrower type 'short' than iteration's upper bound '__size_t'
14:21 loop variable has narrower type 'short' than iteration's upper bound '__size_t'
15:21 loop variable has narrower type 'short' than iteration's upper bound 'long'
17:21 loop variable has narrower type 'short' than iteration's upper bound 'int'
EOF

cat > "$TMP/rare/bugprone-too-small-loop-variable.cpp" <<'EOF'
constexpr int L = 100000; constexpr long M = 40000; enum E { big = 100000, small = 3 };
void f(int n) {
  for (short s = 0; s < L; ++s) {}
  for (short s = 0; s < 100000; ++s) {}
  for (short s = 0; s < big; ++s) {}
  for (short s = 0; s < M; ++s) {}
  for (short s = 0; s < (int)100000; ++s) {}
  for (short s = 0; s < L + 1; ++s) {}
  for (short s = 0; s < n + 1; ++s) {}
  for (short s = 0; s < small + 1; ++s) {}
  for (short s = 0; s < 3L + sizeof(int); ++s) {}
  for (short s = 0; s <= 32767; ++s) {}
  for (short s = 0; s <= 32768; ++s) {}
  for (unsigned char s = 0; s < 256; ++s) {}
  for (short s = 0; s < sizeof(short); ++s) {}
  for (short s = 0; s < __SIZEOF_INT__; ++s) {}
}
EOF
rare_case bugprone-too-small-loop-variable c++17 <<'EOF'
7:21 loop variable has narrower type 'short' than iteration's upper bound 'int'
9:21 loop variable has narrower type 'short' than iteration's upper bound 'int'
11:21 loop variable has narrower type 'short' than iteration's upper bound '__size_t'
15:21 loop variable has narrower type 'short' than iteration's upper bound '__size_t'
EOF

cat > "$TMP/rare/bugprone-string-constructor.cpp" <<'EOF'
#include <string_view>
#include <string>
void f() {
  std::string_view m("abc", -1);
  std::string_view o("abc", 100);
}
std::string_view g("abc", 100);
EOF
rare_case bugprone-string-constructor c++17 <<'EOF'
4:20 negative value used as length parameter
5:20 length is bigger than string literal size
7:18 length is bigger than string literal size
EOF

cat > "$TMP/rare/readability-qualified-auto.cpp" <<'EOF'
int* p();
void f() {
  auto a = p(), b = p();
  auto c = p();
  auto* d = p(), *e = p();
  const auto f = p(), g = p();
  for (auto h = p(), i = p(); h != i; ++h) {}
  auto& j = a, &k = b;
  auto l = 1, m = 2;
}
EOF
rare_case readability-qualified-auto c++17 <<'EOF'
4:3 'auto c' can be declared as 'auto *c'
EOF

cat > "$TMP/rare/modernize-use-auto.cpp" <<'EOF'
#include <string>
#include <algorithm>
struct S { S(int); S(const char*); };
typedef long Lng;
void f(int a, double d) {
  std::string s = static_cast<std::string>("x");
  std::string t = static_cast<std::string>(std::string("x"));
  S u = static_cast<S>(1);
  const std::string& v = static_cast<std::string>("x");
  unsigned long w = static_cast<unsigned long>(std::clamp(a, 0, 10));
  long long w2 = static_cast<long long>(std::max(a, 0));
  unsigned long w3 = static_cast<unsigned long>(a);
  long long w4 = static_cast<long long>(std::min(d, 0.0));
  unsigned long w5 = static_cast<unsigned long>(std::clamp(d, 0.0, 10.0));
  unsigned long w6 = static_cast<unsigned long>(std::clamp<int>(a, 0, 10));
  std::string s2 = static_cast<const char*>("x");
}
EOF
rare_case modernize-use-auto c++17 <<'EOF'
12:3 use auto when initializing with a cast to avoid duplicating the type name
EOF

cat > "$TMP/rare/modernize-use-auto.cpp" <<'EOF'
#include <algorithm>
const int& r(const int&);
int v(int);
int& r2();
template <class T> const T& tr(const T&);
void f(int a, const int* p, long q) {
  long long x = static_cast<long long>(r(a));
  long long y = static_cast<long long>(v(a));
  long long z = static_cast<long long>(r2());
  long long w = static_cast<long long>(*p);
  long long m = static_cast<long long>(tr(a));
  long long n = static_cast<long long>(std::max(a, 0));
  long long o = static_cast<long long>(a + 1);
  unsigned b = static_cast<unsigned>(q);
  long long k = static_cast<long long>(r(1));
}
EOF
rare_case modernize-use-auto c++17 <<'EOF'
7:3 use auto when initializing with a cast to avoid duplicating the type name
8:3 use auto when initializing with a cast to avoid duplicating the type name
9:3 use auto when initializing with a cast to avoid duplicating the type name
10:3 use auto when initializing with a cast to avoid duplicating the type name
11:3 use auto when initializing with a cast to avoid duplicating the type name
13:3 use auto when initializing with a cast to avoid duplicating the type name
14:3 use auto when initializing with a cast to avoid duplicating the type name
EOF

cat > "$TMP/rare/modernize-use-auto.cpp" <<'EOF'
struct Plain { int a; };
struct Derived : Plain {};
void f(Plain p, Derived d, Plain* q) {
  Plain x = static_cast<Plain>(p);
  Plain y = static_cast<Plain>(d);
  Plain z = static_cast<Plain>(*q);
  Plain& r = static_cast<Plain&>(d);
}
EOF
rare_case modernize-use-auto c++17 <<'EOF'
4:3 use auto when initializing with a cast to avoid duplicating the type name
5:3 use auto when initializing with a cast to avoid duplicating the type name
6:3 use auto when initializing with a cast to avoid duplicating the type name
7:3 use auto when initializing with a cast to avoid duplicating the type name
EOF
