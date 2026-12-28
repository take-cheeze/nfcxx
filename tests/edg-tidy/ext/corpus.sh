# Cases met in tests/**/*.cpp; the expected lines are clang-tidy 23's.
# corpus_expect <label> <checks> <file> <expected> [flags]: the whole output.
corpus_expect() {
  local label="$1" checks="$2" file="$3" expected="$4" out
  shift 4
  out="$("$BIN" --semantic --checks="-*,$checks" "$file" -- -std=c++17 "$@" 2>&1 |
    grep -E ':[0-9]+:[0-9]+: (warning|error):' | sed 's/^[^:]*://')" || true
  assert_eq "$label" "$out" "$expected"
}

echo "=== corpus: const correctness ==="
cat > "$TMP/corpus_const.cpp" <<'EOF'
struct S { int x; int get() const { return x; } void set(int v) { x = v; } };
struct A { int a; int *b; };
struct D { int a; D(); D(const D &); };
void take(int *);
void takec(const int *);
void vp(const void *);
void val(int);
void locals(int n) {
  int v[5] = {1, 2, 3, 4, 5};
  val(v[0]);
  char d[8] = {'4', 0};
  takec(&n);
  const char *s = d;
  val(*s);
  A o1{1, nullptr}, o2{2, &o1.a};
  val(o2.a);
  int m = 1, k = 2;
  m = n;
  val(m + k);
  static int t = 4;
  takec(&t);
  int w = 4;
  vp(&w);
}
void pointees(int n) {
  int *p = &n;
  val(*p);
  int *q = new int(n);
  delete q;
  int *r = &n;
  *r = 1;
  int *s = &n;
  take(s);
  int *t = &n;
  takec(t);
  int *u = &n;
  int *u2 = u;
  val(*u2);
  int *x = &n;
  x++;
  val(*x);
  int *y = nullptr;
  val(y != nullptr);
  int *z;
  z = &n;
  val(*z);
  S so{1};
  S *sp = &so;
  val(sp->get());
  S *sp2 = &so;
  sp2->set(1);
  auto *ap = &n;
  val(*ap);
  auto au = &n;
  val(*au);
}
static int p1(int *p, int i) { return p[i]; }
static int p2(int &a, int &b) { return a + b; }
static int p3(int a, int b) { return a + b; }
static void p4(int &a) { a = 1; }
static int p5(int *const __restrict__ tile, int i) { return tile[i]; }
static int p6(S &s) { return s.get(); }
static void p7(S &s) { s.set(1); }
static const int &p8(int &a) { return a; }
static void p9(int &&a) { val(a); }
static int p10(int a[], int b[3]) { return a[0] + b[0]; }
struct W { int m(int &r) { return r; } W(int i) { int *p = new int(i); delete p; } };
template <class T> int tp(int &t, T) { return t; }
int unused_ref(int &a) { return 0; }
D ret() { D d; return d; }
int main(int argc, char **argv) { return argv[0][0]; }
EOF
corpus_expect "corpus const correctness" 'misc-const-correctness' "$TMP/corpus_const.cpp" "$(cat <<'EOF'
9:3: warning: variable 'v' of type 'int[5]' can be declared 'const' [misc-const-correctness]
20:3: warning: variable 't' of type 'int' can be declared 'const' [misc-const-correctness]
26:3: warning: pointee of variable 'p' of type 'int *' can be declared 'const' [misc-const-correctness]
28:3: warning: pointee of variable 'q' of type 'int *' can be declared 'const' [misc-const-correctness]
34:3: warning: pointee of variable 't' of type 'int *' can be declared 'const' [misc-const-correctness]
37:3: warning: pointee of variable 'u2' of type 'int *' can be declared 'const' [misc-const-correctness]
39:3: warning: pointee of variable 'x' of type 'int *' can be declared 'const' [misc-const-correctness]
42:3: warning: pointee of variable 'y' of type 'int *' can be declared 'const' [misc-const-correctness]
48:3: warning: pointee of variable 'sp' of type 'S *' can be declared 'const' [misc-const-correctness]
52:3: warning: pointee of variable 'ap' of type 'int *' can be declared 'const' [misc-const-correctness]
57:15: warning: pointee of variable 'p' of type 'int *' can be declared 'const' [misc-const-correctness]
58:15: warning: variable 'a' of type 'int &' can be declared 'const' [misc-const-correctness]
58:23: warning: variable 'b' of type 'int &' can be declared 'const' [misc-const-correctness]
61:15: warning: pointee of variable 'tile' of type 'int *const __restrict' can be declared 'const' [misc-const-correctness]
62:15: warning: variable 's' of type 'S &' can be declared 'const' [misc-const-correctness]
64:22: warning: variable 'a' of type 'int &' can be declared 'const' [misc-const-correctness]
67:51: warning: pointee of variable 'p' of type 'int *' can be declared 'const' [misc-const-correctness]
69:16: warning: variable 'a' of type 'int &' can be declared 'const' [misc-const-correctness]
70:11: warning: variable 'd' of type 'D' can be declared 'const' [misc-const-correctness]
71:20: warning: pointee of variable 'argv' of type 'char **' can be declared 'const' [misc-const-correctness]
EOF
)"

