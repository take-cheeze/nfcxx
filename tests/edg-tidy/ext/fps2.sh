# False positives that only edg-tidy reported (expected values: clang-tidy 23).
MN=readability-magic-numbers
mkdir -p "$TMP/fps2"
echo '#define HDR(c) use(c)' > "$TMP/fps2/h.h"
cat > "$TMP/fps2/magic.cpp" <<'EOT'
#include "h.h"
#define CHECK(c) do { if (!(c)) use(1); } while (0)
#define N 42
int use(int);
struct V { int *begin(); int *end(); V(double, int); };
void f(int *p) {
  CHECK(use(46) == 0);
  CHECK(use(0) == 9.5);
  HDR(47);
  use(N);
  for (int x : V(52.5, 57)) use(x + 51);
  for (int i = 55; i < 56; ++i) {}
}
struct Bits { unsigned lo : 3, hi : 5; };
const double lows[] = {7.0}, highs[] = {8.0};
EOT
FPS2="$($BIN --checks="-*,$MN" "$TMP/fps2/magic.cpp" -- -std=c++17 2>&1)"
for want in 8:19:9.5 11:37:51 12:16:55 12:24:56; do
  assert_contains "magic $want" "$FPS2" "magic.cpp:${want%:*}: warning: ${want##*:} is a magic number"
done
assert_eq "magic count" "$(grep -c 'is a magic number' <<<"$FPS2")" 4

# Only a macro of literals is a constant; one using # or __attribute__ is left alone.
cat > "$TMP/fps2/macros.cpp" <<'EOT'
#define SUM (1 + 2)
#define PTR ((void *)0)
#define SPEC static
#define ONE 1
#define GUARD
#define STR(x) #x
#define ALIGN(n) __attribute__((aligned(n)))
#define NOP()
#define V(...) f(__VA_ARGS__)
#define F(x) (x)
#define K() 1
EOT
FPS2="$($BIN --checks='-*,cppcoreguidelines-macro-usage' "$TMP/fps2/macros.cpp" -- -std=c++17 2>&1)"
assert_contains "constant" "$FPS2" "macros.cpp:4:9: warning: macro 'ONE' used to declare a constant"
assert_contains "variadic" "$FPS2" "macros.cpp:9:9: warning: variadic macro 'V' used"
assert_contains "function" "$FPS2" "macros.cpp:10:9: warning: function-like macro 'F' used"
assert_contains "call constant" "$FPS2" "macros.cpp:11:9: warning: macro 'K' used to declare a constant"
assert_eq "macro count" "$(grep -c 'macro-usage\]' <<<"$FPS2")" 4

# What is written in a macro's argument is reported there, not at the macro.
cat > "$TMP/fps2/args.cpp" <<'EOT'
#define CHECK(c) do { if (!(c)) g(0); } while (0)
void g(int);
int id(int);
void f() {
  CHECK(id(1) == 1);
}
EOT
FPS2="$($BIN --checks='-*,llvmlibc-callee-namespace' "$TMP/fps2/args.cpp" -- -std=c++17 2>&1)"
assert_contains "argument column" "$FPS2" "args.cpp:5:9: warning: 'id' must resolve"
assert_contains "body column" "$FPS2" "args.cpp:5:3: warning: 'g' must resolve"

# Without -fopenmp there are no OpenMP directives.
printf 'void f() {\n#pragma omp parallel\n  {}\n}\n' > "$TMP/fps2/omp.c"
assert_not_contains "no -fopenmp" "$($BIN --checks='-*,openmp-use-default-none' "$TMP/fps2/omp.c" -- 2>&1)" "OpenMP"
assert_contains "-fopenmp" "$($BIN --checks='-*,openmp-use-default-none' "$TMP/fps2/omp.c" -- -fopenmp 2>&1)" "omp.c:2:1: warning"

# A variadic function is reported where it is defined, unless it has C linkage.
cat > "$TMP/fps2/variadic.cpp" <<'EOT'
extern "C" int printf(const char *, ...);
int decl(int, ...);
int def(int n, ...) { return n; }
extern "C" int c_def(int n, ...) { return n; }
extern "C" { int c_block(int n, ...) { return n; } }
extern "C" { static int internal(int n, ...) { return n; } }
EOT
FPS2="$($BIN --checks='-*,modernize-avoid-variadic-functions' "$TMP/fps2/variadic.cpp" -- -std=c++17 2>&1)"
assert_contains "definition" "$FPS2" "variadic.cpp:3:5: warning"
assert_contains "static in extern C" "$FPS2" "variadic.cpp:6:25: warning"
assert_eq "variadic count" "$(grep -c 'variadic-functions\]' <<<"$FPS2")" 2

# No C-style cast is reported inside a linkage specification.
cat > "$TMP/fps2/casts.cpp" <<'EOT'
extern "C" long a(int x) { return (long)x; }
extern "C" { long g = (long)3.5; struct S { long m(int x) { return (long)x; } }; }
extern "C++" { long i(int x) { return (long)x; } }
long f(int x) { return (long)x; }
EOT
FPS2="$($BIN --checks='-*,modernize-avoid-c-style-cast' "$TMP/fps2/casts.cpp" -- -std=c++17 2>&1)"
assert_contains "cast outside" "$FPS2" "casts.cpp:4:24: warning"
assert_eq "cast count" "$(grep -c 'c-style-cast\]' <<<"$FPS2")" 1

# A parenthesized operand is reported at its parenthesis.
printf 'int f(int a, int b) { return (a < b) + 2; }\n' > "$TMP/fps2/paren.cpp"
assert_contains "paren column" "$($BIN --checks='-*,readability-implicit-bool-conversion' "$TMP/fps2/paren.cpp" -- -std=c++17 2>&1)" "paren.cpp:1:30: warning"
