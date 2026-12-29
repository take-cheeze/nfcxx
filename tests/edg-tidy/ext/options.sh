# CheckOptions, each with a value other than the default and, for the defaults that
# were wrong once, without one. Expected lines are clang-tidy 23's.
mkdir -p "$TMP/options"

options_case() {
  local label="$1" checks="$2" file="$3" config="$4" got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$checks" --config="$config" "$TMP/options/$file" -- -std=c++17 2>/dev/null |
    grep -E ': (warning|error): ' | sed "s#^.*/$file:##;s/: warning: /: /" | LC_ALL=C sort)" || true
  assert_eq "options $label" "$got" "$want"
}

cat > "$TMP/options/alias.cc" <<'XEOF'
struct A {
  A &operator=(const A &o) { x = o.x; return *this; }
  int x;
};
class B { public: int a; private: int b; public: void f(); };
struct C { public: int a; int b; };
class D { public: int a; int b; void f(); };
namespace n {
void f();
void g();
}
int el(int v) {
  if (int y = v) { return y; } else { return 0; }
}
int el2(int v) {
  if (v) { return 1; } else { int z = 0; return z; }
}
int *p();
void q() { const auto a = p(); auto b = p(); (void)a; (void)b; }
XEOF

options_case "1" cppcoreguidelines-non-private-member-variables-in-classes alias.cc '{}' <<'XEOF'
5:23: member variable 'a' has public visibility [cppcoreguidelines-non-private-member-variables-in-classes]
XEOF
cat > "$TMP/options/up.cc" <<'XEOF'
class A { public: int x; int y; };
class B { public: int x; protected: int y; public: void f(); };
struct C { int x; };
struct D { int x; void f(); private: int z; };
struct V {
  virtual void v(int a) { int q = a; (void)q; }
  virtual void w(int b) {}
  void s(int c) {}
  void t(int d) { int k = 1; (void)k; }
};
#define ID(x) x
#define FN(n) void n(int p) { int k = 0; (void)k; }
FN(macro_made)
void plain(int e) {}
struct O : V { void v(int a) override { } };
XEOF

options_case "2" cppcoreguidelines-non-private-member-variables-in-classes up.cc '{}' <<'XEOF'
2:23: member variable 'x' has public visibility [cppcoreguidelines-non-private-member-variables-in-classes]
2:41: member variable 'y' has protected visibility [cppcoreguidelines-non-private-member-variables-in-classes]
4:16: member variable 'x' has public visibility [cppcoreguidelines-non-private-member-variables-in-classes]
XEOF
options_case "3" misc-non-private-member-variables-in-classes,cppcoreguidelines-non-private-member-variables-in-classes alias.cc '{}' <<'XEOF'
3:7: member variable 'x' has public visibility [misc-non-private-member-variables-in-classes]
5:23: member variable 'a' has public visibility [cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes]
7:23: member variable 'a' has public visibility [misc-non-private-member-variables-in-classes]
7:30: member variable 'b' has public visibility [misc-non-private-member-variables-in-classes]
XEOF
options_case "4" misc-non-private-member-variables-in-classes,cppcoreguidelines-non-private-member-variables-in-classes up.cc '{}' <<'XEOF'
2:23: member variable 'x' has public visibility [cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes]
2:41: member variable 'y' has protected visibility [cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes]
4:16: member variable 'x' has public visibility [cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes]
XEOF
options_case "5" misc-non-private-member-variables-in-classes up.cc '{CheckOptions: {misc-non-private-member-variables-in-classes.IgnorePublicMemberVariables: true}}' <<'XEOF'
2:41: member variable 'y' has protected visibility [misc-non-private-member-variables-in-classes]
XEOF
options_case "6" misc-unused-parameters up.cc '{CheckOptions: {misc-unused-parameters.StrictMode: true}}' <<'XEOF'
13:1: parameter 'p' is unused [misc-unused-parameters]
14:16: parameter 'e' is unused [misc-unused-parameters]
15:27: parameter 'a' is unused [misc-unused-parameters]
7:22: parameter 'b' is unused [misc-unused-parameters]
8:14: parameter 'c' is unused [misc-unused-parameters]
9:14: parameter 'd' is unused [misc-unused-parameters]
XEOF
options_case "7" misc-unused-parameters up.cc '{CheckOptions: {misc-unused-parameters.IgnoreVirtual: true}}' <<'XEOF'
13:1: parameter 'p' is unused [misc-unused-parameters]
9:14: parameter 'd' is unused [misc-unused-parameters]
XEOF
options_case "8" misc-unused-parameters up.cc '{CheckOptions: {misc-unused-parameters.IgnoreMacroParameters: true}}' <<'XEOF'
9:14: parameter 'd' is unused [misc-unused-parameters]
XEOF
options_case "9" misc-unused-parameters up.cc '{CheckOptions: {misc-unused-parameters.StrictMode: true,misc-unused-parameters.IgnoreVirtual: true}}' <<'XEOF'
13:1: parameter 'p' is unused [misc-unused-parameters]
14:16: parameter 'e' is unused [misc-unused-parameters]
8:14: parameter 'c' is unused [misc-unused-parameters]
9:14: parameter 'd' is unused [misc-unused-parameters]
XEOF
options_case "10" misc-unused-parameters up.cc '{}' <<'XEOF'
13:1: parameter 'p' is unused [misc-unused-parameters]
9:14: parameter 'd' is unused [misc-unused-parameters]
XEOF
cat > "$TMP/options/ib.cc" <<'XEOF'
int i; int *p; float f; bool b;
void g(bool);
void h() {
  if (i) {}
  if (p) {}
  if (!i) {}
  if (!p) {}
  if (i && p) {}
  while (p) {}
  for (; i;) {}
  bool x = i || p;
  g(i);
  g(p);
  g(i && p);
  int y = i ? 1 : 0;
  int z = p ? 1 : 0;
  if (f) {}
  if (i & 4) {}
  int w = b && b;
  int v = !b;
}
XEOF

options_case "11" readability-implicit-bool-conversion ib.cc '{}' <<'XEOF'
10:10: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
11:12: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
11:17: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
12:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
13:5: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:10: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
15:11: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
16:11: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
17:7: implicit conversion 'float' -> 'bool' [readability-implicit-bool-conversion]
18:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
19:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
20:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
4:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
5:7: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
6:8: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
7:8: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
8:12: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
8:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
9:10: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
XEOF
options_case "12" readability-implicit-bool-conversion ib.cc '{CheckOptions: {readability-implicit-bool-conversion.AllowIntegerConditions: true}}' <<'XEOF'
11:12: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
11:17: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
12:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
13:5: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:10: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
16:11: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
17:7: implicit conversion 'float' -> 'bool' [readability-implicit-bool-conversion]
19:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
20:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
5:7: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
7:8: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
8:12: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
9:10: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
XEOF
options_case "13" readability-implicit-bool-conversion ib.cc '{CheckOptions: {readability-implicit-bool-conversion.AllowPointerConditions: true}}' <<'XEOF'
10:10: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
11:12: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
11:17: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
12:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
13:5: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:10: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
15:11: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
17:7: implicit conversion 'float' -> 'bool' [readability-implicit-bool-conversion]
18:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
19:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
20:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
4:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
6:8: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
8:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
XEOF
options_case "14" readability-implicit-bool-conversion ib.cc '{CheckOptions: {readability-implicit-bool-conversion.AllowIntegerConditions: true,readability-implicit-bool-conversion.AllowPointerConditions: true}}' <<'XEOF'
11:12: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
11:17: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
12:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
13:5: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:10: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
17:7: implicit conversion 'float' -> 'bool' [readability-implicit-bool-conversion]
19:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
20:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
XEOF
cat > "$TMP/options/ib2.cc" <<'XEOF'
int i; int *p; bool b;
void g(bool);
bool h() {
  g(!i);
  bool x = !p;
  g(i ? b : b);
  g((i) && b);
  if ((i)) {}
  if (i && (p || b)) {}
  if (!(i && p)) {}
  do {} while (i);
  if (b ? i : 0) {}
  for (; (p && i);) {}
  g(!(i && p));
  if (bool(i) || b) {}
  if (int y = 3) {}
  return !i;
}
XEOF