echo "=== corpus: named parameters ==="
cat > "$TMP/corpus_np.cpp" <<'EOF'
void d1(int);
void d2(int) {}
template <class T> T d3(T);
void d4(int) { }
void d5(const char *, int &, int []) {}
void d6(int (*)(int), int (&)[3]) {}
void d7(void (*cb)(int)) {}
struct E {}; bool operator==(E, E) { return false; }
struct F { F &operator()(int) { return *this; } F &operator++(int) { return *this; } void m(int) const {} F(const F &) {} F(int, int) {} virtual void v(int) {} };
struct B { virtual void v(int x) {} };
struct D : B { void v(int) override {} };
template <class... T> int pick(T...) { return 0; }
void d8(int, ...) {}
void d9(void) {}
auto l = [](int) { return 0; };
int main(int argc, char **) { return 0; }
void operator delete(void *p, unsigned long) noexcept {}
void d10(int /*unused*/) {}
void d11(int = 0) {}
struct G { G() = default; G(const G &) = default; G &operator=(const G &) = delete; void h(int) = delete; };
void d12(decltype(nullptr)) {}
void d13(unsigned long int) {}
template <class T> void d14(T *) {}
void d15(int) try { } catch (int) { }
struct H { static void s(H *) {} };
void d16(int (*fp)(int, int)) {}
void (*d17(int))(int) { return nullptr; }
void d18(const int *const) {}
void d19(int &&) {}
struct X : B { X(int) : B() {} [[deprecated("x")]] int old() { return 1; } void operator delete[](void *p, unsigned long) noexcept {} };
EOF
corpus_expect "corpus named parameters" 'readability-named-parameter' "$TMP/corpus_np.cpp" "$(cat <<'EOF'
2:12: warning: all parameters should be named in a function [readability-named-parameter]
4:12: warning: all parameters should be named in a function [readability-named-parameter]
5:21: warning: all parameters should be named in a function [readability-named-parameter]
6:15: warning: all parameters should be named in a function [readability-named-parameter]
8:31: warning: all parameters should be named in a function [readability-named-parameter]
9:29: warning: all parameters should be named in a function [readability-named-parameter]
9:96: warning: all parameters should be named in a function [readability-named-parameter]
9:118: warning: all parameters should be named in a function [readability-named-parameter]
9:128: warning: all parameters should be named in a function [readability-named-parameter]
9:156: warning: all parameters should be named in a function [readability-named-parameter]
11:26: warning: all parameters should be named in a function [readability-named-parameter]
12:36: warning: all parameters should be named in a function [readability-named-parameter]
13:12: warning: all parameters should be named in a function [readability-named-parameter]
16:27: warning: all parameters should be named in a function [readability-named-parameter]
17:44: warning: all parameters should be named in a function [readability-named-parameter]
19:14: warning: all parameters should be named in a function [readability-named-parameter]
22:27: warning: all parameters should be named in a function [readability-named-parameter]
23:32: warning: all parameters should be named in a function [readability-named-parameter]
24:13: warning: all parameters should be named in a function [readability-named-parameter]
25:29: warning: all parameters should be named in a function [readability-named-parameter]
27:15: warning: all parameters should be named in a function [readability-named-parameter]
28:26: warning: all parameters should be named in a function [readability-named-parameter]
29:16: warning: all parameters should be named in a function [readability-named-parameter]
30:21: warning: all parameters should be named in a function [readability-named-parameter]
30:121: warning: all parameters should be named in a function [readability-named-parameter]
EOF
)"

echo "=== corpus: redundant function pointer dereference ==="
cat > "$TMP/corpus_63.cpp" <<'EOF'

EOF
corpus_expect "corpus redundant function pointer dereference" 'readability-redundant-function-ptr-dereference' "$TMP/corpus_63.cpp" "$(cat <<'EOF'

EOF
)"

echo "=== corpus: redundant function pointer dereference ==="
cat > "$TMP/corpus_fptr.cpp" <<'EOF'
int g(int x) { return x; }
void h(int (*fp)(int), int (**pp)(int), int (&r)(int)) {
  (*fp)(1);
  (**fp)(2);
  (***fp)(3);
  (**pp)(4);
  (***pp)(4);
  (*g)(5);
  (**g)(6);
  (*r)(1);
  int (*b)(int) = **fp;
  (fp)(1);
  (*&g)(1);
}
struct S { void (*f)(); };
void k(S s, S *p) { (*s.f)(); (**p->f)(); (*(s.f))(); }
void (*arr[3])();
void l() { (*arr[0])(); (**arr)(); }
EOF
corpus_expect "corpus redundant function pointer dereference" 'readability-redundant-function-ptr-dereference' "$TMP/corpus_fptr.cpp" "$(cat <<'EOF'
4:4: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
5:4: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
5:5: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
7:4: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
8:4: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
9:4: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
9:5: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
10:4: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
11:19: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
16:32: warning: redundant repeated dereference of function pointer [readability-redundant-function-ptr-dereference]
EOF
)"

