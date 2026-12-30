# CheckOptions against clang-tidy 23: the expected lines are its own.
mkdir -p "$TMP/options4"
options4_case() {
  local label="$1" checks="$2" file="$3" flags="$4" config="$5" got want
  want="$(cat)"
  # shellcheck disable=SC2086
  got="$("$BIN" --checks="-*,$checks" --config="$config" "$TMP/options4/$file" -- $flags 2>/dev/null |
    grep -E ': (warning|error): ' | sed "s#^[^:]*/$file:##;s#/[^ ']*/$file#$file#g;s/: warning: /: /" | LC_ALL=C sort)" || true
  assert_eq "options4 $label" "$got" "$want"
}
cat > "$TMP/options4/argc.cc" <<'XEOF'
struct T { int x; };
struct U { U() {} U(int) {} };
void f(T a, U b);
void g(int x);
void h() {
  f({}, {});
  f(T{}, U());
  f(T{1}, U(1));
  g({});
  g(int());
  g(int{});
}
struct V { V(int, int); V(int); };
void k(V v, V w, int i);
V mk(int);
namespace n { struct W {}; }
void kw(n::W);
template <class X> struct Y {};
void ky(Y<int> y);
typedef int I;
void h2(int q) {
  k(V(1, 2), mk(1), I(3));
  k(V(q), (V)3, static_cast<int>(3));
  kw(n::W());
  ky(Y<int>());
  g((int())); g(-int()); g(int() + 1); g(q);
  f(T(), U{});
}
XEOF
options4_case "argc.cc bugprone-argument-comment CommentAnonymousInitLists: 1" bugprone-argument-comment argc.cc "-std=c++20" '{CheckOptions: {bugprone-argument-comment.CommentAnonymousInitLists: 1}}' <<'XEOF'
6:5: argument comment missing for argument 'a' [bugprone-argument-comment]
6:9: argument comment missing for argument 'b' [bugprone-argument-comment]
9:5: argument comment missing for argument 'x' [bugprone-argument-comment]
XEOF
options4_case "argc.cc bugprone-argument-comment CommentParenthesizedTemporaries: 1" bugprone-argument-comment argc.cc "-std=c++20" '{CheckOptions: {bugprone-argument-comment.CommentParenthesizedTemporaries: 1}}' <<'XEOF'
22:5: argument comment missing for argument 'v' [bugprone-argument-comment]
25:6: argument comment missing for argument 'y' [bugprone-argument-comment]
27:5: argument comment missing for argument 'a' [bugprone-argument-comment]
7:10: argument comment missing for argument 'b' [bugprone-argument-comment]
XEOF
options4_case "argc.cc bugprone-argument-comment CommentTypedInitLists: 1" bugprone-argument-comment argc.cc "-std=c++20" '{CheckOptions: {bugprone-argument-comment.CommentTypedInitLists: 1}}' <<'XEOF'
11:5: argument comment missing for argument 'x' [bugprone-argument-comment]
27:10: argument comment missing for argument 'b' [bugprone-argument-comment]
7:5: argument comment missing for argument 'a' [bugprone-argument-comment]
8:5: argument comment missing for argument 'a' [bugprone-argument-comment]
XEOF
options4_case "argc.cc bugprone-argument-comment " bugprone-argument-comment argc.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
cat > "$TMP/options4/opt1.cc" <<'XEOF'
#include <algorithm>
#include <cstdio>
#include <optional>
#include <string_view>
#include <vector>
namespace ns { enum G { G1 = 1 }; enum H { H1 = 1 }; }
void e() { ns::G z{}; ns::H h{}; }
void w(int a, int b, unsigned short u) { long r = a * b; long s = (long)(a * b); long t = (u << 3); r = a * b; }
enum P { P1 = 1, P2 = 2, P4 = 4, P7 = 7 };
enum Q { Q1 = 1, Q3 = 3, Q5 = 5 };
void s(P p, Q q, int i) { (void)(p | q); (void)(p + q); (void)(p | 3); (void)(q | 2); (void)(p + 1); (void)(q | i); switch (i) { case P1 | Q1: break; } }
template <class It> It my_find(It, It, int);
namespace x { int *seek(int *, int *); }
void m2(int *p) { if (my_find(p, p + 3, 1)) {} if (x::seek(p, p + 3)) {} }
struct B { virtual void f(); };
struct D : B {};
struct DF : B { void f() override; };
void pa(B *b, D *d, DF *df) { b++; d++; df++; }
namespace my { struct SV { const char *data() const; int size() const; }; }
void take(const char *);
int allowed(const char *);
void sv(my::SV m, std::string_view s) { take(m.data()); take(s.data()); allowed(s.data()); }
namespace o { template <class T> struct Opt { Opt(); Opt(T); T value() const; T &operator*(); T get() const; T unwrap() const; }; }
void use(o::Opt<int>);
void ov(o::Opt<int> v, std::optional<int> s) { use(v.value()); use(*v); use(v.get()); use(v.unwrap()); std::optional<int> q = *s; }
XEOF
options4_case "opt1.cc bugprone-invalid-enum-default-initialization " bugprone-invalid-enum-default-initialization opt1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
7:19: enum value of type 'G' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
7:30: enum value of type 'H' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
XEOF
options4_case "opt1.cc bugprone-invalid-enum-default-initialization IgnoredEnums: 'ns::G'" bugprone-invalid-enum-default-initialization opt1.cc "-std=c++20" '{CheckOptions: {bugprone-invalid-enum-default-initialization.IgnoredEnums: "ns::G"}}' <<'XEOF'
7:30: enum value of type 'H' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
XEOF
options4_case "opt1.cc bugprone-invalid-enum-default-initialization IgnoredEnums: ''" bugprone-invalid-enum-default-initialization opt1.cc "-std=c++20" '{CheckOptions: {bugprone-invalid-enum-default-initialization.IgnoredEnums: ""}}' <<'XEOF'
7:19: enum value of type 'G' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
7:30: enum value of type 'H' initialized with invalid value of 0, enum doesn't have a zero-value enumerator [bugprone-invalid-enum-default-initialization]
XEOF
options4_case "opt1.cc bugprone-misplaced-widening-cast " bugprone-misplaced-widening-cast opt1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
8:67: either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion [bugprone-misplaced-widening-cast]
XEOF
options4_case "opt1.cc bugprone-misplaced-widening-cast CheckImplicitCasts: 'true'" bugprone-misplaced-widening-cast opt1.cc "-std=c++20" '{CheckOptions: {bugprone-misplaced-widening-cast.CheckImplicitCasts: "true"}}' <<'XEOF'
8:105: either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion [bugprone-misplaced-widening-cast]
8:51: either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion [bugprone-misplaced-widening-cast]
8:67: either cast from 'int' to 'long' is ineffective, or there is loss of precision before the conversion [bugprone-misplaced-widening-cast]
XEOF
options4_case "opt1.cc bugprone-missing-end-comparison " bugprone-missing-end-comparison opt1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "opt1.cc bugprone-missing-end-comparison ExtraAlgorithms: 'my_find;x::seek'" bugprone-missing-end-comparison opt1.cc "-std=c++20" '{CheckOptions: {bugprone-missing-end-comparison.ExtraAlgorithms: "my_find;x::seek"}}' <<'XEOF'
14:23: result of standard algorithm used as 'bool'; did you mean to compare with the end iterator? [bugprone-missing-end-comparison]
14:52: result of standard algorithm used as 'bool'; did you mean to compare with the end iterator? [bugprone-missing-end-comparison]
XEOF
options4_case "opt1.cc bugprone-pointer-arithmetic-on-polymorphic-object " bugprone-pointer-arithmetic-on-polymorphic-object opt1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
18:31: pointer arithmetic on polymorphic object of type 'B' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
18:36: pointer arithmetic on polymorphic object of type 'D' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
18:41: pointer arithmetic on polymorphic object of type 'DF' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
XEOF
options4_case "opt1.cc bugprone-pointer-arithmetic-on-polymorphic-object IgnoreInheritedVirtualFunctions: 'true'" bugprone-pointer-arithmetic-on-polymorphic-object opt1.cc "-std=c++20" '{CheckOptions: {bugprone-pointer-arithmetic-on-polymorphic-object.IgnoreInheritedVirtualFunctions: "true"}}' <<'XEOF'
18:31: pointer arithmetic on polymorphic object of type 'B' can result in undefined behavior if the dynamic type differs from the pointer type [bugprone-pointer-arithmetic-on-polymorphic-object]
XEOF
options4_case "opt1.cc bugprone-suspicious-stringview-data-usage " bugprone-suspicious-stringview-data-usage opt1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
22:64: result of a `data()` call may not be null terminated, provide size information to the callee to prevent potential issues [bugprone-suspicious-stringview-data-usage]
22:83: result of a `data()` call may not be null terminated, provide size information to the callee to prevent potential issues [bugprone-suspicious-stringview-data-usage]
XEOF
options4_case "opt1.cc bugprone-suspicious-stringview-data-usage StringViewTypes: 'my::SV'" bugprone-suspicious-stringview-data-usage opt1.cc "-std=c++20" '{CheckOptions: {bugprone-suspicious-stringview-data-usage.StringViewTypes: "my::SV"}}' <<'XEOF'
22:48: result of a `data()` call may not be null terminated, provide size information to the callee to prevent potential issues [bugprone-suspicious-stringview-data-usage]
XEOF
options4_case "opt1.cc bugprone-suspicious-stringview-data-usage AllowedCallees: 'allowed'" bugprone-suspicious-stringview-data-usage opt1.cc "-std=c++20" '{CheckOptions: {bugprone-suspicious-stringview-data-usage.AllowedCallees: "allowed"}}' <<'XEOF'
22:64: result of a `data()` call may not be null terminated, provide size information to the callee to prevent potential issues [bugprone-suspicious-stringview-data-usage]
XEOF
options4_case "opt1.cc bugprone-optional-value-conversion " bugprone-optional-value-conversion opt1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
25:127: conversion from 'std::optional<int>' into 'int' and back into 'std::optional<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
XEOF
options4_case "opt1.cc bugprone-optional-value-conversion OptionalTypes: '::o::Opt'" bugprone-optional-value-conversion opt1.cc "-std=c++20" '{CheckOptions: {bugprone-optional-value-conversion.OptionalTypes: "::o::Opt"}}' <<'XEOF'
25:52: conversion from 'o::Opt<int>' into 'int' and back into 'o::Opt<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
25:68: conversion from 'o::Opt<int>' into 'int' and back into 'o::Opt<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
25:77: conversion from 'o::Opt<int>' into 'int' and back into 'o::Opt<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
XEOF
options4_case "opt1.cc bugprone-optional-value-conversion OptionalTypes: '::o::Opt', ValueMethods: '::unwrap$'" bugprone-optional-value-conversion opt1.cc "-std=c++20" '{CheckOptions: {bugprone-optional-value-conversion.OptionalTypes: "::o::Opt", bugprone-optional-value-conversion.ValueMethods: "::unwrap$"}}' <<'XEOF'
25:68: conversion from 'o::Opt<int>' into 'int' and back into 'o::Opt<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
25:91: conversion from 'o::Opt<int>' into 'int' and back into 'o::Opt<int>', remove potentially error-prone optional dereference [bugprone-optional-value-conversion]
XEOF
cat > "$TMP/options4/mlp2.cc" <<'XEOF'
extern "C" void free(void *);
void f(char **p) { free(p); void *v = p; }
XEOF
options4_case "mlp2.cc bugprone-multi-level-implicit-pointer-conversion " bugprone-multi-level-implicit-pointer-conversion mlp2.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
2:25: multilevel pointer conversion from 'char **' to 'void *', please use explicit cast [bugprone-multi-level-implicit-pointer-conversion]
2:39: multilevel pointer conversion from 'char **' to 'void *', please use explicit cast [bugprone-multi-level-implicit-pointer-conversion]
XEOF
options4_case "mlp2.cc bugprone-multi-level-implicit-pointer-conversion EnableInC: 'false'" bugprone-multi-level-implicit-pointer-conversion mlp2.cc "-std=c++20" '{CheckOptions: {bugprone-multi-level-implicit-pointer-conversion.EnableInC: "false"}}' <<'XEOF'
2:25: multilevel pointer conversion from 'char **' to 'void *', please use explicit cast [bugprone-multi-level-implicit-pointer-conversion]
2:39: multilevel pointer conversion from 'char **' to 'void *', please use explicit cast [bugprone-multi-level-implicit-pointer-conversion]
XEOF
cat > "$TMP/options4/mlp.c" <<'XEOF'
#include <stdlib.h>
void f(char **p) { free(p); void *v = p; }
XEOF
options4_case "mlp.c bugprone-multi-level-implicit-pointer-conversion " bugprone-multi-level-implicit-pointer-conversion mlp.c "-std=c11" '{CheckOptions: {}}' <<'XEOF'
2:25: multilevel pointer conversion from 'char **' to 'void *', please use explicit cast [bugprone-multi-level-implicit-pointer-conversion]
2:39: multilevel pointer conversion from 'char **' to 'void *', please use explicit cast [bugprone-multi-level-implicit-pointer-conversion]
XEOF
options4_case "mlp.c bugprone-multi-level-implicit-pointer-conversion EnableInC: 'false'" bugprone-multi-level-implicit-pointer-conversion mlp.c "-std=c11" '{CheckOptions: {bugprone-multi-level-implicit-pointer-conversion.EnableInC: "false"}}' <<'XEOF'
XEOF
cat > "$TMP/options4/so.cc" <<'XEOF'
#include <cstddef>
#define KK 10
struct S { int a[4]; void f() { (void)sizeof(this); } };
int g(); short h(); enum E { EA };
const char *cp = "x"; char arr[10]; int iarr[10]; S s; S *sp = &s; S **spp = &sp; int *ip;
struct Q { S *m; int *n; } q;
void use(size_t, ...);
void f(int x) {
  use(sizeof(KK));
  use(sizeof(10 + 2));
  use(sizeof(g()));
  use(sizeof(x));
  use(sizeof(x + 1));
  use(sizeof(EA));
  use(sizeof(ip));
  use(sizeof(sp));
  use(sizeof(spp));
  use(sizeof(*spp));
  use(sizeof(&s));
  use(sizeof(cp));
  use(sizeof(char *));
  use(sizeof(S *));
  use(sizeof(int *));
  use(sizeof(q.m));
  use(sizeof(q.n));
  use(sizeof(iarr + 0));
  use(sizeof(&iarr));
  if (sizeof(x) < 10) {}
  if (10 > sizeof(S)) {}
  if (sizeof(x) < 0x80000) {}
  if (sizeof(x) == 0) {}
  for (size_t i = 0; i < sizeof(x); ++i) {}
  for (size_t i = 0; i < sizeof(iarr) / sizeof(int); ++i) {}
  while (x < sizeof(int)) {}
  int *p = iarr;
  p += sizeof(int);
  (void)(p + 10 * sizeof(int));
  (void)((p - iarr) / sizeof(int));
  (void)(offsetof(S, a) / sizeof(int));
  (void)(p + offsetof(S, a));
  use(sizeof(int) * sizeof(int));
  use(sizeof(sizeof(int)));
}
XEOF
options4_case "so.cc bugprone-sizeof-expression " bugprone-sizeof-expression so.cc "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
16:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
19:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [bugprone-sizeof-expression]
24:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
26:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
27:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [bugprone-sizeof-expression]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
3:39: suspicious usage of 'sizeof(this)'; did you mean 'sizeof(*this)' [bugprone-sizeof-expression]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [bugprone-sizeof-expression]
42:7: suspicious usage of 'sizeof(sizeof(...))' [bugprone-sizeof-expression]
9:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
XEOF
cat > "$TMP/options4/so2.cc" <<'XEOF'
#include <cstddef>
void use(size_t, ...);
struct S { int a; }; S sarr[4];
template <class T> void t() { use(sizeof(T)); }
void f(int x, int *a, int *b, char *c, char *d, S *p1, S *p2) {
  use((a - b) / sizeof(int));
  use((a - b) / sizeof(*a));
  use((c - d) / sizeof(char));
  use((p1 - p2) / sizeof(S));
  use((a - b) * sizeof(int));
  if (sizeof(x) < 0) {}
  if (0 < sizeof(x)) {}
  if (sizeof(x) < 0x100000) {}
  if (sizeof(x) >= 100000000) {}
  for (size_t i = 0; sizeof(x) < 4; ++i) {}
  for (int i = 0; i < (int)sizeof(x); i += sizeof(x)) {}
  for (; x < sizeof(sarr) / sizeof(S);) {}
  while (sizeof(x)) { break; }
  do {} while (x < sizeof(x));
  for (int i = 0; sizeof(int) + i < 10; ++i) {}
  if (x > 0 && sizeof(x) == 0) {}
}
XEOF
options4_case "so2.cc bugprone-sizeof-expression " bugprone-sizeof-expression so2.cc "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
11:17: suspicious comparison of 'sizeof(expr)' to a constant [bugprone-sizeof-expression]
12:9: suspicious comparison of 'sizeof(expr)' to a constant [bugprone-sizeof-expression]
13:17: suspicious comparison of 'sizeof(expr)' to a constant [bugprone-sizeof-expression]
14:17: suspicious comparison of 'sizeof(expr)' to a constant [bugprone-sizeof-expression]
6:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
7:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
8:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
9:19: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
XEOF
cat > "$TMP/options4/so3.cc" <<'XEOF'
#include <cstddef>
void use(size_t, ...);
struct S { int a, b; char c[20]; }; S sarr[4];
int arr[10]; char carr[10]; short sh[3]; int *ip; long n;
void f(int x, int *p, char *c) {
  for (int i = 0; i < sizeof(arr); ++i) {}
  for (int i = 0; i < sizeof(carr); ++i) {}
  for (int i = 0; i < 2 * sizeof(arr); ++i) {}
  for (int *q = p; q < arr + sizeof(arr); ++q) {}
  int i = 0; while (i < sizeof(arr)) ++i;
  do {} while (i < sizeof(sarr));
  if (i < sizeof(arr)) {}
  for (int i = 0; arr[i] < sizeof(arr); ++i) {}
  for (int i = 0; i < 10; i += sizeof(arr)) {}
  use(sizeof(arr) / sizeof(short));
  use(sizeof(arr) / sizeof(arr[0]));
  use(sizeof(S) / sizeof(S));
  use(sizeof(arr) / sizeof(sarr));
  use(sizeof(ip) / sizeof(*ip));
  use(sizeof(ip) / sizeof(char *));
  use(sizeof(int) / sizeof(long));
  use(sizeof(arr) / sizeof(char));
  use(sizeof(S) / sizeof(int));
  use(sizeof(carr) / sizeof(int));
  use(sizeof(x, arr));
  use(offsetof(S, c) / sizeof(int));
  use((size_t)(p - arr) / sizeof(int));
  use((long)sizeof(arr) / n);
  use((c - (char *)p) / sizeof(int));
  use(p + sizeof(S) / 2 - p);
}
XEOF
options4_case "so3.cc bugprone-sizeof-expression " bugprone-sizeof-expression so3.cc "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:25: suspicious usage of 'sizeof' in the loop [bugprone-sizeof-expression]
11:20: suspicious usage of 'sizeof' in the loop [bugprone-sizeof-expression]
13:28: suspicious usage of 'sizeof' in the loop [bugprone-sizeof-expression]
17:17: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have the same type [bugprone-sizeof-expression]
18:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [bugprone-sizeof-expression]
19:18: suspicious usage of 'sizeof(...)/sizeof(...)'; size of pointer is divided by size of pointed type [bugprone-sizeof-expression]
20:18: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have pointer types [bugprone-sizeof-expression]
21:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [bugprone-sizeof-expression]
24:20: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [bugprone-sizeof-expression]
25:15: suspicious usage of 'sizeof(..., ...)' [bugprone-sizeof-expression]
25:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
30:9: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
6:23: suspicious usage of 'sizeof' in the loop [bugprone-sizeof-expression]
9:28: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
XEOF
cat > "$TMP/options4/so4.cc" <<'XEOF'
#include <cstddef>
struct S { int a[4]; };
void f(S *p, int *q, size_t n, char *c) {
  (void)(p + n / sizeof(S));
  (void)(p + sizeof(S) / 2);
  (void)(q + (n / sizeof(int)));
  q += n / sizeof(*q);
  (void)(p + sizeof(S) / n + 1);
  (void)(p + n * sizeof(S));
  (void)(p + offsetof(S, a) / 4);
  (void)(c + n / sizeof(int));
}
XEOF
options4_case "so4.cc bugprone-sizeof-expression " bugprone-sizeof-expression so4.cc "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
4:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
5:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
7:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [bugprone-sizeof-expression]
8:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
9:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
XEOF
options4_case "so4.cc bugprone-sizeof-expression WarnOnOffsetDividedBySizeOf: 'false'" bugprone-sizeof-expression so4.cc "-std=c++17" '{CheckOptions: {bugprone-sizeof-expression.WarnOnOffsetDividedBySizeOf: "false"}}' <<'XEOF'
9:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
XEOF
options4_case "so.cc bugprone-sizeof-expression WarnOnSizeOfConstant: 'false'" bugprone-sizeof-expression so.cc "-std=c++17" '{CheckOptions: {bugprone-sizeof-expression.WarnOnSizeOfConstant: "false"}}' <<'XEOF'
16:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
19:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [bugprone-sizeof-expression]
24:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
26:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
27:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [bugprone-sizeof-expression]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
3:39: suspicious usage of 'sizeof(this)'; did you mean 'sizeof(*this)' [bugprone-sizeof-expression]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [bugprone-sizeof-expression]
42:7: suspicious usage of 'sizeof(sizeof(...))' [bugprone-sizeof-expression]
XEOF
options4_case "so.cc bugprone-sizeof-expression WarnOnSizeOfIntegerExpression: 'true'" bugprone-sizeof-expression so.cc "-std=c++17" '{CheckOptions: {bugprone-sizeof-expression.WarnOnSizeOfIntegerExpression: "true"}}' <<'XEOF'
10:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
11:7: suspicious usage of 'sizeof()' on an expression of integer type [bugprone-sizeof-expression]
16:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
19:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [bugprone-sizeof-expression]
24:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
26:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
27:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [bugprone-sizeof-expression]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
3:39: suspicious usage of 'sizeof(this)'; did you mean 'sizeof(*this)' [bugprone-sizeof-expression]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [bugprone-sizeof-expression]
42:7: suspicious usage of 'sizeof(sizeof(...))' [bugprone-sizeof-expression]
9:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
XEOF
options4_case "so.cc bugprone-sizeof-expression WarnOnSizeOfThis: 'false'" bugprone-sizeof-expression so.cc "-std=c++17" '{CheckOptions: {bugprone-sizeof-expression.WarnOnSizeOfThis: "false"}}' <<'XEOF'
10:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
16:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
19:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [bugprone-sizeof-expression]
24:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
26:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
27:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [bugprone-sizeof-expression]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [bugprone-sizeof-expression]
42:7: suspicious usage of 'sizeof(sizeof(...))' [bugprone-sizeof-expression]
9:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
XEOF
options4_case "so2.cc bugprone-sizeof-expression WarnOnSizeOfCompareToConstant: 'false'" bugprone-sizeof-expression so2.cc "-std=c++17" '{CheckOptions: {bugprone-sizeof-expression.WarnOnSizeOfCompareToConstant: "false"}}' <<'XEOF'
6:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
7:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
8:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
9:19: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
XEOF
options4_case "so3.cc bugprone-sizeof-expression WarnOnSizeOfInLoopTermination: 'false'" bugprone-sizeof-expression so3.cc "-std=c++17" '{CheckOptions: {bugprone-sizeof-expression.WarnOnSizeOfInLoopTermination: "false"}}' <<'XEOF'
17:17: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have the same type [bugprone-sizeof-expression]
18:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [bugprone-sizeof-expression]
19:18: suspicious usage of 'sizeof(...)/sizeof(...)'; size of pointer is divided by size of pointed type [bugprone-sizeof-expression]
20:18: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have pointer types [bugprone-sizeof-expression]
21:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [bugprone-sizeof-expression]
24:20: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [bugprone-sizeof-expression]
25:15: suspicious usage of 'sizeof(..., ...)' [bugprone-sizeof-expression]
25:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
30:9: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
9:28: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
XEOF
options4_case "so.cc bugprone-sizeof-expression WarnOnSizeOfPointerToAggregate: 'false'" bugprone-sizeof-expression so.cc "-std=c++17" '{CheckOptions: {bugprone-sizeof-expression.WarnOnSizeOfPointerToAggregate: "false"}}' <<'XEOF'
10:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [bugprone-sizeof-expression]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [bugprone-sizeof-expression]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
3:39: suspicious usage of 'sizeof(this)'; did you mean 'sizeof(*this)' [bugprone-sizeof-expression]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [bugprone-sizeof-expression]
42:7: suspicious usage of 'sizeof(sizeof(...))' [bugprone-sizeof-expression]
9:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
XEOF
options4_case "so3.cc bugprone-sizeof-expression WarnOnSizeOfPointer: 'true'" bugprone-sizeof-expression so3.cc "-std=c++17" '{CheckOptions: {bugprone-sizeof-expression.WarnOnSizeOfPointer: "true"}}' <<'XEOF'
10:25: suspicious usage of 'sizeof' in the loop [bugprone-sizeof-expression]
11:20: suspicious usage of 'sizeof' in the loop [bugprone-sizeof-expression]
13:28: suspicious usage of 'sizeof' in the loop [bugprone-sizeof-expression]
17:17: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have the same type [bugprone-sizeof-expression]
18:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [bugprone-sizeof-expression]
19:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
20:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
21:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [bugprone-sizeof-expression]
24:20: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [bugprone-sizeof-expression]
25:15: suspicious usage of 'sizeof(..., ...)' [bugprone-sizeof-expression]
30:9: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
6:23: suspicious usage of 'sizeof' in the loop [bugprone-sizeof-expression]
9:28: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
XEOF
options4_case "so.cc bugprone-sizeof-expression WarnOnSizeOfPointer: 'true'" bugprone-sizeof-expression so.cc "-std=c++17" '{CheckOptions: {bugprone-sizeof-expression.WarnOnSizeOfPointer: "true"}}' <<'XEOF'
10:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
15:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
16:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
17:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
19:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [bugprone-sizeof-expression]
24:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
25:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
26:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
27:7: suspicious usage of 'sizeof()' on an expression of pointer type [bugprone-sizeof-expression]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [bugprone-sizeof-expression]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [bugprone-sizeof-expression]
3:39: suspicious usage of 'sizeof(this)'; did you mean 'sizeof(*this)' [bugprone-sizeof-expression]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [bugprone-sizeof-expression]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [bugprone-sizeof-expression]
42:7: suspicious usage of 'sizeof(sizeof(...))' [bugprone-sizeof-expression]
9:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
XEOF
options4_case "so.cc cert-arr39-c " cert-arr39-c so.cc "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [cert-arr39-c]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [cert-arr39-c]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [cert-arr39-c]
42:7: suspicious usage of 'sizeof(sizeof(...))' [cert-arr39-c]
XEOF
options4_case "so2.cc cert-arr39-c " cert-arr39-c so2.cc "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
6:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
7:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
8:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
9:19: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
XEOF
options4_case "so3.cc cert-arr39-c " cert-arr39-c so3.cc "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:25: suspicious usage of 'sizeof' in the loop [cert-arr39-c]
11:20: suspicious usage of 'sizeof' in the loop [cert-arr39-c]
13:28: suspicious usage of 'sizeof' in the loop [cert-arr39-c]
17:17: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have the same type [cert-arr39-c]
18:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [cert-arr39-c]
19:18: suspicious usage of 'sizeof(...)/sizeof(...)'; size of pointer is divided by size of pointed type [cert-arr39-c]
20:18: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have pointer types [cert-arr39-c]
21:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [cert-arr39-c]
24:20: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [cert-arr39-c]
25:15: suspicious usage of 'sizeof(..., ...)' [cert-arr39-c]
30:9: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
6:23: suspicious usage of 'sizeof' in the loop [cert-arr39-c]
9:28: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
XEOF
options4_case "so4.cc cert-arr39-c " cert-arr39-c so4.cc "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
4:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
5:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
7:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [cert-arr39-c]
8:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
9:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
XEOF
options4_case "so4.cc cert-arr39-c WarnOnOffsetDividedBySizeOf: 'false'" cert-arr39-c so4.cc "-std=c++17" '{CheckOptions: {cert-arr39-c.WarnOnOffsetDividedBySizeOf: "false"}}' <<'XEOF'
9:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
XEOF
options4_case "so.cc cert-arr39-c WarnOnSizeOfConstant: 'true'" cert-arr39-c so.cc "-std=c++17" '{CheckOptions: {cert-arr39-c.WarnOnSizeOfConstant: "true"}}' <<'XEOF'
10:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [cert-arr39-c]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [cert-arr39-c]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [cert-arr39-c]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [cert-arr39-c]
42:7: suspicious usage of 'sizeof(sizeof(...))' [cert-arr39-c]
9:7: suspicious usage of 'sizeof(K)'; did you mean 'K'? [cert-arr39-c]
XEOF
options4_case "so.cc cert-arr39-c WarnOnSizeOfIntegerExpression: 'true'" cert-arr39-c so.cc "-std=c++17" '{CheckOptions: {cert-arr39-c.WarnOnSizeOfIntegerExpression: "true"}}' <<'XEOF'
11:7: suspicious usage of 'sizeof()' on an expression of integer type [cert-arr39-c]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [cert-arr39-c]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [cert-arr39-c]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [cert-arr39-c]
42:7: suspicious usage of 'sizeof(sizeof(...))' [cert-arr39-c]
XEOF
options4_case "so.cc cert-arr39-c WarnOnSizeOfThis: 'true'" cert-arr39-c so.cc "-std=c++17" '{CheckOptions: {cert-arr39-c.WarnOnSizeOfThis: "true"}}' <<'XEOF'
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [cert-arr39-c]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [cert-arr39-c]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
3:39: suspicious usage of 'sizeof(this)'; did you mean 'sizeof(*this)' [cert-arr39-c]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [cert-arr39-c]
42:7: suspicious usage of 'sizeof(sizeof(...))' [cert-arr39-c]
XEOF
options4_case "so2.cc cert-arr39-c WarnOnSizeOfCompareToConstant: 'true'" cert-arr39-c so2.cc "-std=c++17" '{CheckOptions: {cert-arr39-c.WarnOnSizeOfCompareToConstant: "true"}}' <<'XEOF'
11:17: suspicious comparison of 'sizeof(expr)' to a constant [cert-arr39-c]
12:9: suspicious comparison of 'sizeof(expr)' to a constant [cert-arr39-c]
13:17: suspicious comparison of 'sizeof(expr)' to a constant [cert-arr39-c]
14:17: suspicious comparison of 'sizeof(expr)' to a constant [cert-arr39-c]
6:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
7:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
8:17: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
9:19: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
XEOF
options4_case "so3.cc cert-arr39-c WarnOnSizeOfInLoopTermination: 'false'" cert-arr39-c so3.cc "-std=c++17" '{CheckOptions: {cert-arr39-c.WarnOnSizeOfInLoopTermination: "false"}}' <<'XEOF'
17:17: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have the same type [cert-arr39-c]
18:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [cert-arr39-c]
19:18: suspicious usage of 'sizeof(...)/sizeof(...)'; size of pointer is divided by size of pointed type [cert-arr39-c]
20:18: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have pointer types [cert-arr39-c]
21:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [cert-arr39-c]
24:20: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [cert-arr39-c]
25:15: suspicious usage of 'sizeof(..., ...)' [cert-arr39-c]
30:9: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
9:28: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
XEOF
options4_case "so.cc cert-arr39-c WarnOnSizeOfPointerToAggregate: 'true'" cert-arr39-c so.cc "-std=c++17" '{CheckOptions: {cert-arr39-c.WarnOnSizeOfPointerToAggregate: "true"}}' <<'XEOF'
16:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
19:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [cert-arr39-c]
24:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
26:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
27:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [cert-arr39-c]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [cert-arr39-c]
42:7: suspicious usage of 'sizeof(sizeof(...))' [cert-arr39-c]
XEOF
options4_case "so3.cc cert-arr39-c WarnOnSizeOfPointer: 'true'" cert-arr39-c so3.cc "-std=c++17" '{CheckOptions: {cert-arr39-c.WarnOnSizeOfPointer: "true"}}' <<'XEOF'
10:25: suspicious usage of 'sizeof' in the loop [cert-arr39-c]
11:20: suspicious usage of 'sizeof' in the loop [cert-arr39-c]
13:28: suspicious usage of 'sizeof' in the loop [cert-arr39-c]
17:17: suspicious usage of 'sizeof(...)/sizeof(...)'; both expressions have the same type [cert-arr39-c]
18:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [cert-arr39-c]
19:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
20:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
21:19: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [cert-arr39-c]
24:20: suspicious usage of 'sizeof(...)/sizeof(...)'; numerator is not a multiple of denominator [cert-arr39-c]
25:15: suspicious usage of 'sizeof(..., ...)' [cert-arr39-c]
30:9: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
6:23: suspicious usage of 'sizeof' in the loop [cert-arr39-c]
9:28: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
XEOF
options4_case "so.cc cert-arr39-c WarnOnSizeOfPointer: 'true'" cert-arr39-c so.cc "-std=c++17" '{CheckOptions: {cert-arr39-c.WarnOnSizeOfPointer: "true"}}' <<'XEOF'
15:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
16:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
17:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
19:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
20:7: suspicious usage of 'sizeof(char*)'; do you mean 'strlen'? [cert-arr39-c]
24:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
25:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
26:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
27:7: suspicious usage of 'sizeof()' on an expression of pointer type [cert-arr39-c]
36:5: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator [cert-arr39-c]
37:12: suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
38:23: suspicious usage of 'sizeof(...)' in pointer arithmetic [cert-arr39-c]
40:12: suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator [cert-arr39-c]
41:19: suspicious 'sizeof' by 'sizeof' multiplication [cert-arr39-c]
42:7: suspicious usage of 'sizeof(sizeof(...))' [cert-arr39-c]
XEOF
cat > "$TMP/options4/ex.cc" <<'XEOF'
namespace n { struct E {}; struct F : E {}; }
struct G {};
void thrower() { throw n::F(); }
void undecl();
void opaque_noexcept() noexcept;
struct S {
  ~S() { throw 1; }
  S() {}
  S(S &&) { throw G(); }
  S &operator=(S &&) { thrower(); return *this; }
};
void swap(S &, S &) { throw 2; }
void iter_move(int) { throw 2.0; }
void mine(int) { throw 'c'; }
void a() noexcept { throw n::E(); }
void b() noexcept { thrower(); }
void c() noexcept { throw G(); }
void d() noexcept { undecl(); }
void e() noexcept { thrower(); throw 3; }
void g() throw() { opaque_noexcept(); }
int main() { throw 4; }
XEOF
options4_case "ex.cc bugprone-exception-escape " bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {}}' <<'XEOF'
10:6: an exception may be thrown in function 'operator=' which should not throw exceptions [bugprone-exception-escape]
12:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
13:6: an exception may be thrown in function 'iter_move' which should not throw exceptions [bugprone-exception-escape]
15:6: an exception may be thrown in function 'a' which should not throw exceptions [bugprone-exception-escape]
16:6: an exception may be thrown in function 'b' which should not throw exceptions [bugprone-exception-escape]
17:6: an exception may be thrown in function 'c' which should not throw exceptions [bugprone-exception-escape]
19:6: an exception may be thrown in function 'e' which should not throw exceptions [bugprone-exception-escape]
21:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
9:3: an exception may be thrown in function 'S' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex.cc bugprone-exception-escape CheckDestructors: false" bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.CheckDestructors: false}}' <<'XEOF'
10:6: an exception may be thrown in function 'operator=' which should not throw exceptions [bugprone-exception-escape]
12:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
13:6: an exception may be thrown in function 'iter_move' which should not throw exceptions [bugprone-exception-escape]
15:6: an exception may be thrown in function 'a' which should not throw exceptions [bugprone-exception-escape]
16:6: an exception may be thrown in function 'b' which should not throw exceptions [bugprone-exception-escape]
17:6: an exception may be thrown in function 'c' which should not throw exceptions [bugprone-exception-escape]
19:6: an exception may be thrown in function 'e' which should not throw exceptions [bugprone-exception-escape]
21:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
9:3: an exception may be thrown in function 'S' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex.cc bugprone-exception-escape CheckMain: false" bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.CheckMain: false}}' <<'XEOF'
10:6: an exception may be thrown in function 'operator=' which should not throw exceptions [bugprone-exception-escape]
12:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
13:6: an exception may be thrown in function 'iter_move' which should not throw exceptions [bugprone-exception-escape]
15:6: an exception may be thrown in function 'a' which should not throw exceptions [bugprone-exception-escape]
16:6: an exception may be thrown in function 'b' which should not throw exceptions [bugprone-exception-escape]
17:6: an exception may be thrown in function 'c' which should not throw exceptions [bugprone-exception-escape]
19:6: an exception may be thrown in function 'e' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
9:3: an exception may be thrown in function 'S' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex.cc bugprone-exception-escape CheckMoveMemberFunctions: false" bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.CheckMoveMemberFunctions: false}}' <<'XEOF'
12:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
13:6: an exception may be thrown in function 'iter_move' which should not throw exceptions [bugprone-exception-escape]
15:6: an exception may be thrown in function 'a' which should not throw exceptions [bugprone-exception-escape]
16:6: an exception may be thrown in function 'b' which should not throw exceptions [bugprone-exception-escape]
17:6: an exception may be thrown in function 'c' which should not throw exceptions [bugprone-exception-escape]
19:6: an exception may be thrown in function 'e' which should not throw exceptions [bugprone-exception-escape]
21:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex.cc bugprone-exception-escape CheckNothrowFunctions: false" bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.CheckNothrowFunctions: false}}' <<'XEOF'
10:6: an exception may be thrown in function 'operator=' which should not throw exceptions [bugprone-exception-escape]
12:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
13:6: an exception may be thrown in function 'iter_move' which should not throw exceptions [bugprone-exception-escape]
21:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
9:3: an exception may be thrown in function 'S' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex.cc bugprone-exception-escape CheckedSwapFunctions: 'mine'" bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.CheckedSwapFunctions: "mine"}}' <<'XEOF'
10:6: an exception may be thrown in function 'operator=' which should not throw exceptions [bugprone-exception-escape]
14:6: an exception may be thrown in function 'mine' which should not throw exceptions [bugprone-exception-escape]
15:6: an exception may be thrown in function 'a' which should not throw exceptions [bugprone-exception-escape]
16:6: an exception may be thrown in function 'b' which should not throw exceptions [bugprone-exception-escape]
17:6: an exception may be thrown in function 'c' which should not throw exceptions [bugprone-exception-escape]
19:6: an exception may be thrown in function 'e' which should not throw exceptions [bugprone-exception-escape]
21:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
9:3: an exception may be thrown in function 'S' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex.cc bugprone-exception-escape FunctionsThatShouldNotThrow: 'mine'" bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.FunctionsThatShouldNotThrow: "mine"}}' <<'XEOF'
10:6: an exception may be thrown in function 'operator=' which should not throw exceptions [bugprone-exception-escape]
12:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
13:6: an exception may be thrown in function 'iter_move' which should not throw exceptions [bugprone-exception-escape]
14:6: an exception may be thrown in function 'mine' which should not throw exceptions [bugprone-exception-escape]
15:6: an exception may be thrown in function 'a' which should not throw exceptions [bugprone-exception-escape]
16:6: an exception may be thrown in function 'b' which should not throw exceptions [bugprone-exception-escape]
17:6: an exception may be thrown in function 'c' which should not throw exceptions [bugprone-exception-escape]
19:6: an exception may be thrown in function 'e' which should not throw exceptions [bugprone-exception-escape]
21:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
9:3: an exception may be thrown in function 'S' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex.cc bugprone-exception-escape IgnoredExceptions: 'F'" bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.IgnoredExceptions: "F"}}' <<'XEOF'
12:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
13:6: an exception may be thrown in function 'iter_move' which should not throw exceptions [bugprone-exception-escape]
15:6: an exception may be thrown in function 'a' which should not throw exceptions [bugprone-exception-escape]
17:6: an exception may be thrown in function 'c' which should not throw exceptions [bugprone-exception-escape]
19:6: an exception may be thrown in function 'e' which should not throw exceptions [bugprone-exception-escape]
21:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
9:3: an exception may be thrown in function 'S' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex.cc bugprone-exception-escape IgnoredExceptions: 'G,int'" bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.IgnoredExceptions: "G,int"}}' <<'XEOF'
10:6: an exception may be thrown in function 'operator=' which should not throw exceptions [bugprone-exception-escape]
12:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
13:6: an exception may be thrown in function 'iter_move' which should not throw exceptions [bugprone-exception-escape]
15:6: an exception may be thrown in function 'a' which should not throw exceptions [bugprone-exception-escape]
16:6: an exception may be thrown in function 'b' which should not throw exceptions [bugprone-exception-escape]
19:6: an exception may be thrown in function 'e' which should not throw exceptions [bugprone-exception-escape]
21:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex.cc bugprone-exception-escape TreatFunctionsWithoutSpecificationAsThrowing: OnlyUndefined" bugprone-exception-escape ex.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.TreatFunctionsWithoutSpecificationAsThrowing: OnlyUndefined}}' <<'XEOF'
10:6: an exception may be thrown in function 'operator=' which should not throw exceptions [bugprone-exception-escape]
12:6: an exception may be thrown in function 'swap' which should not throw exceptions [bugprone-exception-escape]
13:6: an exception may be thrown in function 'iter_move' which should not throw exceptions [bugprone-exception-escape]
15:6: an exception may be thrown in function 'a' which should not throw exceptions [bugprone-exception-escape]
16:6: an exception may be thrown in function 'b' which should not throw exceptions [bugprone-exception-escape]
17:6: an exception may be thrown in function 'c' which should not throw exceptions [bugprone-exception-escape]
18:6: an exception may be thrown in function 'd' which should not throw exceptions [bugprone-exception-escape]
19:6: an exception may be thrown in function 'e' which should not throw exceptions [bugprone-exception-escape]
21:5: an exception may be thrown in function 'main' which should not throw exceptions [bugprone-exception-escape]
7:3: an exception may be thrown in function '~S' which should not throw exceptions [bugprone-exception-escape]
9:3: an exception may be thrown in function 'S' which should not throw exceptions [bugprone-exception-escape]
XEOF
cat > "$TMP/options4/ex2.cc" <<'XEOF'
namespace n { struct E {}; void named() { throw E(); } void other() noexcept(false) { throw 1; } }
struct Base {}; struct Der : Base {};
void quiet() {}
void h() noexcept { quiet(); }
void i() noexcept { throw Der(); }
struct M { void named() { throw 2; } };
void swap(int &, int &) noexcept(false) { throw 1; }
void iter_swap(int *, int *) noexcept(false) {}
void mine() noexcept(false) {}
struct T { ~T() noexcept(false) { throw 1; } T(T &&) noexcept(false) {} };
void u() noexcept { quiet(); n::other(); }
XEOF
options4_case "ex2.cc bugprone-exception-escape FunctionsThatShouldNotThrow: 'named'" bugprone-exception-escape ex2.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.FunctionsThatShouldNotThrow: "named"}}' <<'XEOF'
11:6: an exception may be thrown in function 'u' which should not throw exceptions [bugprone-exception-escape]
1:33: an exception may be thrown in function 'named' which should not throw exceptions [bugprone-exception-escape]
5:6: an exception may be thrown in function 'i' which should not throw exceptions [bugprone-exception-escape]
6:17: an exception may be thrown in function 'named' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex2.cc bugprone-exception-escape IgnoredExceptions: 'Base'" bugprone-exception-escape ex2.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.IgnoredExceptions: "Base"}}' <<'XEOF'
11:6: an exception may be thrown in function 'u' which should not throw exceptions [bugprone-exception-escape]
5:6: an exception may be thrown in function 'i' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex2.cc bugprone-exception-escape TreatFunctionsWithoutSpecificationAsThrowing: All" bugprone-exception-escape ex2.cc "-std=c++14 -w" '{CheckOptions: {bugprone-exception-escape.TreatFunctionsWithoutSpecificationAsThrowing: All}}' <<'XEOF'
11:6: an exception may be thrown in function 'u' which should not throw exceptions [bugprone-exception-escape]
4:6: an exception may be thrown in function 'h' which should not throw exceptions [bugprone-exception-escape]
5:6: an exception may be thrown in function 'i' which should not throw exceptions [bugprone-exception-escape]
XEOF
options4_case "ex2.cc bugprone-unsafe-to-allow-exceptions " bugprone-unsafe-to-allow-exceptions ex2.cc "-std=c++14 -w" '{CheckOptions: {}}' <<'XEOF'
10:12: function '~T' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
10:46: function 'T' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
7:6: function 'swap' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
8:6: function 'iter_swap' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
XEOF
options4_case "ex2.cc bugprone-unsafe-to-allow-exceptions CheckedSwapFunctions: 'mine'" bugprone-unsafe-to-allow-exceptions ex2.cc "-std=c++14 -w" '{CheckOptions: {bugprone-unsafe-to-allow-exceptions.CheckedSwapFunctions: "mine"}}' <<'XEOF'
10:12: function '~T' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
10:46: function 'T' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
XEOF
options4_case "ex2.cc bugprone-unsafe-to-allow-exceptions CheckedSwapFunctions: 'mine;swap'" bugprone-unsafe-to-allow-exceptions ex2.cc "-std=c++14 -w" '{CheckOptions: {bugprone-unsafe-to-allow-exceptions.CheckedSwapFunctions: "mine;swap"}}' <<'XEOF'
10:12: function '~T' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
10:46: function 'T' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
7:6: function 'swap' should not throw exceptions but it is still marked as potentially throwing [bugprone-unsafe-to-allow-exceptions]
XEOF
cat > "$TMP/options4/omp.cc" <<'XEOF'
struct G {};
void f() {
#pragma omp parallel
  { throw G(); }
#pragma omp parallel
  { throw 1; }
}
XEOF
options4_case "omp.cc openmp-exception-escape " openmp-exception-escape omp.cc "-std=c++14 -fopenmp" '{CheckOptions: {}}' <<'XEOF'
4:3: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
6:3: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
XEOF
options4_case "omp.cc openmp-exception-escape IgnoredExceptions: 'G'" openmp-exception-escape omp.cc "-std=c++14 -fopenmp" '{CheckOptions: {openmp-exception-escape.IgnoredExceptions: "G"}}' <<'XEOF'
6:3: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
XEOF
cat > "$TMP/options4/il.cc" <<'XEOF'
void f() {}
int v;
struct S {};
enum E { A };
class C {};
union U { int a; };
template <class T> struct Tm {};
extern "C" void g() {}
XEOF
options4_case "il.cc misc-use-internal-linkage " misc-use-internal-linkage il.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
1:6: function 'f' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
2:5: variable 'v' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
3:8: struct 'S' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
4:6: enum 'E' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
5:7: class 'C' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
6:7: union 'U' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
7:27: struct 'Tm' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
XEOF
options4_case "il.cc misc-use-internal-linkage AnalyzeFunctions: false" misc-use-internal-linkage il.cc "-std=c++20" '{CheckOptions: {misc-use-internal-linkage.AnalyzeFunctions: false}}' <<'XEOF'
2:5: variable 'v' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
3:8: struct 'S' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
4:6: enum 'E' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
5:7: class 'C' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
6:7: union 'U' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
7:27: struct 'Tm' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
XEOF
options4_case "il.cc misc-use-internal-linkage AnalyzeTypes: false" misc-use-internal-linkage il.cc "-std=c++20" '{CheckOptions: {misc-use-internal-linkage.AnalyzeTypes: false}}' <<'XEOF'
1:6: function 'f' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
2:5: variable 'v' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
XEOF
options4_case "il.cc misc-use-internal-linkage AnalyzeVariables: false" misc-use-internal-linkage il.cc "-std=c++20" '{CheckOptions: {misc-use-internal-linkage.AnalyzeVariables: false}}' <<'XEOF'
1:6: function 'f' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
3:8: struct 'S' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
4:6: enum 'E' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
5:7: class 'C' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
6:7: union 'U' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
7:27: struct 'Tm' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
XEOF
cat > "$TMP/options4/ov.cc" <<'XEOF'
struct B {
  virtual void a(); virtual void b(); virtual ~B(); virtual void operator+(int); virtual void c(); virtual operator int();
  protected: virtual void d();
};
struct D : B {
private: void a() override; ~D() override; void operator+(int) override; operator int() override;
protected: void b() override;
public: void d() override; void c() override;
};
namespace n { struct N { virtual void q(); }; }
struct M : n::N { private: void q() override; };
XEOF
options4_case "ov.cc misc-override-with-different-visibility " misc-override-with-different-visibility ov.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
11:33: visibility of function 'q' is changed from public in class 'N' to private [misc-override-with-different-visibility]
6:15: visibility of function 'a' is changed from public in class 'B' to private [misc-override-with-different-visibility]
7:17: visibility of function 'b' is changed from public in class 'B' to protected [misc-override-with-different-visibility]
8:14: visibility of function 'd' is changed from protected in class 'B' to public [misc-override-with-different-visibility]
XEOF
options4_case "ov.cc misc-override-with-different-visibility CheckDestructors: true" misc-override-with-different-visibility ov.cc "-std=c++20" '{CheckOptions: {misc-override-with-different-visibility.CheckDestructors: true}}' <<'XEOF'
11:33: visibility of function 'q' is changed from public in class 'N' to private [misc-override-with-different-visibility]
6:15: visibility of function 'a' is changed from public in class 'B' to private [misc-override-with-different-visibility]
6:29: visibility of function '~D' is changed from public in class 'B' to private [misc-override-with-different-visibility]
7:17: visibility of function 'b' is changed from public in class 'B' to protected [misc-override-with-different-visibility]
8:14: visibility of function 'd' is changed from protected in class 'B' to public [misc-override-with-different-visibility]
XEOF
options4_case "ov.cc misc-override-with-different-visibility CheckOperators: true" misc-override-with-different-visibility ov.cc "-std=c++20" '{CheckOptions: {misc-override-with-different-visibility.CheckOperators: true}}' <<'XEOF'
11:33: visibility of function 'q' is changed from public in class 'N' to private [misc-override-with-different-visibility]
6:15: visibility of function 'a' is changed from public in class 'B' to private [misc-override-with-different-visibility]
6:49: visibility of function 'operator+' is changed from public in class 'B' to private [misc-override-with-different-visibility]
6:74: visibility of function 'operator int' is changed from public in class 'B' to private [misc-override-with-different-visibility]
7:17: visibility of function 'b' is changed from public in class 'B' to protected [misc-override-with-different-visibility]
8:14: visibility of function 'd' is changed from protected in class 'B' to public [misc-override-with-different-visibility]
XEOF
options4_case "ov.cc misc-override-with-different-visibility DisallowedVisibilityChange: widening" misc-override-with-different-visibility ov.cc "-std=c++20" '{CheckOptions: {misc-override-with-different-visibility.DisallowedVisibilityChange: widening}}' <<'XEOF'
8:14: visibility of function 'd' is changed from protected in class 'B' to public [misc-override-with-different-visibility]
XEOF
options4_case "ov.cc misc-override-with-different-visibility DisallowedVisibilityChange: narrowing" misc-override-with-different-visibility ov.cc "-std=c++20" '{CheckOptions: {misc-override-with-different-visibility.DisallowedVisibilityChange: narrowing}}' <<'XEOF'
11:33: visibility of function 'q' is changed from public in class 'N' to private [misc-override-with-different-visibility]
6:15: visibility of function 'a' is changed from public in class 'B' to private [misc-override-with-different-visibility]
7:17: visibility of function 'b' is changed from public in class 'B' to protected [misc-override-with-different-visibility]
XEOF
options4_case "ov.cc misc-override-with-different-visibility IgnoredFunctions: 'a;b'" misc-override-with-different-visibility ov.cc "-std=c++20" '{CheckOptions: {misc-override-with-different-visibility.IgnoredFunctions: "a;b"}}' <<'XEOF'
11:33: visibility of function 'q' is changed from public in class 'N' to private [misc-override-with-different-visibility]
8:14: visibility of function 'd' is changed from protected in class 'B' to public [misc-override-with-different-visibility]
XEOF
options4_case "ov.cc misc-override-with-different-visibility IgnoredFunctions: 'B::a'" misc-override-with-different-visibility ov.cc "-std=c++20" '{CheckOptions: {misc-override-with-different-visibility.IgnoredFunctions: "B::a"}}' <<'XEOF'
11:33: visibility of function 'q' is changed from public in class 'N' to private [misc-override-with-different-visibility]
7:17: visibility of function 'b' is changed from public in class 'B' to protected [misc-override-with-different-visibility]
8:14: visibility of function 'd' is changed from protected in class 'B' to public [misc-override-with-different-visibility]
XEOF
options4_case "ov.cc misc-override-with-different-visibility IgnoredFunctions: 'n::N::q'" misc-override-with-different-visibility ov.cc "-std=c++20" '{CheckOptions: {misc-override-with-different-visibility.IgnoredFunctions: "n::N::q"}}' <<'XEOF'
6:15: visibility of function 'a' is changed from public in class 'B' to private [misc-override-with-different-visibility]
7:17: visibility of function 'b' is changed from public in class 'B' to protected [misc-override-with-different-visibility]
8:14: visibility of function 'd' is changed from protected in class 'B' to public [misc-override-with-different-visibility]
XEOF
cat > "$TMP/options4/g1.cc" <<'XEOF'
struct T { int x; }; struct U { U(); };
void f(T aa, U bb);
void h() { f(/*xx=*/{}, /*yy=*/U()); f(/*aa=*/{}, /*bb=*/{}); }
XEOF
options4_case "g1.cc bugprone-argument-comment " bugprone-argument-comment g1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
3:14: argument name 'xx' in comment does not match parameter name 'aa' [bugprone-argument-comment]
3:25: argument name 'yy' in comment does not match parameter name 'bb' [bugprone-argument-comment]
XEOF
cat > "$TMP/options4/g5.cc" <<'XEOF'
extern int e; int *gp; const int *cp; const char *const names[] = {"a"}; const char *arr[] = {"a"};
struct S {}; const S *sp; int &gr = *gp; const int &cr = *cp; void (*fp)(); S *const csp = nullptr;
void a(); void a(); extern int q;
struct Th { Th() noexcept(false); }; struct Th2 { Th2(); }; Th th; Th2 th2; static Th th3;
XEOF
options4_case "g5.cc cppcoreguidelines-avoid-non-const-global-variables " cppcoreguidelines-avoid-non-const-global-variables g5.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
1:12: variable 'e' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
1:20: variable 'gp' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
1:20: variable 'gp' provides global access to a non-const object; consider making the pointed-to data 'const' [cppcoreguidelines-avoid-non-const-global-variables]
1:35: variable 'cp' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
1:86: variable 'arr' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
2:23: variable 'sp' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
2:32: variable 'gr' provides global access to a non-const object; consider making the referenced data 'const' [cppcoreguidelines-avoid-non-const-global-variables]
2:70: variable 'fp' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
2:70: variable 'fp' provides global access to a non-const object; consider making the pointed-to data 'const' [cppcoreguidelines-avoid-non-const-global-variables]
2:86: variable 'csp' provides global access to a non-const object; consider making the pointed-to data 'const' [cppcoreguidelines-avoid-non-const-global-variables]
3:32: variable 'q' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
4:64: variable 'th' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
4:72: variable 'th2' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
4:87: variable 'th3' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
XEOF
cat > "$TMP/options4/g2.cc" <<'XEOF'
extern int e; int *gp; const int *cp; const char *const names[] = {"a"}; const char *arr[] = {"a"};
struct S {}; const S *sp; int &gr = *gp; const int &cr = *cp; void (*fp)(); S *const csp = nullptr;
void a(); void a(); extern int q; extern int q;
struct Th { Th() noexcept(false); }; struct Th2 { Th2(); }; Th th; Th2 th2; static Th th3;
XEOF
options4_case "g2.cc readability-redundant-declaration " readability-redundant-declaration g2.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
3:16: redundant 'a' declaration [readability-redundant-declaration]
3:46: redundant 'q' declaration [readability-redundant-declaration]
XEOF
options4_case "g2.cc bugprone-throwing-static-initialization " bugprone-throwing-static-initialization g2.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
4:64: initialization of 'th' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
4:72: initialization of 'th2' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
4:87: initialization of 'th3' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
XEOF
cat > "$TMP/options4/g6.cc" <<'XEOF'
#include <string>
#include <memory>
struct M { M(); };
template <class T> struct R {
  M m; std::string s;
  int g(int i) { return static_cast<int>(i); }
  void k(std::unique_ptr<int> &p) { if (*p.get()) return; std::string e = ""; return; }
};
void v(std::unique_ptr<int> &p) { R<int> r; r.g(1); r.k(p); }
struct N { void n() { return; } };
namespace ns { void m() { return; } }
extern int q;
extern int q;
XEOF
options4_case "g6.cc readability-redundant-control-flow " readability-redundant-control-flow g6.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
10:23: redundant return statement at the end of a function with a void return type [readability-redundant-control-flow]
11:27: redundant return statement at the end of a function with a void return type [readability-redundant-control-flow]
7:79: redundant return statement at the end of a function with a void return type [readability-redundant-control-flow]
XEOF
options4_case "g6.cc readability-redundant-declaration " readability-redundant-declaration g6.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
13:12: redundant 'q' declaration [readability-redundant-declaration]
XEOF
options4_case "g6.cc readability-redundant-string-init " readability-redundant-string-init g6.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
7:71: redundant string initialization [readability-redundant-string-init]
XEOF
cat > "$TMP/options4/b1.cc" <<'XEOF'
#include <mutex>
#include <functional>
#include <cstdlib>
#define DISALLOW_COPY_AND_ASSIGN(x) x(const x&) = delete
#define NOCOPY(x) x(const x&) = delete
struct S { DISALLOW_COPY_AND_ASSIGN(S); };
struct Q { NOCOPY(Q); };
const char *a = "a\\b\\c";
enum E { E1, E2, E3 };
int arr[] = {1, 2, 3};
enum F { A, B };
int arr2[] = {
  1,
  2
};
void use_seed() { std::srand(1); std::srand(time(0)); }
void locks(std::mutex &m) { std::lock_guard<std::mutex> l(m); }
using LG = std::lock_guard<std::mutex>;
struct St { static int v; }; St s; namespace a1 { namespace b { namespace c { struct St2 { static int v; }; St2 s2; } } } int y = s.v + a1::b::c::s2.v;
int sh(int x, unsigned u) { return x & 4 | u >> 1; }
XEOF
options4_case "b1.cc readability-trailing-comma " readability-trailing-comma b1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
14:4: initializer list should have a trailing comma [readability-trailing-comma]
XEOF
options4_case "b1.cc readability-trailing-comma SingleLineCommaPolicy: Append" readability-trailing-comma b1.cc "-std=c++20" '{CheckOptions: {readability-trailing-comma.SingleLineCommaPolicy: Append}}' <<'XEOF'
10:21: initializer list should have a trailing comma [readability-trailing-comma]
11:14: enum should have a trailing comma [readability-trailing-comma]
14:4: initializer list should have a trailing comma [readability-trailing-comma]
9:20: enum should have a trailing comma [readability-trailing-comma]
XEOF
options4_case "b1.cc readability-trailing-comma SingleLineCommaPolicy: Ignore" readability-trailing-comma b1.cc "-std=c++20" '{CheckOptions: {readability-trailing-comma.SingleLineCommaPolicy: Ignore}}' <<'XEOF'
14:4: initializer list should have a trailing comma [readability-trailing-comma]
XEOF
options4_case "b1.cc readability-trailing-comma MultiLineCommaPolicy: Remove" readability-trailing-comma b1.cc "-std=c++20" '{CheckOptions: {readability-trailing-comma.MultiLineCommaPolicy: Remove}}' <<'XEOF'
XEOF
options4_case "b1.cc readability-trailing-comma MultiLineCommaPolicy: Ignore" readability-trailing-comma b1.cc "-std=c++20" '{CheckOptions: {readability-trailing-comma.MultiLineCommaPolicy: Ignore}}' <<'XEOF'
XEOF
cat > "$TMP/options4/b3.cc" <<'XEOF'
enum E { E1, E2, };
enum F {
  F1,
};
int a[] = {1, 2, };
int b[2][2] = {
  {1, 2},
  {3, 4},
};
int c[] = {};
XEOF
options4_case "b3.cc readability-trailing-comma " readability-trailing-comma b3.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
1:16: enum should not have a trailing comma [readability-trailing-comma]
5:16: initializer list should not have a trailing comma [readability-trailing-comma]
XEOF
options4_case "b3.cc readability-trailing-comma SingleLineCommaPolicy: Append" readability-trailing-comma b3.cc "-std=c++20" '{CheckOptions: {readability-trailing-comma.SingleLineCommaPolicy: Append}}' <<'XEOF'
7:8: initializer list should have a trailing comma [readability-trailing-comma]
8:8: initializer list should have a trailing comma [readability-trailing-comma]
XEOF
options4_case "b3.cc readability-trailing-comma SingleLineCommaPolicy: Ignore" readability-trailing-comma b3.cc "-std=c++20" '{CheckOptions: {readability-trailing-comma.SingleLineCommaPolicy: Ignore}}' <<'XEOF'
XEOF
options4_case "b3.cc readability-trailing-comma MultiLineCommaPolicy: Remove" readability-trailing-comma b3.cc "-std=c++20" '{CheckOptions: {readability-trailing-comma.MultiLineCommaPolicy: Remove}}' <<'XEOF'
1:16: enum should not have a trailing comma [readability-trailing-comma]
3:5: enum should not have a trailing comma [readability-trailing-comma]
5:16: initializer list should not have a trailing comma [readability-trailing-comma]
8:9: initializer list should not have a trailing comma [readability-trailing-comma]
XEOF
options4_case "b3.cc readability-trailing-comma MultiLineCommaPolicy: Ignore" readability-trailing-comma b3.cc "-std=c++20" '{CheckOptions: {readability-trailing-comma.MultiLineCommaPolicy: Ignore}}' <<'XEOF'
1:16: enum should not have a trailing comma [readability-trailing-comma]
5:16: initializer list should not have a trailing comma [readability-trailing-comma]
XEOF
options4_case "b1.cc modernize-replace-disallow-copy-and-assign-macro MacroName: NOCOPY" modernize-replace-disallow-copy-and-assign-macro b1.cc "-std=c++20" '{CheckOptions: {modernize-replace-disallow-copy-and-assign-macro.MacroName: NOCOPY}}' <<'XEOF'
7:12: prefer deleting copy constructor and assignment operator over using macro 'NOCOPY' [modernize-replace-disallow-copy-and-assign-macro]
XEOF
options4_case "b1.cc modernize-raw-string-literal DelimiterStem: zz" modernize-raw-string-literal b1.cc "-std=c++20" '{CheckOptions: {modernize-raw-string-literal.DelimiterStem: zz}}' <<'XEOF'
XEOF
options4_case "b1.cc modernize-use-scoped-lock " modernize-use-scoped-lock b1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
17:29: use 'std::scoped_lock' instead of 'std::lock_guard' [modernize-use-scoped-lock]
18:12: use 'std::scoped_lock' instead of 'std::lock_guard' [modernize-use-scoped-lock]
XEOF
options4_case "b1.cc modernize-use-scoped-lock WarnOnSingleLocks: false" modernize-use-scoped-lock b1.cc "-std=c++20" '{CheckOptions: {modernize-use-scoped-lock.WarnOnSingleLocks: false}}' <<'XEOF'
18:12: use 'std::scoped_lock' instead of 'std::lock_guard' [modernize-use-scoped-lock]
XEOF
options4_case "b1.cc modernize-use-scoped-lock WarnOnUsingAndTypedef: false" modernize-use-scoped-lock b1.cc "-std=c++20" '{CheckOptions: {modernize-use-scoped-lock.WarnOnUsingAndTypedef: false}}' <<'XEOF'
17:29: use 'std::scoped_lock' instead of 'std::lock_guard' [modernize-use-scoped-lock]
XEOF
options4_case "b1.cc bugprone-signed-bitwise IgnorePositiveIntegerLiterals: true" bugprone-signed-bitwise b1.cc "-std=c++20" '{CheckOptions: {bugprone-signed-bitwise.IgnorePositiveIntegerLiterals: true}}' <<'XEOF'
20:36: use of a signed integer operand with a binary bitwise operator [bugprone-signed-bitwise]
XEOF
cat > "$TMP/options4/b2.cc" <<'XEOF'
#include <cstdlib>
#include <random>
typedef long my_t; long get();
void f() { my_t t = get(); std::mt19937 g(t); std::mt19937 h(5); std::srand(t); }
XEOF
options4_case "b2.cc cert-msc51-cpp " cert-msc51-cpp b2.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
4:60: random number generator seeded with a constant value will generate a predictable sequence of values [cert-msc51-cpp]
XEOF
options4_case "b2.cc cert-msc51-cpp DisallowedSeedTypes: 'my_t'" cert-msc51-cpp b2.cc "-std=c++20" '{CheckOptions: {cert-msc51-cpp.DisallowedSeedTypes: "my_t"}}' <<'XEOF'
4:41: random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values [cert-msc51-cpp]
4:60: random number generator seeded with a constant value will generate a predictable sequence of values [cert-msc51-cpp]
4:66: random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values [cert-msc51-cpp]
XEOF
options4_case "b2.cc cert-msc51-cpp DisallowedSeedTypes: ''" cert-msc51-cpp b2.cc "-std=c++20" '{CheckOptions: {cert-msc51-cpp.DisallowedSeedTypes: ""}}' <<'XEOF'
4:60: random number generator seeded with a constant value will generate a predictable sequence of values [cert-msc51-cpp]
XEOF
options4_case "b2.cc bugprone-random-generator-seed " bugprone-random-generator-seed b2.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
4:60: random number generator seeded with a constant value will generate a predictable sequence of values [bugprone-random-generator-seed]
XEOF
options4_case "b2.cc bugprone-random-generator-seed DisallowedSeedTypes: 'my_t'" bugprone-random-generator-seed b2.cc "-std=c++20" '{CheckOptions: {bugprone-random-generator-seed.DisallowedSeedTypes: "my_t"}}' <<'XEOF'
4:41: random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values [bugprone-random-generator-seed]
4:60: random number generator seeded with a constant value will generate a predictable sequence of values [bugprone-random-generator-seed]
4:66: random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values [bugprone-random-generator-seed]
XEOF
options4_case "b2.cc bugprone-random-generator-seed DisallowedSeedTypes: ''" bugprone-random-generator-seed b2.cc "-std=c++20" '{CheckOptions: {bugprone-random-generator-seed.DisallowedSeedTypes: ""}}' <<'XEOF'
4:60: random number generator seeded with a constant value will generate a predictable sequence of values [bugprone-random-generator-seed]
XEOF
options4_case "b2.cc cert-msc32-c " cert-msc32-c b2.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
4:60: random number generator seeded with a constant value will generate a predictable sequence of values [cert-msc32-c]
XEOF
options4_case "b2.cc cert-msc32-c DisallowedSeedTypes: 'my_t'" cert-msc32-c b2.cc "-std=c++20" '{CheckOptions: {cert-msc32-c.DisallowedSeedTypes: "my_t"}}' <<'XEOF'
4:41: random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values [cert-msc32-c]
4:60: random number generator seeded with a constant value will generate a predictable sequence of values [cert-msc32-c]
4:66: random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values [cert-msc32-c]
XEOF
options4_case "b2.cc cert-msc32-c DisallowedSeedTypes: ''" cert-msc32-c b2.cc "-std=c++20" '{CheckOptions: {cert-msc32-c.DisallowedSeedTypes: ""}}' <<'XEOF'
4:60: random number generator seeded with a constant value will generate a predictable sequence of values [cert-msc32-c]
XEOF
cat > "$TMP/options4/m1.cc" <<'XEOF'
#define BL bool b = 1
#define ED struct A { A() {} ~A(); }; A::~A() = default
#define DEL struct B { private: B(const B&); }
#define US typedef int T1
#define CP void f(const int)
#define RV(x) void g() { return x; }
#define V() void vv()
#define DCL struct W { int w; }; extern int q; extern int q
#define CAST int c(int i) { return static_cast<int>(i); }
#define SW(i) switch (i) {}
#define SUF long n = 1l
#define NUL int *p = 0
BL;
ED;
DEL;
US;
CP;
V();
RV(vv());
DCL;
CAST
void s(int i) { SW(i); }
SUF;
NUL;
#define CRT const int crt()
CRT;
#define IDP void idp(int a); void idp(int b) {}
IDP
#include <memory>
#define GET(p) if (*p.get()) {}
void gg(std::unique_ptr<int> &p) { GET(p); }
struct P { int x, y; };
#define PI P pp{1, 2}
PI;
#define MEM struct M2 { int m = 0; M2() : m(0) {} }
MEM;
#define MEM2 struct M3 { int m; M3() : m(0) {} }
MEM2;
#define BOOLR(a) bool br(int a) { if (a > 1) return true; else return false; }
BOOLR(z)
#define DOW void dw() { do {} while (0); }
DOW
XEOF
options4_case "m1.cc modernize-use-equals-default " modernize-use-equals-default m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc modernize-use-equals-default IgnoreMacros: false" modernize-use-equals-default m1.cc "-std=c++20" '{CheckOptions: {modernize-use-equals-default.IgnoreMacros: false}}' <<'XEOF'
14:1: use '= default' to define a trivial default constructor [modernize-use-equals-default]
XEOF
options4_case "m1.cc modernize-use-equals-delete " modernize-use-equals-delete m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc modernize-use-equals-delete IgnoreMacros: false" modernize-use-equals-delete m1.cc "-std=c++20" '{CheckOptions: {modernize-use-equals-delete.IgnoreMacros: false}}' <<'XEOF'
15:1: use '= delete' to prohibit calling of a special member function [modernize-use-equals-delete]
XEOF
options4_case "m1.cc modernize-use-using " modernize-use-using m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc modernize-use-using IgnoreMacros: false" modernize-use-using m1.cc "-std=c++20" '{CheckOptions: {modernize-use-using.IgnoreMacros: false}}' <<'XEOF'
16:1: use 'using' instead of 'typedef' [modernize-use-using]
XEOF
options4_case "m1.cc readability-avoid-const-params-in-decls " readability-avoid-const-params-in-decls m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc readability-avoid-const-params-in-decls IgnoreMacros: false" readability-avoid-const-params-in-decls m1.cc "-std=c++20" '{CheckOptions: {readability-avoid-const-params-in-decls.IgnoreMacros: false}}' <<'XEOF'
17:1: parameter 1 is const-qualified in the function declaration; const-qualification of parameters only has an effect in function definitions [readability-avoid-const-params-in-decls]
XEOF
options4_case "m1.cc readability-avoid-return-with-void-value " readability-avoid-return-with-void-value m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc readability-avoid-return-with-void-value IgnoreMacros: false" readability-avoid-return-with-void-value m1.cc "-std=c++20" '{CheckOptions: {readability-avoid-return-with-void-value.IgnoreMacros: false}}' <<'XEOF'
19:1: return statement within a void function should not have a specified return value [readability-avoid-return-with-void-value]
XEOF
options4_case "m1.cc readability-inconsistent-declaration-parameter-name " readability-inconsistent-declaration-parameter-name m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc readability-inconsistent-declaration-parameter-name IgnoreMacros: false" readability-inconsistent-declaration-parameter-name m1.cc "-std=c++20" '{CheckOptions: {readability-inconsistent-declaration-parameter-name.IgnoreMacros: false}}' <<'XEOF'
28:1: function 'idp' has a definition with different parameter names [readability-inconsistent-declaration-parameter-name]
XEOF
options4_case "m1.cc readability-redundant-casting " readability-redundant-casting m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc readability-redundant-casting IgnoreMacros: false" readability-redundant-casting m1.cc "-std=c++20" '{CheckOptions: {readability-redundant-casting.IgnoreMacros: false}}' <<'XEOF'
21:1: redundant explicit casting to the same type 'int' as the sub-expression, remove this casting [readability-redundant-casting]
XEOF
options4_case "m1.cc readability-redundant-declaration " readability-redundant-declaration m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc readability-redundant-declaration IgnoreMacros: false" readability-redundant-declaration m1.cc "-std=c++20" '{CheckOptions: {readability-redundant-declaration.IgnoreMacros: false}}' <<'XEOF'
20:1: redundant 'q' declaration [readability-redundant-declaration]
XEOF
options4_case "m1.cc readability-redundant-smartptr-get " readability-redundant-smartptr-get m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc readability-redundant-smartptr-get IgnoreMacros: false" readability-redundant-smartptr-get m1.cc "-std=c++20" '{CheckOptions: {readability-redundant-smartptr-get.IgnoreMacros: false}}' <<'XEOF'
31:40: redundant get() call on smart pointer [readability-redundant-smartptr-get]
XEOF
options4_case "m1.cc readability-trivial-switch " readability-trivial-switch m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc readability-trivial-switch IgnoreMacros: false" readability-trivial-switch m1.cc "-std=c++20" '{CheckOptions: {readability-trivial-switch.IgnoreMacros: false}}' <<'XEOF'
22:17: switch statement without labels has no effect [readability-trivial-switch]
XEOF
options4_case "m1.cc readability-uppercase-literal-suffix " readability-uppercase-literal-suffix m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc readability-uppercase-literal-suffix IgnoreMacros: false" readability-uppercase-literal-suffix m1.cc "-std=c++20" '{CheckOptions: {readability-uppercase-literal-suffix.IgnoreMacros: false}}' <<'XEOF'
23:1: integer literal has suffix 'l', which is not uppercase [readability-uppercase-literal-suffix]
XEOF
options4_case "m1.cc modernize-use-designated-initializers " modernize-use-designated-initializers m1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
XEOF
options4_case "m1.cc modernize-use-designated-initializers IgnoreMacros: false" modernize-use-designated-initializers m1.cc "-std=c++20" '{CheckOptions: {modernize-use-designated-initializers.IgnoreMacros: false}}' <<'XEOF'
34:1: use designated initializer list to initialize 'P' [modernize-use-designated-initializers]
XEOF
cat > "$TMP/options4/s1.cc" <<'XEOF'
void f(const int);
void g(int, const char, const int* const);
struct A { void m(const int); A(const int); };
void s(int i) {
  switch (i) {}
  switch (i) ;
  switch (i) { default: break; }
  switch (i) { case 1: break; }
  switch (i) i++;
}
enum E { X };
struct M { int a = 0; int b{1}; char c = 'x'; bool d = false; int *p = nullptr; E e = X; double h = 1.0; int z{}; int n = 0;
  M() : a(0), b(1), c('x'), d(false), p(nullptr), e(X), h(1.0), z(0), n(1) {}
  M(int) : a{}, b{2}, z{} {}
};
XEOF
options4_case "s1.cc readability-trivial-switch " readability-trivial-switch s1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
5:3: switch statement without labels has no effect [readability-trivial-switch]
6:3: switch statement without labels has no effect [readability-trivial-switch]
7:3: switch with default label only [readability-trivial-switch]
8:3: switch with only one case; use an if statement [readability-trivial-switch]
9:3: switch statement without labels has no effect [readability-trivial-switch]
XEOF
options4_case "s1.cc modernize-use-default-member-init " modernize-use-default-member-init s1.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
13:15: member initializer for 'b' is redundant [modernize-use-default-member-init]
13:21: member initializer for 'c' is redundant [modernize-use-default-member-init]
13:29: member initializer for 'd' is redundant [modernize-use-default-member-init]
13:39: member initializer for 'p' is redundant [modernize-use-default-member-init]
13:51: member initializer for 'e' is redundant [modernize-use-default-member-init]
13:57: member initializer for 'h' is redundant [modernize-use-default-member-init]
13:65: member initializer for 'z' is redundant [modernize-use-default-member-init]
13:9: member initializer for 'a' is redundant [modernize-use-default-member-init]
14:12: member initializer for 'a' is redundant [modernize-use-default-member-init]
14:23: member initializer for 'z' is redundant [modernize-use-default-member-init]
XEOF
cat > "$TMP/options4/s2.cc" <<'XEOF'
void s(int i) { switch (i) { case 1: break; default: break; } }
XEOF
options4_case "s2.cc readability-trivial-switch " readability-trivial-switch s2.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
1:17: switch could be better written as an if-else statement [readability-trivial-switch]
XEOF
cat > "$TMP/options4/em.cc" <<'XEOF'
#include <vector>
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <tuple>
struct W { W(int); W(); W(int, int); };
namespace my { template <class T> struct Vec { void push_back(const T &); void push_back(T &&); void push_front(T &&); void push_front(const T &); void push(T &&); void push(const T &); template <class... A> void emplace_back(A &&...); };
template <class T> struct Ptr { Ptr(T *); }; struct Pr { int a, b; Pr(int, int); }; Pr mk(int, int); }
struct X { X(int, int); X(my::Pr); };
void f(my::Vec<W> &m, std::vector<W> &v, std::vector<std::unique_ptr<int>> &u, std::vector<my::Ptr<int>> &p, std::vector<X> &x, std::vector<my::Pr> &pr) {
  m.push_back(W(1));
  m.push_front(W(1));
  m.push(W(1));
  v.push_back(W(1));
  v.push_back(1);
  v.push_back({1, 2});
  v.push_back(W{1, 2});
  p.push_back(my::Ptr<int>(new int(1)));
  x.push_back(my::mk(1, 2));
  pr.push_back(my::Pr(1, 2));
  v.emplace_back(W(1));
  v.emplace_back(W());
  m.emplace_back(W(1, 2));
}
XEOF
options4_case "em.cc modernize-use-emplace " modernize-use-emplace em.cc "-std=c++20" '{CheckOptions: {}}' <<'XEOF'
15:5: use emplace_back instead of push_back [modernize-use-emplace]
16:5: use emplace_back instead of push_back [modernize-use-emplace]
17:5: use emplace_back instead of push_back [modernize-use-emplace]
18:5: use emplace_back instead of push_back [modernize-use-emplace]
20:5: use emplace_back instead of push_back [modernize-use-emplace]
21:6: use emplace_back instead of push_back [modernize-use-emplace]
22:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
23:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
XEOF
options4_case "em.cc modernize-use-emplace ContainersWithPushBack: 'my::Vec'" modernize-use-emplace em.cc "-std=c++20" '{CheckOptions: {modernize-use-emplace.ContainersWithPushBack: "my::Vec"}}' <<'XEOF'
12:5: use emplace_back instead of push_back [modernize-use-emplace]
22:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
23:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
XEOF
options4_case "em.cc modernize-use-emplace ContainersWithPushFront: 'my::Vec'" modernize-use-emplace em.cc "-std=c++20" '{CheckOptions: {modernize-use-emplace.ContainersWithPushFront: "my::Vec"}}' <<'XEOF'
13:5: use emplace_front instead of push_front [modernize-use-emplace]
15:5: use emplace_back instead of push_back [modernize-use-emplace]
16:5: use emplace_back instead of push_back [modernize-use-emplace]
17:5: use emplace_back instead of push_back [modernize-use-emplace]
18:5: use emplace_back instead of push_back [modernize-use-emplace]
20:5: use emplace_back instead of push_back [modernize-use-emplace]
21:6: use emplace_back instead of push_back [modernize-use-emplace]
22:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
23:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
XEOF
options4_case "em.cc modernize-use-emplace ContainersWithPush: 'my::Vec'" modernize-use-emplace em.cc "-std=c++20" '{CheckOptions: {modernize-use-emplace.ContainersWithPush: "my::Vec"}}' <<'XEOF'
14:5: use emplace instead of push [modernize-use-emplace]
15:5: use emplace_back instead of push_back [modernize-use-emplace]
16:5: use emplace_back instead of push_back [modernize-use-emplace]
17:5: use emplace_back instead of push_back [modernize-use-emplace]
18:5: use emplace_back instead of push_back [modernize-use-emplace]
20:5: use emplace_back instead of push_back [modernize-use-emplace]
21:6: use emplace_back instead of push_back [modernize-use-emplace]
22:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
23:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
XEOF
options4_case "em.cc modernize-use-emplace IgnoreImplicitConstructors: true" modernize-use-emplace em.cc "-std=c++20" '{CheckOptions: {modernize-use-emplace.IgnoreImplicitConstructors: true}}' <<'XEOF'
15:5: use emplace_back instead of push_back [modernize-use-emplace]
17:5: use emplace_back instead of push_back [modernize-use-emplace]
18:5: use emplace_back instead of push_back [modernize-use-emplace]
21:6: use emplace_back instead of push_back [modernize-use-emplace]
22:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
23:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
XEOF
options4_case "em.cc modernize-use-emplace SmartPointers: ''" modernize-use-emplace em.cc "-std=c++20" '{CheckOptions: {modernize-use-emplace.SmartPointers: ""}}' <<'XEOF'
15:5: use emplace_back instead of push_back [modernize-use-emplace]
16:5: use emplace_back instead of push_back [modernize-use-emplace]
17:5: use emplace_back instead of push_back [modernize-use-emplace]
18:5: use emplace_back instead of push_back [modernize-use-emplace]
20:5: use emplace_back instead of push_back [modernize-use-emplace]
21:6: use emplace_back instead of push_back [modernize-use-emplace]
22:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
23:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
XEOF
options4_case "em.cc modernize-use-emplace TupleTypes: 'my::Pr'" modernize-use-emplace em.cc "-std=c++20" '{CheckOptions: {modernize-use-emplace.TupleTypes: "my::Pr"}}' <<'XEOF'
15:5: use emplace_back instead of push_back [modernize-use-emplace]
16:5: use emplace_back instead of push_back [modernize-use-emplace]
17:5: use emplace_back instead of push_back [modernize-use-emplace]
18:5: use emplace_back instead of push_back [modernize-use-emplace]
20:5: use emplace_back instead of push_back [modernize-use-emplace]
21:6: use emplace_back instead of push_back [modernize-use-emplace]
22:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
23:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
XEOF
options4_case "em.cc modernize-use-emplace TupleTypes: 'my::Pr', TupleMakeFunctions: 'my::mk'" modernize-use-emplace em.cc "-std=c++20" '{CheckOptions: {modernize-use-emplace.TupleTypes: "my::Pr", modernize-use-emplace.TupleMakeFunctions: "my::mk"}}' <<'XEOF'
15:5: use emplace_back instead of push_back [modernize-use-emplace]
16:5: use emplace_back instead of push_back [modernize-use-emplace]
17:5: use emplace_back instead of push_back [modernize-use-emplace]
18:5: use emplace_back instead of push_back [modernize-use-emplace]
20:5: use emplace_back instead of push_back [modernize-use-emplace]
21:6: use emplace_back instead of push_back [modernize-use-emplace]
22:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
23:18: unnecessary temporary object created while calling emplace_back [modernize-use-emplace]
XEOF
options4_case "em.cc modernize-use-emplace EmplacyFunctions: ''" modernize-use-emplace em.cc "-std=c++20" '{CheckOptions: {modernize-use-emplace.EmplacyFunctions: ""}}' <<'XEOF'
15:5: use emplace_back instead of push_back [modernize-use-emplace]
16:5: use emplace_back instead of push_back [modernize-use-emplace]
17:5: use emplace_back instead of push_back [modernize-use-emplace]
18:5: use emplace_back instead of push_back [modernize-use-emplace]
20:5: use emplace_back instead of push_back [modernize-use-emplace]
21:6: use emplace_back instead of push_back [modernize-use-emplace]
XEOF
