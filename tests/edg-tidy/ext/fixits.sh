# --fix: the edited lines are those clang-tidy 23 writes, one check at a time.
echo "=== fix-its agree with clang-tidy ==="
cat > "$TMP/fixits.cc" <<'EOF'
struct B { B(int); B(B&&); operator bool() const; int v; };
struct C { int shown() const { return 1; } C() {} ~C() {} };
void unnamed(int, int) {}
void unused(int y) {}
int math(int a, int b) { int c = a + b * 2; return c; }
typedef unsigned long sz_t;
typedef int (*cmp_fn)(const int *);
void nest(bool a) {
  if (a) if (a) nest(a);
  for (;a;) while (a) nest(a); // note
}
void two() { int x = 0, *y = nullptr; x = 1; (void)y; (void)x; }
void cond(int i, int *p, unsigned u) { bool b; if (i++) {} while (*p) {} if (!u) {} b = i + 1; int k = b; (void)k; }
void cast(double d, const void *v) { int a = (int)d; a = int(d + 1); (void)a; }
const char *raw = "a\\b\\c";
#define TWICE unnamed(1, 2); unnamed(3, 4)
void mac(bool a) { if (a) TWICE; }
EOF
fixed_by() {
  cp "$TMP/fixits.cc" "$TMP/fixed.cc"
  "$BIN" --semantic --fix --checks="-*,$1" "$TMP/fixed.cc" -- -std=c++17 >/dev/null 2>&1 || true
  diff "$TMP/fixits.cc" "$TMP/fixed.cc" | sed -n 's/^> //p'
}
assert_eq "fix google-explicit-constructor" "$(cat <<'EOF'
struct B { explicit B(int); B(B&&); explicit operator bool() const; int v; };
EOF
)" "$(fixed_by google-explicit-constructor)"
assert_eq "fix modernize-use-nodiscard" "$(cat <<'EOF'
struct C { [[nodiscard]] int shown() const { return 1; } C() {} ~C() {} };
EOF
)" "$(fixed_by modernize-use-nodiscard)"
assert_eq "fix readability-named-parameter" "$(cat <<'EOF'
void unnamed(int /*unused*/, int /*unused*/) {}
EOF
)" "$(fixed_by readability-named-parameter)"
assert_eq "fix misc-unused-parameters" "$(cat <<'EOF'
void cast(double d, const void * /*v*/) { int a = (int)d; a = int(d + 1); (void)a; }
EOF
)" "$(fixed_by misc-unused-parameters)"
assert_eq "fix readability-math-missing-parentheses" "$(cat <<'EOF'
int math(int a, int b) { int c = a + (b * 2); return c; }
EOF
)" "$(fixed_by readability-math-missing-parentheses)"
assert_eq "fix modernize-use-using" "$(cat <<'EOF'
using sz_t = unsigned long;
using cmp_fn = int (*)(const int *);
EOF
)" "$(fixed_by modernize-use-using)"
assert_eq "fix readability-braces-around-statements" "$(cat <<'EOF'
  if (a) { if (a) { nest(a);
}
}
  for (;a;) { while (a) { nest(a); // note
}
}
EOF
)" "$(fixed_by readability-braces-around-statements)"
assert_eq "fix readability-isolate-declaration" "$(cat <<'EOF'
void two() { int x = 0;
int *y = nullptr; x = 1; (void)y; (void)x; }
EOF
)" "$(fixed_by readability-isolate-declaration)"
assert_eq "fix readability-implicit-bool-conversion" "$(cat <<'EOF'
void cond(int i, int *p, unsigned u) { bool b; if ((i++) != 0) {} while ((*p) != 0) {} if (u == 0u) {} b = ((i + 1) != 0); int k = static_cast<int>(b); (void)k; }
EOF
)" "$(fixed_by readability-implicit-bool-conversion)"
assert_eq "fix google-readability-casting" "$(cat <<'EOF'
void cast(double d, const void *v) { int a = static_cast<int>(d); a = static_cast<int>(d + 1); (void)a; }
EOF
)" "$(fixed_by google-readability-casting)"
assert_eq "fix modernize-raw-string-literal" "$(cat <<'EOF'
EOF
)" "$(fixed_by modernize-raw-string-literal)"
assert_eq "fix misc-const-correctness" "$(cat <<'EOF'
int math(int a, int b) { int const c = a + b * 2; return c; }
void cond(int i, int  const*p, unsigned u) { bool b; if (i++) {} while (*p) {} if (!u) {} b = i + 1; int const k = b; (void)k; }
EOF
)" "$(fixed_by misc-const-correctness)"
assert_eq "fix misc-use-internal-linkage" "$(cat <<'EOF'
static void unnamed(int, int) {}
static void unused(int y) {}
static int math(int a, int b) { int c = a + b * 2; return c; }
static void nest(bool a) {
static void two() { int x = 0, *y = nullptr; x = 1; (void)y; (void)x; }
static void cond(int i, int *p, unsigned u) { bool b; if (i++) {} while (*p) {} if (!u) {} b = i + 1; int k = b; (void)k; }
static void cast(double d, const void *v) { int a = (int)d; a = int(d + 1); (void)a; }
static const char *raw = "a\\b\\c";
static void mac(bool a) { if (a) TWICE; }
EOF
)" "$(fixed_by misc-use-internal-linkage)"
assert_eq "fix modernize-use-equals-default" "$(cat <<'EOF'
struct C { int shown() const { return 1; } C() = default; ~C() = default; };
EOF
)" "$(fixed_by modernize-use-equals-default)"
assert_eq "fix performance-noexcept-move-constructor" "$(cat <<'EOF'
struct B { B(int); B(B&&) noexcept ; operator bool() const; int v; };
EOF
)" "$(fixed_by performance-noexcept-move-constructor)"
assert_eq "fix cppcoreguidelines-init-variables" "$(cat <<'EOF'
void cond(int i, int *p, unsigned u) { bool b = false; if (i++) {} while (*p) {} if (!u) {} b = i + 1; int k = b; (void)k; }
EOF
)" "$(fixed_by cppcoreguidelines-init-variables)"
assert_eq "fix modernize-use-trailing-return-type" "$(cat <<'EOF'
struct C { auto shown() const -> int { return 1; } C() {} ~C() {} };
auto math(int a, int b) -> int { int c = a + b * 2; return c; }
EOF
)" "$(fixed_by modernize-use-trailing-return-type)"
# A dereference, a member of another class and a qualified call are not null pointers.
cat > "$TMP/fixnp.cc" <<'EOF'
struct V { static V number(double x); };
void reg(int *number);
double as_dbl(int);
void f(int a, int b) {
  double x = as_dbl(a), y = as_dbl(b);
  if (y == 0) { V::number(0); }
}
void g(int *y, int *d) { *d = 0; }
void h(double y, int **pp) { if (y == 0) {} if (**pp == 0) {} *pp = 0; }
struct P { int *off; }; struct Q { int off; };
void k(Q &q, int *off) { q.off = 0; *off = 0; }
EOF
assert_eq "use-nullptr leaves numbers alone" "$("$BIN" --fast --checks='-*,modernize-use-nullptr' "$TMP/fixnp.cc" -- -std=c++17 2>/dev/null | sed 's/^[^:]*:\([0-9]*:[0-9]*\):.*/\1/')" "9:69"