echo "=== corpus: identifier length ==="
cat > "$TMP/corpus_idlen.cpp" <<'EOF'
#include <string>
#include <vector>
#include <utility>
struct P { int a, b; };
struct S { static int q; static const int cs = 1; int mm; };
int S::q = 0;
static int gg = 0;
int h;
const int *gp = nullptr;
namespace ns { int nn; }
void f(int ab, int n) {
  static int k = 1;
  static int trace[64], nt;
  static const int cst = 2;
  int aaa = 0, bb = 1;
  try { } catch (int x) { }
  try { } catch (double dd) { }
  try { } catch (const std::string &t) { }
  try { } catch (int e) { } catch (...) { }
  auto [x, y] = P{1, 2};
  auto &&[qq, rr] = P{1, 2};
  for (auto [u, v] : std::vector<P>{}) {}
  for (int i = 0, m = 0; i < 1; ++i) {}
  int arr[2] = {1, 2}; for (int zz : arr) {}
  if (int w = ab; w) {}
  if (int *zq = nullptr) {}
  auto l = [cc = 1](int d) { int yy = 0; return cc + d; };
  extern int ex;
  typedef int (*fn)();
  using T = int;
}
struct Q { void m(int a, int b); Q(int c) : d(c) {} int d; };
void Q::m(int aa, int) {}
void proto(int pp);
typedef void (*F)(int zz);
template <class T> void tf(T tt) { T vv = tt; }
EOF
corpus_expect "corpus identifier length" 'readability-identifier-length' "$TMP/corpus_idlen.cpp" "$(cat <<'EOF'
5:23: warning: variable name 'q' is too short, expected at least 3 characters [readability-identifier-length]
5:43: warning: variable name 'cs' is too short, expected at least 3 characters [readability-identifier-length]
6:8: warning: variable name 'q' is too short, expected at least 3 characters [readability-identifier-length]
7:12: warning: variable name 'gg' is too short, expected at least 3 characters [readability-identifier-length]
8:5: warning: variable name 'h' is too short, expected at least 3 characters [readability-identifier-length]
9:12: warning: variable name 'gp' is too short, expected at least 3 characters [readability-identifier-length]
10:20: warning: variable name 'nn' is too short, expected at least 3 characters [readability-identifier-length]
11:12: warning: parameter name 'ab' is too short, expected at least 3 characters [readability-identifier-length]
12:14: warning: variable name 'k' is too short, expected at least 3 characters [readability-identifier-length]
13:25: warning: variable name 'nt' is too short, expected at least 3 characters [readability-identifier-length]
15:16: warning: variable name 'bb' is too short, expected at least 3 characters [readability-identifier-length]
16:22: warning: exception variable name 'x' is too short, expected at least 2 characters [readability-identifier-length]
18:37: warning: exception variable name 't' is too short, expected at least 2 characters [readability-identifier-length]
20:9: warning: binding variable name 'x' is too short, expected at least 2 characters [readability-identifier-length]
20:12: warning: binding variable name 'y' is too short, expected at least 2 characters [readability-identifier-length]
22:14: warning: binding variable name 'u' is too short, expected at least 2 characters [readability-identifier-length]
22:17: warning: binding variable name 'v' is too short, expected at least 2 characters [readability-identifier-length]
23:19: warning: loop variable name 'm' is too short, expected at least 2 characters [readability-identifier-length]
24:33: warning: variable name 'zz' is too short, expected at least 3 characters [readability-identifier-length]
25:11: warning: variable name 'w' is too short, expected at least 3 characters [readability-identifier-length]
26:12: warning: variable name 'zq' is too short, expected at least 3 characters [readability-identifier-length]
27:8: warning: variable name 'l' is too short, expected at least 3 characters [readability-identifier-length]
27:13: warning: variable name 'cc' is too short, expected at least 3 characters [readability-identifier-length]
27:25: warning: parameter name 'd' is too short, expected at least 3 characters [readability-identifier-length]
27:34: warning: variable name 'yy' is too short, expected at least 3 characters [readability-identifier-length]
28:14: warning: variable name 'ex' is too short, expected at least 3 characters [readability-identifier-length]
32:23: warning: parameter name 'a' is too short, expected at least 3 characters [readability-identifier-length]
32:30: warning: parameter name 'b' is too short, expected at least 3 characters [readability-identifier-length]
32:40: warning: parameter name 'c' is too short, expected at least 3 characters [readability-identifier-length]
33:15: warning: parameter name 'aa' is too short, expected at least 3 characters [readability-identifier-length]
34:16: warning: parameter name 'pp' is too short, expected at least 3 characters [readability-identifier-length]
35:23: warning: parameter name 'zz' is too short, expected at least 3 characters [readability-identifier-length]
36:30: warning: parameter name 'tt' is too short, expected at least 3 characters [readability-identifier-length]
36:38: warning: variable name 'vv' is too short, expected at least 3 characters [readability-identifier-length]
EOF
)" -std=c++20

