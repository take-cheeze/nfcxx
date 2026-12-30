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
