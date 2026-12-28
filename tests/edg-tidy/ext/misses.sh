# Cases edg-tidy used to miss. Expected lines are clang-tidy 23's.
mkdir -p "$TMP/misses"

misses_case() {
  local label="$1" checks="$2" file="$3" got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$checks" "$TMP/misses/$file" -- -std=c++17 | sed -n "s#^.*/$file:##p" |
    grep ': warning: ' | sed 's/: warning: .*\[/ [/' | LC_ALL=C sort -t: -k1n -k2n)" || true
  assert_eq "misses $label" "$got" "$want"
}

cat > "$TMP/misses/al.cpp" <<'EOF'
void g(int);
void f(int x, char *p) {
  if (x) g(1);
  if (x)
    g(2);
  if (x) g(1); else g(3);
  for (;;) g(
      4);
  int y = (int)1.5;
  g(42);
  unsigned long u = 1ul;
}
struct S { S(int); };
static int a[3];
namespace N {
static void h() {}
}
EOF
misses_case 'alias lists' 'readability-braces-around-statements,google-readability-braces-around-statements,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers,modernize-avoid-c-style-cast,google-readability-casting,google-explicit-constructor,misc-explicit-constructor,cppcoreguidelines-explicit-constructor' al.cpp <<'EOF'
3:9 [readability-braces-around-statements]
4:9 [google-readability-braces-around-statements,readability-braces-around-statements]
6:9 [readability-braces-around-statements]
6:20 [readability-braces-around-statements]
7:11 [google-readability-braces-around-statements,readability-braces-around-statements]
9:11 [google-readability-casting,modernize-avoid-c-style-cast]
9:16 [cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers]
10:5 [cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers]
13:12 [cppcoreguidelines-explicit-constructor,google-explicit-constructor,misc-explicit-constructor]
EOF
misses_case 'alias alone' 'google-readability-braces-around-statements,cppcoreguidelines-avoid-magic-numbers' al.cpp <<'EOF'
4:9 [google-readability-braces-around-statements]
7:11 [google-readability-braces-around-statements]
9:16 [cppcoreguidelines-avoid-magic-numbers]
10:5 [cppcoreguidelines-avoid-magic-numbers]
EOF

cat > "$TMP/misses/br.cpp" <<'EOF'
void g(int);
void f(int x) {
  if (x) g(1); else g(2);
  if (x) g(1);
  else g(2);
  if (x) {
    g(1);
  } else g(2);
  if (x)
    g(1);
  else g(2);
  if (x) g(1); else if (x > 1) g(2); else
    g(3);
  if (x) g(1);
  else if (x > 1) g(2);
  else g(3);
  if (x) g(1);
  else { g(2); }
  if (x) {} else if (x > 1) g(2); else g(3);
  if (x) {
  } else if (x > 1) g(2);
  else g(3);
  if (x)
    g(1);
  else if (x > 2) g(2); else g(3);
  if (x)
    for (;;) g(1);
}
EOF
misses_case 'google braces chains' 'google-readability-braces-around-statements,readability-braces-around-statements' br.cpp <<'EOF'
3:9 [readability-braces-around-statements]
3:20 [readability-braces-around-statements]
4:9 [google-readability-braces-around-statements,readability-braces-around-statements]
5:7 [google-readability-braces-around-statements,readability-braces-around-statements]
8:9 [google-readability-braces-around-statements,readability-braces-around-statements]
9:9 [google-readability-braces-around-statements,readability-braces-around-statements]
11:7 [google-readability-braces-around-statements,readability-braces-around-statements]
12:9 [readability-braces-around-statements]
12:31 [readability-braces-around-statements]
12:42 [google-readability-braces-around-statements,readability-braces-around-statements]
14:9 [google-readability-braces-around-statements,readability-braces-around-statements]
15:18 [google-readability-braces-around-statements,readability-braces-around-statements]
16:7 [google-readability-braces-around-statements,readability-braces-around-statements]
17:9 [google-readability-braces-around-statements,readability-braces-around-statements]
19:28 [google-readability-braces-around-statements,readability-braces-around-statements]
19:39 [google-readability-braces-around-statements,readability-braces-around-statements]
21:20 [google-readability-braces-around-statements,readability-braces-around-statements]
22:7 [google-readability-braces-around-statements,readability-braces-around-statements]
23:9 [google-readability-braces-around-statements,readability-braces-around-statements]
25:18 [google-readability-braces-around-statements,readability-braces-around-statements]
25:29 [google-readability-braces-around-statements,readability-braces-around-statements]
26:9 [google-readability-braces-around-statements,readability-braces-around-statements]
27:13 [readability-braces-around-statements]
EOF