echo "=== corpus: struct alignment ==="
cat > "$TMP/corpus_align.cpp" <<'EOF'
struct Em {};
struct V { virtual void f() {} };
struct B { int a; };
struct D : B {};
struct D2 : B { int b; };
struct C : V { char c; };
class K { virtual void f() {} };
union U { int a; };
template <class T> struct Tm { virtual ~Tm() {} };
Tm<int> ti;
template <int N> struct Tn { int x; char y; };
struct alignas(16) Al { char c; };
EOF
corpus_expect "corpus struct alignment" 'altera-struct-pack-align' "$TMP/corpus_align.cpp" "$(cat <<'EOF'
2:8: warning: accessing fields in struct 'V' is inefficient due to padding; only needs 1 bytes but is using 8 bytes [altera-struct-pack-align]
2:8: warning: accessing fields in struct 'V' is inefficient due to poor alignment; currently aligned to 8 bytes, but recommended alignment is 1 bytes [altera-struct-pack-align]
4:8: warning: accessing fields in struct 'D' is inefficient due to padding; only needs 1 bytes but is using 4 bytes [altera-struct-pack-align]
4:8: warning: accessing fields in struct 'D' is inefficient due to poor alignment; currently aligned to 4 bytes, but recommended alignment is 1 bytes [altera-struct-pack-align]
5:8: warning: accessing fields in struct 'D2' is inefficient due to padding; only needs 4 bytes but is using 8 bytes [altera-struct-pack-align]
6:8: warning: accessing fields in struct 'C' is inefficient due to padding; only needs 1 bytes but is using 16 bytes [altera-struct-pack-align]
6:8: warning: accessing fields in struct 'C' is inefficient due to poor alignment; currently aligned to 8 bytes, but recommended alignment is 1 bytes [altera-struct-pack-align]
9:27: warning: accessing fields in struct 'Tm<int>' is inefficient due to padding; only needs 1 bytes but is using 8 bytes [altera-struct-pack-align]
9:27: warning: accessing fields in struct 'Tm<int>' is inefficient due to poor alignment; currently aligned to 8 bytes, but recommended alignment is 1 bytes [altera-struct-pack-align]
12:20: warning: accessing fields in struct 'Al' is inefficient due to padding; only needs 1 bytes but is using 16 bytes [altera-struct-pack-align]
12:20: warning: accessing fields in struct 'Al' is inefficient due to poor alignment; currently aligned to 16 bytes, but recommended alignment is 1 bytes [altera-struct-pack-align]
EOF
)"

echo "=== corpus: C-style cast kinds ==="
cat > "$TMP/corpus_cast.cpp" <<'EOF'
struct B { virtual ~B() {} }; struct D : B {}; struct X {};
typedef long L;
void f(void *v, const char *cc, B *b, D *d, int i, double dd, const int *ci, char *c, X *x) {
  int *a1 = (int *)v;
  char *a2 = (char *)cc;
  D *a3 = (D *)b;
  B *a4 = (B *)d;
  int a5 = (int)dd;
  L a6 = (L)i;
  int *a7 = (int *)ci;
  const char *a8 = (const char *)c;
  X *a9 = (X *)b;
  long a10 = (long)v;
  int *a11 = (int *)i;
  void *a12 = (void *)d;
  (void)i;
  B &r = (B &)*d; D &r2 = (D &)*b;
  int a13 = int(dd);
  auto a14 = (unsigned char *)c;
  char *a15 = (char *)c;
  void (*fp)() = (void (*)())v;
}
struct P { int x; };
template <class T> T *tf(void *p) { return (T *)p; }
void g(void *p) { tf<int>(p); }
typedef int (*cmp_fn)(const int *);
int nx(const int *) noexcept;
cmp_fn pick = (cmp_fn)nx;
void g2(const int **pp) { int **a = (int **)pp; const int *k = (const int *)pp; }
EOF
corpus_expect "corpus C-style cast kinds" 'cppcoreguidelines-pro-type-cstyle-cast' "$TMP/corpus_cast.cpp" "$(cat <<'EOF'
4:13: warning: do not use C-style cast to convert between unrelated types [cppcoreguidelines-pro-type-cstyle-cast]
5:14: warning: do not use C-style cast to cast away constness [cppcoreguidelines-pro-type-cstyle-cast]
6:11: warning: do not use C-style cast to downcast from a base to a derived class; use dynamic_cast instead [cppcoreguidelines-pro-type-cstyle-cast]
10:13: warning: do not use C-style cast to cast away constness [cppcoreguidelines-pro-type-cstyle-cast]
12:11: warning: do not use C-style cast to convert between unrelated types [cppcoreguidelines-pro-type-cstyle-cast]
13:14: warning: do not use C-style cast to convert between unrelated types [cppcoreguidelines-pro-type-cstyle-cast]
14:14: warning: do not use C-style cast to convert between unrelated types [cppcoreguidelines-pro-type-cstyle-cast]
17:27: warning: do not use C-style cast to downcast from a base to a derived class; use dynamic_cast instead [cppcoreguidelines-pro-type-cstyle-cast]
19:14: warning: do not use C-style cast to convert between unrelated types [cppcoreguidelines-pro-type-cstyle-cast]
21:18: warning: do not use C-style cast to convert between unrelated types [cppcoreguidelines-pro-type-cstyle-cast]
29:37: warning: do not use C-style cast to cast away constness [cppcoreguidelines-pro-type-cstyle-cast]
29:64: warning: do not use C-style cast to convert between unrelated types [cppcoreguidelines-pro-type-cstyle-cast]
EOF
)"

