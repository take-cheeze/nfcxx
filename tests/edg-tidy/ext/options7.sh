# CheckOptions against clang-tidy 23 (positions are its own), both settings.
mkdir -p "$TMP/options7"
options7_case() {
  local label="$1" check="$2" file="$3" std="$4" options="$5" got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$check" --config="{CheckOptions: {$options}}" --semantic "$TMP/options7/$file" -- -std="$std" 2>/dev/null |
    grep -E ': (warning|error): ' | sed "s#^[^:]*/$file:##;s/: warning: /: /;s/ \[[^ ]*\]$//" | LC_ALL=C sort)" || true
  assert_eq "options7 $label" "$got" "$(LC_ALL=C sort <<<"$want")"
}
cat > "$TMP/options7/sig.cc" <<'XEOF'
#include <signal.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
extern "C" void h(int) { char b[4]; memcpy(b, "a", 1); strlen(b); abort(); getpid(); isatty(0); printf("x"); }
void f() { signal(SIGINT, h); }
XEOF
options7_case "handler-set minimal" bugprone-signal-handler sig.cc c++14 "bugprone-signal-handler.AsyncSafeFunctionSet: 'minimal'" <<'XEOF'
6:37: standard function 'memcpy' may not be asynchronous-safe; calling it from a signal handler may be dangerous
6:56: standard function 'strlen' may not be asynchronous-safe; calling it from a signal handler may be dangerous
6:76: standard function 'getpid' may not be asynchronous-safe; calling it from a signal handler may be dangerous
6:86: standard function 'isatty' may not be asynchronous-safe; calling it from a signal handler may be dangerous
6:97: standard function 'printf' may not be asynchronous-safe; calling it from a signal handler may be dangerous
XEOF
options7_case "handler-set POSIX" bugprone-signal-handler sig.cc c++14 "bugprone-signal-handler.AsyncSafeFunctionSet: 'POSIX'" <<'XEOF'
6:86: standard function 'isatty' may not be asynchronous-safe; calling it from a signal handler may be dangerous
6:97: standard function 'printf' may not be asynchronous-safe; calling it from a signal handler may be dangerous
XEOF
cat > "$TMP/options7/sig2.cc" <<'XEOF'
#include <signal.h>
#include <time.h>
extern "C" void ext_fn(void);
extern "C" void def_fn(void) {}
namespace n { void cpp_fn(); }
extern "C" void h(int) { ext_fn(); def_fn(); n::cpp_fn(); __builtin_trap(); __builtin_abort(); asctime(0); }
void f() { signal(SIGINT, h); }
XEOF
options7_case "handler external" bugprone-signal-handler sig2.cc c++14 "" <<'XEOF'
6:26: cannot verify that external function 'ext_fn' is asynchronous-safe; calling it from a signal handler may be dangerous
6:46: cannot verify that external function 'cpp_fn' is asynchronous-safe; calling it from a signal handler may be dangerous
6:59: cannot verify that external function '__builtin_trap' is asynchronous-safe; calling it from a signal handler may be dangerous
6:77: cannot verify that external function '__builtin_abort' is asynchronous-safe; calling it from a signal handler may be dangerous
6:96: standard function 'asctime' may not be asynchronous-safe; calling it from a signal handler may be dangerous
XEOF
cat > "$TMP/options7/un.cc" <<'XEOF'
void f(int *p) {
#pragma unroll
  for (int i = 0; i < 10; ++i) p[i] = 0;
#pragma unroll
  for (int i = 0; i < 200; ++i) p[i] = 0;
#pragma unroll
  for (int i = 0; i < 1000; i += 2) p[i] = 0;
}
XEOF
options7_case "unroll 5" altera-unroll-loops un.cc c++20 "altera-unroll-loops.MaxLoopIterations: '5'" <<'XEOF'
3:3: loop likely has a large number of iterations and thus cannot be fully unrolled; to partially unroll this loop, use the '#pragma unroll <num>' directive
5:3: loop likely has a large number of iterations and thus cannot be fully unrolled; to partially unroll this loop, use the '#pragma unroll <num>' directive
7:3: loop likely has a large number of iterations and thus cannot be fully unrolled; to partially unroll this loop, use the '#pragma unroll <num>' directive
XEOF
options7_case "unroll 2000" altera-unroll-loops un.cc c++20 "altera-unroll-loops.MaxLoopIterations: '2000'" <<'XEOF'