cat > "$TMP/misses/def.cpp" <<'EOF'
struct A { A(const char *, int x = 0); };
A ret1() { return "r"; }
A g_arr[] = {"x", "y"};
void h() {
  A arr[2] = {"f", "g"};
  A *q = new A[2]{"l", "m"};
  A y{"k"};
}
EOF
misses_case 'default arguments' 'fuchsia-default-arguments-calls' def.cpp <<'EOF'
2:19 [fuchsia-default-arguments-calls]
3:14 [fuchsia-default-arguments-calls]
3:19 [fuchsia-default-arguments-calls]
5:15 [fuchsia-default-arguments-calls]
5:20 [fuchsia-default-arguments-calls]
6:19 [fuchsia-default-arguments-calls]
6:24 [fuchsia-default-arguments-calls]
7:5 [fuchsia-default-arguments-calls]
EOF

cat > "$TMP/misses/callee.cpp" <<'EOF'
struct It { int operator*() const; It &operator++(); bool operator!=(const It &) const; };
struct R { It begin() const; It end() const; };
struct F { int operator()(int) const; static int s(); F operator-() const; };
void f(R r, F fn, int y) {
  auto cap = [&](int a) { return a + y; };
  cap(1);
  for (int x : r) {}
  fn(1);
  F::s();
  fn.s();
  -fn;
  F copy = fn;
  copy = fn;
}
EOF
misses_case 'callee namespace' 'llvmlibc-callee-namespace' callee.cpp <<'EOF'
6:6 [llvmlibc-callee-namespace]
7:14 [llvmlibc-callee-namespace]
7:14 [llvmlibc-callee-namespace]
7:14 [llvmlibc-callee-namespace]
8:5 [llvmlibc-callee-namespace]
9:3 [llvmlibc-callee-namespace]
11:3 [llvmlibc-callee-namespace]
13:8 [llvmlibc-callee-namespace]
EOF

cat > "$TMP/misses/bool.cpp" <<'EOF'
#define CHECK(x) if (x) {}
struct S { int *p; unsigned n : 1; explicit operator bool() const; };
template <class T> void tm(T t) { if (t) {} }
void take(bool);
void f(int i, char *s, double d, S o, bool b, bool c) {
  if (i) {}
  if (!i) {}
  if (s && i) {}
  bool x = d;
  take(*s);
  if (o.p) {}
  if (o.n) {}
  if (o) {}
  int y = b;
  y = b + c;
  y += b;
  if (b == c) {}
  b |= c;
  tm(i);
  CHECK(i)
  auto l = [](int k) -> bool { return k && k == 1; };
}
EOF
misses_case 'implicit bool' 'readability-implicit-bool-conversion' bool.cpp <<'EOF'
6:7 [readability-implicit-bool-conversion]
7:8 [readability-implicit-bool-conversion]
8:7 [readability-implicit-bool-conversion]
8:12 [readability-implicit-bool-conversion]
9:12 [readability-implicit-bool-conversion]
10:8 [readability-implicit-bool-conversion]
11:7 [readability-implicit-bool-conversion]
14:11 [readability-implicit-bool-conversion]
15:7 [readability-implicit-bool-conversion]
15:11 [readability-implicit-bool-conversion]
16:8 [readability-implicit-bool-conversion]
EOF

