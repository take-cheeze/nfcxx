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