XEOF
cat > "$TMP/options7/ri.cc" <<'XEOF'
int _Foo; int good; int __bar; int _baz; void f(int __x); struct _S {};
namespace n { int _ok; int a__b; }
XEOF
options7_case "reserved invert false" bugprone-reserved-identifier ri.cc c++20 "bugprone-reserved-identifier.Invert: 'false'" <<'XEOF'
1:25: declaration uses identifier '__bar', which is a reserved identifier
1:36: declaration uses identifier '_baz', which is reserved in the global namespace
1:5: declaration uses identifier '_Foo', which is a reserved identifier
1:53: declaration uses identifier '__x', which is a reserved identifier
1:66: declaration uses identifier '_S', which is a reserved identifier
2:28: declaration uses identifier 'a__b', which is a reserved identifier
XEOF
cat > "$TMP/options7/on.cc" <<'XEOF'
namespace ns { struct S {}; }
using ns::S;
namespace q { using S = ns::S; }
struct A { using S = ns::S; };
void f() { using S = ns::S; }
XEOF
options7_case "alias namespace-only false" readability-redundant-qualified-alias on.cc c++20 "readability-redundant-qualified-alias.OnlyNamespaceScope: 'false'" <<'XEOF'
3:21: type alias is redundant; use a using-declaration instead
5:18: type alias is redundant; use a using-declaration instead
XEOF
cat > "$TMP/options7/pv.cc" <<'XEOF'
#include <string>
#include <utility>
struct A { std::string s; std::string t; A(const std::string &s) : s(s) {} A(std::string t, int) : t(t) {} };
XEOF
options7_case "values-only false" modernize-pass-by-value pv.cc c++20 "modernize-pass-by-value.ValuesOnly: 'false'" <<'XEOF'
3:44: pass by value and use std::move
3:78: pass by value and use std::move
XEOF
cat > "$TMP/options7/sm.cc" <<'XEOF'
#include <functional>
#include <map>
#include <set>
#include <string>
std::set<int, std::less<int>> a; std::map<std::string, int, std::less<std::string>> b;
auto f() { return std::greater<std::string>(); }
XEOF
options7_case "safe-mode false" modernize-use-transparent-functors sm.cc c++20 "modernize-use-transparent-functors.SafeMode: 'false'" <<'XEOF'
5:15: prefer transparent functors 'less<>'
5:61: prefer transparent functors 'less<>'
6:19: prefer transparent functors 'greater<>'
XEOF
cat > "$TMP/options7/sc.cc" <<'XEOF'
#include <string>
void f(std::string a, std::string b) { a = a + b; for (int i = 0; i < 3; ++i) a = a + b; a = b + a; }
XEOF
options7_case "strict-concat false" performance-inefficient-string-concatenation sc.cc c++20 "performance-inefficient-string-concatenation.StrictMode: 'false'" <<'XEOF'
2:79: string concatenation results in allocation of unnecessary temporary strings; consider using 'operator+=' or 'string::append()' instead
XEOF
cat > "$TMP/options7/fsz.cc" <<'XEOF'
#define M if (1) {} if (1) {}
void f() { M M }
#define T const int
const int g() { return 1; }
T h() { return 1; }
XEOF
options7_case "const-macros false" readability-const-return-type fsz.cc c++20 "readability-const-return-type.IgnoreMacros: 'false'" <<'XEOF'
4:1: return type 'const int' is 'const'-qualified at the top level, which may reduce code readability without improving const correctness
5:1: return type 'const int' is 'const'-qualified at the top level, which may reduce code readability without improving const correctness
XEOF
cat > "$TMP/options7/uo.cc" <<'XEOF'
#include <optional>
struct A { std::optional<int> o; std::optional<int> get() const; };
int f(std::optional<int> a, A *p) { int r = a.value(); r += p->o.value(); r += *p->o; if (p->get().has_value()) r += *p->get(); return r + *a; }
XEOF
options7_case "value-calls false" bugprone-unchecked-optional-access uo.cc c++20 "bugprone-unchecked-optional-access.IgnoreValueCalls: 'false'" <<'XEOF'
3:141: unchecked access to optional value
3:45: unchecked access to optional value
3:61: unchecked access to optional value
3:81: unchecked access to optional value
XEOF
cat > "$TMP/options7/iw.cc" <<'XEOF'
void f(char *p, int a, int b) { long long x = a * b; long long y = 1024 * 1024; p += 4 * 1024; p[a*b] = 0; char c = p[10*3]; }
XEOF
options7_case "constant-product false" bugprone-implicit-widening-of-multiplication-result iw.cc c++20 "bugprone-implicit-widening-of-multiplication-result.IgnoreConstantIntExpr: 'false'" <<'XEOF'
1:117: result of multiplication is used as a pointer offset after an implicit widening conversion to type 'ptrdiff_t'
1:47: performing an implicit widening conversion to type larger than multiplication result; consider casting one operand before multiplying
1:68: performing an implicit widening conversion to type larger than multiplication result; consider casting one operand before multiplying
1:81: result of multiplication is used as a pointer offset after an implicit widening conversion to type 'ptrdiff_t'
1:96: result of multiplication is used as a pointer offset after an implicit widening conversion to type 'ptrdiff_t'
XEOF
options7_case "reserved invert true" bugprone-reserved-identifier ri.cc c++20 "bugprone-reserved-identifier.Invert: 'true'" <<'XEOF'
1:15: declaration uses identifier 'good', which is not a reserved identifier
1:47: declaration uses identifier 'f', which is not a reserved identifier
2:11: declaration uses identifier 'n', which is not a reserved identifier
2:19: declaration uses identifier '_ok', which is not a reserved identifier
XEOF
options7_case "alias namespace-only true" readability-redundant-qualified-alias on.cc c++20 "readability-redundant-qualified-alias.OnlyNamespaceScope: 'true'" <<'XEOF'
3:21: type alias is redundant; use a using-declaration instead
XEOF
options7_case "values-only true" modernize-pass-by-value pv.cc c++20 "modernize-pass-by-value.ValuesOnly: 'true'" <<'XEOF'
3:78: pass by value and use std::move
XEOF
options7_case "safe-mode true" modernize-use-transparent-functors sm.cc c++20 "modernize-use-transparent-functors.SafeMode: 'true'" <<'XEOF'
5:15: prefer transparent functors 'less<>'
5:61: prefer transparent functors 'less<>'
XEOF
options7_case "strict-concat true" performance-inefficient-string-concatenation sc.cc c++20 "performance-inefficient-string-concatenation.StrictMode: 'true'" <<'XEOF'
2:40: string concatenation results in allocation of unnecessary temporary strings; consider using 'operator+=' or 'string::append()' instead
2:79: string concatenation results in allocation of unnecessary temporary strings; consider using 'operator+=' or 'string::append()' instead
2:90: string concatenation results in allocation of unnecessary temporary strings; consider using 'operator+=' or 'string::append()' instead
XEOF
options7_case "const-macros true" readability-const-return-type fsz.cc c++20 "readability-const-return-type.IgnoreMacros: 'true'" <<'XEOF'
4:1: return type 'const int' is 'const'-qualified at the top level, which may reduce code readability without improving const correctness
XEOF
options7_case "value-calls true" bugprone-unchecked-optional-access uo.cc c++20 "bugprone-unchecked-optional-access.IgnoreValueCalls: 'true'" <<'XEOF'
3:141: unchecked access to optional value
3:81: unchecked access to optional value
XEOF
options7_case "constant-product true" bugprone-implicit-widening-of-multiplication-result iw.cc c++20 "bugprone-implicit-widening-of-multiplication-result.IgnoreConstantIntExpr: 'true'" <<'XEOF'
1:117: result of multiplication is used as a pointer offset after an implicit widening conversion to type 'ptrdiff_t'
1:47: performing an implicit widening conversion to type larger than multiplication result; consider casting one operand before multiplying
1:81: result of multiplication is used as a pointer offset after an implicit widening conversion to type 'ptrdiff_t'
1:96: result of multiplication is used as a pointer offset after an implicit widening conversion to type 'ptrdiff_t'
XEOF
cat > "$TMP/options7/sb.cc" <<'XEOF'
bool a(int i) { bool b; if (i < 0) b = true; else if (i > 3) b = true; else b = false; return b; }
bool c(int i) { if (i < 0) return true; else if (i > 3) return true; else return false; }
bool d(bool x, bool y) { return !(!x || y) && !(x && y); }
bool e(bool x, bool y) { return !(x && y); }
XEOF
options7_case "boolean default" readability-simplify-boolean-expr sb.cc c++20 "" <<'XEOF'
3:33: boolean expression can be simplified by DeMorgan's theorem
XEOF
options7_case "boolean assignment" readability-simplify-boolean-expr sb.cc c++20 "readability-simplify-boolean-expr.ChainedConditionalAssignment: 'true'" <<'XEOF'
1:66: redundant boolean literal in conditional assignment
3:33: boolean expression can be simplified by DeMorgan's theorem
XEOF
options7_case "boolean return" readability-simplify-boolean-expr sb.cc c++20 "readability-simplify-boolean-expr.ChainedConditionalReturn: 'true'" <<'XEOF'
2:64: redundant boolean literal in conditional return statement
3:33: boolean expression can be simplified by DeMorgan's theorem
XEOF
options7_case "boolean relaxed" readability-simplify-boolean-expr sb.cc c++20 "readability-simplify-boolean-expr.SimplifyDeMorganRelaxed: 'true'" <<'XEOF'
3:33: boolean expression can be simplified by DeMorgan's theorem
3:47: boolean expression can be simplified by DeMorgan's theorem
4:33: boolean expression can be simplified by DeMorgan's theorem
XEOF
cat > "$TMP/options7/mm.cc" <<'XEOF'
#include <algorithm>
#include <string>
struct Big { char x[64]; bool operator<(const Big&) const; };
void f(std::string a, std::string b, std::string c, Big p, Big q, Big r) { auto s = std::max(a, std::max(b, c)); auto t = std::max(p, std::max(q, r)); }
XEOF
options7_case "min-max default" modernize-min-max-use-initializer-list mm.cc c++20 "" <<'XEOF'

