# misc-header-include-cycle. Expected lines are clang-tidy 23's.
echo "=== includes: header include cycles ==="

D="$TMP/includes"
mkdir -p "$D/inc"
printf '#ifndef A_H\n#define A_H\n#include "b.h"\n#endif\n' > "$D/a.h"
printf '#ifndef B_H\n#define B_H\n  #  include "a.h"\n#endif\n' > "$D/b.h"
printf '#pragma once\n#include "self.h"\n' > "$D/self.h"
# Includes in a skipped region are not read; one through a macro is.
printf '#ifndef C_H\n#define C_H\n#if 0\n#include "c.h"\n#endif\n#define H "c.h"\n#include H\n#endif\n' > "$D/c.h"
printf '#ifndef D_H\n#define D_H\n#include "inc/e.h"\n#endif\n' > "$D/d.h"
printf '#ifndef E_H\n#define E_H\n#include "../d.h"\n#endif\n' > "$D/inc/e.h"
printf '#include "a.h"\n#include "self.h"\n#include "c.h"\n#include "d.h"\n#include "b.h"\nint x;\n' > "$D/m.cc"

C='-*,misc-header-include-cycle'
circular() { echo "warning: circular header file dependency detected while including '$1', please check the include path [misc-header-include-cycle]"; }
out=$("$BIN" --checks="$C" "$D/m.cc" -- -I"$D" 2>&1) || true
assert_contains "includes: cycle of two" "$out" "b.h:3:14: $(circular a.h)"
assert_contains "includes: direct, through a macro" "$out" "c.h:7:10: warning: direct self-inclusion of header file 'c.h' [misc-header-include-cycle]"
assert_contains "includes: name without its directory" "$out" "e.h:3:10: $(circular d.h)"
assert_contains "includes: pragma once" "$out" "self.h:2:10: warning: direct self-inclusion of header file 'self.h'"
assert_eq "includes: no other reports" "$(echo "$out" | grep -c 'warning:')" 4

# With no header filter, only the cycles of files that the main file includes.
out=$("$BIN" --checks="$C" --header-filter= "$D/m.cc" -- -I"$D" 2>&1) || true
assert_contains "includes: unfiltered cycle from the main file" "$out" "b.h:3:14: $(circular a.h)"
assert_not_contains "includes: self-inclusion filtered" "$out" "self-inclusion"

out=$("$BIN" --config="{Checks: '$C', CheckOptions: {misc-header-include-cycle.IgnoredFilesList: 'a\.h;d\.h'}}" \
  "$D/m.cc" -- -I"$D" 2>&1) || true
assert_not_contains "includes: ignored files" "$out" "circular"
assert_contains "includes: others stay" "$out" "c.h:7:10: warning: direct self-inclusion"

# One report per declaration: another overload or specialization of a name
# that was already reported is reported again, the same one is not.
mkdir -p "$TMP/once"
cat > "$TMP/once/decls.h" <<'END'
#pragma once
namespace n {
template <class T> T id(T x) { return x; }
void o(int);
void o(double);
struct S { static void make(int); static void make(double); };
}
END
cat > "$TMP/once/mid.h" <<'END'
#pragma once
#include <string>
#include <utility>
#include "decls.h"
END
cat > "$TMP/once/once.cpp" <<'END'
#include "mid.h"
void f(int x, double d) {
  n::id(x);
  n::id(x);
  n::id(d);
  n::o(x);
  n::o(x);
  n::o(d);
  n::S::make(x);
  n::S::make(d);
  auto a = std::to_string(x);
  auto b = std::to_string(x);
  auto c = std::to_string(d);
  auto m1 = std::move(x);
  auto m2 = std::move(a);
  auto m3 = std::move(x);
}
END
echo "=== includes: one report per declaration ==="
out="$("$BIN" --checks='-*,misc-include-cleaner' "$TMP/once/once.cpp" -- -std=c++17 |
  sed -n 's#^.*/once.cpp:\([0-9]*:[0-9]*\): warning: \(.*\) is directly.*#\1 \2#p' | LC_ALL=C sort -t: -k1n -k2n)"
