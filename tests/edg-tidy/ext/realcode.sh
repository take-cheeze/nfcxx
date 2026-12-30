# realcode: differences from clang-tidy 23 found on real code. Expected positions are clang-tidy's.
# $1 check, $2 fixture: the `line:col` of each finding, in order
realcode_at() {
  "$BIN" --semantic --checks="-*,$1" "$TMP/$2" -- -std=c++17 2>/dev/null |
    sed -n "s|^.*/$2:\([0-9]*:[0-9]*\): warning: .*\[$1\]$|\1|p" | sort -t: -k1n -k2n | tr '\n' ' '
}

cat > "$TMP/rc_macro.cpp" <<'EOF'
#define OPS(N) N<1>, N<2>
#define NEXT goto* kNext[(pc++)->op]
#define MEMBER(x) (x->y)
#define SUM(x) x + 1
#define CALL(x) f(x, x++)
#define CAST(x) (x*)
#define NAMED(x) int x = 0
#define SUB(x) a[x]
#define ONE f(1) + 2
#define TWO (1) + x + 1
#define PTR int *
#define LIST 1 + 2, 3
EOF
assert_eq "bugprone-macro-parentheses" "$(realcode_at bugprone-macro-parentheses rc_macro.cpp)" \
  "1:22 2:18 3:20 4:18 5:22 10:21 "

cat > "$TMP/rc_braces.cpp" <<'EOF'
template <int O> int f(int x) {
  if constexpr (O == 0) { return x; }
  else if constexpr (O == 1) return x + 1;
  else return x + 2;
}
template <int O> int g(int x) {
  if constexpr (O == 0) return x;
  else if constexpr (O == 1) return x + 1;
  else return x + 2;
}
EOF
assert_eq "readability-inconsistent-ifelse-braces of if constexpr" \
  "$(realcode_at readability-inconsistent-ifelse-braces rc_braces.cpp)" "3:29 4:7 "

cat > "$TMP/rc_static.cpp" <<'EOF'
#include <csignal>
#include <memory>
struct M { int x; M() {} };
struct Agg { int x = 1; };
struct P { int x; };
struct E {};
struct sigaction old_action;
std::shared_ptr<int> last;
static M m;
Agg agg;
P plain;
P braced{};
extern P elsewhere;
E empty;
std::unique_ptr<int> owned;
EOF
assert_eq "fuchsia-statically-constructed-objects" \
  "$(realcode_at fuchsia-statically-constructed-objects rc_static.cpp)" "7:1 8:1 9:1 11:1 15:1 "

cat > "$TMP/rc_widen.cpp" <<'EOF'
#include <cstddef>
#include <ctime>
#include <vector>
void f(long lim, std::size_t *p, int a, int k, char *q, float x[], std::size_t z) {
  std::vector<int> heads(3 * 129, 0);
  long m = lim > 64 * 1024 ? lim : 64 * 1024;
  *p = 3 * 129;
  char *e = q + k * a + 3;
  float y = x[a * k] + x[a * k + 1] + x[z * a] + x[(2 * a)];
  q += a * k;
  long n = a + k * 2;
  int same = a * k;
}
constexpr time_t age = 24 * 3600;
EOF
assert_eq "bugprone-implicit-widening-of-multiplication-result" \
  "$(realcode_at bugprone-implicit-widening-of-multiplication-result rc_widen.cpp)" "5:26 6:18 6:36 7:8 8:13 9:13 9:50 10:3 14:24 "


cat > "$TMP/rc_reset.h" <<'EOF'
struct Impl { Impl() {} Impl(int) {} };
struct H { std::unique_ptr<Impl> impl; std::shared_ptr<Impl> shared; std::unique_ptr<int[]> arr; std::unique_ptr<int> n; };
EOF
cat > "$TMP/rc_reset.cpp" <<'EOF'
#include <map>
#include <memory>
#include "rc_reset.h"
void f(H &h, std::map<int, std::unique_ptr<Impl>> &t) {
  h.impl.reset(new Impl());
  h.shared.reset(new Impl(1));
  t[0].reset(new Impl);
  h.arr.reset(new int[3]);
  h.n.reset(new int);
  h.n.reset(new int(3));
  h.impl.reset();
  std::unique_ptr<int[]> local(new int[3]);
}
EOF
assert_eq "modernize-make-unique through a header's member" \
  "$(realcode_at modernize-make-unique rc_reset.cpp)" "5:10 7:8 10:7 "