options_case "15" readability-implicit-bool-conversion ib2.cc '{}' <<'XEOF'
10:14: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
10:9: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
11:16: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
12:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
13:11: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
13:16: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
14:12: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
17:11: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
4:6: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
5:13: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
6:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
7:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
8:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
9:13: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
9:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
XEOF
options_case "16" readability-implicit-bool-conversion ib2.cc '{CheckOptions: {readability-implicit-bool-conversion.AllowIntegerConditions: true}}' <<'XEOF'
10:14: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
13:11: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:12: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
17:11: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
4:6: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
5:13: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
7:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
9:13: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
XEOF
options_case "17" readability-implicit-bool-conversion ib2.cc '{CheckOptions: {readability-implicit-bool-conversion.AllowPointerConditions: true}}' <<'XEOF'
10:9: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
11:16: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
12:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
13:16: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
14:12: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
17:11: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
4:6: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
5:13: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
6:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
7:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
8:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
9:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
XEOF
options_case "18" readability-implicit-bool-conversion ib2.cc '{CheckOptions: {readability-implicit-bool-conversion.AllowIntegerConditions: true,readability-implicit-bool-conversion.AllowPointerConditions: true}}' <<'XEOF'
14:12: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
14:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
17:11: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
4:6: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
5:13: implicit conversion 'int *' -> 'bool' [readability-implicit-bool-conversion]
7:5: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
XEOF
cat > "$TMP/options/mn.cc" <<'XEOF'
struct S { int a : 7; };
using T = int[17];
typedef char U[19];
long double operator""_x(long double v);
template <int N> struct A {};
void g(double);
void h() {
  int x = 23;
  g(2.5);
  g(3.5_x);
  A<29> a;
  using V = char[31];
}
XEOF

options_case "19" readability-magic-numbers mn.cc '{CheckOptions: {readability-magic-numbers.IgnoreAllFloatingPointValues: true}}' <<'XEOF'
11:5: 29 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
12:18: 31 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
2:15: 17 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
3:16: 19 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
8:11: 23 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
XEOF
options_case "20" readability-magic-numbers mn.cc '{CheckOptions: {readability-magic-numbers.IgnoreTypeAliases: true}}' <<'XEOF'
10:5: 3.5_x is a magic number; consider replacing it with a named constant [readability-magic-numbers]
11:5: 29 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
8:11: 23 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
9:5: 2.5 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
XEOF
options_case "21" readability-magic-numbers mn.cc '{CheckOptions: {readability-magic-numbers.IgnoreUserDefinedLiterals: true}}' <<'XEOF'
11:5: 29 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
12:18: 31 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
2:15: 17 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
3:16: 19 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
8:11: 23 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
9:5: 2.5 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
XEOF
options_case "22" readability-magic-numbers mn.cc '{}' <<'XEOF'
10:5: 3.5_x is a magic number; consider replacing it with a named constant [readability-magic-numbers]
11:5: 29 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
12:18: 31 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
2:15: 17 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
3:16: 19 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
8:11: 23 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
9:5: 2.5 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
XEOF
options_case "23" readability-magic-numbers mn.cc '{CheckOptions: {readability-magic-numbers.IgnoreBitFieldsWidths: false}}' <<'XEOF'
10:5: 3.5_x is a magic number; consider replacing it with a named constant [readability-magic-numbers]
11:5: 29 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
12:18: 31 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
1:20: 7 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
2:15: 17 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
3:16: 19 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
8:11: 23 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
9:5: 2.5 is a magic number; consider replacing it with a named constant [readability-magic-numbers]
XEOF
options_case "24" cppcoreguidelines-avoid-magic-numbers mn.cc '{CheckOptions: {cppcoreguidelines-avoid-magic-numbers.IgnoreTypeAliases: true}}' <<'XEOF'
10:5: 3.5_x is a magic number; consider replacing it with a named constant [cppcoreguidelines-avoid-magic-numbers]
11:5: 29 is a magic number; consider replacing it with a named constant [cppcoreguidelines-avoid-magic-numbers]
8:11: 23 is a magic number; consider replacing it with a named constant [cppcoreguidelines-avoid-magic-numbers]
9:5: 2.5 is a magic number; consider replacing it with a named constant [cppcoreguidelines-avoid-magic-numbers]
XEOF
cat > "$TMP/options/mu.cc" <<'XEOF'
#define DEBUG_X 1
#define lower_one 2
#define UPPER 3
#define ADD(a, b) ((a) + (b))
#define low_fn(a) (a)
#define VAR(...) __VA_ARGS__
#define KEEP_ME 4
XEOF

options_case "25" cppcoreguidelines-macro-usage mu.cc '{}' <<'XEOF'
2:9: macro 'lower_one' used to declare a constant; consider using a 'constexpr' constant [cppcoreguidelines-macro-usage]
3:9: macro 'UPPER' used to declare a constant; consider using a 'constexpr' constant [cppcoreguidelines-macro-usage]
4:9: function-like macro 'ADD' used; consider a 'constexpr' template function [cppcoreguidelines-macro-usage]
5:9: function-like macro 'low_fn' used; consider a 'constexpr' template function [cppcoreguidelines-macro-usage]
6:9: variadic macro 'VAR' used; consider using a 'constexpr' variadic template function [cppcoreguidelines-macro-usage]
7:9: macro 'KEEP_ME' used to declare a constant; consider using a 'constexpr' constant [cppcoreguidelines-macro-usage]
XEOF
options_case "26" cppcoreguidelines-macro-usage mu.cc '{CheckOptions: {cppcoreguidelines-macro-usage.AllowedRegexp: '"'"'^KEEP_'"'"'}}' <<'XEOF'
1:9: macro 'DEBUG_X' used to declare a constant; consider using a 'constexpr' constant [cppcoreguidelines-macro-usage]
2:9: macro 'lower_one' used to declare a constant; consider using a 'constexpr' constant [cppcoreguidelines-macro-usage]
3:9: macro 'UPPER' used to declare a constant; consider using a 'constexpr' constant [cppcoreguidelines-macro-usage]
4:9: function-like macro 'ADD' used; consider a 'constexpr' template function [cppcoreguidelines-macro-usage]
5:9: function-like macro 'low_fn' used; consider a 'constexpr' template function [cppcoreguidelines-macro-usage]
6:9: variadic macro 'VAR' used; consider using a 'constexpr' variadic template function [cppcoreguidelines-macro-usage]
XEOF
options_case "27" cppcoreguidelines-macro-usage mu.cc '{CheckOptions: {cppcoreguidelines-macro-usage.CheckCapsOnly: true}}' <<'XEOF'
2:9: macro definition does not define the macro name 'lower_one' using all uppercase characters [cppcoreguidelines-macro-usage]
5:9: macro definition does not define the macro name 'low_fn' using all uppercase characters [cppcoreguidelines-macro-usage]
XEOF
cat > "$TMP/options/fs.cc" <<'XEOF'
void f(int a) {
  int x, y = 0;
  int z = 1;
  if (a) { for (;;) { if (a) { break; } } } else { }
}
void h(int a) {
  switch (a) { case 1: break; default: break; }
  while (a) a--;
  do a++; while (a < 1);
  try { } catch (...) { }
  auto l = [](int q) { int w = q; if (w) {} };
  int arr[2]; for (int v : arr) { }
  a ? 1 : 2;
  if (a && a || a) {}
}
XEOF