echo "=== corpus: discarded values, cert-err33-c ==="
cat > "$TMP/corpus_dropped.cpp" <<'EOF'
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <vector>
#include <string>
#include <algorithm>
#include <memory>
#include <system_error>
void h(int);
std::error_code ec();
[[nodiscard]] int nd();
void f(FILE *fp, char *b, std::vector<int> &v, std::unique_ptr<int> &u, int c) {
  std::fprintf(stderr, "x");
  fprintf(stderr, "x");
  snprintf(b, 4, "x");
  printf("x");
  std::printf("x");
  if (c) fclose(fp);
  if (c) c++; else fclose(fp);
  while (c--) fflush(fp);
  for (fflush(fp); c > 0; fflush(fp)) fflush(fp);
  switch (c) { case 1: fclose(fp); break; default: fclose(fp); }
  (void)fclose(fp);
  static_cast<void>(fclose(fp));
  fclose(fp), c++;
  std::signal(SIGINT, h);
  fread(b, 1, 4, stdin);
  std::strcmp(b, b);
  strlen(b);
  memchr(b, 0, 4);
  malloc(1);
  v.empty();
  std::find(v.begin(), v.end(), 1);
  std::remove(v.begin(), v.end(), 1);
  std::remove("f");
  remove("f");
  u.release();
  ec();
  nd();
  (void)v.empty();
  (void)nd();
  std::string s; s.empty();
  strchr(b, 'a');
}
EOF
corpus_expect "corpus discarded values, cert-err33-c" 'cert-err33-c' "$TMP/corpus_dropped.cpp" "$(cat <<'EOF'
14:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
15:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
16:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
19:10: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
20:20: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
21:15: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
22:8: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
22:27: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
22:39: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
23:24: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
23:52: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
27:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
28:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
31:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
32:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
36:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
37:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
44:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
EOF
)"

echo "=== corpus: discarded values, unused-return-value ==="
cat > "$TMP/corpus_unused.cpp" <<'EOF'
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <vector>
#include <string>
#include <algorithm>
#include <memory>
#include <system_error>
void h(int);
std::error_code ec();
[[nodiscard]] int nd();
void f(FILE *fp, char *b, std::vector<int> &v, std::unique_ptr<int> &u, int c) {
  std::fprintf(stderr, "x");
  fprintf(stderr, "x");
  snprintf(b, 4, "x");
  printf("x");
  std::printf("x");
  if (c) fclose(fp);
  if (c) c++; else fclose(fp);
  while (c--) fflush(fp);
  for (fflush(fp); c > 0; fflush(fp)) fflush(fp);
  switch (c) { case 1: fclose(fp); break; default: fclose(fp); }
  (void)fclose(fp);
  static_cast<void>(fclose(fp));
  fclose(fp), c++;
  std::signal(SIGINT, h);
  fread(b, 1, 4, stdin);
  std::strcmp(b, b);
  strlen(b);
  memchr(b, 0, 4);
  malloc(1);
  v.empty();
  std::find(v.begin(), v.end(), 1);
  std::remove(v.begin(), v.end(), 1);
  std::remove("f");
  remove("f");
  u.release();
  ec();
  nd();
  (void)v.empty();
  (void)nd();
  std::string s; s.empty();
  strchr(b, 'a');
}
EOF
corpus_expect "corpus discarded values, unused-return-value" 'bugprone-unused-return-value' "$TMP/corpus_unused.cpp" "$(cat <<'EOF'
29:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
31:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
33:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
34:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
35:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
38:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
39:3: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
41:9: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
43:18: warning: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
EOF
)"