want='3:6 no header providing "n::id"
5:6 no header providing "n::id"
6:6 no header providing "n::o"
8:6 no header providing "n::o"
9:6 no header providing "n::S"
11:17 no header providing "std::to_string"
13:17 no header providing "std::to_string"
14:18 no header providing "std::move"
15:18 no header providing "std::move"'
assert_eq "includes once per declaration" "$out" "$want"

# What clang-tidy 23 says of these: a member access uses a class up for the
# rest of the file, a `#define x x` name is never reported, `a && f()` and
# `a > X` declare nothing, and <fstream> does not provide std::ios.
{
  d="$TMP/inc7"
  mkdir -p "$d"
  cat >"$d/x.h" <<'X'
#pragma once
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
namespace a { struct T { int x; }; }
extern int q1;
#define q1 q1
struct N { std::string s; a::T t; };
X
  cat >"$d/m.cpp" <<'X'
#include <fstream>

#include "x.h"
void g(N &n) { n.t.x = static_cast<int>(n.s.size()) + q1; }
void h() { a::T t; std::string w; }
bool k(unsigned long v, const char *s) { return v > UINT32_MAX || (v && strchr(s, 1)) || v > INT32_MAX; }
void o(const char *p) { std::ifstream in(p, std::ios::binary); }
X
  out=$("$BIN" --semantic --checks='-*,misc-include-cleaner' "$d/m.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning: no header providing "[^"]*"' | sed 's/: warning: no header providing//')
  assert_eq "include-cleaner: used-up classes, self macros, operators" "$out" \
    '6:53 "UINT32_MAX"
6:73 "strchr"
6:94 "INT32_MAX"
7:50 "std::ios"'
}

# misc-include-cleaner: what a macro spells is met where the macro is first
# used, an argument it only pastes is no reference, a braced temporary made by
# a constructor says nothing of its class, a header with no guard is its
# includer's, and a member function hides a global of its name.
echo "=== includes: include-cleaner references ==="
mkdir -p "$TMP/ic"
cat > "$TMP/ic/base.h" <<'END'
#pragma once
#include <string>
struct Thing { int v; };
enum { E1, E2, E3 };
enum { BIT = 4 };
namespace n {
struct Err { std::string why; explicit Err(const char* w) : why(w) {} };
struct Paren { explicit Paren(const char*) {} };
int name(int);
void raise(int);
}
END
printf 'static const int kTable[] = {1, 2};\n' > "$TMP/ic/table.inc"
cat > "$TMP/ic/mid.h" <<'END'
#pragma once
#include "base.h"
END
cat > "$TMP/ic/m.cpp" <<'END'
#include <deque>
#include <string>
#include <sys/wait.h>
#include "mid.h"
#include "table.inc"
#define FN(f) static int f(const Thing& a)
#define AS(a, b) case a: goto in_##b;
FN(x) { return a.v; }
int sw(int o) {
  switch (o) {
    AS(E1, E2)
    AS(E2, E3)
    case E3:
    in_E2: return kTable[0];
    in_E3: return 2;
  }
  return 0;
}
int late(const Thing& t, int flags) { return t.v + (flags & BIT); }
namespace n {
void a() { throw Err{"a"}; Err later("b"); }
void b() { throw Paren("a"); }
int c(const std::string& name_) { int name = 1; return n::name(name) + name; }
struct S { void raise() {} void go() { raise(); } };
void d(std::deque<int>& q) { std::swap(q, q); }
}
END
out=$("$BIN" --semantic --checks='-*,misc-include-cleaner' "$TMP/ic/m.cpp" -- -std=c++17 2>&1) || true
for want in '3:1: warning: included header wait.h is not used directly' \
    '4:1: warning: included header mid.h is not used directly' \
    '6:34: warning: no header providing "Thing"' \
    '11:8: warning: no header providing "E1"' \
    '12:8: warning: no header providing "E2"' \
    '13:10: warning: no header providing "E3"' \
    '19:61: warning: no header providing "BIT"' \
    '22:18: warning: no header providing "n::Paren"' \
    '23:59: warning: no header providing "n::name"' \
    '25:35: warning: no header providing "std::swap"'; do
  assert_contains "includes: $want" "$out" "m.cpp:$want"
done
assert_eq "includes: nothing else" "$(echo "$out" | grep -c 'warning:')" 10
