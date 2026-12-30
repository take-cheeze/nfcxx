# bugprone: sourced by ../run.sh (uses $BIN, $TMP and the assert_ helpers).
# The expected lines are what clang-tidy 23 prints for the same file.

# bp_check <fixture> <std> <checks>, the expected `line:col: message [check]` on stdin.
bp_check() {
  local got want
  want=$(cat)
  got=$("$BIN" "--checks=-*,$3" "$TMP/$1" -- "-std=$2" 2>&1 |
    sed -n 's/^.*'"$1"':\([0-9]*:[0-9]*: \)warning: /\1/p' | sort -t: -k1n -k2n)
  assert_eq "$1 $3" "$got" "$want"
}

cat > "$TMP/bp_b.cpp" <<'EOF'
namespace std { struct bad_alloc {}; struct exception {}; }
struct S { int x; };
void f(S *, S *);
struct P { S *a; S *b; };
void g() {
  try {
    f(new S, new S);
    P p{new S, new S};
    int n = (new S)->x + (new S)->x;
  } catch (std::bad_alloc &) {}
  try { f(new S, new S); } catch (...) {}
}
void h() noexcept { S *p = new S; delete p; }
void h2() throw() { S *p = new S[3]; }
void h3() noexcept { try { S *p = new S; } catch (const std::bad_alloc &) {} S *q = new S; }
enum E1 { A1 = 1, B1 = 2, C1 = 4 };
enum E2 { A2 = 1, B2 = 2, C2 = 3 };
enum E3 { X3 = 8, Y3 = 16, Z3 = 32 };
void en(int k, E1 e1) {
  int r = A1 | A2;
  r = B1 | X3;
  r = B2 | B1;
  r = A1 + A2;
  e1 = static_cast<E1>(e1 | C2);
  r |= C2;
  r = e1 | A2;
  r = X3 + B2;
}
EOF

bp_check bp_b.cpp c++17 'bugprone-multiple-new-in-one-expression,bugprone-unhandled-exception-at-new,bugprone-suspicious-enum-usage' <<'EOF'
7:7: memory allocation may leak if an other allocation is sequenced after it and throws an exception; order of these allocations is undefined [bugprone-multiple-new-in-one-expression]
11:11: memory allocation may leak if an other allocation is sequenced after it and throws an exception; order of these allocations is undefined [bugprone-multiple-new-in-one-expression]
13:28: missing exception handler for allocation failure at 'new' [bugprone-unhandled-exception-at-new]
14:28: missing exception handler for allocation failure at 'new' [bugprone-unhandled-exception-at-new]
15:85: missing exception handler for allocation failure at 'new' [bugprone-unhandled-exception-at-new]
20:14: enum values are from different enum types [bugprone-suspicious-enum-usage]
22:10: enum values are from different enum types [bugprone-suspicious-enum-usage]
24:27: enum values are from different enum types [bugprone-suspicious-enum-usage]
26:10: enum values are from different enum types [bugprone-suspicious-enum-usage]
EOF

cat > "$TMP/bp_a.cpp" <<'EOF'
// forward-declaration-namespace
namespace na { struct A; struct B {}; class C; }
namespace nb { class A {}; struct B; struct D; }
namespace nc { struct D; }
// multiple-new / unhandled exception
struct S { int x; };
struct P { S *a; S *b; };
void f(S *, S *);
void g() {
  f(new S, new S);
  P p{new S, new S};
  S *q = new S;
  S *r = new S, *t = new S;
}
// swapped-arguments
void sw(int, double);
void h(int i, double d, float fl, bool b) {
  sw(d, i);
  sw(2.0, 3);
  sw(i, d);
  sw(b, fl);
}
// too-small-loop-variable
void loops(long n, int m, unsigned u) {
  for (short i = 0; i < n; ++i) {}
  for (int i = 0; i < n; i++) {}
  for (short i = 0; m > i; i++) {}
  for (int i = 0; i < u; i++) {}
  for (char c = 0; c < 100; c++) {}
}
// misplaced-widening-cast
void w(int a, int b) {
  long x = (long)(a * b);
  long y = static_cast<long>(a + b);
  long z = (long)a * b;
  long s = (long)(a << 3);
  long v;
  v = (long)(a * b);
}
long ret(int a) { return (long)(a * 1000); }
// suspicious-enum-usage
enum E1 { A1 = 1, B1 = 2, C1 = 4 };
enum E2 { A2 = 1, B2 = 2, C2 = 3 };
enum E3 { X3 = 8, Y3 = 16, Z3 = 32 };
void en(int k) {
  int r = A1 | B1;
  r = A1 | X3;
  r = B2 | X3;
  r = A1 + Y3;
}
// multi-level-implicit-pointer-conversion
void vp(void *);
void ml(char **pp, int ***ppp, char *p) {
  vp(pp);
  void *v = ppp;
  vp(p);
  vp((void*)pp);
}
EOF

bp_check bp_a.cpp c++17 'bugprone-swapped-arguments,bugprone-too-small-loop-variable,bugprone-misplaced-widening-cast,bugprone-suspicious-enum-usage,bugprone-multi-level-implicit-pointer-conversion,bugprone-forward-declaration-namespace' <<'EOF'
2:23: no definition found for 'A', but a definition with the same name 'A' found in another namespace 'nb' [bugprone-forward-declaration-namespace]
3:35: no definition found for 'B', but a definition with the same name 'B' found in another namespace 'na' [bugprone-forward-declaration-namespace]
3:45: declaration 'D' is never referenced, but a declaration with the same name found in another namespace 'nc' [bugprone-forward-declaration-namespace]
4:23: declaration 'D' is never referenced, but a declaration with the same name found in another namespace 'nb' [bugprone-forward-declaration-namespace]
18:3: argument with implicit conversion from 'double' to 'int' followed by argument converted from 'int' to 'double', potentially swapped arguments. [bugprone-swapped-arguments]
19:3: argument with implicit conversion from 'double' to 'int' followed by argument converted from 'int' to 'double', potentially swapped arguments. [bugprone-swapped-arguments]
25:21: loop variable has narrower type 'short' than iteration's upper bound 'long' [bugprone-too-small-loop-variable]
27:25: loop variable has narrower type 'short' than iteration's upper bound 'int' [bugprone-too-small-loop-variable]
33:12: either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion [bugprone-misplaced-widening-cast]
34:12: either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion [bugprone-misplaced-widening-cast]
36:12: either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion [bugprone-misplaced-widening-cast]
38:7: either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion [bugprone-misplaced-widening-cast]
40:26: either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion [bugprone-misplaced-widening-cast]
54:6: multilevel pointer conversion from 'char **' to 'void *', please use explicit cast [bugprone-multi-level-implicit-pointer-conversion]
55:13: multilevel pointer conversion from 'int ***' to 'void *', please use explicit cast [bugprone-multi-level-implicit-pointer-conversion]
EOF

cat > "$TMP/bp_n.cpp" <<'EOF'
enum P { P1 = 1, P2 = 2, P4 = 4 };
enum N { N0 = 0, N1 = 1, N2 = 2, N3 = 3 };
enum H { H8 = 8, H16 = 16 };
enum B { B32 = 32, B33 = 33 };
void f(P p, N n, H h, B b, int i) {
  i = p | h;
  i = p | n;
  i = n + h;
  i = h | b;
  i = P1 | N0;
  i = p | N1;
  p = (P)(P1 | P2);
  i |= P1;
  p = P(p | H8);
  i = n & h;
  i = P4 + N1;
}
EOF

bp_check bp_n.cpp c++17 'bugprone-suspicious-enum-usage' <<'EOF'
7:9: enum values are from different enum types [bugprone-suspicious-enum-usage]
10:10: enum values are from different enum types [bugprone-suspicious-enum-usage]
11:9: enum values are from different enum types [bugprone-suspicious-enum-usage]
EOF