echo "=== corpus: libc callee namespace ==="
cat > "$TMP/corpus_callee.cpp" <<'EOF'
#include <cstdio>
#include <cmath>
#include <cstring>
#include <cstdlib>
void f(double y, float g, int i, const char *s) {
  puts("a");
  std::puts("a");
  printf("a");
  std::printf("a");
  putchar('a');
  std::sqrt(y);
  std::sqrt(g);
  sqrt(y);
  std::pow(y, 2.0f);
  std::fmin(y, 1.0f);
  std::strstr(s, s);
  strstr(s, s);
  strlen(s);
  std::abs(i);
  memcpy(0, 0, 0);
  exit(1);
}
int run(int x) { return x; }
struct S { void m() {} };
void g() {
  int (*q)(int) = run;
  auto mp = &S::m;
}
EOF
corpus_expect "corpus libc callee namespace" 'llvmlibc-callee-namespace' "$TMP/corpus_callee.cpp" "$(cat <<'EOF'
6:3: warning: 'puts' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
7:3: warning: 'puts' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
10:3: warning: 'putchar' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
12:3: warning: 'sqrt' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
14:3: warning: 'pow<double, float>' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
15:3: warning: 'fmin<double, float>' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
16:3: warning: 'strstr' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
17:3: warning: 'strstr' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
26:19: warning: 'run' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
27:14: warning: 'm' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
EOF
)"

echo "=== corpus: narrowing conversions ==="
cat > "$TMP/corpus_narrow.cpp" <<'EOF'
typedef unsigned long sz_t;
enum E1 { A, B };
void use(int, float, double, unsigned, short, bool, char);
void f(int i, unsigned u, long l, unsigned long ul, short s, char c, signed char sc, unsigned short us, float x, double d, long double ld, bool b, E1 e, long long ll) {
  int i1 = u; int i2 = l; int i3 = ul; int i4 = s; int i5 = us; int i6 = ll;
  short s1 = us; short s2 = i; char c1 = i; signed char c2 = c; char c3 = sc; long l1 = u; long l2 = ul; long long l3 = ul;
  unsigned u1 = i; unsigned u2 = l;
  float f1 = i; float f2 = s; float f3 = c; float f4 = us; float f5 = u; float f6 = d; float f7 = ld;
  double d1 = i; double d2 = l; double d3 = ul; double d4 = ld; double d5 = ll;
  long double ld1 = ll;
  int i7 = x; int i8 = d; unsigned u3 = d; bool b1 = d; bool b2 = i;
  i += u; i -= l; i *= d; i += s; s += i; s -= c; c += i; x += d; x += i; d += l; u += d; u += l; i |= u; i <<= l; i /= ul; i += 1.5; i += 2; s += 1; f1 += 1.0;
  use(u, i, l, d, ul, d, l);
  int m1 = b ? l : 0; int m2 = e; float m3 = e; int m4 = c + s; char m5 = c + 1; short m6 = s + s; int m7 = u >> 1;
}
int r(long l) { return l; }
struct S { int a; int b : 3; unsigned cnt : 4; };
void g(S s, long l) { S t{l, 0, 0}; s.a = l; s.b = l; float q = s.cnt; int arr[2] = {l, 1}; }
EOF
corpus_expect "corpus narrowing conversions" 'bugprone-narrowing-conversions' "$TMP/corpus_narrow.cpp" "$(cat <<'EOF'
5:12: warning: narrowing conversion from 'unsigned int' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
5:24: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
5:36: warning: narrowing conversion from 'unsigned long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
5:74: warning: narrowing conversion from 'long long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
6:14: warning: narrowing conversion from 'unsigned short' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
6:29: warning: narrowing conversion from 'int' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
6:42: warning: narrowing conversion from 'int' to signed type 'char' is implementation-defined [bugprone-narrowing-conversions]
6:102: warning: narrowing conversion from 'unsigned long' to signed type 'long' is implementation-defined [bugprone-narrowing-conversions]
6:121: warning: narrowing conversion from 'unsigned long' to signed type 'long long' is implementation-defined [bugprone-narrowing-conversions]
8:14: warning: narrowing conversion from 'int' to 'float' [bugprone-narrowing-conversions]
8:71: warning: narrowing conversion from 'unsigned int' to 'float' [bugprone-narrowing-conversions]
8:85: warning: narrowing conversion from 'double' to 'float' [bugprone-narrowing-conversions]
8:99: warning: narrowing conversion from 'long double' to 'float' [bugprone-narrowing-conversions]
9:30: warning: narrowing conversion from 'long' to 'double' [bugprone-narrowing-conversions]
9:45: warning: narrowing conversion from 'unsigned long' to 'double' [bugprone-narrowing-conversions]
9:61: warning: narrowing conversion from 'long double' to 'double' [bugprone-narrowing-conversions]
9:77: warning: narrowing conversion from 'long long' to 'double' [bugprone-narrowing-conversions]
11:12: warning: narrowing conversion from 'float' to 'int' [bugprone-narrowing-conversions]
11:24: warning: narrowing conversion from 'double' to 'int' [bugprone-narrowing-conversions]
11:41: warning: narrowing conversion from 'double' to 'unsigned int' [bugprone-narrowing-conversions]
11:54: warning: narrowing conversion from 'double' to 'bool' [bugprone-narrowing-conversions]
12:8: warning: narrowing conversion from 'unsigned int' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
12:16: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
12:24: warning: narrowing conversion from 'double' to 'int' [bugprone-narrowing-conversions]
12:40: warning: narrowing conversion from 'int' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
12:48: warning: narrowing conversion from 'int' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
12:56: warning: narrowing conversion from 'int' to signed type 'char' is implementation-defined [bugprone-narrowing-conversions]
12:64: warning: narrowing conversion from 'double' to 'float' [bugprone-narrowing-conversions]
12:72: warning: narrowing conversion from 'int' to 'float' [bugprone-narrowing-conversions]
12:80: warning: narrowing conversion from 'long' to 'double' [bugprone-narrowing-conversions]
12:88: warning: narrowing conversion from 'double' to 'unsigned int' [bugprone-narrowing-conversions]
12:104: warning: narrowing conversion from 'unsigned int' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
12:113: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
12:121: warning: narrowing conversion from 'unsigned long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
12:130: warning: narrowing conversion from constant 'double' to 'int' [bugprone-narrowing-conversions]
13:7: warning: narrowing conversion from 'unsigned int' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
13:10: warning: narrowing conversion from 'int' to 'float' [bugprone-narrowing-conversions]
13:13: warning: narrowing conversion from 'long' to 'double' [bugprone-narrowing-conversions]
13:16: warning: narrowing conversion from 'double' to 'unsigned int' [bugprone-narrowing-conversions]
13:19: warning: narrowing conversion from 'unsigned long' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
13:23: warning: narrowing conversion from 'double' to 'bool' [bugprone-narrowing-conversions]
13:26: warning: narrowing conversion from 'long' to signed type 'char' is implementation-defined [bugprone-narrowing-conversions]
14:16: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
14:75: warning: narrowing conversion from 'int' to signed type 'char' is implementation-defined [bugprone-narrowing-conversions]
14:93: warning: narrowing conversion from 'int' to signed type 'short' is implementation-defined [bugprone-narrowing-conversions]
14:109: warning: narrowing conversion from 'unsigned int' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
16:24: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
18:27: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
18:43: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
18:52: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
18:65: warning: narrowing conversion from 'unsigned int' to 'float' [bugprone-narrowing-conversions]
18:86: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined [bugprone-narrowing-conversions]
EOF
)" -Wno-c++11-narrowing