assert_eq "modernize-make-shared through a header's member" \
  "$(realcode_at modernize-make-shared rc_reset.cpp)" "6:12 "

cat > "$TMP/rc_over.cpp" <<'EOF'
#include <cstddef>
void *operator new(std::size_t n) { return nullptr; }
void operator delete(void *p) noexcept {}
struct S {
  void *operator new[](std::size_t);
  S &operator=(const S &);
  S &operator=(S &&);
  S &operator=(int);
  operator bool() const;
  int operator[](int);
};
template <class T> void *operator new(std::size_t, T *);
long long operator""_x(unsigned long long);
EOF
assert_eq "fuchsia-overloaded-operator" "$(realcode_at fuchsia-overloaded-operator rc_over.cpp)" \
  "2:1 3:1 5:3 8:3 10:3 12:20 "

cat > "$TMP/rc_clone.cpp" <<'EOF'
void g(int); 
int f(int t, int a) {
  switch (t) {
    case 1: break;
    case 2: break;
    case 3: g(1); break;
    case 4: g(1); break;
    case 5: case 6: return 4;
    case 7: return 4;
    case 8: { return 1; }
    case 9: { return 1; }
    case 10: g(2); [[fallthrough]];
    case 11: g(2); [[fallthrough]];
    case 12: break;
  }
  switch (t) {
    case 1: break;  // why
    case 2: break;
    case 3:
      a++;
      break;
    case 4:
      a++;
      break;
    default:
      a++;
      break;
  }
  switch (t) {
    case 1:
    case 2: g(1); break;
    case 3: g(3); break;
    case 4: g(1); break;
  }
  if (a == 1) { } else if (a == 2) g(1); else if (a == 3) { }
  if (a == 1) { } else if (a == 2) { }
  if (a == 1) { } else { }
  if (a) {
  } else if (t) {
  } else {
    g(1);
  }
  return a ? t : t;
}
int h(int a, int b) { int x = a ? b + 1 : b + 1; return x + (a > 1 ? (b) : b); }
EOF
assert_eq "bugprone-branch-clone" "$(realcode_at bugprone-branch-clone rc_clone.cpp)" \
  "4:5 6:5 8:5 10:5 17:5 19:5 35:15 36:15 37:3 38:10 43:12 45:33 "

cat > "$TMP/rc_named.cpp" <<'EOF'
#include <cstdlib>
#include <string>
#include <memory>
struct E { const char* a; const char* b; };
struct P { int* f(int); int* binary(int* (P::*sub)(), int ops); };
void k(E& e) { e = E{std::getenv("CC") ? std::getenv("CC") : "cc", std::getenv("CXX") ? std::getenv("CXX") : "c++"}; }
template <int O> int g(int x) {
  if constexpr (O == 1) { return x; }
  else if constexpr (O == 2) {
    return 2;
  }
  return 0;
}
void h(void* a, std::unique_ptr<void, void (*)(void*)> keep) {}
void i(void (*)(int), int) {}
void j(void (*cb)(int), int (&)[3]) {}
struct C { int m; };
void l(int C::*, int (C::*)() , int (C::*f)()) {}
struct V { V(const char*, const char*); };
V m(bool q) { return V{q ? std::getenv("A") : "a", std::getenv("B") ? "b" : "c"}; }
EOF
assert_eq "readability-named-parameter" "$(realcode_at readability-named-parameter rc_named.cpp)" "15:15 16:31 18:16 "