XEOF
options7_case "min-max non-trivial" modernize-min-max-use-initializer-list mm.cc c++20 "modernize-min-max-use-initializer-list.IgnoreNonTrivialTypes: 'false'" <<'XEOF'
4:85: do not use nested 'std::max' calls, use an initializer list instead
XEOF
options7_case "min-max size" modernize-min-max-use-initializer-list mm.cc c++20 "modernize-min-max-use-initializer-list.IgnoreTrivialTypesOfSizeAbove: '100'" <<'XEOF'
4:123: do not use nested 'std::max' calls, use an initializer list instead
XEOF
cat > "$TMP/options7/lc.cc" <<'XEOF'
#include <vector>
struct Big { char x[64]; };
void use(int); void useb(Big);
void f(std::vector<int> &v, std::vector<Big> &w, int *p) {
  for (std::vector<int>::iterator it = v.begin(); it != v.end(); ++it) use(*it);
  for (int i = 0; i < w.size(); ++i) useb(w[i]);
  int arr[3]; for (int i = 0; i < 3; ++i) use(arr[i]);
}
XEOF
options7_case "confidence reasonable" modernize-loop-convert lc.cc c++20 "modernize-loop-convert.MinConfidence: 'reasonable'" <<'XEOF'
5:3: use range-based for loop instead
6:3: use range-based for loop instead
7:15: use range-based for loop instead
XEOF
options7_case "confidence safe" modernize-loop-convert lc.cc c++20 "modernize-loop-convert.MinConfidence: 'safe'" <<'XEOF'
7:15: use range-based for loop instead
XEOF