cat > "$TMP/misses/arr.cpp" <<'EOF'
#include <cstddef>
static const char *k[] = {"a"};
char tmpl[] = "/tmp/x";
struct S { int m[3]; static const unsigned long n[2]; };
void f(int p[3], char *argv[]) {
  int a[2][3];
  static const struct { int a; } u[] = {{1}};
  unsigned char b[4], c, d[5];
  const int *const q[] = {nullptr};
  S s[2];
  using A = int[3];
  typedef char T[8];
  auto x = new int[3];
  extern int e[];
}
int main(int argc, char *argv[]) { return 0; }
int g[3];
EOF
misses_case 'c arrays' 'modernize-avoid-c-arrays' arr.cpp <<'EOF'
2:14 [modernize-avoid-c-arrays]
3:1 [modernize-avoid-c-arrays]
4:12 [modernize-avoid-c-arrays]
4:35 [modernize-avoid-c-arrays]
5:8 [modernize-avoid-c-arrays]
5:18 [modernize-avoid-c-arrays]
6:3 [modernize-avoid-c-arrays]
7:16 [modernize-avoid-c-arrays]
8:3 [modernize-avoid-c-arrays]
9:9 [modernize-avoid-c-arrays]
10:3 [modernize-avoid-c-arrays]
11:13 [modernize-avoid-c-arrays]
12:11 [modernize-avoid-c-arrays]
14:10 [modernize-avoid-c-arrays]
17:1 [modernize-avoid-c-arrays]
EOF

cat > "$TMP/misses/dm.cpp" <<'EOF'
bool g(int); struct S { bool a; bool f() const; int n; };
#define M(x) (x)
bool f(bool a, bool b, int x, int y, S s, int *p) {
  bool r;
  r = !(a && b);
  r = !(g(x) && g(y));
  r = !(x == 1 && b);
  r = !(a || y < 2);
  r = !(!a && b);
  r = !(a && !g(y));
  r = !(x && b);
  r = !(p && b);
  r = !(s.a && s.f());
  r = !(x + 1 && b);
  r = !(a && b && x == 1);
  r = !(a && b && y);
  r = !(x > 0 && (a || b));
  r = !((x > 0 && a) || b);
  r = !(x & 1 && b);
  r = !(x == 1);
  r = !(s.n && a);
  return !(x != y || a);
}
EOF
misses_case 'de morgan' 'readability-simplify-boolean-expr' dm.cpp <<'EOF'
7:7 [readability-simplify-boolean-expr]
8:7 [readability-simplify-boolean-expr]
9:7 [readability-simplify-boolean-expr]
10:7 [readability-simplify-boolean-expr]
15:7 [readability-simplify-boolean-expr]
17:7 [readability-simplify-boolean-expr]
18:7 [readability-simplify-boolean-expr]
22:10 [readability-simplify-boolean-expr]
EOF

cat > "$TMP/misses/bc.cpp" <<'EOF'
void g(int); 
void f(int x) {
  if (x == 1) {
    g(1);
  } else if (x == 2) {
    g(2);
  } else if (x == 3) g(1);
  else if (x == 4) { g(2); }
  else { g(3); }
  if (x) g(1); else if (x > 2) g(1); else g(1);
}
EOF
misses_case 'branch chain' 'bugprone-branch-clone' bc.cpp <<'EOF'
3:15 [bugprone-branch-clone]
5:22 [bugprone-branch-clone]
10:10 [bugprone-branch-clone]
EOF

cat > "$TMP/misses/iso.cpp" <<'EOF'
#include <cstddef>
namespace n {
static std::size_t f() { std::size_t c = 0, d = 1; return c + d; }
}
namespace { static void g() {} }
EOF
misses_case 'isolate and static' 'readability-isolate-declaration,misc-use-anonymous-namespace' iso.cpp <<'EOF'
3:20 [misc-use-anonymous-namespace]
3:26 [readability-isolate-declaration]
EOF

cat > "$TMP/misses/libc.cpp" <<'EOF'
#define LIBC_NAMESPACE_DECL [[gnu::visibility("hidden")]] LIBC_NAMESPACE
#define LIBC_NAMESPACE __llvm_libc_20
namespace LIBC_NAMESPACE_DECL {
namespace internal { void g(); }
struct S { static void s(); }; void u() { S::s(); internal::g(); }
}
EOF
misses_case 'callee in the namespace' 'llvmlibc-callee-namespace' libc.cpp <<'EOF'
EOF