cat > "$TMP/bp_c.cpp" <<'EOF'
#include <algorithm>
#include <vector>
#include <numeric>
#include <memory>
#include <string_view>
#include <string>
#include <optional>
#include <iostream>
#include <set>
#include <unordered_map>
#include <functional>
// fold
void fold(std::vector<float> &v, std::vector<double> &d, std::vector<long long> &l) {
  auto a = std::accumulate(v.begin(), v.end(), 0);
  auto b = std::accumulate(d.begin(), d.end(), 0.0f);
  auto c = std::accumulate(l.begin(), l.end(), 0);
  auto e = std::accumulate(v.begin(), v.end(), 0.0f);
  auto f = std::reduce(d.begin(), d.end(), 0);
}
// shared from this
class A : public std::enable_shared_from_this<A> {};
class B : private std::enable_shared_from_this<B> {};
struct C : std::enable_shared_from_this<C> {};
class D : std::enable_shared_from_this<D> {};
class E : protected std::enable_shared_from_this<E> {};
class F : public A {};
// forwarding ref overload
struct Person {
  template <typename T> explicit Person(T &&t) {}
  template <typename T> Person(T &&t, int a = 1) {}
};
struct Person2 {
  template <typename T> explicit Person2(T &&t) {}
  Person2(const Person2 &) = default;
};
struct Person3 {
  template <typename T, typename = std::enable_if_t<std::is_integral_v<T>>> Person3(T &&t) {}
};
// move forwarding
template <class T> void fw(T &&t) { auto x = std::move(t); }
template <class T> void fw2(T &t) { auto x = std::move(t); }
template <class... T> void fw3(T &&...t) { auto x = std::make_tuple(std::move(t)...); }
// stringview nullptr
void sv() {
  std::string_view a(nullptr);
  std::string_view b = nullptr;
  std::string_view c{nullptr};
  std::string_view d = {};
  a = nullptr;
  bool q = a == nullptr;
  bool r = a != nullptr;
}
void take(std::string_view);
void sv2() { take(nullptr); }
// suspicious data
void cs(const char *);
void use(std::string_view s) {
  cs(s.data());
  std::string x(s.data());
  std::string y(s.data(), s.size());
  auto p = s.data();
  cs(s.substr(1).data());
}
// optional conversion
void io(std::optional<int>);
void opt(std::optional<int> o) {
  io(o.value());
  io(*o);
  std::optional<int> p = o.value();
  std::optional<int> q = *o;
  io(o);
}
// char ostream
void out(std::ostream &os, unsigned char u, signed char s, char c) {
  os << u;
  os << s;
  os << c;
  std::cout << static_cast<uint8_t>(1);
}
// nondeterministic
void it(std::unordered_map<int *, int> &m, std::set<int *> &s) {
  for (auto &p : m) {}
  for (auto *p : s) {}
  std::vector<int*> v;
  std::sort(v.begin(), v.end());
  std::unique(v.begin(), v.end());
}
EOF

bp_check bp_c.cpp c++17 'bugprone-fold-init-type,bugprone-stringview-nullptr,bugprone-suspicious-stringview-data-usage,bugprone-optional-value-conversion,bugprone-unintended-char-ostream-output,bugprone-incorrect-enable-shared-from-this,bugprone-forwarding-reference-overload,bugprone-move-forwarding-reference' <<'EOF'
14:12: folding type 'float' into type 'int' might result in loss of precision [bugprone-fold-init-type]
15:12: folding type 'double' into type 'float' might result in loss of precision [bugprone-fold-init-type]
16:12: folding type 'long long' into type 'int' might result in loss of precision [bugprone-fold-init-type]
18:12: folding type 'double' into type 'int' might result in loss of precision [bugprone-fold-init-type]
22:7: 'B' is not publicly inheriting from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public [bugprone-incorrect-enable-shared-from-this]
24:7: 'D' is not publicly inheriting from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public [bugprone-incorrect-enable-shared-from-this]
25:7: 'E' is not publicly inheriting from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public [bugprone-incorrect-enable-shared-from-this]
29:34: constructor accepting a forwarding reference can hide the copy and move constructors [bugprone-forwarding-reference-overload]
30:25: constructor accepting a forwarding reference can hide the copy and move constructors [bugprone-forwarding-reference-overload]
33:34: constructor accepting a forwarding reference can hide the copy and move constructors [bugprone-forwarding-reference-overload]
40:46: forwarding reference passed to std::move(), which may unexpectedly cause lvalues to be moved; use std::forward() instead [bugprone-move-forwarding-reference]
45:20: constructing basic_string_view from null is undefined; replace with the default constructor [bugprone-stringview-nullptr]
46:24: constructing basic_string_view from null is undefined; replace with the default constructor [bugprone-stringview-nullptr]
47:22: constructing basic_string_view from null is undefined; replace with the default constructor [bugprone-stringview-nullptr]
49:7: assignment to basic_string_view from null is undefined; replace with the default constructor [bugprone-stringview-nullptr]
50:12: comparing basic_string_view to null is undefined; replace with the emptiness query [bugprone-stringview-nullptr]
51:12: comparing basic_string_view to null is undefined; replace with the emptiness query [bugprone-stringview-nullptr]
54:19: passing null as basic_string_view is undefined; replace with the empty string [bugprone-stringview-nullptr]
58:8: result of a `data()` call may not be null terminated, provide size information to the callee to prevent potential issues [bugprone-suspicious-stringview-data-usage]
59:19: result of a `data()` call may not be null terminated, provide size information to the callee to prevent potential issues [bugprone-suspicious-stringview-data-usage]
62:18: result of a `data()` call may not be null terminated, provide size information to the callee to prevent potential issues [bugprone-suspicious-stringview-data-usage]
67:6: conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
68:6: conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
69:26: conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
70:26: conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
78:13: 'uint8_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
EOF

cat > "$TMP/bp_d.cpp" <<'EOF'
#include <algorithm>
#include <vector>
#include <set>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <iostream>
#include <cstdint>
void it(std::unordered_map<int *, int> &m, std::unordered_set<int *> &s, std::set<int*> &o) {
  for (auto &p : m) {}
  for (auto *p : s) {}
  for (int *p : s) {}
  for (auto p : o) {}
  std::vector<int*> v;
  std::sort(v.begin(), v.end());
  std::stable_sort(v.begin(), v.end());
  std::partition(v.begin(), v.end(), [](int*p){return p;});
  std::sort(v.begin(), v.end(), [](int*a, int*b){return a<b;});
}
void out(std::ostream &os, unsigned char u, signed char s, uint8_t w, int8_t z, const uint8_t &r) {
  os << u;
  os << s;
  os << w;
  os << z;
  os << r;
  os << w + 1;
  os << (uint8_t)3;
  std::cout << "x" << w;
}
struct U { uint8_t m; unsigned char n; };
void out2(U x) { std::cout << x.m << x.n; std::wcout << x.m; }
EOF