echo "=== corpus: lambdas, literals and arrays: readability-implicit-bool-conversion ==="
cat > "$TMP/corpus_mm.cpp" <<'EOF'
bool rv();
struct A { int v = 7; const int w = 8; static const int x = 9; int arr[3] = {1, 2, 3}; int u{11}; int y = v * 12; A() : v(13) {}
  int go() { auto f = [this]() { return v; }; return f(); }
  int go2() { auto f = [*this]() { return v; }; return f(); }
  void show() { printv("%d", (int)u); } static void printv(const char *, ...); };
template <class T> struct B { T a; T m2(T x) { return x + a; } };
B<int> bi;
int use() { return bi.m2(1); }
void g(int fails, bool c, int *a, int n) {
  fails += rv() != false;
  fails += c != true;
  fails += c == true;
  int i = c != false;
  int vla[n]; vla[0] = 1; int q = vla[n - 1];
}
EOF
corpus_expect "corpus lambdas, literals and arrays: readability-implicit-bool-conversion" 'readability-implicit-bool-conversion' "$TMP/corpus_mm.cpp" "$(cat <<'EOF'
10:12: warning: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
11:12: warning: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
12:12: warning: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
13:11: warning: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
EOF
)"

echo "=== corpus: lambdas, literals and arrays: readability-make-member-function-const ==="
cat > "$TMP/corpus_mm.cpp" <<'EOF'
bool rv();
struct A { int v = 7; const int w = 8; static const int x = 9; int arr[3] = {1, 2, 3}; int u{11}; int y = v * 12; A() : v(13) {}
  int go() { auto f = [this]() { return v; }; return f(); }
  int go2() { auto f = [*this]() { return v; }; return f(); }
  void show() { printv("%d", (int)u); } static void printv(const char *, ...); };
template <class T> struct B { T a; T m2(T x) { return x + a; } };
B<int> bi;
int use() { return bi.m2(1); }
void g(int fails, bool c, int *a, int n) {
  fails += rv() != false;
  fails += c != true;
  fails += c == true;
  int i = c != false;
  int vla[n]; vla[0] = 1; int q = vla[n - 1];
}
EOF
corpus_expect "corpus lambdas, literals and arrays: readability-make-member-function-const" 'readability-make-member-function-const' "$TMP/corpus_mm.cpp" "$(cat <<'EOF'
5:8: warning: method 'show' can be made const [readability-make-member-function-const]
EOF
)"