# The fixes the options shape: what clang-tidy 23 writes.
options7_fix() {
  local label="$1" check="$2" options="$3" source="$4" want="$5"
  printf '%s\n' "$source" > "$TMP/options7/fix.cc"
  "$BIN" --checks="-*,$check" --config="{CheckOptions: {$options}}" --semantic --fix "$TMP/options7/fix.cc" -- -std=c++20 > /dev/null 2>&1 || true
  assert_eq "options7 $label" "$(cat "$TMP/options7/fix.cc")" "$want"
}
options7_fix todo-Hyphen google-readability-todo "google-readability-todo.Style: 'Hyphen'" '// TODO: a
//TODO c
int x;' \
  '// TODO: unknown - a
// TODO: unknown - c
int x;'
options7_fix todo-Parentheses google-readability-todo "google-readability-todo.Style: 'Parentheses'" '// TODO: a
//TODO c
int x;' \
  '// TODO(unknown): a
// TODO(unknown): c
int x;'
options7_fix remove-stars-false modernize-use-auto "modernize-use-auto.RemoveStars: 'false', modernize-use-auto.MinTypeNameLength: '0'" 'void f(int *p) { int *a = static_cast<int*>(p); int *const b = static_cast<int*>(p); int **c = new int*; }' \
  'void f(int *p) { auto *a = static_cast<int*>(p); auto *const b = static_cast<int*>(p); auto **c = new int*; }'
