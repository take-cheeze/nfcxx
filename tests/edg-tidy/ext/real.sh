# Differences found on real sources; sourced by ../run.sh.
# Expected positions are clang-tidy 23's.

# real_case CHECK FILE "LINE:COL ..."
real_case() {
  local check="$1" file="$2" want="$3" got
  got=$("$BIN" --semantic "--checks=-*,$check" "$file" -- -std=c++17 2>&1 | grep -F "[$check]" | grep -F "/$(basename "$file"):" |
    sed -E 's/^[^:]*:([0-9]+):([0-9]+):.*/\1:\2/' | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ' || true)
  assert_eq "$check in $(basename "$file")" "${got% }" "$want"
}

mkdir -p "$TMP/real"

echo "=== real: const_typedef_nrvo ==="
cat > "$TMP/real/const_typedef_nrvo.cc" <<'REAL_EOF'
struct S { int a; };
struct R { int pc; S* cl; };
void sink(int);
void f1(R& r) {
  [[maybe_unused]] int& pc = r.pc;
  [[maybe_unused]] S* cl = r.cl;
  sink(pc + cl->a);
  r.pc = 0;
}
struct V { int t; long n; };
V get();
V r1(bool b) { if (b) { V v = get(); if (v.n) return v; } return V{0, 0}; }
V r2() { V v = get(); return v; }
int r3() { int v = get().t; return v; }
typedef S* T; using U = S*; T make();
void a() { T p = make(); int x = p->a; }
void c() { U p = make(); int x = p->a; }
void e() { T const p = make(); int x = p->a; }
void o() { auto* p = make(); int x = p->a; }
void g(long&&); void h(const long&);
void f2(int a) { int y = a; g(static_cast<long>(y)); }
void f3(int a) { int y = a; g(y); }
struct Arr : S { int n; };
int f4(S* b) { return static_cast<Arr*>(b)->n; }
REAL_EOF
real_case misc-const-correctness "$TMP/real/const_typedef_nrvo.cc" \
  "5:20 6:20 14:12 16:26 17:26 18:32 19:12 19:30"

echo "=== real: braced_default ==="
cat > "$TMP/real/braced_default.cc" <<'REAL_EOF'
#include <vector>
#include <string>
int node(int, const std::string&, std::vector<int> in, int attrs = 0);
struct T {
  int id_; T* p;
  int f(int x) {
    int r = node(x, "Reshape", {id_, x});
    r = node(x, "Reshape", {this->id_, x});
    r = node(x, "Reshape", {p->id_, x});
    r = node(x, "Reshape", {x, id_});
    return node(x, "R", {id_});
  }
};
REAL_EOF
real_case fuchsia-default-arguments-calls "$TMP/real/braced_default.cc" \
  "7:13 7:21 7:32 8:9 8:17 8:28 9:9 9:17 9:28 10:9 10:17 10:28 11:12 11:20 11:25"

echo "=== real: decay_roots ==="
cat > "$TMP/real/decay_roots.cc" <<'REAL_EOF'
struct S { S(const char*); };
int len(const char*);
extern int tab[4];
void f1() {
  char buf[8] = {0};
  for (char* p = buf; *p; p++) {}
  const char* q = buf;
  int* y = tab;
  int n = len(buf);
  S s(buf);
  throw S(buf);
}
int f3(int c) { const char* n = c ? "add" : "sub"; return len(c == 1 ? "add" : c == 2 ? "sub" : "mul") + len(n); }
struct T { char a[4]; char* g() { return a; } char* h; T() : h(a) {} };
void f4(long* t) { auto v = reinterpret_cast<unsigned char*>(t) - reinterpret_cast<unsigned char*>(tab); }
REAL_EOF
real_case cppcoreguidelines-pro-bounds-array-to-pointer-decay "$TMP/real/decay_roots.cc" \
  "6:18 7:19 8:12 9:15 10:7 11:11 13:63 14:42 14:64"

echo "=== real: static_throw ==="
cat > "$TMP/real/static_throw.cc" <<'REAL_EOF'
#include <string>
#include <vector>
#include <map>
#include <set>
struct Ty { const char* n; std::string s; int x; };
const Ty a{"ptr", "p", 1};
const Ty b{"ptr", std::string(), 1};
const Ty c{};
const Ty d{"q"}, e{"r", "s"};
Ty arr[] = {{"a", "b"}, {"c"}};
std::vector<int> v1;
static std::vector<std::vector<char>> v2;
std::map<std::string, int> m1;
std::set<std::string> s1;
std::string st;
std::vector<int> v3{1, 2};
std::vector<int> v4(3);
struct D { std::string s; D() = default; };
D d1;
struct E { E() {} };
E e1; E e2{};
struct F { int a; std::vector<int> v; };
F f1; F f2{1, {}}; F f3{1, {2}};
int main() { static const Ty q{"a", "b"}; static std::vector<int> z; static E e3; }
REAL_EOF
real_case cert-err58-cpp "$TMP/real/static_throw.cc" \
  "6:10 9:18 10:4 16:18 17:18 21:3 21:9 23:22"

echo "=== real: swappable_used ==="
cat > "$TMP/real/swappable_used.cc" <<'REAL_EOF'
#include <string>
#include <string_view>
#include <memory>
struct V { int t; long u; };
struct I { int intern(const std::string&); int in2(std::string_view); };
struct C { int a, b; I* p;
  void f(const std::string& name, const std::string& qual) { a = p->intern(name); b = p->intern(qual); }
  void g(const std::string& name, const std::string& qual) { a = p->in2(name); b = p->in2(qual); }
  C(std::unique_ptr<int> x, std::unique_ptr<int> y) : m(std::move(x)), n(std::move(y)) {}
  std::unique_ptr<int> m, n;
  V s[2];
  void h(V x, V y) { s[0] = x; s[1] = y; }
  void k(const V& x, const V& y) { s[0] = x; s[1] = y; }
  C(std::string x, std::string y, int) : sx(x), sy(y) {}
  std::string sx, sy;
};
REAL_EOF
real_case bugprone-easily-swappable-parameters "$TMP/real/swappable_used.cc" \
  "14:5"

echo "=== real: implicit_ctor_fields ==="
cat > "$TMP/real/implicit_ctor_fields.cc" <<'REAL_EOF'
#include <string>
struct C { virtual void f(); int k; };
struct G { std::string s; int k; }; G g;
struct J { std::string s; int k; J() = default; };
struct L { std::string s; long k; }; void f() { L l; }
struct U { std::string s; int k; }; void h() { U u{}; }
struct W { std::string s; int k = 0; };  W w;
REAL_EOF
real_case cppcoreguidelines-pro-type-member-init "$TMP/real/implicit_ctor_fields.cc" \
  "2:8 3:8 4:8 5:8"

echo "=== real: value_param_copied_once ==="
cat > "$TMP/real/value_param_copied_once.cc" <<'REAL_EOF'
#include <string>
#include <vector>
struct S { std::string s; std::vector<int> v; };
void take(std::string); void ref(const std::string&);
void a(std::string x) { std::string y = x; ref(y); }
void b(S& o, std::string x) { o.s = x; }
void c(std::string x) { take(x); }
std::string d(std::string x) { return x; }
void e(S o) { std::vector<S> v{o}; }
void f(std::vector<S>& v, S o) { v.push_back(o); }
void g(std::string x, int n) { for (int i = 0; i < n; ++i) take(x); }
void h(std::string x) { take(x); ref(x); }
void i(std::string x) { ref(x); take(x); }
void j(std::string x, bool c) { if (c) take(x); }
void k(const std::string x) { take(x); }
struct C { void m(std::string x) { s = x; } std::string s; static void n(std::string x) { take(x); } virtual void v(std::string x) { take(x); } };
void l(std::string x) { auto q = [&] { take(x); }; q(); }
void m(std::string x) { std::string y; y = x; }
void n(S o) { S p(o); }
REAL_EOF
real_case performance-unnecessary-value-param "$TMP/real/value_param_copied_once.cc" \
  "5:41 6:37 7:30 9:32 10:29 11:20 14:45 15:26 16:40 16:96 16:139 18:44 19:19"

echo "=== real: enum_size_extern_c ==="
cat > "$TMP/real/enum_size_extern_c.cc" <<'REAL_EOF'
struct S { int k; };
extern "C" { enum A { a1 }; typedef enum { b1 } B; }
enum D { d1 };
extern "C" { struct T { enum E { e1 } m; }; }
namespace n { extern "C" { enum F { f1 }; } }
REAL_EOF
real_case performance-enum-size "$TMP/real/enum_size_extern_c.cc" \
  "3:6"

echo "=== real: function_size_ctor ==="
cat > "$TMP/real/function_size_ctor.cc" <<'REAL_EOF'
struct B { B(int){} };
struct S : B {
  int a, b;
  S()
      : B(1),
        a(0),
        b(0) {
    a = 1;
  }
  S(char) try : B(1), a(0), b(0) {
    a = 2;
  } catch (...) {
  }
};
REAL_EOF
assert_eq "function-size on a constructor with initializers" "$("$BIN" '--config={Checks: "-*,readability-function-size", CheckOptions: {readability-function-size.LineThreshold: 1}}' "$TMP/real/function_size_ctor.cc" -- -std=c++17 2>&1 | grep -F '[readability-function-size]' | sed -E 's/^[^:]*:([0-9]+):([0-9]+):.*/\1:\2/' | tr '\n' ' ')" "4:3 10:3 "

echo "=== real: qualified_decl_names ==="
cat > "$TMP/real/qualified_decl_names.cc" <<'REAL_EOF'
namespace a { namespace b { void f(int x); } }
void a::b::f(int y) {}
namespace c::d { struct S { void m(int p); }; void S::m(int q) {} }
namespace { void g(int u); void g(int v) {} }
struct T { static void h(int k); };
void T::h(int z) {}
extern "C" { void e(int k); }
void e(int w) {}
REAL_EOF
real_case readability-inconsistent-declaration-parameter-name "$TMP/real/qualified_decl_names.cc" \
  "1:34 3:34 4:18 5:24 7:19"

echo "=== real: unknown key in a discovered .clang-tidy ==="
mkdir -p "$TMP/real/uk"
printf 'Checks: "-*,readability-magic-numbers"\nFooBar: 1\n' > "$TMP/real/uk/.clang-tidy"
echo 'int* p = 0;' > "$TMP/real/uk/a.cpp"
got=$("$BIN" '--checks=-*,modernize-use-nullptr' "$TMP/real/uk/a.cpp" -- -std=c++17 2>&1)
assert_contains "the unknown key is an error" "$got" "error: unknown key 'FooBar'"
assert_contains "the command line's checks still run" "$got" "[modernize-use-nullptr]"
assert_not_contains "the file's checks are not used" "$got" "readability-magic-numbers"

echo "=== real: decay_paren_conditional ==="
cat > "$TMP/real/decay_paren_conditional.cc" <<'REAL_EOF'
#include <string>
std::string h(const std::string&);
std::string f(int s, std::string x, bool g) {
  if (s) return h((s == 8 ? "d" : s == 2 ? "h" : "f") + x + "_rn");
  return h((g ? "d" : "f") + x);
}
REAL_EOF
real_case cppcoreguidelines-pro-bounds-array-to-pointer-decay "$TMP/real/decay_paren_conditional.cc" \
  "4:19"

echo "=== real: defaulted_may_throw ==="
cat > "$TMP/real/defaulted_may_throw.cc" <<'REAL_EOF'
struct Alloc { Alloc(); int* p; };
struct Base { Alloc a; };
struct Holder { Holder() = default; Base b; };
static Holder h1;
struct Plain { Plain() = default; int k; };
static Plain p1;
REAL_EOF
real_case cert-err58-cpp "$TMP/real/defaulted_may_throw.cc" \
  "4:15"

echo "=== real: deleted_default_ctor ==="
cat > "$TMP/real/deleted_default_ctor.cc" <<'REAL_EOF'
struct R { int& r; int n; virtual void f() {} };
struct C { const int c; int n; virtual void f() {} };
struct B0 { B0(int) {} virtual void g() {} };
struct D : B0 { using B0::B0; int n; };
struct F : B0 { F(const F&) = default; int n; };
struct G : B0 { int n; };
struct E { int n; virtual void f() {} };
REAL_EOF
real_case cppcoreguidelines-pro-type-member-init "$TMP/real/deleted_default_ctor.cc" \
  "1:8 2:8 6:8 7:8"
