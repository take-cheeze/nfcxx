# Differences from clang-tidy found on this repository's own sources.

findings_run() {
  "$BIN" --semantic --checks="-*,$1" "$TMP/$2" -- -std=c++17 2>/dev/null |
    sed -n 's/^[^:]*:\([0-9]*:[0-9]*\): warning: .*/\1/p' | sort -t: -k1,1n -k2,2n | tr '\n' ' '
}

printf '#define TD typedef int two\n#define ST(n) struct n { ~n() {} }\n#define VOIDRET return f()\n' > "$TMP/findings_m.h"
printf '#include "findings_m.h"\nTD;\nST(S);\nvoid f();\nvoid g() { VOIDRET; }\ntypedef int three;\n' > "$TMP/findings_m.cc"
assert_eq "IgnoreMacros: a macro of a header" \
  "$(findings_run modernize-use-using,modernize-use-equals-default,readability-avoid-return-with-void-value findings_m.cc)" "6:1 "

cat > "$TMP/findings_init.cc" <<'SRC'
extern int ext_a;
extern "C" {
int in_block = ext_a;
}
extern "C" int single = ext_a;
namespace m { extern "C" { int nested = ext_a; } }
int plain = ext_a;
SRC
assert_eq "interfaces-global-init: not in a linkage specification" \
  "$(findings_run cppcoreguidelines-interfaces-global-init findings_init.cc)" "7:5 "

cat > "$TMP/findings_lambda.cc" <<'SRC'
template <class T> int f(T t) {
  auto a = [&](long v) { return v + t; };
  auto b = [&](long v) { return v + t; };
  auto x = a(2);
  auto w = [&]() { b(1); };
  w();
  auto &r = a;
  return static_cast<int>(r(1));
}
void z() { f(1); }
SRC
assert_eq "const-correctness: a lambda of a template, called" \
  "$("$BIN" --semantic --checks='-*,misc-const-correctness' "$TMP/findings_lambda.cc" -- -std=c++17 2>/dev/null |
     sed -n "s/^[^:]*:\([0-9]*\):[0-9]*: warning: .*lambda at.*/\1/p" | sort -n | tr '\n' ' ')" "2 5 7 "

cat > "$TMP/findings_arrow.cc" <<'SRC'
#include <memory>
struct S { int st; };
struct H { std::unique_ptr<S> p; };
void f(H *hs) {
  H &a = hs[0];
  (void)a.p->st;
  H &q = hs[1];
  if (q.p) {}
}
SRC
assert_eq "const-correctness: ->  through a unique_ptr member" \
  "$(findings_run misc-const-correctness findings_arrow.cc)" "7:3 "

cat > "$TMP/findings_const.cc" <<'SRC'
template <int O> int apply(int y) {
  if constexpr (O == 0) { unsigned n = y & 63; return n; }
  else return 0;
}
template <class F> void uses(F fn) {
  int a[2] = {1, 2}; for (int t : a) fn(t);
  int d = 1; fn(d, 0);
}
void z() { apply<0>(1); uses([](auto...) {}); }
SRC
assert_eq "const-correctness: if constexpr, and calls an instantiation resolves" \
  "$(findings_run misc-const-correctness findings_const.cc)" "2:27 6:3 6:27 7:3 "

printf '#include <cmath>\n' > "$TMP/findings_m2.h"
printf '#include "findings_m2.h"\nint f() { int c, round, sh; c = 1; sh = 2; round = c; return round + sh; }\n' > "$TMP/findings_decl.cc"
assert_eq "include-cleaner: a later declarator is the file's own" "$(findings_run misc-include-cleaner findings_decl.cc)" ""

printf '#include <ctime>\nvoid f(time_t n, struct tm *t) { gmtime_r(&n, t); localtime_r(&n, t); }\n' > "$TMP/findings_time.cc"
assert_eq "include-cleaner: <ctime> provides gmtime_r" "$(findings_run misc-include-cleaner findings_time.cc)" ""

cat > "$TMP/findings_arr.cc" <<'SRC'
#include <memory>
struct Loc { int k, n; };
void *operator new[](std::size_t);
Loc f(int *reg, int v, int *ws) {
  for (int k = 0; k < sizeof reg / sizeof reg[0]; k++) {}
  for (int o = 0; o < ws[0] * ws[1]; o++) {}
  auto m = std::make_unique<unsigned char[]>(16);
  return {1, reg[v]};
}
template <int N> bool same(const char (&word)[N], int (&inr)[2]);
SRC
assert_eq "avoid-c-arrays: references to arrays, template arguments, braced returns" \
  "$(findings_run modernize-avoid-c-arrays findings_arr.cc)" "7:29 10:34 10:51 "

printf 'void g(int);\nvoid f(int a) {\n  do g(a); while (--a);\n  if (a) ;\n  else a = 1;\n  for (; a < 3; a++)\n    ;\n}\n' > "$TMP/findings_br.cc"
assert_eq "braces: do bodies and empty statements" \
  "$(findings_run readability-braces-around-statements findings_br.cc)" "3:5 4:9 5:7 6:21 "