cat > "$TMP/fixits.cc" <<'EOF'
#include <string>
#include <vector>
void rv();
void rv2(int x) { if (x) return rv(); return rv(); }
void rv3(int x) { if (x) { return rv(); } rv(); }
void g(int);
void braces(int x) { if (x > 1) { g(1); } else g(2); if (x) g(1); else { g(3); } }
int table[] = {
  1,
  2
};
void def(int a, int b = 0, std::string s = std::string());
void sz(const std::vector<int> &v) { if (v.size()) {} if (!v.size()) {} if (v.size() == 0) {} if (0 != v.size()) {} }
EOF
assert_eq "fix readability-inconsistent-ifelse-braces" "$(cat <<'EOF'
void braces(int x) { if (x > 1) { g(1); } else { g(2); 
}if (x) { g(1); } else { g(3); } }
EOF
)" "$(fixed_by readability-inconsistent-ifelse-braces)"
assert_eq "fix readability-trailing-comma" "$(cat <<'EOF'
  2,
EOF
)" "$(fixed_by readability-trailing-comma)"
assert_eq "fix fuchsia-default-arguments-declarations" "$(cat <<'EOF'
void def(int a, int b, std::string s);
EOF
)" "$(fixed_by fuchsia-default-arguments-declarations)"
assert_eq "fix readability-container-size-empty" "$(cat <<'EOF'
void sz(const std::vector<int> &v) { if (!v.empty()) {} if (v.empty()) {} if (v.empty()) {} if (!v.empty()) {} }
EOF
)" "$(fixed_by readability-container-size-empty)"
cat > "$TMP/fixnp2.cc" <<'EOF'
struct C { int *gc_flag; };
long t(long);
void h(long);
bool f(long a, C &ctx, int *rel, long *v) {
  long sa = t(a), sb = t(a);
  h(sa * sb);
  if (sb == 0) *ctx.gc_flag = 0;
  if (rel) *rel = 0;
  return *v = 0;
}
EOF
assert_eq "use-nullptr: a product, a dereferenced member" "$("$BIN" --fast --checks='-*,modernize-use-nullptr' "$TMP/fixnp2.cc" -- -std=c++17 2>/dev/null)" ""

