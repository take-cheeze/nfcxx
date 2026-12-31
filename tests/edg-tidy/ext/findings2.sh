# Differences from clang-tidy 23 that small examples showed; the expected lines and columns are its own.

findings2_run() {
  "$BIN" --semantic --checks="-*,$1" "$TMP/$2" -- -std=c++17 2>/dev/null |
    sed -n 's/^[^:]*:\([0-9]*:[0-9]*\): warning: .*/\1/p' | sort -u -t: -k1,1n -k2,2n | tr '\n' ' '
}

cat > "$TMP/f2_literal.cc" <<'SRC'
void take(int *p, bool b);
void a(bool c) {
  take(0, 1);
  c = static_cast<bool>(1);
  int *u = (int *)0;
}
typedef int *IntPtr;
void t(IntPtr p, int *q = 0L);
SRC
assert_eq "literals cast to bool" "$(findings2_run modernize-use-bool-literals f2_literal.cc)" "3:11 4:7 "
assert_eq "literals cast to a pointer" "$(findings2_run modernize-use-nullptr f2_literal.cc)" "3:8 5:19 8:27 "

cat > "$TMP/f2_loop.cc" <<'SRC'
#include <vector>
void a1(int (&a)[4]) { for (int i = 0; i < 4; ++i) a[i] = 0; }
void a2(std::vector<int> &v) { for (std::vector<int>::iterator it = v.begin(); it != v.end(); ++it) *it += 1; }
void a3(std::vector<int> &v) { for (auto i = 0u; i < v.size(); ++i) v.at(i) = 0; }
void a4(std::vector<int> &v) { for (auto it = v.begin(), e = v.end(); it != e; ++it) *it = 0; }
SRC
assert_eq "loop-convert forms" "$(findings2_run modernize-loop-convert f2_loop.cc)" "2:24 3:32 4:32 5:32 "
assert_eq "a reference to an array is no cast" "$(findings2_run google-readability-casting f2_loop.cc)" ""

cat > "$TMP/f2_misc.cc" <<'SRC'
#include <string>
struct B { explicit operator bool() const; };
void r(B b, bool c, int n) {
  if (c) { if (b) {} }
  if (c) { if (n) {} }
}
struct R { std::string t{""}; std::string u = {""}; };
struct L { int a; constexpr L(int x) : a(x) {} };
L make() { return L(1); }
size_t copy(const std::string &v) { const std::string w = v; return w.size(); }
#define ASSIGN(a, b) a = b
void nar(double d) { int i; ASSIGN(i, d); }
SRC
assert_eq "nested if with a conversion operator" "$(findings2_run readability-redundant-nested-if f2_misc.cc)" "5:3 "
assert_eq "braced empty string initializers" "$(findings2_run readability-redundant-string-init f2_misc.cc)" "7:24 7:43 "
assert_eq "return of a folded literal class" "$(findings2_run modernize-return-braced-init-list f2_misc.cc)" "9:19 "
assert_eq "a const copy of a parameter" \
  "$(findings2_run performance-unnecessary-copy-initialization f2_misc.cc)" "10:55 "
assert_eq "no narrowing inside an invocation" "$(findings2_run bugprone-narrowing-conversions f2_misc.cc)" ""

cat > "$TMP/f2_init.cc" <<'SRC'
struct Pod { int a; };
struct B : Pod { B() {} };
struct C { Pod p; C() {} };
struct N { int v[4]; };
typedef struct { int a[4]; } Anon;
void f() {
  N n;
  Anon x;
}
SRC
assert_eq "pro-type-member-init: nested records, arrays and bases" \
  "$(findings2_run cppcoreguidelines-pro-type-member-init f2_init.cc)" "2:18 3:19 7:3 "