options7_fix remove-stars-true modernize-use-auto "modernize-use-auto.RemoveStars: 'true', modernize-use-auto.MinTypeNameLength: '0'" 'void f(int *p) { int *a = static_cast<int*>(p); int *const b = static_cast<int*>(p); int **c = new int*; }' \
  'void f(int *p) { auto a = static_cast<int*>(p); auto const b = static_cast<int*>(p); auto c = new int*; }'
options7_fix nesting-1 readability-static-accessed-through-instance "readability-static-accessed-through-instance.NameSpecifierNestingThreshold: '1'" 'namespace a { struct S { static int x; }; }
void g(a::S s) { s.x = 1; }' \
  'namespace a { struct S { static int x; }; }
void g(a::S s) { s.x = 1; }'
options7_fix nesting-3 readability-static-accessed-through-instance "readability-static-accessed-through-instance.NameSpecifierNestingThreshold: '3'" 'namespace a { struct S { static int x; }; }
void g(a::S s) { s.x = 1; }' \
  'namespace a { struct S { static int x; }; }
void g(a::S s) { a::S::x = 1; }'
cat > "$TMP/options7/br.cc" <<'XEOF'
#define ID(x) x
void g();
void f(int a) { ID(if (a) g();) ID(for (;;) g();) ID(if (a) { g(); } else g();) }
XEOF
options7_case "braces in macro argument" readability-braces-around-statements br.cc c++20 "" <<'XEOF'
3:44: statement should be inside braces
XEOF
cat > "$TMP/options7/db2.cc" <<'XEOF'
void f() { bool b = 1.0; }
void g(bool); void h() { g(2.5); bool c; c = 0.5f; }
XEOF
options7_case "constant to bool" bugprone-narrowing-conversions db2.cc c++20 "" <<'XEOF'
1:21: narrowing conversion from constant 'double' to 'bool'
2:28: narrowing conversion from constant 'double' to 'bool'
2:46: narrowing conversion from constant 'float' to 'bool'
XEOF
cat > "$TMP/options7/sm3.cc" <<'XEOF'
#define ID(x) x
bool f(bool a, bool b) {
bool c = ID(a == true);
c = ID(a) == true;
c = a == ID(true);
c = ID(true && a);
if (ID(true)) {}
c = ID(a != false && b);
return ID(a ? true : false); }
XEOF
options7_case "literal in macro argument" readability-simplify-boolean-expr sm3.cc c++20 "" <<'XEOF'
4:14: redundant boolean literal supplied to boolean operator
9:15: redundant boolean literal in ternary expression result
XEOF
cat > "$TMP/options7/es.cc" <<'XEOF'
XEOF
options7_case "qualified convertible pair" bugprone-easily-swappable-parameters es.cc c++20 "" <<'XEOF'

XEOF