cat > "$TMP/rc_retvoid.cpp" <<'EOF'
void v(); int fail(const char*); void line(int);
struct C { void line(int); };
void a(C& c, bool two) { if (!two) return c.line(1); return v(); }
void b(bool& ok) { auto f = [&](int x) { if (x) return void(ok = false); ok = true; }; f(1); auto g = [&] { return v(); }; }
auto d() { return v(); }
template <class T> void t(T x) { return v(); }
void e(int x) { switch (x) { case 1: return v(); default: return (void)0; } }
EOF
assert_eq "readability-avoid-return-with-void-value" "$(realcode_at readability-avoid-return-with-void-value rc_retvoid.cpp)" "3:36 3:54 4:49 4:109 5:12 6:34 7:38 7:59 "

cat > "$TMP/rc_move.cpp" <<'EOF'
#include <string>
#include <optional>
std::string a(bool b) { const std::string tag = "x"; if (b) return tag; return tag; }
std::string b1(bool b) { const std::string tag = "x"; if (tag.empty()) return tag; if (b) return "y"; return tag; }
std::string c(bool b) { if (b) { const std::string in = "a"; return in; } return "z"; }
std::string d(bool b) { const std::string e = "x"; if (b) return std::string("q"); return e; }
std::string f(const std::string x) { return x; }
std::string g(bool b) { if (b) return "n"; const std::string e = "x"; return e; }
std::string h(bool b) { const std::string e = "x", f = "y"; if (b) return f; return e; }
std::optional<std::string> i() { const std::string e = "x"; return e; }
auto j = [](bool b) -> std::string { const std::string e = "x"; if (b) return e; return ""; };
EOF
assert_eq "performance-no-automatic-move" "$(realcode_at performance-no-automatic-move rc_move.cpp)" "4:79 4:110 6:91 7:45 9:75 9:85 10:68 11:79 "

cat > "$TMP/rc_sys.cpp" <<'EOF'
#include <sys/mman.h>
#include <cstdio>
struct V { static V boolean(bool); };
V f(int op, double x, double y) { return V::boolean(op == 1 ? x < y : op == 2 ? x <= y : x >= y); }
const char* g(int v) { return v >= 16 ? "20" : v >= 11 ? "17" : "14"; }
bool h(void* m) { if (m == MAP_FAILED) return false; void* p = MAP_FAILED; void* q = (void*)-1; return p == q; }
void k(const char* p) { FILE* f = std::fopen(p, "a"); ::fopen(p, "rb"); fopen(p, "r"); }
struct F { static int* fopen(const char*, const char*); };
void m() { F::fopen("x", "r"); }
EOF
assert_eq "android-cloexec-fopen" "$(realcode_at android-cloexec-fopen rc_sys.cpp)" "7:49 7:66 7:82 "
assert_eq "performance-no-int-to-ptr" "$(realcode_at performance-no-int-to-ptr rc_sys.cpp)" "6:86 "

cat > "$TMP/rc_aggr.cpp" <<'EOF'
#include <string>
namespace {
struct Ty { std::string kind; int size = -1; bool s = false; bool b = false; };
const Ty kPtr{"ptr", -1, false, false};
const Ty kA{"a", 1}, kB{"b", 2};
struct U { std::string a; };
U u{"x"};
U u2 = {"y"};
std::string s = "q";
const std::string arr[] = {"a", "b"};
}
EOF
assert_eq "fuchsia-statically-constructed-objects of aggregates" \
  "$(realcode_at fuchsia-statically-constructed-objects rc_aggr.cpp)" "4:1 5:1 7:1 8:1 9:1 10:1 "

cat > "$TMP/rc_proxy.cpp" <<'EOF'
namespace a {
struct S { int x; };
template <class E>
struct T : S { E e; static S* run(S* s) { auto* self = static_cast<T*>(s); self->e.E::eval(); return self; } };
struct D { void eval(); };
S* (*p)(S*) = &T<D>::run;
}
EOF
assert_eq "llvmlibc-implementation-in-namespace" "$(realcode_at llvmlibc-implementation-in-namespace rc_proxy.cpp)" "1:11 "
