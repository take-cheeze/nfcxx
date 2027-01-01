# More cases edg-tidy used to miss. Expected lines are clang-tidy 23's.
mkdir -p "$TMP/misses2"

misses2_case() {
  local label="$1" checks="$2" file="$3" got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$checks" "$TMP/misses2/$file" -- -std=c++17 | sed -n "s#^.*/$file:##p" |
    grep ': warning: ' | sed 's/: warning: .*\[/ [/' | LC_ALL=C sort -t: -k1n -k2n)" || true
  assert_eq "misses2 $label" "$got" "$want"
}

cat > "$TMP/misses2/va.cpp" <<'XEOF'
typedef __builtin_va_list myva;
extern "C" int printf(const char *, ...);
extern "C" int vprintf(const char *, __builtin_va_list);
void p(__builtin_va_list ap) { (void)vprintf("x", ap); }
void p2(const char *f, ...) {
  __builtin_va_list a2; myva a3; __builtin_va_list arr[2];
  __builtin_va_start(a2, f);
  (void)__builtin_va_arg(a2, double);
  __builtin_va_end(a2);
}
struct W { void m(int, ...); void operator()(...); };
void q(void (*fp)(int, ...), W w, double d) {
  fp(1, 2);
  printf("a");
  w.m(1, 2);
  w(3);
  (void)__builtin_isinf(d);
  int n = sizeof(printf(""));
}
XEOF
misses2_case 'varargs' 'cppcoreguidelines-pro-type-vararg' va.cpp <<'XEOF'
6:3 [cppcoreguidelines-pro-type-vararg]
6:25 [cppcoreguidelines-pro-type-vararg]
8:9 [cppcoreguidelines-pro-type-vararg]
14:3 [cppcoreguidelines-pro-type-vararg]
15:5 [cppcoreguidelines-pro-type-vararg]
16:3 [cppcoreguidelines-pro-type-vararg]
XEOF

cat > "$TMP/misses2/mac.cpp" <<'XEOF'
#define CHECK(c) do { if (!(c)) return 1; } while (0)
#define TWICE(c) CHECK(c)
union U { struct S { int x, y; } s; int raw; };
int f(U u, int n) {
  CHECK(u.s.x == 1 && u.raw == 2);
  for (int i = 0; i < 3; i++) TWICE(n == i);
  CHECK(n == 1);
  return 0;
}
XEOF
misses2_case 'macros' 'cppcoreguidelines-avoid-do-while,altera-unroll-loops,readability-simplify-boolean-expr,cppcoreguidelines-pro-type-union-access' mac.cpp <<'XEOF'
5:3 [altera-unroll-loops]
5:3 [cppcoreguidelines-avoid-do-while]
5:3 [readability-simplify-boolean-expr]
5:11 [cppcoreguidelines-pro-type-union-access]
5:25 [cppcoreguidelines-pro-type-union-access]
6:31 [altera-unroll-loops]
6:31 [cppcoreguidelines-avoid-do-while]
7:3 [altera-unroll-loops]
7:3 [cppcoreguidelines-avoid-do-while]
XEOF

cat > "$TMP/misses2/ns.cpp" <<'XEOF'
struct A { A(); ~A(); int go(); };
template <class T> struct B { static T v; };
namespace N { void f(); struct C {}; }
A::A() {}
A::~A() {}
int A::go() { N::f(); return 0; }
template <class T> T B<T>::v;
void N::f() {}
static_assert(sizeof(A) > 0);
N::C make();
int main() { return 0; }
namespace M { static_assert(true); }
XEOF
misses2_case 'outside the libc namespace' 'llvmlibc-implementation-in-namespace' ns.cpp <<'XEOF'
1:8 [llvmlibc-implementation-in-namespace]
2:27 [llvmlibc-implementation-in-namespace]
3:11 [llvmlibc-implementation-in-namespace]
4:4 [llvmlibc-implementation-in-namespace]
5:4 [llvmlibc-implementation-in-namespace]
6:8 [llvmlibc-implementation-in-namespace]
7:28 [llvmlibc-implementation-in-namespace]
8:9 [llvmlibc-implementation-in-namespace]
9:1 [llvmlibc-implementation-in-namespace]
10:6 [llvmlibc-implementation-in-namespace]
11:5 [llvmlibc-implementation-in-namespace]
12:11 [llvmlibc-implementation-in-namespace]
XEOF