echo "=== corpus: lambdas, literals and arrays: cppcoreguidelines-pro-bounds-constant-array-index ==="
cat > "$TMP/corpus_mm.cpp" <<'EOF'
bool rv();
struct A { int v = 7; const int w = 8; static const int x = 9; int arr[3] = {1, 2, 3}; int u{11}; int y = v * 12; A() : v(13) {}
  int go() { auto f = [this]() { return v; }; return f(); }
  int go2() { auto f = [*this]() { return v; }; return f(); }
  void show() { printv("%d", (int)u); } static void printv(const char *, ...); };
template <class T> struct B { T a; T m2(T x) { return x + a; } };
B<int> bi;
int use() { return bi.m2(1); }
void g(int fails, bool c, int *a, int n) {
  fails += rv() != false;
  fails += c != true;
  fails += c == true;
  int i = c != false;
  int vla[n]; vla[0] = 1; int q = vla[n - 1];
}
EOF
corpus_expect "corpus lambdas, literals and arrays: cppcoreguidelines-pro-bounds-constant-array-index" 'cppcoreguidelines-pro-bounds-constant-array-index' "$TMP/corpus_mm.cpp" "$(cat <<'EOF'

EOF
)"

echo "=== corpus: long double literals ==="
cat > "$TMP/corpus_runtime_float.cpp" <<'EOF'
long double f(long double x);
void g(__builtin_va_list ap){ long double a[2] = {1.25L, 2.5l}; auto b = 1.0L; long c = 1L; long long d = 2LL; unsigned long e = 3UL; long double h = __builtin_va_arg(ap, long double); (void)sizeof(long double); (void)(long double)a[0]; }
EOF
corpus_expect "corpus long double literals" 'google-runtime-float,google-runtime-int' "$TMP/corpus_runtime_float.cpp" "$(cat <<'EOF'
1:1: warning: 'long double' type is not portable and should not be used [google-runtime-float]
1:15: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:31: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:51: warning: 'long double' type from literal suffix 'L' is not portable and should not be used [google-runtime-float]
2:58: warning: 'long double' type from literal suffix 'L' is not portable and should not be used [google-runtime-float]
2:74: warning: 'long double' type from literal suffix 'L' is not portable and should not be used [google-runtime-float]
2:80: warning: consider replacing 'long' with 'int64' [google-runtime-int]
2:93: warning: consider replacing 'long long' with 'int64' [google-runtime-int]
2:112: warning: consider replacing 'unsigned long' with 'uint64' [google-runtime-int]
2:135: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:172: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:199: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:220: warning: 'long double' type is not portable and should not be used [google-runtime-float]
EOF
)"

echo "=== corpus: long double in macro arguments ==="
cat > "$TMP/corpus_runtime_float.cpp" <<'EOF'
long double f(long double x);
void g(__builtin_va_list ap){ long double a[2] = {1.25L, 2.5l}; auto b = 1.0L; long c = 1L; long long d = 2LL; unsigned long e = 3UL; long double h = __builtin_va_arg(ap, long double); (void)sizeof(long double); (void)(long double)a[0]; }
#define CHECK(x) (void)(x)
void h(){ CHECK(1.5L == 1.5L); CHECK(sizeof(long double)); long double d = 2.0L; }
EOF
corpus_expect "corpus long double in macro arguments" 'google-runtime-float' "$TMP/corpus_runtime_float.cpp" "$(cat <<'EOF'
1:1: warning: 'long double' type is not portable and should not be used [google-runtime-float]
1:15: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:31: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:51: warning: 'long double' type from literal suffix 'L' is not portable and should not be used [google-runtime-float]
2:58: warning: 'long double' type from literal suffix 'L' is not portable and should not be used [google-runtime-float]
2:74: warning: 'long double' type from literal suffix 'L' is not portable and should not be used [google-runtime-float]
2:135: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:172: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:199: warning: 'long double' type is not portable and should not be used [google-runtime-float]
2:220: warning: 'long double' type is not portable and should not be used [google-runtime-float]
4:60: warning: 'long double' type is not portable and should not be used [google-runtime-float]
4:76: warning: 'long double' type from literal suffix 'L' is not portable and should not be used [google-runtime-float]
EOF
)"

echo "=== corpus: default arguments of list elements ==="
cat > "$TMP/corpus_default_elem.cpp" <<'EOF'
struct R { R(const char *p, int f = 0); };
bool m() {
  static const R res[] = {
      R("^.*"),
      R("^a")};
  return sizeof res > 0;
}
EOF
corpus_expect "corpus default arguments of list elements" 'fuchsia-default-arguments-calls' "$TMP/corpus_default_elem.cpp" "$(cat <<'EOF'
4:7: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
5:7: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
EOF
)"