bp_check bp_d.cpp c++17 'bugprone-unintended-char-ostream-output' <<'EOF'
23:6: 'uint8_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
24:6: 'int8_t' (aka 'signed char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
25:6: 'uint8_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
27:6: 'uint8_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
28:20: 'uint8_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
31:28: 'uint8_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
31:35: 'unsigned char' passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
EOF

cat > "$TMP/bp_e.cpp" <<'EOF'
#include <iostream>
#include <cstdint>
unsigned char g; signed char gs;
typedef unsigned char byte_t;
void a1(std::ostream &os, unsigned char u) {
  os << u;
  os << g;
  os << gs;
  unsigned char l = 0;
  os << l;
  byte_t b = 0;
  os << b;
  const unsigned char cu = 1;
  os << cu;
  os << static_cast<unsigned char>(1);
  unsigned char *p = &l;
  os << *p;
  os << p[0];
}
EOF

bp_check bp_e.cpp c++17 'bugprone-unintended-char-ostream-output' <<'EOF'
12:6: 'byte_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
17:6: 'unsigned char' passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
18:6: 'unsigned char' passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
EOF

cat > "$TMP/bp_f2.cpp" <<'EOF'
#include <algorithm>
#include <vector>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <set>
std::unordered_set<int*> g;
void it(std::unordered_map<int*,int> &r, const std::unordered_set<int*> &cr) {
  int *arr[3];
  std::sort(arr, arr+3);
  std::stable_sort(arr, arr+3);
  std::partial_sort(arr, arr+1, arr+3);
  std::nth_element(arr, arr+1, arr+3);
  std::is_sorted(arr, arr+3);
  std::unique(arr, arr+3);
  std::partition(arr, arr+3, [](int*p){return p!=nullptr;});
  std::sort(arr, arr+3, [](int*p, int*q){return *p<*q;});
  for (auto &x : r) {}
  for (int *x : cr) {}
  for (int *x : g) {}
  std::unordered_map<int*,int> m; for (auto &x : m) {}
  std::unordered_multiset<char*> ms; for (char *x : ms) {}
  std::set<int*> os; for (int *x : os) {}
}
EOF

bp_check bp_f2.cpp c++17 'bugprone-nondeterministic-pointer-iteration-order' <<'EOF'
20:17: iteration of pointers is nondeterministic [bugprone-nondeterministic-pointer-iteration-order]
21:50: iteration of pointers is nondeterministic [bugprone-nondeterministic-pointer-iteration-order]
22:53: iteration of pointers is nondeterministic [bugprone-nondeterministic-pointer-iteration-order]
EOF

cat > "$TMP/bp_g.cpp" <<'EOF'
#include <cstring>
#include <new>
#include <string>
#include <vector>
#include <algorithm>
#include <memory>
#include <functional>
// pointer arithmetic
struct Base { virtual ~Base(); int x; };
struct Der : Base { int y; };
struct Fin final : Base {};
struct Plain { int x; };
void pa(Base *b, Der *d, Fin *f, Plain *p, int i) {
  b += 1;
  b = b + i;
  int v = b[i].x;
  d++;
  --b;
  f += 1;
  p += 1;
  Base arr[3]; arr[1].x = 0;
  auto q = d - 1;
  long n = d - d;
  int w = i[b].x;
}
// enum default init
enum class E { A = 1, B = 2 };
enum Z { Z0 = 0, Z1 = 1 };
enum class Y : int { P = 3, Q };
struct SE { E e; int i; };
void en() {
  E a{};
  E b = E();
  Z c{};
  E d;
  SE s{};
  SE s2 = {E::A};
  Y arr[3] = {Y::P};
  E *p = new E();
  std::vector<E> v(3);
}
// raw memory
struct NT { std::string s; };
struct TC { int a; };
void rm(NT *n, NT *m, TC *t) {
  std::memset(n, 0, sizeof(NT));
  std::memcpy(n, m, sizeof(NT));
  std::memcmp(n, m, sizeof(NT));
  std::memmove(t, t, sizeof(TC));
  memset(t, 0, sizeof(TC));
}
// bitwise pointer cast
void bc(float *f, int i) {
  int *p;
  std::memcpy(&p, &f, sizeof(p));
  float *g;
  std::memcpy(&g, &f, sizeof(g));
  long l;
  std::memcpy(&l, &f, sizeof(l));
}
// pmf compare
struct V { virtual void f(); void g(); virtual void h(); };
bool cmp(void (V::*p)()) {
  bool a = p == &V::f;
  bool b = p != &V::g;
  bool c = &V::h == p;
  bool d = p == nullptr;
  return a && b && c && d;
}
// capturing this
struct Cap { std::function<void()> cb; int x;
  Cap() : cb([this] { x++; }) {}
};
struct Cap2 { std::function<void()> cb; int x;
  Cap2() : cb([&] { x++; }) {}
  Cap2(const Cap2&) = delete; Cap2(Cap2&&) = delete;
};
struct Cap3 { std::function<void()> cb; int x = 0;
  Cap3() { cb = [=] { x++; }; }
};
// misleading setter
class M { int *p; int q; public:
  void setP(int &v) { *p = v; }
  void setQ(int &v) { q = v; }
  void set_p(int v) { *p = v; }
  void setR(const int &v) { *p = v; }
};
// crtp
template <class T> class CR {};
class A : CR<A> {};
template <class T> class CR2 { public: CR2() = default; };
class A2 : CR2<A2> {};
template <class T> class CR3 { CR3() = default; };
class A3 : CR3<A3> { };
template <class T> class CR4 { CR4() = default; friend T; };
class A4 : CR4<A4> { };
template <class T> class CR5 { protected: CR5() = default; };
class A5 : CR5<A5> { };
// tagged union
enum Tag { T1, T2, T3 };
struct TU { Tag tag; union { int a; float b; } u; };
struct TU2 { Tag tag; union { int a; float b; char c; char d; } u; };
struct TU3 { Tag tag; union { int a; float b; char c; } u; };
// missing end
void me(std::vector<int> &v, int *a) {
  if (std::find(v.begin(), v.end(), 1) != v.end()) {}
  if (std::find(a, a + 3, 1)) {}
  while (std::lower_bound(a, a+3, 1) == nullptr) {}
  bool b = !std::find_if(a, a+3, [](int x){return x;});
  bool c = std::search(a, a+3, a, a+1);
  auto it = std::find(a, a+3, 2);
  if (std::min_element(a, a+3)) {}
}
// overaligned new
struct alignas(128) OA { int x; };
void ov() { OA *p = new OA; OA *q = new OA[2]; }
EOF

bp_check bp_g.cpp c++17 'bugprone-pointer-arithmetic-on-polymorphic-object,bugprone-bitwise-pointer-cast,bugprone-compare-pointer-to-member-virtual-function,bugprone-missing-end-comparison,bugprone-crtp-constructor-accessibility,bugprone-tagged-union-member-count,bugprone-capturing-this-in-member-variable,bugprone-invalid-enum-default-initialization' <<'EOF'
14:3: pointer arithmetic on polymorphic object of type 'Base' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
15:7: pointer arithmetic on polymorphic object of type 'Base' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
16:11: pointer arithmetic on polymorphic object of type 'Base' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
17:3: pointer arithmetic on polymorphic object of type 'Der' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
18:5: pointer arithmetic on polymorphic object of type 'Base' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
22:12: pointer arithmetic on polymorphic object of type 'Der' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
23:12: pointer arithmetic on polymorphic object of type 'Der' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
24:13: pointer arithmetic on polymorphic object of type 'Base' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
32:6: enum value of type 'E' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
33:9: enum value of type 'E' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
36:7: enum value of type 'E' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
38:14: enum value of type 'Y' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
55:3: do not use 'memcpy' to cast between pointers [bugprone-bitwise-pointer-cast]
57:3: do not use 'memcpy' to cast between pointers [bugprone-bitwise-pointer-cast]
64:14: comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality. [bugprone-compare-pointer-to-member-virtual-function]
65:14: comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality. [bugprone-compare-pointer-to-member-virtual-function]
66:18: comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality. [bugprone-compare-pointer-to-member-virtual-function]
72:14: 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free [bugprone-capturing-this-in-member-variable]
89:26: the implicit default constructor of the CRTP is publicly accessible; consider making it private and declaring the derived class as friend [bugprone-crtp-constructor-accessibility]
91:40: public constructor allows the CRTP to be constructed as a regular template class; consider making it private and declaring the derived class as friend [bugprone-crtp-constructor-accessibility]
93:26: the CRTP cannot be constructed from the derived class; consider declaring the derived class as friend [bugprone-crtp-constructor-accessibility]
97:43: protected constructor allows the CRTP to be inherited from as a regular template class; consider making it private and declaring the derived class as friend [bugprone-crtp-constructor-accessibility]
102:8: tagged union has more data members (4) than tags (3)! [bugprone-tagged-union-member-count]
107:7: result of standard algorithm used as 'bool'; did you mean to compare with the end iterator? [bugprone-missing-end-comparison]
109:13: result of standard algorithm used as 'bool'; did you mean to compare with the end iterator? [bugprone-missing-end-comparison]
110:12: result of standard algorithm used as 'bool'; did you mean to compare with the end iterator? [bugprone-missing-end-comparison]
112:7: result of standard algorithm used as 'bool'; did you mean to compare with the end iterator? [bugprone-missing-end-comparison]
EOF

cat > "$TMP/bp_o.cpp" <<'EOF'
struct V { virtual void f(); void g(); virtual void h(int); void k(int); };
struct W { void g(); };
bool cmp(void (V::*p)(), void (V::*q)(), void (W::*w)(), void (V::*r)(int)) {
  bool a = p != &V::g;
  bool b = p == q;
  bool c = w == &W::g;
  bool d = r == &V::k;
  bool e = p == 0;
  bool f = &V::g == &V::f;
  return a;
}
EOF

bp_check bp_o.cpp c++17 'bugprone-compare-pointer-to-member-virtual-function' <<'EOF'
4:14: comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality. [bugprone-compare-pointer-to-member-virtual-function]
7:14: comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality. [bugprone-compare-pointer-to-member-virtual-function]
9:18: comparing a pointer to member virtual function with other pointer is unspecified behavior, only compare it with a null-pointer constant for equality. [bugprone-compare-pointer-to-member-virtual-function]
EOF

cat > "$TMP/bp_j.cpp" <<'EOF'
#include <utility>
#include <stdexcept>
void f(int count, bool flag, int *ptr);
struct S { S(int width, int height); void m(int value_); };
void g(S &s) {
  f(/*count=*/1, /*flag=*/true, /*ptr=*/nullptr);
  f(/*cont=*/1, /*flg=*/true, /*xyz=*/nullptr);
  f(1, /* flag = */ false, /*other=*/0);
  s.m(/*value=*/1);
  s.m(/*valu=*/1);
  S t(/*height=*/1, /*width=*/2);
  S u{/*w=*/1, 2};
  f(/*Count=*/1, /*flag_=*/1, 0);
  f(1 /*count=*/, 1, 0);
  f(/*count*/1, 1, 0);
}
void h() noexcept { throw 1; }
void i1() noexcept { try { throw 1; } catch (...) {} }
void thrower() { throw std::runtime_error("x"); }
void i2() noexcept { thrower(); }
struct D { ~D() { throw 1; } };
struct M { M(M&&) { throw 1; } M &operator=(M&&) { thrower(); return *this; } };
void swap(int &, int &) { throw 1; }
int main() { throw 1; }
extern "C" void ex() throw() { throw 1; }
void i3() noexcept { try { thrower(); } catch (const std::exception &) {} }
void i4() noexcept { try { throw 1; } catch (const std::exception &) {} }
void i5() noexcept(false) { throw 1; }
struct D2 { ~D2() noexcept(false) {} D2(D2&&) noexcept(false) {} };
void swap(D2 &, D2 &) noexcept(false) {}
EOF

bp_check bp_j.cpp c++17 'bugprone-exception-escape,bugprone-unsafe-to-allow-exceptions,bugprone-argument-comment' <<'EOF'
7:5: argument name 'cont' in comment does not match parameter name 'count' [bugprone-argument-comment]
7:17: argument name 'flg' in comment does not match parameter name 'flag' [bugprone-argument-comment]
7:31: argument name 'xyz' in comment does not match parameter name 'ptr' [bugprone-argument-comment]
8:28: argument name 'other' in comment does not match parameter name 'ptr' [bugprone-argument-comment]
10:7: argument name 'valu' in comment does not match parameter name 'value_' [bugprone-argument-comment]
11:7: argument name 'height' in comment does not match parameter name 'width' [bugprone-argument-comment]
11:21: argument name 'width' in comment does not match parameter name 'height' [bugprone-argument-comment]
12:7: argument name 'w' in comment does not match parameter name 'width' [bugprone-argument-comment]
17:6: an exception may be thrown in function 'h' which should not throw exceptions [bugprone-exception-escape]
20:6: an exception may be thrown in function 'i2' which should not throw exceptions [bugprone-exception-escape]
21:12: an exception may be thrown in function '~D' which should not throw exceptions [bugprone-exception-escape]
22:12: an exception may be thrown in function 'M' which should not throw exceptions [bugprone-exception-escape]
22:35: an exception may be thrown in function 'operator=' which should not throw exceptions [bugprone-exception-escape]
23:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
24:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
25:17: an exception may be thrown in function 'ex' which should not throw exceptions [bugprone-exception-escape]
27:6: an exception may be thrown in function 'i4' which should not throw exceptions [bugprone-exception-escape]
29:13: function '~D2' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
29:38: function 'D2' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
30:6: function 'swap' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
EOF

cat > "$TMP/bp_k.cpp" <<'EOF'
enum E { A, B, C };
void f(E e, int i, bool b) {
  switch (e) { case A: break; case B: break; }
  switch (e) { case A: break; default: break; }
  switch (i) { case 1: break; case 2: break; }
  switch (i) { case 1: break; }
  switch (i) { default: break; }
  switch (i) { }
  switch (b) { case true: break; }
  switch (b) { case true: break; case false: break; }
  unsigned char c = i;
  switch (c) { case 1: break; }
  if (i > 0) {} else if (i < 0) {}
  if (i > 0) {} else if (i < 0) {} else {}
  if (i > 0) {}
  switch (e) { case A: case B: case C: break; }
}
EOF

bp_check bp_k.cpp c++17 'bugprone-unhandled-code-paths' <<'EOF'
5:3: potential uncovered code path; add a default label [bugprone-unhandled-code-paths]
EOF

cat > "$TMP/bp_l.cpp" <<'EOF'
enum E { A, B, C };
int g();
void f(int i, bool b, short s, long l, E e, unsigned u) {
  switch (i) { case 1: break; }
  switch (i) { case 1: case 2: break; }
  switch (s) { case 1: break; case 2: break; }
  switch (l) { case 1: break; case 2: break; }
  switch (u & 3) { case 0: break; case 1: break; }
  switch (g()) { case 1: break; case 2: break; }
  switch (+e) { case 1: break; case 2: break; }
  switch (static_cast<int>(e)) { case 1: break; case 2: break; }
  struct { E e; } q{}; switch (q.e) { case A: break; case B: break; }
  int *p = &i; switch (*p) { case 1: break; case 2: break; }
  switch (i + 1) { case 1: break; case 2: break; }
  switch (p[0]) { case 1: break; case 2: break; }
  struct W { int x; } w{}; switch (w.x) { case 1: break; case 2: break; }
  switch (char(i)) { case 1: break; case 2: break; }
}
EOF

bp_check bp_l.cpp c++17 'bugprone-unhandled-code-paths' <<'EOF'
5:3: potential uncovered code path; add a default label [bugprone-unhandled-code-paths]
6:3: potential uncovered code path; add a default label [bugprone-unhandled-code-paths]
7:3: potential uncovered code path; add a default label [bugprone-unhandled-code-paths]
EOF

cat > "$TMP/bp_m.cpp" <<'EOF'
class M { int &r; int q; public: int &pub;
  void setR(int *v) { r = *v; }
  void set_r(int *v) { this->r = *v; }
  void SetR(int *v) { r = *v; }
  void reset(int *v) { r = *v; }
  void set2(int *v) { r = *v; q = 0; }
  void setPub(int *v) { pub = *v; }
  void setC(const int *v) { r = *v; }
  void setQ(int *v) { q = *v; }
private:
  void setPriv(int *v) { r = *v; }
};
struct S { int x; };
struct N { S &s; void setS(S *v) { s = *v; } };
EOF

bp_check bp_m.cpp c++17 'bugprone-misleading-setter-of-reference' <<'EOF'
2:3: function 'setR' can be mistakenly used in order to change the reference 'r' instead of the value of it; consider not using a pointer as argument [bugprone-misleading-setter-of-reference]
3:3: function 'set_r' can be mistakenly used in order to change the reference 'r' instead of the value of it; consider not using a pointer as argument [bugprone-misleading-setter-of-reference]
4:3: function 'SetR' can be mistakenly used in order to change the reference 'r' instead of the value of it; consider not using a pointer as argument [bugprone-misleading-setter-of-reference]
5:3: function 'reset' can be mistakenly used in order to change the reference 'r' instead of the value of it; consider not using a pointer as argument [bugprone-misleading-setter-of-reference]
7:3: function 'setPub' can be mistakenly used in order to change the reference 'pub' instead of the value of it; consider not using a pointer as argument [bugprone-misleading-setter-of-reference]
11:3: function 'setPriv' can be mistakenly used in order to change the reference 'r' instead of the value of it; consider not using a pointer as argument [bugprone-misleading-setter-of-reference]
14:18: function 'setS' can be mistakenly used in order to change the reference 's' instead of the value of it; consider not using a pointer as argument [bugprone-misleading-setter-of-reference]
EOF

cat > "$TMP/bp_r.cpp" <<'EOF'
struct G1; struct G2 {};
namespace a::b { struct G1 {}; struct G2; struct R; struct F; template <class T> struct TT; struct TT2; }
namespace c { struct R {}; struct F {}; struct TT {}; template <class T> struct TT2 {}; R *x; }
namespace d { extern "C++" { struct R; } struct Q { friend struct F; struct R; }; }
EOF

bp_check bp_r.cpp c++17 'bugprone-forward-declaration-namespace' <<'EOF'
1:8: no definition found for 'G1', but a definition with the same name 'G1' found in another namespace 'a::b' [bugprone-forward-declaration-namespace]
2:39: no definition found for 'G2', but a definition with the same name 'G2' found in another namespace '(global)' [bugprone-forward-declaration-namespace]
2:50: no definition found for 'R', but a definition with the same name 'R' found in another namespace 'c' [bugprone-forward-declaration-namespace]
2:60: no definition found for 'F', but a definition with the same name 'F' found in another namespace 'c' [bugprone-forward-declaration-namespace]
EOF

cat > "$TMP/bp_s.cpp" <<'EOF'
#include <utility>
#include <type_traits>
struct A { template <class T> A(T &&v); template <class T, class U> A(T &&a, U &&b); };
struct B { template <class... T> B(T &&...v); };
struct C { template <class T> C(T &&v) requires true; };
struct D { template <class T> D(T &&v); D(const D &) = delete; D(D &&) = delete; };
struct E { template <class T> E(const T &&v); };
struct F { template <class T, class = typename std::enable_if<true>::type> F(T &&v); };
struct G { template <class T> G(T &&v, std::enable_if_t<true> * = nullptr); };
template <class T> struct H { H(T &&v); template <class U = T> H(U &&u, int = 0) {} };
struct I { template <class T> I(T v); template <class T> I(T &v); };
template <class T> void f(T &&t) { g(std::move(t)); g(move(t)); }
struct J { template <class T> void m(T &&x) { auto l = [&] { return std::move(x); }; } };
void k(int &&x) { auto y = std::move(x); }
auto lam = [](auto &&z) { return std::move(z); };
template <class T> struct K { void m(T &&t) { auto a = std::move(t); } };
template <class T> void f2(T &&t) { auto y = std::move(t.first); }
EOF

bp_check bp_s.cpp c++20 'bugprone-forwarding-reference-overload,bugprone-move-forwarding-reference' <<'EOF'
3:31: constructor accepting a forwarding reference can hide the copy and move constructors [bugprone-forwarding-reference-overload]
10:64: constructor accepting a forwarding reference can hide the copy and move constructors [bugprone-forwarding-reference-overload]
12:38: forwarding reference passed to std::move(), which may unexpectedly cause lvalues to be moved; use std::forward() instead [bugprone-move-forwarding-reference]
15:34: forwarding reference passed to std::move(), which may unexpectedly cause lvalues to be moved; use std::forward() instead [bugprone-move-forwarding-reference]
EOF

cat > "$TMP/bp_t.cpp" <<'EOF'
#include <memory>
class A : public std::enable_shared_from_this<A> {};
class G : private A {};
struct H : private A {};
template <class T> class CR { friend T; public: CR(); };
class X : CR<X> {};
enum Tag { T1, T2, TagCount };
struct TU { Tag tag; union { int a; float b; char c; } u; };
struct TU2 { Tag tag; int z; union { int a; float b; } u; };
enum T3 { X1 = 1, X2 = 1, X3 = 2 };
class TU3 { T3 tag; union U { int a; float b; char c; } u; };
struct TU4 { T3 tag; T3 tag2; union { int a; float b; char c; } u; };
union TU5 { T3 tag; };
EOF

bp_check bp_t.cpp c++17 'bugprone-incorrect-enable-shared-from-this,bugprone-crtp-constructor-accessibility,bugprone-tagged-union-member-count' <<'EOF'
3:7: 'G' is not publicly inheriting from 'A' which inherits from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public [bugprone-incorrect-enable-shared-from-this]
4:8: 'H' is not publicly inheriting from 'A' which inherits from 'std::enable_shared_from_this', which will cause unintended behaviour when using 'shared_from_this'; make the inheritance public [bugprone-incorrect-enable-shared-from-this]
5:49: public constructor allows the CRTP to be constructed as a regular template class; consider making it private [bugprone-crtp-constructor-accessibility]
8:8: tagged union has more data members (3) than tags (2)! [bugprone-tagged-union-member-count]
11:7: tagged union has more data members (3) than tags (2)! [bugprone-tagged-union-member-count]
EOF

cat > "$TMP/bp_u.cpp" <<'EOF'
enum class E { A = 1, B = 2 };
E glob{};
void en() {
  E a{};
  E b = E();
}
EOF

bp_check bp_u.cpp c++17 'bugprone-invalid-enum-default-initialization' <<'EOF'
2:7: enum value of type 'E' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
4:6: enum value of type 'E' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
5:9: enum value of type 'E' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
EOF

cat > "$TMP/bp_v.cpp" <<'EOF'
#include <cstdlib>
#include <cstdio>
#include <cwchar>
#include <inttypes.h>
void f(const char *s, FILE *fp, const wchar_t *w) {
  int i; unsigned u; float g; double d; long l; long long ll; unsigned long long ull; char c[8]; long double ld; size_t z; intmax_t im;
  atoi(s); std::atol(s); ::atoll(s); atof(s);
  sscanf(s, "%d", &i);
  scanf("%u", &u);
  fscanf(fp, "%f", &g);
  sscanf(s, "%lf", &d);
  sscanf(s, "%ld", &l);
  sscanf(s, "%lld", &ll);
  sscanf(s, "%llu", &ull);
  sscanf(s, "%7s %c", c, c);
  sscanf(s, "%*d %s", c);
  sscanf(s, "%Lf", &ld);
  sscanf(s, "%zu", &z);
  sscanf(s, "%jd", &im);
  sscanf(s, "%s %x", c, &u);
  sscanf(s, "%[0-9]%%d", c);
  swscanf(w, L"%d", &i);
  std::sscanf(s, "%5i", &i);
}
EOF

bp_check bp_v.cpp c++17 'bugprone-unchecked-string-to-number-conversion' <<'EOF'
7:3: 'atoi' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtol' instead [bugprone-unchecked-string-to-number-conversion]
7:12: 'atol' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtol' instead [bugprone-unchecked-string-to-number-conversion]
7:26: 'atoll' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtoll' instead [bugprone-unchecked-string-to-number-conversion]
7:38: 'atof' used to convert a string to a floating-point value, but function will not report conversion errors; consider using 'strtod' instead [bugprone-unchecked-string-to-number-conversion]
8:3: 'sscanf' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtol' instead [bugprone-unchecked-string-to-number-conversion]
9:3: 'scanf' used to convert a string to an unsigned integer value, but function will not report conversion errors; consider using 'strtoul' instead [bugprone-unchecked-string-to-number-conversion]
10:3: 'fscanf' used to convert a string to a floating-point value, but function will not report conversion errors; consider using 'strtof' instead [bugprone-unchecked-string-to-number-conversion]
11:3: 'sscanf' used to convert a string to a floating-point value, but function will not report conversion errors; consider using 'strtod' instead [bugprone-unchecked-string-to-number-conversion]
12:3: 'sscanf' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtol' instead [bugprone-unchecked-string-to-number-conversion]
13:3: 'sscanf' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtoll' instead [bugprone-unchecked-string-to-number-conversion]
14:3: 'sscanf' used to convert a string to an unsigned integer value, but function will not report conversion errors; consider using 'strtoull' instead [bugprone-unchecked-string-to-number-conversion]
17:3: 'sscanf' used to convert a string to a floating-point value, but function will not report conversion errors; consider using 'strtold' instead [bugprone-unchecked-string-to-number-conversion]
18:3: 'sscanf' used to convert a string to an unsigned integer value, but function will not report conversion errors; consider using 'strtoul' instead [bugprone-unchecked-string-to-number-conversion]
19:3: 'sscanf' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtoimax' instead [bugprone-unchecked-string-to-number-conversion]
20:3: 'sscanf' used to convert a string to an unsigned integer value, but function will not report conversion errors; consider using 'strtoul' instead [bugprone-unchecked-string-to-number-conversion]
23:3: 'sscanf' used to convert a string to an integer value, but function will not report conversion errors; consider using 'strtol' instead [bugprone-unchecked-string-to-number-conversion]
EOF

out_bp=$("$BIN" '--checks=-*,cert-ctr56-cpp' "$TMP/bp_g.cpp" -- -std=c++17 2>&1 || true)
assert_contains "cert-ctr56-cpp" "$out_bp" "pointer arithmetic on polymorphic object of type 'Base'"

# cert-flp30-c: the variable the condition tests and the increment sets is a
# floating one; an assembler label is reported at a variable's name only.
{
  cat >"$TMP/flp.cpp" <<'X'
void f(double fp, float a, int n) {
  for (float x = 0; x < 1; x += 0.1f) {}
  for (int i = 0; i < 52 && fp > 0; i++) {}
  for (; fp < 1; fp = fp + 1) {}
  for (; n < 3; a++) {}
  for (; a < 3; n++) {}
  for (; a < 3; a++, n++) {}
}
void g() __asm__("g_sym");
extern const char c __asm__("c_sym");
void (*p)(int) __asm__("p_sym");
void h() { __asm__ volatile("nop"); }
X
  out=$("$BIN" --semantic --checks='-*,cert-flp30-c,portability-no-assembler' "$TMP/flp.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "flp30 and assembler labels" "$out" "2:28 4:18 7:17 10:19 11:8 12:12 "
}

# Each declaration directly in namespace std or posix, as clang-tidy 23 places it.
{
  cat >"$TMP/stdns.cpp" <<'X'
namespace std {
void a() {}
void b(int);
inline void c() {}
int v;
extern int w;
struct S {};
struct D;
template <class T> struct hash;
template <class T> void g(T) {}
using U = int;
typedef int V;
enum E { X };
namespace y { int q; }
static_assert(true);
using ::printf;
}
struct M {};
namespace std { template <> struct hash<M> {}; void swap(M &, M &); }
namespace std __attribute__((visibility("default"))) { int vv; }
int std_like;
namespace posix { int p; }
namespace std::inner { int r; }
X
  out=$("$BIN" --semantic --checks='-*,cert-dcl58-cpp' "$TMP/stdns.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "std namespace modifications" "$out" "2:6 3:6 4:13 5:5 6:12 7:8 8:8 9:27 10:25 11:7 12:13 13:6 14:11 15:1 16:9 19:53 20:60 22:23 23:16 "
}

# What clang-tidy leaves alone: calls and casts as statements, floating self-comparisons,
# constant arrays, declarations of macros, stores through a pointer, chained returns.
{
  cat >"$TMP/quiet.cpp" <<'X'
#include <cstddef>
#include <vector>
#include <cstring>
struct L { L(int); ~L(); };
struct A { int a; ~A(); };
L mk(int); std::vector<int> dims(int);
void f(int n, std::size_t *size) {
  (void)dims(n);
  dims(n);
  mk(n);
  (void)L(n);
  L(1);
  L{2};
  A{1};
  A();

  *size = 0;
#define X(K, T) case K: { T v; std::memcpy(&v, size, sizeof v); break; }
  switch (n) {
    X(1, int)
    X(2, char)
  }
  int z;
#define Y int w;
  Y

}
static const char *const kD[] = {"a", "b"};
const char *const kE[] = {"a"};
static const char *kF[] = {"a"};
const int kG[2] = {1, 2};
struct V { static V number(double); V(); };
V g() { return V::number(0); }
bool h(const int *p, const int *q);
bool i(int a) {
  for (int k = 0; k < a; ++k)
    if (k == 3) return true;
  return false;
}
bool j(int a) {
  if (a == 1) return true;
  if (a == 2) return true;
  return false;
}
bool j2(int a) {
  if (a == 1) return true;
  return false;
}
bool k() {
  auto hit = [](int p) {
#if 1
    for (int x = 0; x < p; ++x)
      if (x == 2) return true;
#endif
    return false;
  };
  return hit(1);
}
int l(double t) { if (t != t || t > 1) return 1; return t == t; }
X
  out=$("$BIN" --semantic --checks='-*,bugprone-unused-raii,misc-redundant-expression,cppcoreguidelines-init-variables,cppcoreguidelines-avoid-non-const-global-variables,modernize-use-nullptr,readability-simplify-boolean-expr' "$TMP/quiet.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "what stays quiet" "$out" "12:3 13:3 15:3 23:7 30:20 46:22 "
}

# Lambdas: only one converted to a function pointer (as __invoke) or an operator() of other than two parameters.
# Expected lines are clang-tidy 23's.
echo "=== swappable: bugprone-easily-swappable-parameters ==="
mkdir -p "$TMP/swappable"
cat > "$TMP/swappable/swappable_a.cpp" <<'END'
#include <cmath>
int take(float (*f)(float, float));
int g(int a) {
  auto add = [&](int x, int y) { int c = x; c += y; return c; };
  take([](float y, float x) { return std::atan2(y, x); });
  take([](float y, float x) { return y + x; });
  take([](float y, float x) { float r = y; return r; });
  auto two = [](int x, int y) { return x + y; };
  auto three = [](int x, int y) { int q = 0; q += x; q -= y; return q; };
  auto gen = [](auto x, int y, int z) { int q = y; return q; };
  [a](int x, int y) { int q = x; return q + a; }(1, 2);
  return add(1, 2);
}
void h() { auto f = [](int x, int y) { int q = x; return q; }; }
auto glob = [](int x, int y) { int q = x; return q; };
END
out=$("$BIN" --semantic --checks='-*,bugprone-easily-swappable-parameters' "$TMP/swappable/swappable_a.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "swappable: lines of swappable_a.cpp" "$got" "5:11 6:11 7:11 10:25 "
cat > "$TMP/swappable/swappable_c.cpp" <<'END'
void s(int);
void plain(int from, int to) {}
void g(int a) {
  auto f1 = [&](int from, int to) { s(from); if (to) return; };
  auto f2 = [](int from, int to) {};
  for (int b = 0; b < a; ++b) { auto use = [&](int from, int to, int at) { if (from) s(to); else s(at + 1); }; use(1,2,3); }
}
struct S { void m() { auto f3 = [this](int from, int to) { if (from) return; }; } };
END
out=$("$BIN" --semantic --checks='-*,bugprone-easily-swappable-parameters' "$TMP/swappable/swappable_c.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "swappable: lines of swappable_c.cpp" "$got" "2:12 6:48 "
cat > "$TMP/swappable/swappable_e.cpp" <<'END'
struct P {};
void g(int a) {
  auto f1 = [](int from, int to, P at) {};
  auto f2 = [](P at, int from, int to) {};
  auto f3 = [](int from, int to, P at, P b2) {};
  auto f4 = [](P at, P b2) {};
  struct F { void operator()(int from, int to) const {} };
  auto f5 = [](int from, int to, int x, int y) {};
}
END
out=$("$BIN" --semantic --checks='-*,bugprone-easily-swappable-parameters' "$TMP/swappable/swappable_e.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "swappable: lines of swappable_e.cpp" "$got" "3:16 4:22 5:16 5:34 8:16 "

# A constant-like macro of the file's own header is not a system macro.
# Expected lines are clang-tidy 23's.
echo "=== bitwise: header macros ==="
mkdir -p "$TMP/bitwise"
printf '#define NFC_IO_BYTES (64u << 10)\n' > "$TMP/bitwise/proto.h"
printf '#include "proto.h"\nbool f(unsigned long n) { return n > NFC_IO_BYTES; }\n' > "$TMP/bitwise/m.cpp"
out=$("$BIN" --semantic --checks='-*,bugprone-signed-bitwise' "$TMP/bitwise/m.cpp" -- -std=c++17 2>&1) || true
assert_contains "bitwise: header macro" "$out" "m.cpp:2:38: warning"

# Copies from unmodified sources, one per declaration.
# Expected lines are clang-tidy 23's.
echo "=== copyinit: performance-unnecessary-copy-initialization ==="
mkdir -p "$TMP/copyinit"
cat > "$TMP/copyinit/copyinit_a.cpp" <<'END'
#include <string>
#include <vector>
using Args = std::vector<std::string>;
struct B { std::string s; std::string &get(); const std::string &cget() const; std::string &operator[](int); Args v; };
void use(const std::string &);
void f1(Args &a) { const std::string url = a[1]; use(url); }
void f2(Args &a) { std::string u2 = a[1]; use(u2); }
void f3(Args &a) { std::string u3 = a[1]; use(u3); a[0] = "x"; }
void f4(Args &a) { std::string u4 = a[1]; use(u4); a.clear(); }
void f5(B &b) { std::string u5 = b.get(); use(u5); }
void f6(B &b) { std::string u6 = b[1]; use(u6); }
void f7(B &b) { std::string u7 = b.v[1]; use(u7); }
void f8(Args a) { std::string u8 = a[1]; use(u8); }
void f9() { Args a{"x"}; std::string u9 = a[0]; use(u9); }
void f10(Args &a) { std::string x1 = a.front(); use(x1); }
void f11(Args &a) { std::string x2 = a.at(1); use(x2); }
void f12(Args &a) { std::string x3 = a[1]; std::string x4 = a[2]; use(x3); use(x4); }
void f13(Args &a, int k) { std::string x5 = a[++k]; use(x5); }
void f14(std::vector<Args> &a) { std::string x6 = a[1][0]; use(x6); }
END
out=$("$BIN" --semantic --checks='-*,performance-unnecessary-copy-initialization' "$TMP/copyinit/copyinit_a.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "copyinit: lines of copyinit_a.cpp" "$got" "6:38 7:32 13:31 14:38 15:33 16:33 17:33 17:56 18:40 "
cat > "$TMP/copyinit/copyinit_c.cpp" <<'END'
#include <string>
#include <vector>
using Args = std::vector<std::string>;
using Shape = std::vector<long>;
struct U { Shape shape; };
struct T { U *u_; const Shape &shape() const { return u_->shape; } };
void use(const std::string &); void use2(const Shape &);
void f1(Args &a) { std::string action = a[2]; std::size_t k = 3; int n = action == "A" ? 1 : 2; use(a[k]); }
void f2(const T &a) { const Shape s = a.shape(); use2(s); }
void f3(T a) { const Shape s = a.shape(); use2(s); }
void f4(const T &x, const T &i) { const Shape xs = x.shape(), is = i.shape(); use2(xs); use2(is); }
void f5(const std::string &path) { std::string p = path; use(p); }
void f6() { std::string now = "x"; std::string arg = now; use(arg); }
void f7(std::string now) { std::string arg = now; use(arg); now = "y"; }
void f8(std::string now) { std::string arg = now; arg += "1"; use(arg); }
std::string g9; void f9() { std::string arg = g9; use(arg); }
void f10(const std::vector<std::string> &toks, int p) { std::string tk = toks[p]; use(tk); }
void f11(std::string &r) { std::string c = r; use(c); }
void f12(std::string *r) { std::string c = *r; use(c); }
struct M { std::string m; void f() { std::string c = m; use(c); } };
void f13() { static std::string now; std::string arg = now; use(arg); }
void f14(Args &a) { std::string x = a[0], y = a[1]; use(x); use(y); }
void f15(int k) { std::string now = "x"; std::string arg = now; use(arg); std::string arg2 = arg; use(arg2); }
END
out=$("$BIN" --semantic --checks='-*,performance-unnecessary-copy-initialization' "$TMP/copyinit/copyinit_c.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "copyinit: lines of copyinit_c.cpp" "$got" "8:32 9:35 10:28 11:47 12:48 13:48 17:69 18:40 22:33 23:54 23:87 "
cat > "$TMP/copyinit/copyinit_d.cpp" <<'END'
#include <string>
#include <vector>
struct N { const std::string &str(const char *key) const; const std::string &at(int) const; };
void use(const std::string &);
void f1(const N &p) { std::string name = p.str("name"); use(name); }
void f2(const N *p) { std::string name = p->str("name"); use(name); }
void f3(const N &p) { std::string name = p.at(1); use(name); }
void f4(const N *p) { std::string name = p->at(1); use(name); }
END
out=$("$BIN" --semantic --checks='-*,performance-unnecessary-copy-initialization' "$TMP/copyinit/copyinit_d.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "copyinit: lines of copyinit_d.cpp" "$got" "5:35 6:35 7:35 8:35 "
cat > "$TMP/copyinit/copyinit_e.cpp" <<'END'
#include <string>
#include <vector>
#include <set>
#include <map>
#include <memory>
struct N { const std::string &str(const char *key) const; std::string kind; };
std::shared_ptr<N> get(int); const N *Np(int);
void use(const std::string &);
void f1(std::set<std::string> &s) { const N &p = *Np(1); std::string name = p.str("name"); s.insert(name); }
void f2(std::set<std::string> &s) { const N &p = *Np(1); std::string name = p.str("name"); if (p.kind == "a") { s.insert(name); } }
void f3(std::set<std::string> &s) { for (int i = 0; i < 3; i++) { const N &p = *Np(i); std::string name = p.str("name"); use(name); } }
void f4() { const N *cn = Np(1); if (cn) { std::string name = cn->str("name"); use(name); } }
void f5() { const N *cn = Np(1); std::string name = cn->str("name"); use(name); }
struct L { std::set<std::string> ub; void f(const N &p) { std::string name = p.str("name"); ub.insert(name); } };
END
out=$("$BIN" --semantic --checks='-*,performance-unnecessary-copy-initialization' "$TMP/copyinit/copyinit_e.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "copyinit: lines of copyinit_e.cpp" "$got" "14:71 "

# Braced lists that make a temporary are reported at their brace.
# Expected lines are clang-tidy 23's.
echo "=== defargs: fuchsia-default-arguments-calls ==="
mkdir -p "$TMP/defargs"
cat > "$TMP/defargs/defargs_a.cpp" <<'END'
#include <string>
#include <vector>
#include <string_view>
#include <utility>
struct Err { Err(const char *m, int c = 0); };
struct V { std::vector<int> a; int b; };
struct W { V x; V y; };
void take(const std::vector<int> &); void takev(V); void take2(std::vector<int>, std::vector<int>);
struct Val { std::string s; int k; };
std::string fc(const char *, const std::vector<std::string> &);
Val f() { return Val{fc("x", {"a", "1.0"}), 1}; }
void g() {
  std::vector<int> indents{0};
  Err err{""};
  Err err2("");
  std::vector<std::pair<std::string_view, int>> h{64};
  take({1, 2});
  takev({{1}, 2});
  take2({1}, {2});
  W w = {{{1}, 2}, {{3}, 4}};
  w = {{{1}, 2}, {{3}, 4}};
  std::vector<V> vs; vs.push_back({{0, 1}, 2});
  std::string s = std::string(1, '\0');
  auto def = [](int x, int y = 1) {}; def(1);
  takev(V{{1}, 2});
}
struct Launch { std::vector<int> d; std::string s; };
END
out=$("$BIN" --semantic --checks='-*,fuchsia-default-arguments-calls' "$TMP/defargs/defargs_a.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "defargs: lines of defargs_a.cpp" "$got" "11:30 11:31 11:36 13:20 14:7 15:7 16:49 17:8 18:10 19:9 19:14 20:11 20:21 21:9 21:19 22:36 23:19 24:42 25:11 "
cat > "$TMP/defargs/defargs_b.cpp" <<'END'
#include <string>
#include <vector>
struct F { void operator()(int a, int b = 1) const; };
void g(F f) { f(1); auto d = [](int x, int y = 1) {}; d(1); }
struct Err { Err(const char *m, int c = 0); };
void h() {
  Err err{""};
  std::vector<int> indents{0};
  std::string s = std::string(1, '\0');
  std::string t = "x";
}
struct R { std::vector<int> own; };
void run(const std::vector<int> &, const std::vector<int> &);
void i(R &I, int mid) { run({I.own.begin(), I.own.begin() + mid}, {I.own.end() - mid, I.own.end()}); }
struct FI { std::string n; unsigned long s; };
void j(std::vector<FI> &files, const char *n) { files.push_back({std::string(n), 1ul}); }

void k() { std::string s2; s2 = std::string(1, 'a'); }
END
out=$("$BIN" --semantic --checks='-*,fuchsia-default-arguments-calls' "$TMP/defargs/defargs_b.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "defargs: lines of defargs_b.cpp" "$got" "4:16 4:56 7:7 8:20 9:19 10:19 14:29 14:67 16:66 18:33 "

# Returns and stream operators in template prototypes.
# Expected lines are clang-tidy 23's.
echo "=== constproto: misc-const-correctness ==="
mkdir -p "$TMP/constproto"
cat > "$TMP/constproto/constproto_h.cpp" <<'END'
#include <string>
#include <sstream>
template <typename F> void e(F reg, std::ostringstream &out) {
std::string r = reg();
out << r;
}
template <typename F> void f(F reg, std::ostringstream &out) {
long c = reg(); long d = 3;
out << c << d;
}
int main() { std::ostringstream o; e([]{ return std::string(); }, o); f([]{return 1;}, o); }
END
out=$("$BIN" --semantic --checks='-*,misc-const-correctness' "$TMP/constproto/constproto_h.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "constproto: lines of constproto_h.cpp" "$got" "4:1 8:1 8:17 "
cat > "$TMP/constproto/constproto_l.cpp" <<'END'
#include <sstream>
#include <string>
template <typename F> auto e1(F reg, std::ostringstream &out) { long d = 3; reg(); out << d; }
template <typename F> auto e2(F reg, std::ostringstream &out) { long d = reg(); out << d; }
template <typename F> auto e3(F reg, std::ostringstream &out) { std::string r = "a"; out << r; }
template <typename F> auto e4(F reg, std::ostringstream &out) { long c = 1; long d = 3; out << c << d; }
template <typename F> auto e5(F reg, std::ostringstream &out) { long d = 3; out << d << reg(); }
template <typename F> auto e6(F reg, std::ostringstream &out) { long d = 3; out << d; return reg(); }
int main() { std::ostringstream o; auto f = []{return 1;}; e1(f,o); e2(f,o); e3(f,o); e4(f,o); e5(f,o); e6(f,o); }
END
out=$("$BIN" --semantic --checks='-*,misc-const-correctness' "$TMP/constproto/constproto_l.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "constproto: lines of constproto_l.cpp" "$got" "3:65 4:65 5:65 6:65 6:77 7:65 8:65 9:36 "
cat > "$TMP/constproto/constproto_d.cpp" <<'END'
long g();
template <typename F> int e1(F &&reg) { long c = 1; return c; }
template <typename F> int e2(F reg) { long c = 1; return c; }
template <typename F> long e3(F &&reg) { long c = 1; return c; }
template <typename F> void e4(F &&reg) { long c = 1; }
template <typename F> void e5(F &&reg) { long c = 1; reg(); }
template <typename F> int e6(long av) { long c = av; return c; }
int f7(long av) { long c = av; return c; }
END
out=$("$BIN" --semantic --checks='-*,misc-const-correctness' "$TMP/constproto/constproto_d.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "constproto: lines of constproto_d.cpp" "$got" "2:41 3:39 4:42 5:42 6:42 7:41 8:19 "
cat > "$TMP/constproto/constproto_e.cpp" <<'END'
void v(long); long g(); struct S { long m; S(long); };
template <typename F> void e1(F reg, long av) { long c = av; long y = c; (void)y; }
template <typename F> void e2(F reg, long av) { long c = av; long x; x = c; }
template <typename F> void e3(F reg, long av) { long c = av; v(c); }
template <typename F> void e4(F reg, long av) { long c = av; if (c) v(1); }
template <typename F> void e5(F reg, long av) { long c = av; v(c + 1); }
template <typename F> void e6(F reg, long av) { long c = av; long a[2] = {c, 1}; }
template <typename F> void e9(F reg, long av) { long c = av; while (c > 0) break; }
template <typename F> void e10(F reg, long av) { long c = av; switch (c) { default: break; } }
template <typename F> void e11(F reg, long av) { long c = av; for (long i = c; i < 2; ++i) {} }
template <typename F> void e12(F reg, long av) { long c = av; long y = c ? c : 1; }
template <typename F> void e13(F reg, long av) { long c = av; auto y = c; }
template <typename F> void e14(F reg, long av) { long c = av; v(static_cast<int>(c)); }
template <typename F> void e15(F reg, long av) { long c = av; int *p = new int[c]; delete[] p; }
template <typename F> void e16(F reg, long av) { long c = av; throw c; }
template <typename F> void e17(F reg, long av) { long c = av; int a[4]; a[c] = 1; }
template <typename F> void e18(F reg, long av) { long c = av; long y = -c; y = c, v(y); }
END
out=$("$BIN" --semantic --checks='-*,misc-const-correctness' "$TMP/constproto/constproto_e.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "constproto: lines of constproto_e.cpp" "$got" "2:49 2:62 3:49 4:49 5:49 6:49 7:49 7:62 8:49 9:50 10:50 11:50 11:63 12:50 12:63 13:50 14:50 14:63 15:50 16:50 17:50 "
cat > "$TMP/constproto/constproto_c.cpp" <<'END'
long g();
template <typename F> void e1(F reg, long av) { long c = av; }
template <typename F> void e2(F reg) { long c = g(); }
template <typename F> void e3(F reg) { long c = 1; }
template <typename F> void e4(F reg) { long c = g(); reg(c); }
template <typename F> void e5(F reg) { int c = 1; reg(); (void)c; }
void e6(long av) { long c = av; }
END
out=$("$BIN" --semantic --checks='-*,misc-const-correctness' "$TMP/constproto/constproto_c.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "constproto: lines of constproto_c.cpp" "$got" "2:49 3:40 4:40 6:40 7:20 "