options_case "28" readability-function-size fs.cc '{CheckOptions: {readability-function-size.BranchThreshold: 0, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "29" readability-function-size fs.cc '{CheckOptions: {readability-function-size.NestingThreshold: 0, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "30" readability-function-size fs.cc '{CheckOptions: {readability-function-size.VariableThreshold: 0, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "31" readability-function-size fs.cc '{CheckOptions: {readability-function-size.BranchThreshold: 1, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "32" readability-function-size fs.cc '{CheckOptions: {readability-function-size.NestingThreshold: 1, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "33" readability-function-size fs.cc '{CheckOptions: {readability-function-size.VariableThreshold: 1, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "34" readability-function-size fs.cc '{CheckOptions: {readability-function-size.BranchThreshold: 2, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "35" readability-function-size fs.cc '{CheckOptions: {readability-function-size.NestingThreshold: 2, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "36" readability-function-size fs.cc '{CheckOptions: {readability-function-size.VariableThreshold: 2, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "37" readability-function-size fs.cc '{CheckOptions: {readability-function-size.BranchThreshold: 3, readability-function-size.StatementThreshold: none}}' <<'XEOF'
6:6: function 'h' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "38" readability-function-size fs.cc '{CheckOptions: {readability-function-size.NestingThreshold: 3, readability-function-size.StatementThreshold: none}}' <<'XEOF'
1:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options_case "39" readability-function-size fs.cc '{CheckOptions: {readability-function-size.VariableThreshold: 3, readability-function-size.StatementThreshold: none}}' <<'XEOF'
XEOF
cat > "$TMP/options/sw.cc" <<'XEOF'
void a(int x, int y);
void a(int x, int y) {}
void b(int first, int last) {}
void c(int alpha, int) {}
void d(int width, double height) {}
void e(int val1, int val2) {}
void f(int red, int blue) { int s = red + blue; (void)s; }
struct Idx {}; void g(Idx one, Idx two) {}
void h(bool aa, bool bb) {}
void i(const int left, int right) {}
XEOF

options_case "40" bugprone-easily-swappable-parameters sw.cc '{CheckOptions: {}}' <<'XEOF'
2:8: 2 adjacent parameters of 'a' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
5:8: 2 adjacent parameters of 'd' of convertible types are easily swapped by mistake [bugprone-easily-swappable-parameters]
8:23: 2 adjacent parameters of 'g' of similar type ('Idx') are easily swapped by mistake [bugprone-easily-swappable-parameters]
XEOF
options_case "41" bugprone-easily-swappable-parameters sw.cc '{CheckOptions: {bugprone-easily-swappable-parameters.IgnoredParameterNames: '"'"'alpha;""'"'"'}}' <<'XEOF'
2:8: 2 adjacent parameters of 'a' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
3:8: 2 adjacent parameters of 'b' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
5:8: 2 adjacent parameters of 'd' of convertible types are easily swapped by mistake [bugprone-easily-swappable-parameters]
8:23: 2 adjacent parameters of 'g' of similar type ('Idx') are easily swapped by mistake [bugprone-easily-swappable-parameters]
XEOF
options_case "42" bugprone-easily-swappable-parameters sw.cc '{CheckOptions: {bugprone-easily-swappable-parameters.IgnoredParameterNames: '"'"'red'"'"'}}' <<'XEOF'
2:8: 2 adjacent parameters of 'a' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
3:8: 2 adjacent parameters of 'b' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
4:8: 2 adjacent parameters of 'c' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
5:8: 2 adjacent parameters of 'd' of convertible types are easily swapped by mistake [bugprone-easily-swappable-parameters]
8:23: 2 adjacent parameters of 'g' of similar type ('Idx') are easily swapped by mistake [bugprone-easily-swappable-parameters]
XEOF
options_case "43" bugprone-easily-swappable-parameters sw.cc '{CheckOptions: {bugprone-easily-swappable-parameters.IgnoredParameterTypeSuffixes: '"'"'Idx'"'"'}}' <<'XEOF'
2:8: 2 adjacent parameters of 'a' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
5:8: 2 adjacent parameters of 'd' of convertible types are easily swapped by mistake [bugprone-easily-swappable-parameters]
9:8: 2 adjacent parameters of 'h' of similar type ('bool') are easily swapped by mistake [bugprone-easily-swappable-parameters]
XEOF
options_case "44" bugprone-easily-swappable-parameters sw.cc '{CheckOptions: {bugprone-easily-swappable-parameters.ModelImplicitConversions: false}}' <<'XEOF'
2:8: 2 adjacent parameters of 'a' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
8:23: 2 adjacent parameters of 'g' of similar type ('Idx') are easily swapped by mistake [bugprone-easily-swappable-parameters]
XEOF
options_case "45" bugprone-easily-swappable-parameters sw.cc '{CheckOptions: {bugprone-easily-swappable-parameters.SuppressParametersUsedTogether: false}}' <<'XEOF'
2:8: 2 adjacent parameters of 'a' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
5:8: 2 adjacent parameters of 'd' of convertible types are easily swapped by mistake [bugprone-easily-swappable-parameters]
7:8: 2 adjacent parameters of 'f' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
8:23: 2 adjacent parameters of 'g' of similar type ('Idx') are easily swapped by mistake [bugprone-easily-swappable-parameters]
XEOF
options_case "46" bugprone-easily-swappable-parameters sw.cc '{CheckOptions: {bugprone-easily-swappable-parameters.NamePrefixSuffixSilenceDissimilarityThreshold: 0}}' <<'XEOF'
2:8: 2 adjacent parameters of 'a' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
5:8: 2 adjacent parameters of 'd' of convertible types are easily swapped by mistake [bugprone-easily-swappable-parameters]
6:8: 2 adjacent parameters of 'e' of similar type ('int') are easily swapped by mistake [bugprone-easily-swappable-parameters]
8:23: 2 adjacent parameters of 'g' of similar type ('Idx') are easily swapped by mistake [bugprone-easily-swappable-parameters]
XEOF
cat > "$TMP/options/nw.cc" <<'XEOF'
typedef unsigned long long u64;
void f(int i, long long l, double d, float fl, unsigned u) {
  short s = i;
  int a = l;
  float x = i;
  float y = d;
  int b = d;
  int c = u;
  double z = l;
}
XEOF

options_case "47" bugprone-narrowing-conversions nw.cc '{CheckOptions: {}}' <<'XEOF'
3:13: narrowing conversion from 'int' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
4:11: narrowing conversion from 'long long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
5:13: narrowing conversion from 'int' to 'float' [bugprone-narrowing-conversions]
6:13: narrowing conversion from 'double' to 'float' [bugprone-narrowing-conversions]
7:11: narrowing conversion from 'double' to 'int' [bugprone-narrowing-conversions]
8:11: narrowing conversion from 'unsigned int' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
9:14: narrowing conversion from 'long long' to 'double' [bugprone-narrowing-conversions]
XEOF
options_case "48" bugprone-narrowing-conversions nw.cc '{CheckOptions: {bugprone-narrowing-conversions.WarnOnIntegerNarrowingConversion: false}}' <<'XEOF'
5:13: narrowing conversion from 'int' to 'float' [bugprone-narrowing-conversions]
6:13: narrowing conversion from 'double' to 'float' [bugprone-narrowing-conversions]
7:11: narrowing conversion from 'double' to 'int' [bugprone-narrowing-conversions]
9:14: narrowing conversion from 'long long' to 'double' [bugprone-narrowing-conversions]
XEOF
options_case "49" bugprone-narrowing-conversions nw.cc '{CheckOptions: {bugprone-narrowing-conversions.WarnOnIntegerToFloatingPointNarrowingConversion: false}}' <<'XEOF'
3:13: narrowing conversion from 'int' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
4:11: narrowing conversion from 'long long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
6:13: narrowing conversion from 'double' to 'float' [bugprone-narrowing-conversions]
7:11: narrowing conversion from 'double' to 'int' [bugprone-narrowing-conversions]
8:11: narrowing conversion from 'unsigned int' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
XEOF
options_case "50" bugprone-narrowing-conversions nw.cc '{CheckOptions: {bugprone-narrowing-conversions.WarnOnFloatingPointNarrowingConversion: false}}' <<'XEOF'
3:13: narrowing conversion from 'int' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
4:11: narrowing conversion from 'long long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
5:13: narrowing conversion from 'int' to 'float' [bugprone-narrowing-conversions]
7:11: narrowing conversion from 'double' to 'int' [bugprone-narrowing-conversions]
8:11: narrowing conversion from 'unsigned int' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
9:14: narrowing conversion from 'long long' to 'double' [bugprone-narrowing-conversions]
XEOF
options_case "51" bugprone-narrowing-conversions nw.cc '{CheckOptions: {bugprone-narrowing-conversions.WarnOnEquivalentBitWidth: false}}' <<'XEOF'
3:13: narrowing conversion from 'int' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
4:11: narrowing conversion from 'long long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
6:13: narrowing conversion from 'double' to 'float' [bugprone-narrowing-conversions]
7:11: narrowing conversion from 'double' to 'int' [bugprone-narrowing-conversions]
XEOF
options_case "52" bugprone-narrowing-conversions nw.cc '{CheckOptions: {bugprone-narrowing-conversions.IgnoreConversionFromTypes: '"'"'long long;double'"'"'}}' <<'XEOF'
3:13: narrowing conversion from 'int' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
5:13: narrowing conversion from 'int' to 'float' [bugprone-narrowing-conversions]
8:11: narrowing conversion from 'unsigned int' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
XEOF
cat > "$TMP/options/mv.cc" <<'XEOF'
namespace std { template <class T> T &&move(T &x) { return static_cast<T &&>(x); } }
struct S { S(); S(const S &); S(S &&); };
struct T { T(); T(const T &); T(T &&); ~T(); };
void sink(const T &);
void f() {
  int i = 0; int j = std::move(i);
  const T c; T d = std::move(c);
  T t; sink(std::move(t));
}
XEOF

options_case "53" performance-move-const-arg mv.cc '{CheckOptions: {}}' <<'XEOF'
6:22: std::move of the variable 'i' of the trivially-copyable type 'int' has no effect; remove std::move() [performance-move-const-arg]
7:20: std::move of the const variable 'c' has no effect; remove std::move() or make the variable non-const [performance-move-const-arg]
8:13: passing result of std::move() as a const reference argument; no move will actually happen [performance-move-const-arg]
XEOF
options_case "54" performance-move-const-arg mv.cc '{CheckOptions: {performance-move-const-arg.CheckTriviallyCopyableMove: false}}' <<'XEOF'
7:20: std::move of the const variable 'c' has no effect; remove std::move() or make the variable non-const [performance-move-const-arg]
8:13: passing result of std::move() as a const reference argument; no move will actually happen [performance-move-const-arg]
XEOF
options_case "55" performance-move-const-arg mv.cc '{CheckOptions: {performance-move-const-arg.CheckMoveToConstRef: false}}' <<'XEOF'
6:22: std::move of the variable 'i' of the trivially-copyable type 'int' has no effect; remove std::move() [performance-move-const-arg]
7:20: std::move of the const variable 'c' has no effect; remove std::move() or make the variable non-const [performance-move-const-arg]
XEOF
cat > "$TMP/options/ov.cc" <<'XEOF'
struct B { virtual ~B(); virtual void f(); virtual void g(); };
struct D : B { ~D(); void f(); virtual void g(); };
enum class Big { a, b };
enum Other { x };
namespace n { enum K { k }; }
XEOF

options_case "56" modernize-use-override ov.cc '{CheckOptions: {}}' <<'XEOF'
2:16: annotate this function with 'override' or (rarely) 'final' [modernize-use-override]
2:27: annotate this function with 'override' or (rarely) 'final' [modernize-use-override]
2:45: prefer using 'override' or (rarely) 'final' instead of 'virtual' [modernize-use-override]
XEOF
options_case "57" modernize-use-override ov.cc '{CheckOptions: {modernize-use-override.IgnoreDestructors: true}}' <<'XEOF'
2:27: annotate this function with 'override' or (rarely) 'final' [modernize-use-override]
2:45: prefer using 'override' or (rarely) 'final' instead of 'virtual' [modernize-use-override]
XEOF
options_case "58" modernize-use-override ov.cc '{CheckOptions: {modernize-use-override.OverrideSpelling: OVR}}' <<'XEOF'
2:16: annotate this function with 'OVR' or (rarely) 'final' [modernize-use-override]
2:27: annotate this function with 'OVR' or (rarely) 'final' [modernize-use-override]
2:45: prefer using 'OVR' or (rarely) 'final' instead of 'virtual' [modernize-use-override]
XEOF
options_case "59" modernize-use-override ov.cc '{CheckOptions: {modernize-use-override.FinalSpelling: FNL}}' <<'XEOF'
2:16: annotate this function with 'override' or (rarely) 'FNL' [modernize-use-override]
2:27: annotate this function with 'override' or (rarely) 'FNL' [modernize-use-override]
2:45: prefer using 'override' or (rarely) 'FNL' instead of 'virtual' [modernize-use-override]
XEOF
options_case "60" performance-enum-size ov.cc '{CheckOptions: {}}' <<'XEOF'
3:12: enum 'Big' uses a larger base type ('int', size: 4 bytes) than necessary for its value set, consider using 'std::uint8_t' (1 byte) as the base type to reduce its size [performance-enum-size]
4:6: enum 'Other' uses a larger base type ('unsigned int', size: 4 bytes) than necessary for its value set, consider using 'std::uint8_t' (1 byte) as the base type to reduce its size [performance-enum-size]
5:20: enum 'K' uses a larger base type ('unsigned int', size: 4 bytes) than necessary for its value set, consider using 'std::uint8_t' (1 byte) as the base type to reduce its size [performance-enum-size]
XEOF
options_case "61" performance-enum-size ov.cc '{CheckOptions: {performance-enum-size.EnumIgnoreList: '"'"'::Other;n::K'"'"'}}' <<'XEOF'
3:12: enum 'Big' uses a larger base type ('int', size: 4 bytes) than necessary for its value set, consider using 'std::uint8_t' (1 byte) as the base type to reduce its size [performance-enum-size]
XEOF
options_case "62" performance-enum-size ov.cc '{CheckOptions: {performance-enum-size.EnumIgnoreList: '"'"'Big'"'"'}}' <<'XEOF'
4:6: enum 'Other' uses a larger base type ('unsigned int', size: 4 bytes) than necessary for its value set, consider using 'std::uint8_t' (1 byte) as the base type to reduce its size [performance-enum-size]
5:20: enum 'K' uses a larger base type ('unsigned int', size: 4 bytes) than necessary for its value set, consider using 'std::uint8_t' (1 byte) as the base type to reduce its size [performance-enum-size]
XEOF
cat > "$TMP/options/ur.cc" <<'XEOF'
namespace std { template <class T> struct vector { bool empty() const; }; int remove(int, int); struct error_code {}; }
int mine(); std::error_code err(); namespace q { int other(); }
void f() {
  std::vector<int> v;
  v.empty();
  (void)v.empty();
  mine();
  (void)mine();
  q::other();
  err();
  std::remove(1, 2);
}
XEOF

options_case "63" bugprone-unused-return-value ur.cc '{CheckOptions: {}}' <<'XEOF'
10:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
11:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
5:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
6:9: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
XEOF
options_case "64" bugprone-unused-return-value ur.cc '{CheckOptions: {bugprone-unused-return-value.CheckedFunctions: '"'"'^::mine$;^::q::other$'"'"'}}' <<'XEOF'
10:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
7:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
8:9: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
9:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
XEOF
options_case "65" bugprone-unused-return-value ur.cc '{CheckOptions: {bugprone-unused-return-value.CheckedReturnTypes: '"'"'^::std::error_code$'"'"'}}' <<'XEOF'
10:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
11:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
5:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
6:9: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
XEOF
options_case "66" bugprone-unused-return-value ur.cc '{CheckOptions: {bugprone-unused-return-value.CheckedReturnTypes: '"'"'nothing'"'"'}}' <<'XEOF'
11:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
5:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
6:9: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
XEOF
options_case "67" bugprone-unused-return-value ur.cc '{CheckOptions: {bugprone-unused-return-value.AllowCastToVoid: true}}' <<'XEOF'
10:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
11:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
5:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
XEOF
options_case "68" cert-err33-c ur.cc '{CheckOptions: {cert-err33-c.CheckedFunctions: '"'"'^::mine$'"'"'}}' <<'XEOF'
7:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
XEOF
options_case "69" cert-err33-c ur.cc '{CheckOptions: {cert-err33-c.CheckedFunctions: '"'"'^::mine$'"'"', cert-err33-c.AllowCastToVoid: false}}' <<'XEOF'
7:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
8:9: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
XEOF
cat > "$TMP/options/ac.cc" <<'XEOF'
struct P { int a, b; };
struct S { S(); S(int v); };
void f(bool flag); void i(int count); void d(double ratio); void c(char sep); void s(const char *text);
void n(int *ptr); void two(int one, bool more); void p(P pair); void u(long long big);
void o(S obj); void v(int count, ...);
long long operator""_k(unsigned long long);
#define T true
void g() {
  f(true);
  i(3);
  i(-4);
  d(1.5);
  c('x');
  s("hi");
  s(u8"hi");
  n(nullptr);
  two(1, false);
  p(P{1, 2});
  p({1, 2});
  u(5_k);
  o(S(1));
  o(S{});
  o({});
  o(S());
  i((int)3);
  i((3));
  f(T);
  f(/*flag=*/true);
  i(1 + 2);
  d(3);
  s(R"(x)");
  i(/* x */ 3);
}
XEOF

options_case "70" bugprone-argument-comment ac.cc '{CheckOptions: {}}' <<'XEOF'
XEOF
options_case "71" bugprone-argument-comment ac.cc '{CheckOptions: {bugprone-argument-comment.CommentBoolLiterals: 1}}' <<'XEOF'
17:10: argument comment missing for literal argument 'more' [bugprone-argument-comment]
9:5: argument comment missing for literal argument 'flag' [bugprone-argument-comment]
XEOF
options_case "72" bugprone-argument-comment ac.cc '{CheckOptions: {bugprone-argument-comment.CommentIntegerLiterals: 1}}' <<'XEOF'
10:5: argument comment missing for literal argument 'count' [bugprone-argument-comment]
11:5: argument comment missing for literal argument 'count' [bugprone-argument-comment]
17:7: argument comment missing for literal argument 'one' [bugprone-argument-comment]
21:7: argument comment missing for literal argument 'v' [bugprone-argument-comment]
30:5: argument comment missing for literal argument 'ratio' [bugprone-argument-comment]
XEOF
options_case "73" bugprone-argument-comment ac.cc '{CheckOptions: {bugprone-argument-comment.CommentFloatLiterals: 1}}' <<'XEOF'
12:5: argument comment missing for literal argument 'ratio' [bugprone-argument-comment]
XEOF
options_case "74" bugprone-argument-comment ac.cc '{CheckOptions: {bugprone-argument-comment.CommentCharacterLiterals: 1}}' <<'XEOF'
13:5: argument comment missing for literal argument 'sep' [bugprone-argument-comment]
XEOF
options_case "75" bugprone-argument-comment ac.cc '{CheckOptions: {bugprone-argument-comment.CommentStringLiterals: 1}}' <<'XEOF'
14:5: argument comment missing for literal argument 'text' [bugprone-argument-comment]
15:5: argument comment missing for literal argument 'text' [bugprone-argument-comment]
31:5: argument comment missing for literal argument 'text' [bugprone-argument-comment]
XEOF
options_case "76" bugprone-argument-comment ac.cc '{CheckOptions: {bugprone-argument-comment.CommentNullPtrs: 1}}' <<'XEOF'
16:5: argument comment missing for literal argument 'ptr' [bugprone-argument-comment]
XEOF
options_case "77" bugprone-argument-comment ac.cc '{CheckOptions: {bugprone-argument-comment.CommentUserDefinedLiterals: 1}}' <<'XEOF'
20:5: argument comment missing for literal argument 'big' [bugprone-argument-comment]
XEOF
options_case "78" bugprone-argument-comment ac.cc '{CheckOptions: {bugprone-argument-comment.CommentTypedInitLists: 1}}' <<'XEOF'
18:5: argument comment missing for argument 'pair' [bugprone-argument-comment]
22:5: argument comment missing for argument 'obj' [bugprone-argument-comment]
XEOF
options_case "79" bugprone-argument-comment ac.cc '{CheckOptions: {bugprone-argument-comment.CommentIntegerLiterals: 1, bugprone-argument-comment.IgnoreSingleArgument: 1}}' <<'XEOF'
17:7: argument comment missing for literal argument 'one' [bugprone-argument-comment]
XEOF
cat > "$TMP/options/b2.cc" <<'XEOF'
#define LOOP do { } while (0)
#define GO goto done
#define BRANCH(x) if (x) { if (x) {} }
void f(int a) {
  LOOP;
  GO;
  BRANCH(a)
done:;
}
int _Allowed; int _Other__x;
char s1[] = "abc"; const char s2[6] = "hello"; int ints[3];
void g(int n) {
  try {} catch (...) {}
  try {} catch (int) { /* IGNORE */ }
  try {} catch (char) { /* TODO */ }
  for (short i = 0; i < n; ++i) {}
}
#include <stddef.h>
// TODO: no owner
// TODO(me): fine
long q(unsigned short v);
struct X { int size() const; };
typedef int MyInt;
#define TD(n) typedef int n;
TD(Gen)
extern "C" { typedef int CInt; }
void decl(int a, int b);
void decl(int alpha, int b) {}
void decl2(int count);
void decl2(int count_) {}
const char *names[] = {"a", "b", "c", "d" "e", "f", "g"};
XEOF

options_case "80" cppcoreguidelines-avoid-do-while b2.cc '{}' <<'XEOF'
5:3: avoid do-while loops [cppcoreguidelines-avoid-do-while]
XEOF
options_case "81" cppcoreguidelines-avoid-do-while b2.cc '{CheckOptions: {cppcoreguidelines-avoid-do-while.IgnoreMacros: true}}' <<'XEOF'
XEOF
options_case "82" cppcoreguidelines-avoid-goto b2.cc '{}' <<'XEOF'
6:3: avoid using 'goto' for flow control [cppcoreguidelines-avoid-goto]
XEOF
options_case "83" cppcoreguidelines-avoid-goto b2.cc '{CheckOptions: {cppcoreguidelines-avoid-goto.IgnoreMacros: true}}' <<'XEOF'
XEOF
options_case "84" readability-function-cognitive-complexity b2.cc '{CheckOptions: {readability-function-cognitive-complexity.Threshold: 0}}' <<'XEOF'
12:6: function 'g' has cognitive complexity of 4 (threshold 0) [readability-function-cognitive-complexity]
4:6: function 'f' has cognitive complexity of 5 (threshold 0) [readability-function-cognitive-complexity]
XEOF
options_case "85" readability-function-cognitive-complexity b2.cc '{CheckOptions: {readability-function-cognitive-complexity.Threshold: 0, readability-function-cognitive-complexity.IgnoreMacros: true}}' <<'XEOF'
12:6: function 'g' has cognitive complexity of 4 (threshold 0) [readability-function-cognitive-complexity]
XEOF
options_case "86" bugprone-reserved-identifier b2.cc '{}' <<'XEOF'
10:19: declaration uses identifier '_Other__x', which is a reserved identifier [bugprone-reserved-identifier]
10:5: declaration uses identifier '_Allowed', which is a reserved identifier [bugprone-reserved-identifier]
XEOF
options_case "87" bugprone-reserved-identifier b2.cc '{CheckOptions: {bugprone-reserved-identifier.AllowedIdentifiers: '"'"'_Allowed;.*__x'"'"'}}' <<'XEOF'
XEOF
options_case "88" modernize-avoid-c-arrays b2.cc '{}' <<'XEOF'
11:1: do not declare C-style arrays, use 'std::array' instead [modernize-avoid-c-arrays]
11:26: do not declare C-style arrays, use 'std::array' instead [modernize-avoid-c-arrays]
11:48: do not declare C-style arrays, use 'std::array' instead [modernize-avoid-c-arrays]
31:7: do not declare C-style arrays, use 'std::array' instead [modernize-avoid-c-arrays]
XEOF
options_case "89" modernize-avoid-c-arrays b2.cc '{CheckOptions: {modernize-avoid-c-arrays.AllowStringArrays: true}}' <<'XEOF'
11:26: do not declare C-style arrays, use 'std::array' instead [modernize-avoid-c-arrays]
11:48: do not declare C-style arrays, use 'std::array' instead [modernize-avoid-c-arrays]
31:7: do not declare C-style arrays, use 'std::array' instead [modernize-avoid-c-arrays]
XEOF
options_case "90" bugprone-empty-catch b2.cc '{}' <<'XEOF'
13:10: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
14:10: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
15:10: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
XEOF
options_case "91" bugprone-empty-catch b2.cc '{CheckOptions: {bugprone-empty-catch.IgnoreCatchWithKeywords: '"'"'@IGNORE'"'"'}}' <<'XEOF'
13:10: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
14:10: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
15:10: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
XEOF
options_case "92" bugprone-empty-catch b2.cc '{CheckOptions: {bugprone-empty-catch.AllowEmptyCatchForExceptions: '"'"'int'"'"'}}' <<'XEOF'
13:10: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
14:10: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
15:10: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
XEOF
options_case "93" bugprone-too-small-loop-variable b2.cc '{}' <<'XEOF'
16:21: loop variable has narrower type 'short' than iteration's upper bound 'int' [bugprone-too-small-loop-variable]
XEOF
options_case "94" bugprone-too-small-loop-variable b2.cc '{CheckOptions: {bugprone-too-small-loop-variable.MagnitudeBitsUpperLimit: 8}}' <<'XEOF'
XEOF
options_case "95" google-readability-todo b2.cc '{}' <<'XEOF'
19:1: missing username/bug in TODO [google-readability-todo]
XEOF
options_case "96" google-readability-todo b2.cc '{CheckOptions: {google-readability-todo.Style: Colon}}' <<'XEOF'
19:1: missing username/bug in TODO [google-readability-todo]
XEOF
options_case "97" google-runtime-int b2.cc '{}' <<'XEOF'
16:8: consider replacing 'short' with 'int16' [google-runtime-int]
21:1: consider replacing 'long' with 'int64' [google-runtime-int]
21:8: consider replacing 'unsigned short' with 'uint16' [google-runtime-int]
XEOF
options_case "98" google-runtime-int b2.cc '{CheckOptions: {google-runtime-int.TypeSuffix: _t}}' <<'XEOF'
16:8: consider replacing 'short' with 'int16_t' [google-runtime-int]
21:1: consider replacing 'long' with 'int64_t' [google-runtime-int]
21:8: consider replacing 'unsigned short' with 'uint16_t' [google-runtime-int]
XEOF
options_case "99" google-runtime-int b2.cc '{CheckOptions: {google-runtime-int.SignedTypePrefix: s, google-runtime-int.UnsignedTypePrefix: u}}' <<'XEOF'
16:8: consider replacing 'short' with 's16' [google-runtime-int]
21:1: consider replacing 'long' with 's64' [google-runtime-int]
21:8: consider replacing 'unsigned short' with 'u16' [google-runtime-int]
XEOF
options_case "100" modernize-use-using b2.cc '{}' <<'XEOF'
23:1: use 'using' instead of 'typedef' [modernize-use-using]
XEOF
options_case "101" modernize-use-using b2.cc '{CheckOptions: {modernize-use-using.IgnoreExternC: false}}' <<'XEOF'
23:1: use 'using' instead of 'typedef' [modernize-use-using]
26:14: use 'using' instead of 'typedef' [modernize-use-using]
XEOF
options_case "102" readability-inconsistent-declaration-parameter-name b2.cc '{}' <<'XEOF'
XEOF
options_case "103" readability-inconsistent-declaration-parameter-name b2.cc '{CheckOptions: {readability-inconsistent-declaration-parameter-name.Strict: true}}' <<'XEOF'
27:6: function 'decl' has a definition with different parameter names [readability-inconsistent-declaration-parameter-name]
29:6: function 'decl2' has a definition with different parameter names [readability-inconsistent-declaration-parameter-name]
XEOF
options_case "104" bugprone-suspicious-missing-comma b2.cc '{}' <<'XEOF'
31:39: suspicious string literal, probably missing a comma [bugprone-suspicious-missing-comma]
XEOF
options_case "105" bugprone-suspicious-missing-comma b2.cc '{CheckOptions: {bugprone-suspicious-missing-comma.SizeThreshold: 3, bugprone-suspicious-missing-comma.RatioThreshold: 1}}' <<'XEOF'
31:39: suspicious string literal, probably missing a comma [bugprone-suspicious-missing-comma]
XEOF
cat > "$TMP/options/b3.cc" <<'XEOF'
typedef __SIZE_TYPE__ size_t;
namespace std {
template <class T> struct unique_ptr { unique_ptr(T *p = nullptr); };
}
void use(int *); void use(const int &);
void cc(int param) {
  int v = 1; use(v);
  int *p = &v; *p = 2;
  int arr[3] = {}; use(arr[0]);
  int &r = v; use(r);
}
struct SM { ~SM(); };
struct SM2 { SM2(const SM2 &) = delete; SM2 &operator=(const SM2 &) = delete; ~SM2() = default; };
#define DTOR(n) struct n { ~n() {} };
DTOR(SM3)
bool sbe(bool a, bool b) { bool x = !(!a || b); return !(a && b); }
void throws() { try {} catch (int &e) {} throw new int(1); }
struct Big { char d[100]; };
void tbv() { try {} catch (Big b) {} }
struct En { int a; };
enum E1 { e1_a = 0, e1_b, e1_c };
enum E2 { e2_a = 1, e2_b = 2, e2_c = 3 };
struct [[nodiscard]] ND {};
struct Get { int get() const; int x; };
struct Mem { int a[3]; int b; Mem() {} };
void uu(int (&)[3]);
template <class T> void sz() {}
void so(int *ip) { int a = sizeof(3); int b = sizeof(int *); int c = sizeof(sizeof(int)); int d = sizeof ip; (void)a; }
struct Sc { bool f(signed char c, char d) { int i = c; unsigned char u = 1; return c == u; } };
typedef signed char int8_t;
int sc2(int8_t v) { int i = v; return i; }
XEOF

options_case "106" misc-const-correctness b3.cc '{}' <<'XEOF'
10:3: variable 'r' of type 'int &' can be declared 'const' [misc-const-correctness]
16:28: variable 'x' of type 'bool' can be declared 'const' [misc-const-correctness]
28:20: variable 'a' of type 'int' can be declared 'const' [misc-const-correctness]
28:39: variable 'b' of type 'int' can be declared 'const' [misc-const-correctness]
28:62: variable 'c' of type 'int' can be declared 'const' [misc-const-correctness]
28:91: variable 'd' of type 'int' can be declared 'const' [misc-const-correctness]
28:9: pointee of variable 'ip' of type 'int *' can be declared 'const' [misc-const-correctness]
29:45: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
29:56: variable 'u' of type 'unsigned char' can be declared 'const' [misc-const-correctness]
31:21: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
9:3: variable 'arr' of type 'int[3]' can be declared 'const' [misc-const-correctness]
XEOF
options_case "107" misc-const-correctness b3.cc '{CheckOptions: {misc-const-correctness.AnalyzeValues: false}}' <<'XEOF'
10:3: variable 'r' of type 'int &' can be declared 'const' [misc-const-correctness]
28:9: pointee of variable 'ip' of type 'int *' can be declared 'const' [misc-const-correctness]
XEOF
options_case "108" misc-const-correctness b3.cc '{CheckOptions: {misc-const-correctness.AnalyzeReferences: false}}' <<'XEOF'
16:28: variable 'x' of type 'bool' can be declared 'const' [misc-const-correctness]
28:20: variable 'a' of type 'int' can be declared 'const' [misc-const-correctness]
28:39: variable 'b' of type 'int' can be declared 'const' [misc-const-correctness]
28:62: variable 'c' of type 'int' can be declared 'const' [misc-const-correctness]
28:91: variable 'd' of type 'int' can be declared 'const' [misc-const-correctness]
28:9: pointee of variable 'ip' of type 'int *' can be declared 'const' [misc-const-correctness]
29:45: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
29:56: variable 'u' of type 'unsigned char' can be declared 'const' [misc-const-correctness]
31:21: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
9:3: variable 'arr' of type 'int[3]' can be declared 'const' [misc-const-correctness]
XEOF
options_case "109" misc-const-correctness b3.cc '{CheckOptions: {misc-const-correctness.AnalyzeParameters: false}}' <<'XEOF'
10:3: variable 'r' of type 'int &' can be declared 'const' [misc-const-correctness]
16:28: variable 'x' of type 'bool' can be declared 'const' [misc-const-correctness]
28:20: variable 'a' of type 'int' can be declared 'const' [misc-const-correctness]
28:39: variable 'b' of type 'int' can be declared 'const' [misc-const-correctness]
28:62: variable 'c' of type 'int' can be declared 'const' [misc-const-correctness]
28:91: variable 'd' of type 'int' can be declared 'const' [misc-const-correctness]
29:45: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
29:56: variable 'u' of type 'unsigned char' can be declared 'const' [misc-const-correctness]
31:21: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
9:3: variable 'arr' of type 'int[3]' can be declared 'const' [misc-const-correctness]
XEOF
options_case "110" misc-const-correctness b3.cc '{CheckOptions: {misc-const-correctness.AnalyzePointers: false}}' <<'XEOF'
10:3: variable 'r' of type 'int &' can be declared 'const' [misc-const-correctness]
16:28: variable 'x' of type 'bool' can be declared 'const' [misc-const-correctness]
28:20: variable 'a' of type 'int' can be declared 'const' [misc-const-correctness]
28:39: variable 'b' of type 'int' can be declared 'const' [misc-const-correctness]
28:62: variable 'c' of type 'int' can be declared 'const' [misc-const-correctness]
28:91: variable 'd' of type 'int' can be declared 'const' [misc-const-correctness]
29:45: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
29:56: variable 'u' of type 'unsigned char' can be declared 'const' [misc-const-correctness]
31:21: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
9:3: variable 'arr' of type 'int[3]' can be declared 'const' [misc-const-correctness]
XEOF
options_case "111" misc-const-correctness b3.cc '{CheckOptions: {misc-const-correctness.WarnPointersAsValues: true}}' <<'XEOF'
10:3: variable 'r' of type 'int &' can be declared 'const' [misc-const-correctness]
16:28: variable 'x' of type 'bool' can be declared 'const' [misc-const-correctness]
28:20: variable 'a' of type 'int' can be declared 'const' [misc-const-correctness]
28:39: variable 'b' of type 'int' can be declared 'const' [misc-const-correctness]
28:62: variable 'c' of type 'int' can be declared 'const' [misc-const-correctness]
28:91: variable 'd' of type 'int' can be declared 'const' [misc-const-correctness]
28:9: pointee of variable 'ip' of type 'int *' can be declared 'const' [misc-const-correctness]
28:9: variable 'ip' of type 'int *' can be declared 'const' [misc-const-correctness]
29:45: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
29:56: variable 'u' of type 'unsigned char' can be declared 'const' [misc-const-correctness]
31:21: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
8:3: variable 'p' of type 'int *' can be declared 'const' [misc-const-correctness]
9:3: variable 'arr' of type 'int[3]' can be declared 'const' [misc-const-correctness]
XEOF
options_case "112" misc-const-correctness b3.cc '{CheckOptions: {misc-const-correctness.WarnPointersAsPointers: false}}' <<'XEOF'
10:3: variable 'r' of type 'int &' can be declared 'const' [misc-const-correctness]
16:28: variable 'x' of type 'bool' can be declared 'const' [misc-const-correctness]
28:20: variable 'a' of type 'int' can be declared 'const' [misc-const-correctness]
28:39: variable 'b' of type 'int' can be declared 'const' [misc-const-correctness]
28:62: variable 'c' of type 'int' can be declared 'const' [misc-const-correctness]
28:91: variable 'd' of type 'int' can be declared 'const' [misc-const-correctness]
29:45: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
29:56: variable 'u' of type 'unsigned char' can be declared 'const' [misc-const-correctness]
31:21: variable 'i' of type 'int' can be declared 'const' [misc-const-correctness]
9:3: variable 'arr' of type 'int[3]' can be declared 'const' [misc-const-correctness]
XEOF
options_case "113" cppcoreguidelines-special-member-functions b3.cc '{}' <<'XEOF'
12:8: class 'SM' defines a destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator [cppcoreguidelines-special-member-functions]
13:8: class 'SM2' defines a default destructor, a copy constructor and a copy assignment operator but does not define a move constructor or a move assignment operator [cppcoreguidelines-special-member-functions]
XEOF
options_case "114" readability-simplify-boolean-expr b3.cc '{}' <<'XEOF'
16:37: boolean expression can be simplified by DeMorgan's theorem [readability-simplify-boolean-expr]
XEOF
options_case "115" readability-simplify-boolean-expr b3.cc '{CheckOptions: {readability-simplify-boolean-expr.SimplifyDeMorgan: false}}' <<'XEOF'
XEOF
options_case "116" readability-enum-initial-value b3.cc '{}' <<'XEOF'
XEOF
options_case "117" readability-enum-initial-value b3.cc '{CheckOptions: {readability-enum-initial-value.AllowExplicitZeroFirstInitialValue: false}}' <<'XEOF'
21:11: zero initial value for the first enumerator in 'E1' can be disregarded [readability-enum-initial-value]
XEOF
options_case "118" readability-enum-initial-value b3.cc '{CheckOptions: {readability-enum-initial-value.AllowExplicitSequentialInitialValues: false}}' <<'XEOF'
22:1: sequential initial value in 'E2' can be ignored [readability-enum-initial-value]
XEOF
options_case "119" cppcoreguidelines-pro-type-member-init b3.cc '{}' <<'XEOF'
25:31: constructor does not initialize these fields: a, b [cppcoreguidelines-pro-type-member-init]
XEOF
options_case "120" cppcoreguidelines-pro-type-member-init b3.cc '{CheckOptions: {cppcoreguidelines-pro-type-member-init.IgnoreArrays: true}}' <<'XEOF'
25:31: constructor does not initialize these fields: b [cppcoreguidelines-pro-type-member-init]
XEOF
options_case "121" bugprone-sizeof-expression b3.cc '{}' <<'XEOF'
28:28: suspicious usage of 'sizeof(K)'; did you mean 'K'? [bugprone-sizeof-expression]
28:70: suspicious usage of 'sizeof(sizeof(...))' [bugprone-sizeof-expression]
XEOF
options_case "122" bugprone-sizeof-expression b3.cc '{CheckOptions: {bugprone-sizeof-expression.WarnOnSizeOfConstant: false}}' <<'XEOF'
28:70: suspicious usage of 'sizeof(sizeof(...))' [bugprone-sizeof-expression]
XEOF
options_case "123" bugprone-signed-char-misuse b3.cc '{}' <<'XEOF'
29:53: 'signed char' to 'int' conversion; consider casting to 'unsigned char' first. [bugprone-signed-char-misuse]
29:84: comparison between 'signed char' and 'unsigned char' [bugprone-signed-char-misuse]
31:29: 'signed char' to 'int' conversion; consider casting to 'unsigned char' first. [bugprone-signed-char-misuse]
XEOF
options_case "124" bugprone-signed-char-misuse b3.cc '{CheckOptions: {bugprone-signed-char-misuse.DiagnoseSignedUnsignedCharComparisons: false}}' <<'XEOF'
29:53: 'signed char' to 'int' conversion; consider casting to 'unsigned char' first. [bugprone-signed-char-misuse]
31:29: 'signed char' to 'int' conversion; consider casting to 'unsigned char' first. [bugprone-signed-char-misuse]
XEOF
options_case "125" bugprone-signed-char-misuse b3.cc '{CheckOptions: {bugprone-signed-char-misuse.CharTypedefsToIgnore: int8_t}}' <<'XEOF'
29:53: 'signed char' to 'int' conversion; consider casting to 'unsigned char' first. [bugprone-signed-char-misuse]
29:84: comparison between 'signed char' and 'unsigned char' [bugprone-signed-char-misuse]
XEOF
cat > "$TMP/options/tb.cc" <<'XEOF'
struct Big { char d[100]; };
struct Small { int d; };
void t() { try {} catch (Big b) {} try {} catch (Small s) {} Big g; try {} catch (const Big &r) {} throw g; }
XEOF

options_case "126" misc-throw-by-value-catch-by-reference tb.cc '{CheckOptions: {}}' <<'XEOF'
3:106: throw expression should throw anonymous temporary values instead [misc-throw-by-value-catch-by-reference]
XEOF
options_case "127" misc-throw-by-value-catch-by-reference tb.cc '{CheckOptions: {misc-throw-by-value-catch-by-reference.WarnOnLargeObject: true}}' <<'XEOF'
3:106: throw expression should throw anonymous temporary values instead [misc-throw-by-value-catch-by-reference]
3:26: catch handler catches by value; should catch by reference instead [misc-throw-by-value-catch-by-reference]
XEOF
options_case "128" misc-throw-by-value-catch-by-reference tb.cc '{CheckOptions: {misc-throw-by-value-catch-by-reference.WarnOnLargeObject: true, misc-throw-by-value-catch-by-reference.MaxSize: 3}}' <<'XEOF'
3:106: throw expression should throw anonymous temporary values instead [misc-throw-by-value-catch-by-reference]
3:26: catch handler catches by value; should catch by reference instead [misc-throw-by-value-catch-by-reference]
3:50: catch handler catches by value; should catch by reference instead [misc-throw-by-value-catch-by-reference]
XEOF
options_case "129" misc-throw-by-value-catch-by-reference tb.cc '{CheckOptions: {misc-throw-by-value-catch-by-reference.CheckThrowTemporaries: false}}' <<'XEOF'
XEOF
cat > "$TMP/options/at.cc" <<'XEOF'
struct Heavy { Heavy(); Heavy(const Heavy &); ~Heavy(); int x; };
struct Ptr { Ptr(); Ptr(const Ptr &); ~Ptr(); };
namespace ns { struct Ref { Ref(); Ref(const Ref &); ~Ref(); }; }
Heavy arr[3]; Ptr ps[3]; ns::Ref rs[2];
const Heavy &get(); const Ptr &gp();
void f(Heavy h, Ptr p, ns::Ref r) {
  for (const Heavy a : arr) { (void)a; }
  for (auto b : ps) { (void)b; }
  for (const ns::Ref c : rs) { (void)c; }
  const Heavy d = get(); const Ptr e = gp(); (void)d; (void)e;
}
int *gip(); const int *gcp();
void q() { auto a = gip(); auto b = gcp(); const auto c = gcp(); }
XEOF

options_case "130" performance-for-range-copy at.cc '{CheckOptions: {}}' <<'XEOF'
7:20: the loop variable's type is not a reference type; this creates a copy in each iteration; consider making this a reference [performance-for-range-copy]
8:13: loop variable is copied but only used as const reference; consider making it a const reference [performance-for-range-copy]
9:22: the loop variable's type is not a reference type; this creates a copy in each iteration; consider making this a reference [performance-for-range-copy]
XEOF
options_case "131" performance-for-range-copy at.cc '{CheckOptions: {performance-for-range-copy.AllowedTypes: '"'"'Ptr$;::ns::.*'"'"'}}' <<'XEOF'
7:20: the loop variable's type is not a reference type; this creates a copy in each iteration; consider making this a reference [performance-for-range-copy]
XEOF
options_case "132" performance-unnecessary-value-param at.cc '{CheckOptions: {performance-unnecessary-value-param.AllowedTypes: '"'"'Ptr$;::ns::.*'"'"'}}' <<'XEOF'
6:14: the parameter 'h' of type 'Heavy' is copied for each invocation but only used as a const reference; consider making it a const reference [performance-unnecessary-value-param]
XEOF
options_case "133" performance-unnecessary-copy-initialization at.cc '{CheckOptions: {}}' <<'XEOF'
10:15: the const qualified variable 'd' of type 'const Heavy' is copy-constructed from a const reference; consider making it a const reference [performance-unnecessary-copy-initialization]
10:36: the const qualified variable 'e' of type 'const Ptr' is copy-constructed from a const reference; consider making it a const reference [performance-unnecessary-copy-initialization]
XEOF
options_case "134" performance-unnecessary-copy-initialization at.cc '{CheckOptions: {performance-unnecessary-copy-initialization.AllowedTypes: '"'"'Ptr$;::ns::.*'"'"'}}' <<'XEOF'
10:15: the const qualified variable 'd' of type 'const Heavy' is copy-constructed from a const reference; consider making it a const reference [performance-unnecessary-copy-initialization]
XEOF
options_case "135" performance-for-range-copy at.cc '{CheckOptions: {performance-for-range-copy.WarnOnAllAutoCopies: true}}' <<'XEOF'
8:13: the loop variable's type is not a reference type; this creates a copy in each iteration; consider making this a reference [performance-for-range-copy]
XEOF
options_case "136" readability-qualified-auto at.cc '{}' <<'XEOF'
13:12: 'auto a' can be declared as 'auto *a' [readability-qualified-auto]
13:28: 'auto b' can be declared as 'const auto *b' [readability-qualified-auto]
13:44: 'const auto c' can be declared as 'const auto *const c' [readability-qualified-auto]
XEOF
options_case "137" readability-qualified-auto at.cc '{CheckOptions: {readability-qualified-auto.AddConstToQualified: false}}' <<'XEOF'
13:12: 'auto a' can be declared as 'auto *a' [readability-qualified-auto]
13:28: 'auto b' can be declared as 'const auto *b' [readability-qualified-auto]
13:44: 'const auto c' can be declared as 'const auto *const c' [readability-qualified-auto]
XEOF
options_case "138" readability-qualified-auto at.cc '{CheckOptions: {readability-qualified-auto.AllowedTypes: '"'"'int'"'"'}}' <<'XEOF'
XEOF