cat > "$TMP/misses2/st.cpp" <<'XEOF'
static int a, b[3];
static const int c = 1;
static constexpr int d = 2;
static volatile double e = 1;
static const char *f = "";
static const char *const g = "";
struct S { static int m; };
static bool operator<(S, S) { return false; }
namespace N { static int i; static void j() {} }
namespace { static int k; static void l() {} }
void fn() { static int loc; }
XEOF
misses2_case 'statics' 'misc-use-anonymous-namespace' st.cpp <<'XEOF'
1:12 [misc-use-anonymous-namespace]
1:15 [misc-use-anonymous-namespace]
4:24 [misc-use-anonymous-namespace]
5:20 [misc-use-anonymous-namespace]
8:13 [misc-use-anonymous-namespace]
9:26 [misc-use-anonymous-namespace]
9:41 [misc-use-anonymous-namespace]
XEOF

cat > "$TMP/misses2/ib.cpp" <<'XEOF'
struct V { int type() const; };
void f(int fails, int x, V v) {
  fails += sizeof(int) != 4;
  fails += 1 < 2;
  int y = fails + (v.type() != 7);
  int z = (x < 1) + 2 * (x <= 2);
#define M(c) if (c) {}
  M(x)
}
XEOF
misses2_case 'implicit bool' 'readability-implicit-bool-conversion' ib.cpp <<'XEOF'
3:12 [readability-implicit-bool-conversion]
4:12 [readability-implicit-bool-conversion]
5:19 [readability-implicit-bool-conversion]
6:11 [readability-implicit-bool-conversion]
6:25 [readability-implicit-bool-conversion]
XEOF

cat > "$TMP/misses2/def.cpp" <<'XEOF'
#define __shared__ static
#define __host__
extern "C" void *__addr(void);
struct alignas(4) __pair { int x; };
XEOF
misses2_case 'reserved' 'bugprone-reserved-identifier' def.cpp <<'XEOF'
1:9 [bugprone-reserved-identifier]
2:9 [bugprone-reserved-identifier]
3:18 [bugprone-reserved-identifier]
4:19 [bugprone-reserved-identifier]
XEOF

cat > "$TMP/misses2/en.cpp" <<'XEOF'
#define A1 1
#define S "x"

#define C1 (1 << 2)
#define F(x) x

#define G1 1
#include <cstddef>

#define J1 1
#undef J1

#define O1 1.5
XEOF
misses2_case 'macro to enum' 'modernize-macro-to-enum' en.cpp <<'XEOF'
1:1 [modernize-macro-to-enum]
1:9 [modernize-macro-to-enum]
4:1 [modernize-macro-to-enum]
4:9 [modernize-macro-to-enum]
XEOF

cat > "$TMP/misses2/cast.cpp" <<'XEOF'
typedef __int128 i128;
typedef unsigned __int128 u128;
void p(u128);
void f(double big) {
  i128 v = (i128)(big * 2.0);
  p((u128)(i128)-3);
}
XEOF
misses2_case 'casts to typedefs' 'google-readability-casting' cast.cpp <<'XEOF'
5:12 [google-readability-casting]
6:5 [google-readability-casting]
6:11 [google-readability-casting]
XEOF

cat > "$TMP/misses2/fold.cpp" <<'XEOF'
typedef __int128 i128;
int id(int);
void g(i128);
void f() {
  g((i128)1 << 64);
  id(3.0);
  id(3.5);
}
XEOF
misses2_case 'folded operands' 'bugprone-signed-bitwise,bugprone-narrowing-conversions' fold.cpp <<'XEOF'
5:5 [bugprone-signed-bitwise]
7:6 [bugprone-narrowing-conversions]
XEOF

# A header's finding does not hide the main file's one at the same place.
mkdir -p "$TMP/samepos"
printf '#pragma once\n\nstatic int in_header() { return 1; }\n' > "$TMP/samepos/h.h"
printf '#include "h.h"\n\nstatic int in_main_() { return 2; }\n' > "$TMP/samepos/m.cpp"
echo "=== same place in a header and the main file ==="
out="$("$BIN" --checks='-*,modernize-use-trailing-return-type' --header-filter='.*' "$TMP/samepos/m.cpp" -- -std=c++17 |
  sed -n 's#^.*/\([^/]*:[0-9]*:[0-9]*\): warning: .*#\1#p' | LC_ALL=C sort)"
assert_eq "same place in two files" "$out" 'h.h:3:12
m.cpp:3:12'
