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