# A pointer plus a size is arithmetic, not a concatenation.
cat > "$TMP/cstrptr.cc" <<'SRC'
#include <string>
const char *end_of(const std::string &head) { return head.data() + head.size(); }
std::string join(const std::string &a, const std::string &b) { return a.c_str() + b; }
SRC
assert_eq "string-cstr leaves pointer arithmetic alone" "$("$BIN" --fast --checks='-*,readability-redundant-string-cstr' "$TMP/cstrptr.cc" -- -std=c++17 2>/dev/null | sed 's/^[^:]*:\([0-9]*:[0-9]*\):.*/\1/')" "3:71"

# Fixes read off the types and the whole file. $1 check; expected: the changed lines.
cat > "$TMP/fixgap.cc" <<'EOF'
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <stdio.h>
#include <unistd.h>
#include <vector>
typedef long long ll;
struct Big { int a, b; };
struct Fields { int n; double d; };
struct Box { static int count(); unsigned sym; void cast(); };
struct Base { virtual void take(int value); };
struct Derived : Base { void take(int) override {} };
typedef int Ref;
void vars() { ll off; bool b; char *p; double d; Big s; }
void bounds(ll left, int n, size_t len, int *out) {
  const int limit = 3;
  if (left < 0) left = 0;
  if (n > 7) n = 7;
  if (len > 45) { len = 45; }
  *out = n + static_cast<int>(left + len);
}
void fill(const std::vector<int> &in, std::vector<int> &sink) {
  std::vector<int> a;
  for (size_t i = 0; i < in.size(); ++i) a.push_back(in[i]);
  std::vector<int> b;
  for (int x : in) b.push_back(x);
  sink = a;
}
void nest(int x, int y) {
  if (x > 0 || y) {
    if (y < 3) vars();
  }
  if (x) if (y) if (x > y) vars();
}
int through(Box &box, Box *ptr) { return box.count() + ptr->count(); }
void Box::cast() { Ref r = (Ref)sym; uint8_t z = 0; if (r) z = (uint8_t)sym; (void)z; }
uint64_t wide(int v) { return std::uint64_t(v) << 3; }
int __twice__(int _Qx) { return _Qx * 2; }
int use_twice() { return __twice__(1); }
void repeat(int);
void repeat(int);
int files(int *fds, const char *path) {
  FILE *f = fopen(path, "rb");
  int fd = open(path, O_RDONLY);
  if (strcmp(path, "x")) return pipe(fds);
  if (!strncmp(path, "y", 1)) return fd;
  return f == nullptr;
}
void own(std::unique_ptr<Big> &q) {
  std::unique_ptr<Big> p(new Big);
  q.reset(new Big());
}
int chain(int w) {
  for (;;) {
    if (w == 1) {
      break;
    } else if (w == 2) {
      w = 1;
    }
  }
  return w;
}
EOF
gap_fixed_by() {
  cp "$TMP/fixgap.cc" "$TMP/fixedgap.cc"
  "$BIN" --semantic --fix --checks="-*,$1" "$TMP/fixedgap.cc" -- -std=c++17 >/dev/null 2>&1 || true
  diff "$TMP/fixgap.cc" "$TMP/fixedgap.cc" | grep '^[<>]'
}
assert_eq "fix cppcoreguidelines-init-variables" "$(cat <<'EOF'
> #include <math.h>
< void vars() { ll off; bool b; char *p; double d; Big s; }
> void vars() { ll off = 0; bool b = false; char *p = nullptr; double d = NAN; Big s; }
EOF
)" "$(gap_fixed_by cppcoreguidelines-init-variables)"
assert_eq "fix readability-use-std-min-max" "$(cat <<'EOF'
<   if (left < 0) left = 0;
<   if (n > 7) n = 7;
<   if (len > 45) { len = 45; }
>   left = std::max<ll>(left, 0);
>   n = std::min(n, 7);
>   len = std::min<size_t>(len, 45);
EOF
)" "$(gap_fixed_by readability-use-std-min-max)"
assert_eq "fix performance-inefficient-vector-operation" "$(cat <<'EOF'
<   for (size_t i = 0; i < in.size(); ++i) a.push_back(in[i]);
>   a.reserve(in.size());
> for (size_t i = 0; i < in.size(); ++i) a.push_back(in[i]);
<   for (int x : in) b.push_back(x);
>   b.reserve(in.size());
> for (int x : in) b.push_back(x);
EOF
)" "$(gap_fixed_by performance-inefficient-vector-operation)"
assert_eq "fix readability-redundant-nested-if" "$(cat <<'EOF'
<   if (x > 0 || y) {
<     if (y < 3) vars();
<   }
<   if (x) if (y) if (x > y) vars();
>   if ((x > 0 || y) && (y < 3)) 
>     vars();
>   
>   if ((x) && (y) && (x > y)) vars();
EOF
)" "$(gap_fixed_by readability-redundant-nested-if)"
assert_eq "fix cppcoreguidelines-pro-type-member-init" "$(cat <<'EOF'
< void vars() { ll off; bool b; char *p; double d; Big s; }
> void vars() { ll off; bool b; char *p; double d; Big s{}; }
EOF
)" "$(gap_fixed_by cppcoreguidelines-pro-type-member-init)"
assert_eq "fix readability-static-accessed-through-instance" "$(cat <<'EOF'
< int through(Box &box, Box *ptr) { return box.count() + ptr->count(); }
> int through(Box &box, Box *ptr) { return Box::count() + Box::count(); }
EOF
)" "$(gap_fixed_by readability-static-accessed-through-instance)"
assert_eq "fix google-readability-casting" "$(cat <<'EOF'
< void Box::cast() { Ref r = (Ref)sym; uint8_t z = 0; if (r) z = (uint8_t)sym; (void)z; }
< uint64_t wide(int v) { return std::uint64_t(v) << 3; }
> void Box::cast() { Ref r = static_cast<Ref>(sym); uint8_t z = 0; if (r) z = static_cast<uint8_t>(sym); (void)z; }
> uint64_t wide(int v) { return static_cast<std::uint64_t>(v) << 3; }
EOF
)" "$(gap_fixed_by google-readability-casting)"
assert_eq "fix bugprone-reserved-identifier" "$(cat <<'EOF'
< int __twice__(int _Qx) { return _Qx * 2; }
< int use_twice() { return __twice__(1); }
> int twice_(int Qx) { return Qx * 2; }
> int use_twice() { return twice_(1); }
EOF
)" "$(gap_fixed_by bugprone-reserved-identifier)"
assert_eq "fix readability-named-parameter" "$(cat <<'EOF'
< struct Derived : Base { void take(int) override {} };
> struct Derived : Base { void take(int /*value*/) override {} };
EOF
)" "$(gap_fixed_by readability-named-parameter)"
assert_eq "fix android-cloexec-fopen" "$(cat <<'EOF'
<   FILE *f = fopen(path, "rb");
>   FILE *f = fopen(path, "rbe");
EOF
)" "$(gap_fixed_by android-cloexec-fopen)"
assert_eq "fix android-cloexec-open" "$(cat <<'EOF'
<   int fd = open(path, O_RDONLY);
>   int fd = open(path, O_RDONLY | O_CLOEXEC);
EOF
)" "$(gap_fixed_by android-cloexec-open)"
assert_eq "fix android-cloexec-pipe" "$(cat <<'EOF'
<   if (strcmp(path, "x")) return pipe(fds);
>   if (strcmp(path, "x")) return pipe2(fds, O_CLOEXEC);
EOF
)" "$(gap_fixed_by android-cloexec-pipe)"
assert_eq "fix bugprone-suspicious-string-compare" "$(cat <<'EOF'
<   if (strcmp(path, "x")) return pipe(fds);
>   if (strcmp(path, "x") != 0) return pipe(fds);
EOF
)" "$(gap_fixed_by bugprone-suspicious-string-compare)"
assert_eq "fix readability-redundant-declaration" "$(cat <<'EOF'
< void repeat(int);
> 
EOF
)" "$(gap_fixed_by readability-redundant-declaration)"
assert_eq "fix modernize-make-unique" "$(cat <<'EOF'
<   std::unique_ptr<Big> p(new Big);
<   q.reset(new Big());
>   std::unique_ptr<Big> p = std::make_unique<Big>();
>   q = std::make_unique<Big>();
EOF
)" "$(gap_fixed_by modernize-make-unique)"
assert_eq "fix readability-else-after-return" "$(cat <<'EOF'
<     } else if (w == 2) {
>     } if (w == 2) {
EOF
)" "$(gap_fixed_by readability-else-after-return)"
