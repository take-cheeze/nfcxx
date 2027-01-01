# modern: sourced by ../run.sh (uses $BIN, $TMP and the assert_ helpers).
# The expected lines are what clang-tidy 23 prints for each fixture.
echo "=== modern: ported modernize/performance/readability/misc checks ==="

# modern_case label checks std file: reads the expected lines from stdin
modern_case() {
  local want got
  want="$(cat)"
  got="$(cd "$TMP" && "$BIN" --checks="-*,$2" "$4" -- -std="$3" 2>/dev/null |
    grep 'warning:' | sed 's|^.*/||' | sort -t: -k2n -k3n || true)"
  assert_eq "modern $1" "$got" "$want"
}

cat > "$TMP/modern_il.cc" <<'EOF'
int helper(int a) { return a + 1; }
static int ok_static() { return 1; }
namespace { int anon_fn() { return 2; } struct AnonS { int x; }; }
int global_var = 0;
const int kConst = 1;
static int sv = 0;
extern int ev;
int ev = 3;
inline int inl() { return 0; }
constexpr int cex() { return 0; }
int declared_later(int);
int declared_later(int x) { return x; }
extern "C" int cfn() { return 0; }
template <class T> T tmpl(T v) { return v; }
struct S { int m(); static int sm; };
int S::m() { return 0; }
int S::sm = 0;
enum E { e1 };
enum class F { f1 };
using Al = int;
typedef struct { int q; } TD;
template <class T> struct TS { T v; };
template <> struct TS<int> { int v; };
union U { int a; };
namespace ns { void nsfn() {} struct N {}; class C; }
template int tmpl<int>(int);
template <class T> int tvar = 1;
auto lam = [] { return 1; };
thread_local int tl;
__attribute__((unused)) int attr_fn() { return 0; }
void operator delete(void*) noexcept {}
int main() { return 0; }
EOF
modern_case use-internal-linkage misc-use-internal-linkage c++17 modern_il.cc <<'EOF'
modern_il.cc:1:5: warning: function 'helper' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:4:5: warning: variable 'global_var' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:9:12: warning: function 'inl' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:10:15: warning: function 'cex' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:11:5: warning: function 'declared_later' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:14:22: warning: function 'tmpl' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:15:8: warning: struct 'S' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:18:6: warning: enum 'E' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:19:12: warning: enum 'F' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:21:9: warning: struct 'TD' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:22:27: warning: struct 'TS' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:24:7: warning: union 'U' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:25:21: warning: function 'nsfn' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:25:38: warning: struct 'N' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:27:24: warning: variable 'tvar' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:28:6: warning: variable 'lam' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_il.cc:30:29: warning: function 'attr_fn' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
EOF

cat > "$TMP/modern_tp.cc" <<'EOF'
template <class V> static int cap(const V &v) { return v.size(); }
template <class T, template <class> class U> struct TS { T t; };
static void f() { auto x = [](auto a) { return a; }; x(1); }
struct { int a; } obj;
EOF
modern_case internal-linkage-template-params misc-use-internal-linkage c++17 modern_tp.cc <<'EOF'
modern_tp.cc:2:53: warning: struct 'TS' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_tp.cc:4:19: warning: variable 'obj' can be made static or moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
EOF

cat > "$TMP/modern_fw.cc" <<'EOF'
struct A;
struct A { int x; };
struct B { int y; };
struct B;
typedef struct C { int z; } C_t;
EOF
modern_case internal-linkage-forward-tags misc-use-internal-linkage c++17 modern_fw.cc <<'EOF'
modern_fw.cc:3:8: warning: struct 'B' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
modern_fw.cc:5:16: warning: struct 'C' can be moved into an anonymous namespace to enforce internal linkage [misc-use-internal-linkage]
EOF

cat > "$TMP/modern_ncp.cc" <<'EOF'
struct B { virtual void v(int *p) { (void)*p; } };
int f1(int *p) { return *p; }
int f2(int *p) { *p = 1; return 0; }
void g(int *); void cg(const int *); void rg(int *&); void vg(void *);
int f3(int *p) { g(p); return 0; }
int f4(int *p) { cg(p); return 0; }
int *f5(int *p) { return p; }
int f6(char *p) { int n = 0; while (*p) { n++; ++p; } return n; }
int f7(int *p) { int *q = p; return *q; }
int f8(int *p) { const int *q = p; return *q; }
int f9(int *p) { return p[0] + p[1]; }
void f10(int *p) { p[0] = 1; }
void f11(int *p) { (*p)++; }
int f12(int *p) { return *(p + 1); }
int f13(float *p, int *unused) { return (int)*p; }
int f14(int *p, int *q) { return q - p; }
int f15(int *p) { if (p) return 1; return 0; }
struct C { int *m; C(int *p) : m(p) {} };
struct D { const int *m; D(int *p) : m(p) {} };
int f16(int *a, int i) { int &r = a[i]; return r; }
int f17(int *p) { const int &r = *p; return r; }
void f18(int *p) { delete p; }
void f19(int *p, int *o) { o = p; (void)*o; }
template <class T> int f20(int *p, T t) { t.foo(p); return *p; }
int f21(bool b, int *x, int *y) { return *(b ? x : y); }
void f22(int *p) { *p += 2; }
int f23(int *p);
int f23(int *p) { return *p; }
void over(const int *p); void over(int *p) { (void)*p; }
int f24(int *p) { auto l = [&] { *p = 1; }; l(); return 0; }
int f25(int *p) { auto l = [p] { return *p; }; return l(); }
int f26(unsigned char *s) { return s[0] == 0; }
int f27(int arr[]) { return arr[0]; }
int f28(int *p) { int s = 0; for (int i = 0; i < 3; ++i) s += p[i]; return s; }
EOF
modern_case non-const-parameter readability-non-const-parameter c++17 modern_ncp.cc <<'EOF'
modern_ncp.cc:2:13: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:10:13: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:14:14: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:15:16: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:17:14: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:19:33: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:21:14: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:22:15: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:23:23: warning: pointer parameter 'o' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:25:22: warning: pointer parameter 'x' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:25:30: warning: pointer parameter 'y' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:28:14: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:31:14: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:32:24: warning: pointer parameter 's' can be pointer to const [readability-non-const-parameter]
modern_ncp.cc:34:14: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
EOF

cat > "$TMP/modern_any.cc" <<'EOF'
#include <vector>
bool a1(std::vector<int> v) {
  for (int x : v) {
    if (x > 0) return true;
  }
  return false;
}
bool a2(const std::vector<int> &v) {
  for (const auto &x : v)
    if (x > 0)
      return false;
  return true;
}
std::vector<int> mk();
bool a3() { for (int x : mk()) { if (x) return true; } return false; }
bool a4(std::vector<int> v) { int n = 0; for (int x : v) { n++; if (x) return true; } return false; }
bool a5(std::vector<int> v) { for (int x : v) { x++; if (x) return true; } return false; }
bool a6(std::vector<int> v) { for (int x : v) { if (x) break; if (x) return true; } return false; }
bool a7(std::vector<int> v) { for (int x : v) { if (x) return true; else return x > 1; } return false; }
bool a8(std::vector<int> v) { for (int x : v) { if (x) return true; } int y = 0; return false; }
bool a9(int (&v)[3]) { for (int x : v) { if (x) return true; } return false; }
struct W { bool has(std::vector<int> &v) { for (int x : v) if (x == m) return true; return false; } int m; };
template <class T> bool t1(const T &v) { for (auto x : v) if (x) return true; return false; }
EOF
modern_case anyofallof readability-use-anyofallof c++17 modern_any.cc <<'EOF'
modern_any.cc:3:3: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any.cc:9:3: warning: replace loop by 'std::all_of()' [readability-use-anyofallof]
modern_any.cc:15:13: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any.cc:21:24: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any.cc:22:44: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any.cc:23:42: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
EOF

cat > "$TMP/modern_any2.cc" <<'EOF'
#include <vector>
#include <string>
struct Tk { bool is(int) const { return true; } bool is_text(const std::string &) const { return false; } };
namespace {
class F {
  std::vector<Tk> tokens;
  bool a() const {
    for (const auto &tk : tokens) {
      if (tk.is(1)) return true;
    }
    return false;
  }
  bool b() const {
    for (const auto &tk : tokens) {
      if (tk.is(1) || tk.is_text("struct")) {
        return false;
      }
    }
    return true;
  }
};
}
bool c(const std::vector<Tk> &v) {
  for (const auto &tk : v) {
    if (tk.is_text("x")) return true;
  }
  return false;
}
EOF
modern_case anyofallof-const-calls readability-use-anyofallof c++17 modern_any2.cc <<'EOF'
modern_any2.cc:8:5: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any2.cc:14:5: warning: replace loop by 'std::all_of()' [readability-use-anyofallof]
modern_any2.cc:24:3: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
EOF

cat > "$TMP/modern_any3.cc" <<'EOF'
#include <memory>
#include <vector>
#include <set>
#include <map>
struct T { int st; std::set<int> s; };
bool a(std::vector<std::unique_ptr<T>> &v) { for (auto &d : v) if (d->st) return true; return false; }
bool b(const std::vector<std::unique_ptr<T>> &v) { for (auto &d : v) if (d->st) return true; return false; }
bool c(std::vector<T *> &v) { for (auto &d : v) if (d->st) return true; return false; }
bool e(std::vector<std::unique_ptr<T>> &v) { for (const auto &d : v) if (d->st) return true; return false; }
bool f(std::vector<std::unique_ptr<T>> &v) { for (auto d = 0; auto &x : v) if (x->st) return true; return false; }
bool g(std::vector<T> &v) { for (auto &d : v) if (d.st) return true; return false; }
bool h(std::vector<std::shared_ptr<T>> &v, int x) { for (auto &d : v) if (d->s.count(x)) return true; return false; }
bool i(std::vector<std::pair<int, int>> &v) { for (auto &d : v) if (d.first) return true; return false; }
bool j(std::map<int, T *> &v) { for (auto &d : v) if (d.second->st != 1) return true; return false; }
bool k(std::vector<std::unique_ptr<T>> v) { for (auto d = v.begin(); d != v.end(); ++d) {} for (auto &d : v) if (d.get()) return true; return false; }
EOF
modern_case anyofallof-smart-pointers readability-use-anyofallof c++17 modern_any3.cc <<'EOF'
modern_any3.cc:8:31: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any3.cc:11:29: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any3.cc:12:53: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any3.cc:13:47: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any3.cc:14:33: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
modern_any3.cc:15:92: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
EOF

cat > "$TMP/modern_any5.cc" <<'EOF'
#include <vector>
int f(std::vector<int> &v) { for (int x : v) if (x) return true; return false; }
bool g(std::vector<int> &v) { for (int x : v) if (x) return true; return false; }
EOF
modern_case anyofallof-int-result readability-use-anyofallof c++17 modern_any5.cc <<'EOF'
modern_any5.cc:3:31: warning: replace loop by 'std::any_of()' [readability-use-anyofallof]
EOF

cat > "$TMP/modern_sv.cc" <<'EOF'
#include <string>
#include <string_view>
std::string a() { return "abc"; }
std::string b(int x) { return x ? "a" : "b"; }
std::string c() { return {}; }
std::string d() { return std::string(); }
std::string e(std::string_view v) { return std::string(v); }
std::string f(int x) { if (x) return "a"; return ""; }
std::string g() { return std::string("abc"); }
std::string h() { return std::string{"abc"}; }
std::string i() { return {"abc"}; }
std::string o(int) { return "a"; }
std::string o(char) { return "a"; }
std::string to_string(int) { return "a"; }
struct S { std::string name() const { return "S"; } virtual std::string v() { return "x"; } static std::string s() { return "s"; } };
std::wstring w() { return L"w"; }
std::u8string u8() { return u8"w"; }
const std::string cs() { return "a"; }
std::string both(int x) { std::string s; if (x) return s; return "a"; }
auto au() { return std::string(); }
template <class T> std::string tn() { return "t"; }
std::string sv(std::string_view v) { return v.data(); }
std::string lit() { using namespace std::literals; return "a"s; }
void take(std::string_view);
void use(std::string_view v, const std::string &s, const char *p) {
  take(std::string(v));
  take(std::string{s});
  take(std::string(p));
  take(std::string("lit"));
  take(std::string(v).c_str());
  take(std::string(s).data());
  take(std::string(p, 3));
  take(std::string(3, 'x'));
  std::string_view x = std::string(s);
  std::string_view y{std::string(v)};
  take(s);
  take(static_cast<std::string>(v));
  take((std::string)p);
  std::string keep(v); take(keep);
  take(std::string());
}
void ref() {
  const std::string &a = std::string("a");
  const std::string &b = "b";
  std::string &&c = std::string{};
  struct P { int x, y; };
  const P &d = P{1, 2};
  const P &e = {1, 2};
  P &&f = P();
  const int &g = int{1};
  const int &h = 1;
  const double &i = int(1);
  auto &&j = P{};
  const std::string_view &k = std::string_view("q");
  extern const std::string &mk();
  const std::string &l = mk();
  std::string l2; const std::string &m = l2;
  const P &n = P(d);
  const std::string &o = std::string("a") + "b";
}
EOF
modern_case string-view modernize-use-string-view,performance-string-view-conversions,readability-reference-to-constructed-temporary c++20 modern_sv.cc <<'EOF'
modern_sv.cc:3:1: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:4:1: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:5:1: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:6:1: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:8:1: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:11:1: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:15:12: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:15:100: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:16:1: warning: consider using 'std::wstring_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:17:1: warning: consider using 'std::u8string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:18:7: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:20:1: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:21:20: warning: consider using 'std::string_view' to avoid unnecessary copying and allocations [modernize-use-string-view]
modern_sv.cc:26:8: warning: redundant conversion to 'std::string' (aka 'basic_string<char>') and then back to '__sv_type' (aka 'basic_string_view<char, std::char_traits<char>>') [performance-string-view-conversions]
modern_sv.cc:27:8: warning: redundant conversion to 'std::string' (aka 'basic_string<char>') and then back to '__sv_type' (aka 'basic_string_view<char, std::char_traits<char>>') [performance-string-view-conversions]
modern_sv.cc:28:8: warning: redundant conversion to 'std::string' (aka 'basic_string<char>') and then back to '__sv_type' (aka 'basic_string_view<char, std::char_traits<char>>') [performance-string-view-conversions]
modern_sv.cc:29:8: warning: redundant conversion to 'std::string' (aka 'basic_string<char>') and then back to '__sv_type' (aka 'basic_string_view<char, std::char_traits<char>>') [performance-string-view-conversions]
modern_sv.cc:30:8: warning: redundant conversion to 'const std::basic_string<char>' and calling .c_str() and then back to 'std::string_view' (aka 'basic_string_view<char>') [performance-string-view-conversions]
modern_sv.cc:31:8: warning: redundant conversion to 'std::string' (aka 'basic_string<char>') and calling .data() and then back to 'std::string_view' (aka 'basic_string_view<char>') [performance-string-view-conversions]
modern_sv.cc:34:24: warning: redundant conversion to 'std::string' (aka 'basic_string<char>') and then back to '__sv_type' (aka 'basic_string_view<char, std::char_traits<char>>') [performance-string-view-conversions]
modern_sv.cc:35:22: warning: redundant conversion to 'std::string' (aka 'basic_string<char>') and then back to '__sv_type' (aka 'basic_string_view<char, std::char_traits<char>>') [performance-string-view-conversions]
modern_sv.cc:48:12: warning: reference variable 'e' extends the lifetime of a just-constructed temporary object 'const P', consider changing reference to value [readability-reference-to-constructed-temporary]
modern_sv.cc:49:7: warning: reference variable 'f' extends the lifetime of a just-constructed temporary object 'P', consider changing reference to value [readability-reference-to-constructed-temporary]
EOF

cat > "$TMP/modern_rf.cc" <<'EOF'
struct S { S() = default; S(int); S(int, int); int v = 0; };
struct D { D(); D(int); ~D(); };
namespace n { struct Q { Q(int, int); }; }
void f() {
  const S &a = S();
  const S &b = S(1);
  const S &c = S(1, 2);
  const S &d = S{1, 2};
  const S &e = 5;
  const S &g = {1, 2};
  const S &h = {};
  S &&i = S{};
  const D &j = D();
  const D &k = D(1);
  const n::Q &l = n::Q(1, 2);
  const n::Q &m = {1, 2};
  auto &&o = S(1, 2);
  static const S &p = S(3, 4);
  const S q = S(1, 2);
}
const S &glob = S(1, 2);
EOF
modern_case constructed-temporary readability-reference-to-constructed-temporary c++17 modern_rf.cc <<'EOF'
modern_rf.cc:9:12: warning: reference variable 'e' extends the lifetime of a just-constructed temporary object 'const S', consider changing reference to value [readability-reference-to-constructed-temporary]
modern_rf.cc:10:12: warning: reference variable 'g' extends the lifetime of a just-constructed temporary object 'const S', consider changing reference to value [readability-reference-to-constructed-temporary]
modern_rf.cc:11:12: warning: reference variable 'h' extends the lifetime of a just-constructed temporary object 'const S', consider changing reference to value [readability-reference-to-constructed-temporary]
modern_rf.cc:12:7: warning: reference variable 'i' extends the lifetime of a just-constructed temporary object 'S', consider changing reference to value [readability-reference-to-constructed-temporary]
modern_rf.cc:16:15: warning: reference variable 'm' extends the lifetime of a just-constructed temporary object 'const n::Q', consider changing reference to value [readability-reference-to-constructed-temporary]
EOF

cat > "$TMP/modern_ic2.cc" <<'EOF'
#include <vector>
#include <string>
#include <utility>
struct A { A(int); };
struct B { B(const int &); };
struct C { int v; }; struct CC { operator C() const; };
struct F { F(const char *); ~F(); };
struct G { G(const F &); };
void f(std::vector<int> &v, std::vector<const char *> &cs, std::vector<CC> &cc, std::vector<std::pair<int,int>> &pv, std::vector<F> &fv) {
  for (const A &x : v) {}
  for (const B &x : v) {}
  for (const C &x : cc) {}
  for (const std::pair<long,long> &x : pv) {}
  for (const std::pair<const int,int> &x : pv) {}
  for (const F &x : cs) {}
  for (const G &x : fv) {}
  for (const std::string &x : cs) {}
  for (const unsigned &x : v) {}
}
EOF
modern_case loop-conversion performance-implicit-conversion-in-loop c++17 modern_ic2.cc <<'EOF'
modern_ic2.cc:12:8: warning: the type of the loop variable 'x' is different from the one returned by the iterator and generates an implicit conversion; you can either change the type to the matching one ('const CC &' but 'const auto&' is always a valid option) or remove the reference to make it explicit that you are creating a new value [performance-implicit-conversion-in-loop]
modern_ic2.cc:13:8: warning: the type of the loop variable 'x' is different from the one returned by the iterator and generates an implicit conversion; you can either change the type to the matching one ('const std::pair<int, int> &' but 'const auto&' is always a valid option) or remove the reference to make it explicit that you are creating a new value [performance-implicit-conversion-in-loop]
modern_ic2.cc:14:8: warning: the type of the loop variable 'x' is different from the one returned by the iterator and generates an implicit conversion; you can either change the type to the matching one ('const std::pair<int, int> &' but 'const auto&' is always a valid option) or remove the reference to make it explicit that you are creating a new value [performance-implicit-conversion-in-loop]
modern_ic2.cc:16:8: warning: the type of the loop variable 'x' is different from the one returned by the iterator and generates an implicit conversion; you can either change the type to the matching one ('const F &' but 'const auto&' is always a valid option) or remove the reference to make it explicit that you are creating a new value [performance-implicit-conversion-in-loop]
modern_ic2.cc:18:8: warning: the type of the loop variable 'x' is different from the one returned by the iterator and generates an implicit conversion; you can either change the type to the matching one ('const int &' but 'const auto&' is always a valid option) or remove the reference to make it explicit that you are creating a new value [performance-implicit-conversion-in-loop]
EOF

cat > "$TMP/modern_mv.cc" <<'EOF'
#include <string>
#include <vector>
void use(const std::string &);
struct P { std::string a; };
void f1(std::string &out) { std::string s = "a"; out = s; }
void f2(std::string &out) { std::string s = "a"; out = s; use(s); }
void f3(std::string &out, std::string s) { out = s; }
void f4(std::string &out, const std::string &s) { out = s; }
void f5(std::string &out) { const std::string s = "a"; out = s; }
void f6(std::string &out) { static std::string s; out = s; }
void f7(std::string &out, bool c) { std::string s; if (c) out = s; }
void f8(std::string &out, bool c) { std::string s; if (c) { out = s; } use(s); }
void f9(std::string &out, int n) { std::string s; for (int i = 0; i < n; ++i) out = s; }
void f10(std::string &out, int n) { std::string s; out = s; for (int i = 0; i < n; ++i) {} }
void f11(std::string &out) { std::string s, t; out = s; t = s; }
void f12(std::vector<int> &o) { std::vector<int> v; o = v; }
void f13(int &o) { int v = 0; o = v; }
void f14(std::string &out) { std::string s; auto l = [&] { out = s; }; l(); }
void f15(P &o) { P p; o = p; }
struct M { std::string m; void g() { std::string s; m = s; } };
void f16(std::string &out, int n) { for (int i = 0; i < n; ++i) { std::string s; out = s; } }
void f17(std::string &out, int k) { std::string s; switch (k) { case 1: out = s; break; default: break; } }
EOF
modern_case use-std-move performance-use-std-move c++17 modern_mv.cc <<'EOF'
modern_mv.cc:16:57: warning: 'v' could be moved here [performance-use-std-move]
modern_mv.cc:19:27: warning: 'p' could be moved here [performance-use-std-move]
EOF

cat > "$TMP/modern_mv2.cc" <<'EOF'
#include <string>
#include <vector>
#include <memory>
struct U { U &operator=(const U &); U &operator=(U &&); };
struct V { V(); V(const V &); V(V &&); V &operator=(const V &) = default; V &operator=(V &&) = default; std::vector<int> m; };
void g1(U &o) { U u; o = u; }
void g2(V &o) { V u; o = u; }
void g3(std::string &o) { std::string u; o = u; }
void g4(std::wstring &o) { std::wstring u; o = u; }
void g5(std::shared_ptr<int> &o) { std::shared_ptr<int> u; o = u; }
void g6(std::vector<std::string> &o) { std::vector<std::string> u; o = u; }
struct W { std::string s; };
void g7(W &o) { W u; o = u; }
EOF
modern_case use-std-move-types performance-use-std-move c++17 modern_mv2.cc <<'EOF'
modern_mv2.cc:6:26: warning: 'u' could be moved here [performance-use-std-move]
modern_mv2.cc:7:26: warning: 'u' could be moved here [performance-use-std-move]
modern_mv2.cc:10:64: warning: 'u' could be moved here [performance-use-std-move]
modern_mv2.cc:11:72: warning: 'u' could be moved here [performance-use-std-move]
modern_mv2.cc:13:26: warning: 'u' could be moved here [performance-use-std-move]
EOF

cat > "$TMP/modern_mv4.cc" <<'EOF'
#include <vector>
#include <cstdint>
typedef std::vector<std::uint32_t> Mag;
struct Big { std::vector<int> d; bool neg; };
void a(Big &x, std::vector<int> r) { x.d = r; }
void b(Mag &o, Mag r) { o = r; }
void c(std::vector<uint32_t> &o, std::vector<uint32_t> r) { o = r; }
void d(std::vector<unsigned> &o, std::vector<unsigned> r) { o = r; }
struct B2 { std::vector<unsigned> d; };
void e(B2 &x, std::vector<unsigned> r) { x.d = r; }
void f(std::vector<int> *o, std::vector<int> r) { *o = r; }
void g(Big *x, std::vector<int> r) { x->d = r; }
void h(std::vector<std::vector<int>> &o, std::vector<int> r) { o[0] = r; }
typedef std::vector<int> VI;
void i(VI &o, VI r) { o = r; }
using VJ = std::vector<int>;
void j(VJ &o, VJ r) { o = r; }
EOF
modern_case use-std-move-aliases performance-use-std-move c++17 modern_mv4.cc <<'EOF'
modern_mv4.cc:5:44: warning: 'r' could be moved here [performance-use-std-move]
modern_mv4.cc:7:65: warning: 'r' could be moved here [performance-use-std-move]
modern_mv4.cc:8:65: warning: 'r' could be moved here [performance-use-std-move]
modern_mv4.cc:10:48: warning: 'r' could be moved here [performance-use-std-move]
modern_mv4.cc:11:56: warning: 'r' could be moved here [performance-use-std-move]
modern_mv4.cc:12:45: warning: 'r' could be moved here [performance-use-std-move]
EOF

cat > "$TMP/modern_bit.cc" <<'EOF'
#include <bitset>
#include <cstdint>
bool a(unsigned v) { return v && !(v & (v - 1)); }
bool b(unsigned v) { return v != 0 && !(v & (v - 1)); }
bool c(unsigned v) { return !(v & (v - 1)) && v > 0; }
bool d(unsigned long long v) { return 1 <= v && !((v - 1) & v); }
bool e(int v) { return v && !(v & (v - 1)); }
bool f(unsigned v, unsigned w) { return v && !(w & (w - 1)); }
int g(unsigned v) { return std::bitset<32>(v).count(); }
int h(uint64_t v) { return std::bitset<32>(v).count(); }
int i(int v) { return std::bitset<32>(v).count(); }
unsigned j(unsigned v) { return (v << 3) | (v >> 29); }
unsigned k(unsigned v) { return (v << 29) | (v >> 3); }
unsigned l(unsigned v) { return (v >> 29) | (v << 3); }
unsigned m(unsigned v) { return (v << 3) | (v >> 28); }
int n(unsigned char v) { return std::bitset<8>{v}.count(); }
EOF
modern_case use-std-bit modernize-use-std-bit c++20 modern_bit.cc <<'EOF'
modern_bit.cc:3:29: warning: use 'std::has_single_bit' instead [modernize-use-std-bit]
modern_bit.cc:4:29: warning: use 'std::has_single_bit' instead [modernize-use-std-bit]
modern_bit.cc:5:29: warning: use 'std::has_single_bit' instead [modernize-use-std-bit]
modern_bit.cc:6:39: warning: use 'std::has_single_bit' instead [modernize-use-std-bit]
modern_bit.cc:9:28: warning: use 'std::popcount' instead [modernize-use-std-bit]
modern_bit.cc:12:33: warning: use 'std::rotl' instead [modernize-use-std-bit]
modern_bit.cc:13:33: warning: use 'std::rotr' instead [modernize-use-std-bit]
modern_bit.cc:14:33: warning: use 'std::rotl' instead [modernize-use-std-bit]
modern_bit.cc:16:33: warning: use 'std::popcount' instead [modernize-use-std-bit]
EOF

cat > "$TMP/modern_fmt.cc" <<'EOF'
#include <string>
namespace absl { template <class... A> std::string StrFormat(const char *, const A &...); }
using absl::StrFormat;
void f(const char *p, int v) {
  auto a = absl::StrFormat("%d", v);
  auto b = StrFormat("%s %s", p, p);
  auto c = absl::StrFormat(p, v);
  auto d = absl::StrFormat("%n", &v);
  std::string e = absl::StrFormat("x");
}
EOF
modern_case use-std-format modernize-use-std-format c++20 modern_fmt.cc <<'EOF'
modern_fmt.cc:5:12: warning: use 'std::format' instead of 'StrFormat' [modernize-use-std-format]
modern_fmt.cc:6:12: warning: use 'std::format' instead of 'StrFormat' [modernize-use-std-format]
modern_fmt.cc:8:12: warning: unable to use 'std::format' instead of 'StrFormat' because '%n' is not supported in format string [modernize-use-std-format]
modern_fmt.cc:9:19: warning: use 'std::format' instead of 'StrFormat' [modernize-use-std-format]
EOF

cat > "$TMP/modern_sb.cc" <<'EOF'
#include <utility>
#include <map>
#include <tuple>
#include <string>
std::pair<int, int> get();
struct P2 { int first; int second; };
struct P3 { int first; int second; int third; };
void use(int, int);
void t1() { int a; int b; std::tie(a, b) = get(); use(a, b); }
void t2() { std::pair<int, int> p = get(); int x = p.first; int y = p.second; use(x, y); }
void t3() { auto p = get(); int x = p.first; int y = p.second; use(x, y); }
void t4() { auto p = get(); int x = p.first; int y = p.second; use(x, p.first); }
void t5(std::map<int, int> &m) { for (auto &p : m) { int k = p.first; int &v = p.second; use(k, v); } }
void t6(std::map<int, int> &m) { for (const auto &p : m) { const int &k = p.first; const int &v = p.second; use(k, v); } }
void t7(std::map<int, int> m) { for (auto p : m) { int k = p.first; int v = p.second; use(k, v); } }
void t8() { P2 p{1, 2}; int x = p.first; int y = p.second; use(x, y); }
void t9() { P3 p{1, 2, 3}; int x = p.first; int y = p.second; use(x, y); }
void t10() { const auto p = get(); const int x = p.first; const int y = p.second; use(x, y); }
void t11() { auto &&p = get(); int x = p.first; int y = p.second; use(x, y); }
void t12(std::pair<int,int> &q) { auto &p = q; auto &x = p.first; auto &y = p.second; use(x, y); }
void t13() { static auto p = get(); int x = p.first; int y = p.second; use(x, y); }
void t14(std::map<int, std::string> &m) { for (const auto &kv : m) { const auto &k = kv.first; const auto &v = kv.second; use(k, v.size()); } }
EOF
modern_case structured-binding modernize-use-structured-binding c++17 modern_sb.cc <<'EOF'
modern_sb.cc:9:27: warning: use a structured binding to decompose a pair [modernize-use-structured-binding]
modern_sb.cc:10:13: warning: use a structured binding to decompose a pair [modernize-use-structured-binding]
modern_sb.cc:11:13: warning: use a structured binding to decompose a pair [modernize-use-structured-binding]
modern_sb.cc:14:39: warning: use a structured binding to decompose a pair [modernize-use-structured-binding]
modern_sb.cc:18:14: warning: use a structured binding to decompose a pair [modernize-use-structured-binding]
modern_sb.cc:20:35: warning: use a structured binding to decompose a pair [modernize-use-structured-binding]
modern_sb.cc:22:48: warning: use a structured binding to decompose a pair [modernize-use-structured-binding]
EOF

cat > "$TMP/modern_co.cc" <<'EOF'
#include <coroutine>
#include <mutex>
struct Task { struct promise_type { Task get_return_object(); std::suspend_never initial_suspend(); std::suspend_never final_suspend() noexcept; void return_void(); void unhandled_exception(); std::suspend_always yield_value(int); }; };
struct [[clang::scoped_lockable]] My { My(); ~My(); };
std::mutex mu;
Task a() { std::lock_guard<std::mutex> g(mu); co_await std::suspend_always{}; }
Task b() { { std::scoped_lock g(mu); } co_await std::suspend_always{}; }
Task c() { co_await std::suspend_always{}; std::lock_guard<std::mutex> g(mu); }
Task d(int x) { std::scoped_lock l(mu); if (x) { co_yield 1; } }
Task e() { My m; for (;;) { co_await std::suspend_always{}; } }
Task f() { std::unique_lock<std::mutex> u(mu); co_await std::suspend_always{}; }
Task g(int x) { if (x) { std::lock_guard<std::mutex> g1(mu); } else { co_await std::suspend_always{}; } }
EOF
modern_case coroutine-raii misc-coroutine-hostile-raii c++20 modern_co.cc <<'EOF'
modern_co.cc:6:40: warning: 'g' persists across a suspension point of coroutine [misc-coroutine-hostile-raii]
modern_co.cc:9:34: warning: 'l' persists across a suspension point of coroutine [misc-coroutine-hostile-raii]
modern_co.cc:10:15: warning: 'm' holds a lock across a suspension point of coroutine and could be unlocked by a different thread [misc-coroutine-hostile-raii]
EOF

cat > "$TMP/modern_cyc.cc" <<'EOF'
int a();
int x = a();
int a() { return x; }
int y = y + 1;
extern int q;
int p = q;
int q = p;
int fr() { return fr(); }
struct S { static int m; static int n; };
int S::m = S::n;
int S::n = S::m;
int ok = 1;
int ok2 = ok;
int g() { static int s = g(); return s; }
int h(int);
int z = h(1);
int h(int k) { return k ? z : h(k - 1); }
EOF
modern_case static-init-cycle misc-static-initialization-cycle c++17 modern_cyc.cc <<'EOF'
modern_cyc.cc:2:5: warning: static variable initialization cycle detected involving 'x' [misc-static-initialization-cycle]
modern_cyc.cc:4:5: warning: static variable initialization cycle detected involving 'y' [misc-static-initialization-cycle]
modern_cyc.cc:6:5: warning: static variable initialization cycle detected involving 'p' [misc-static-initialization-cycle]
modern_cyc.cc:9:37: warning: static variable initialization cycle detected involving 'n' [misc-static-initialization-cycle]
modern_cyc.cc:14:22: warning: static variable initialization cycle detected involving 's' [misc-static-initialization-cycle]
modern_cyc.cc:16:5: warning: static variable initialization cycle detected involving 'z' [misc-static-initialization-cycle]
EOF

cat > "$TMP/modern_sus.cc" <<'EOF'
void set(int width, int height);
void copy(const char *source, const char *destination);
void named(int first, int second) {}
void idx(int index, int length);
void f(int width, int height, const char *src, const char *dest, int len, int i) {
  set(height, width);
  set(width, height);
  copy(dest, src);
  copy(src, dest);
  idx(len, i);
  int aaa = 0, bbb = 0;
  set(aaa, bbb);
}
void rect(int left, int top, int right, int bottom);
void g(int left, int top, int right, int bottom) {
  rect(top, left, right, bottom);
  rect(left, top, bottom, right);
}
void named2(double value, int count) {}
void h(int value, double count) { named2(count, value); }
struct T { void move(int from_x, int from_y); void go(int from_x, int from_y) { move(from_y, from_x); this->move(from_y, from_x); } };
EOF
modern_case suspicious-argument readability-suspicious-call-argument c++17 modern_sus.cc <<'EOF'
modern_sus.cc:6:3: warning: 1st argument 'height' (passed to 'width') looks like it might be swapped with the 2nd, 'width' (passed to 'height') [readability-suspicious-call-argument]
modern_sus.cc:8:3: warning: 1st argument 'dest' (passed to 'source') looks like it might be swapped with the 2nd, 'src' (passed to 'destination') [readability-suspicious-call-argument]
modern_sus.cc:16:3: warning: 1st argument 'top' (passed to 'left') looks like it might be swapped with the 2nd, 'left' (passed to 'top') [readability-suspicious-call-argument]
modern_sus.cc:17:3: warning: 3rd argument 'bottom' (passed to 'right') looks like it might be swapped with the 4th, 'right' (passed to 'bottom') [readability-suspicious-call-argument]
modern_sus.cc:20:35: warning: 1st argument 'count' (passed to 'value') looks like it might be swapped with the 2nd, 'value' (passed to 'count') [readability-suspicious-call-argument]
modern_sus.cc:21:81: warning: 1st argument 'from_y' (passed to 'from_x') looks like it might be swapped with the 2nd, 'from_x' (passed to 'from_y') [readability-suspicious-call-argument]
modern_sus.cc:21:109: warning: 1st argument 'from_y' (passed to 'from_x') looks like it might be swapped with the 2nd, 'from_x' (passed to 'from_y') [readability-suspicious-call-argument]
EOF

cat > "$TMP/modern_qa.cc" <<'EOF'
namespace n { struct X {}; template <class T> struct Y {}; typedef int I; enum E {}; }
using X = n::X;
using I = ::n::I;
using E = n::E;
typedef n::X X2;
using Z = n::X;
template <class T> using Y = n::Y<T>;
struct B { struct In {}; };
struct D : B { using In = B::In; };
struct F { using X = n::X; };
void f() { using n2 = int; using E = n::E; }
namespace m { using X = n::X; }
EOF
modern_case qualified-alias readability-redundant-qualified-alias c++17 modern_qa.cc <<'EOF'
modern_qa.cc:2:7: warning: type alias is redundant; use a using-declaration instead [readability-redundant-qualified-alias]
modern_qa.cc:3:7: warning: type alias is redundant; use a using-declaration instead [readability-redundant-qualified-alias]
modern_qa.cc:4:7: warning: type alias is redundant; use a using-declaration instead [readability-redundant-qualified-alias]
modern_qa.cc:9:22: warning: type alias is redundant; use a using-declaration instead [readability-redundant-qualified-alias]
modern_qa.cc:11:34: warning: type alias is redundant; use a using-declaration instead [readability-redundant-qualified-alias]
modern_qa.cc:12:21: warning: type alias is redundant; use a using-declaration instead [readability-redundant-qualified-alias]
EOF

cat > "$TMP/modern_tn.cc" <<'EOF'
#include <vector>
struct S { using type = int; };
namespace ns { template <class T> struct A { using type = T; }; }
typename S::type a;
typename ns::A<int>::type b;
typename std::vector<int>::iterator c;
template <class T> struct B {
  typename T::type m;
  typedef typename T::type t;
  using u = typename T::type;
  typename S::type n;
  typename T::type f(typename T::type x);
  void g() { typename T::type y = 0; typename std::vector<int>::size_type z = 0; }
};
template <class T> typename T::type h(typename T::type x);
template <class T> void i() { auto p = static_cast<typename T::type>(0); auto q = new typename T::type; typename std::vector<T>::iterator it; }
template <class T> struct C { std::vector<typename T::type> v; };
EOF
modern_case redundant-typename-17 readability-redundant-typename c++17 modern_tn.cc <<'EOF'
modern_tn.cc:4:1: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:5:1: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:6:1: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:11:3: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:13:38: warning: redundant 'typename' [readability-redundant-typename]
EOF

modern_case redundant-typename-20 readability-redundant-typename c++20 modern_tn.cc <<'EOF'
modern_tn.cc:4:1: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:5:1: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:6:1: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:8:3: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:9:11: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:10:13: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:11:3: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:12:3: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:12:22: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:13:38: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:15:20: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:16:52: warning: redundant 'typename' [readability-redundant-typename]
modern_tn.cc:16:87: warning: redundant 'typename' [readability-redundant-typename]
EOF

cat > "$TMP/modern_uc.cc" <<'EOF'
#include <type_traits>
template <class T> typename std::enable_if<std::is_integral<T>::value, int>::type a(T) { return 0; }
template <class T> std::enable_if_t<std::is_integral_v<T>> b(T) {}
template <class T, typename = std::enable_if_t<std::is_integral_v<T>>> void c(T) {}
template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0> void d(T) {}
template <class T, typename std::enable_if<std::is_integral_v<T>, int>::type = 0> void e(T) {}
template <class T> std::enable_if_t<std::is_integral_v<T>, T> *f(T) { return 0; }
template <class T> std::enable_if_t<std::is_integral_v<T>> g(T) {}
template <class T> std::enable_if_t<std::is_floating_point_v<T>> g(T) {}
template <class T> std::enable_if_t<std::is_integral_v<T>> h(T);
template <class T> void i(std::enable_if_t<std::is_integral_v<T>, T>) {}
struct S { template <class T, class = std::enable_if_t<std::is_integral_v<T>>> S(T) {} };
template <class T, class U = std::enable_if_t<true>> struct K {};
template <class T> auto j(T) -> std::enable_if_t<std::is_integral_v<T>> {}
template <class T> const std::enable_if_t<std::is_integral_v<T>, T> &k(T &t) { return t; }
template <class T> static inline std::enable_if_t<std::is_integral_v<T>> l(T) {}
EOF
modern_case use-constraints modernize-use-constraints c++20 modern_uc.cc <<'EOF'
modern_uc.cc:2:20: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:3:20: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:4:20: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:5:20: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:6:20: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:7:20: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:8:20: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:9:20: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:12:31: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:14:33: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:15:26: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
modern_uc.cc:16:34: warning: use C++20 requires constraints instead of enable_if [modernize-use-constraints]
EOF

cat > "$TMP/modern_c.c" <<'EOF'
int g;
int f(int *p) { return *p; }
static int h(void) { return g; }
EOF
modern_case c-language misc-use-internal-linkage,readability-non-const-parameter c11 modern_c.c <<'EOF'
modern_c.c:1:5: warning: variable 'g' can be made static to enforce internal linkage [misc-use-internal-linkage]
modern_c.c:2:5: warning: function 'f' can be made static to enforce internal linkage [misc-use-internal-linkage]
modern_c.c:2:12: warning: pointer parameter 'p' can be pointer to const [readability-non-const-parameter]
EOF

# Every declaration of a function, not only its definition.
mkdir -p "$TMP/redecl"
cat > "$TMP/redecl/r.cpp" <<'EOF'
#include <vector>
#define FN(name) static int name(int a)
namespace n {
FN(map_set);
FN(set_add) { return a; }
static bool shadow_wrap(int v);
void f() {
  extern int binop_builtin(int op);
  binop_builtin(1);
}
struct R {
  int run(int);
  int dim(const int* n) const;
  std::vector<int> dims(const int* n) const;
};
int R::run(int x) { return x; }
static bool shadow_wrap(int v) { return v; }
}
EOF
echo "=== trailing return type on redeclarations ==="
out="$("$BIN" --checks='-*,modernize-use-trailing-return-type' "$TMP/redecl/r.cpp" -- -std=c++17 |
  sed -n 's#^.*/r.cpp:\([0-9]*:[0-9]*\): warning: .*#\1#p' | LC_ALL=C sort -t: -k1n -k2n | tr '\n' ' ')"
assert_eq "trailing return redeclarations" "$out" '4:4 5:4 6:13 8:14 12:7 13:7 14:20 16:8 17:13 '

# `extern "C" {` in a comment or a literal opens no block.
mkdir -p "$TMP/externc"
cat > "$TMP/externc/e.cpp" <<'END'
// The braces of an `extern "C" {` piece are skipped.
const char *const kOpen = "extern \"C\" {";
int usage() { return 2; }
extern "C" {
int c_name() { return 0; }
}
int after() { return 1; }
END
echo "=== internal linkage past extern C in text ==="
out="$("$BIN" --checks='-*,misc-use-internal-linkage' "$TMP/externc/e.cpp" -- -std=c++17 |
  sed -n 's#^.*/e.cpp:\([0-9]*:[0-9]*\): warning: .*#\1#p' | LC_ALL=C sort -t: -k1n -k2n | tr '\n' ' ')"
assert_eq "internal linkage past extern C in text" "$out" '3:5 7:5 '

# Value-initialized returns, and defaults of lambdas and delegating constructors.
mkdir -p "$TMP/retdef"
cat > "$TMP/retdef/t.cpp" <<'EOF'
#include <string>
#include <vector>
struct Result { Result(); Result(int); int v; };
struct R {
  explicit R(bool a, bool b = false, bool c = false) {}
  R(int a, const char *m = nullptr) : R(a != 0) {}
};
void f() {
  auto def = [&](int o, void *data = nullptr) {};
  auto bin = [](bool neg2 = false, int x = 1) {};
}
Result r1() { return Result(); }
std::string r2() { return std::string(); }
std::vector<int> r3(int x) { if (x) return std::vector<int>(); return std::vector<int>(x); }
Result r4() { return Result{}; }
Result r5(int x) { return Result(x); }
struct A { int a, b; };
A r6() { return A(); }
int r7() { return int(); }
EOF
echo "=== value-initialized returns and lambda defaults ==="
out="$("$BIN" --checks='-*,fuchsia-default-arguments-declarations' "$TMP/retdef/t.cpp" -- -std=c++17 |
  sed -n 's#^.*/t.cpp:\([0-9]*:[0-9]*\): warning: .*#\1#p' | LC_ALL=C sort -u -t: -k1n -k2n | tr '\n' ' ')"
assert_eq "fuchsia-default-arguments-declarations" "$out" '5:22 5:38 6:12 9:25 10:17 10:36 '
out="$("$BIN" --checks='-*,modernize-return-braced-init-list' "$TMP/retdef/t.cpp" -- -std=c++17 |
  sed -n 's#^.*/t.cpp:\([0-9]*:[0-9]*\): warning: .*#\1#p' | LC_ALL=C sort -u -t: -k1n -k2n | tr '\n' ' ')"
assert_eq "modernize-return-braced-init-list" "$out" '12:22 13:27 14:44 16:27 18:17 '

# A variable of an alias of lock_guard is a lock too.
{
  cat >"$TMP/lock.cpp" <<'X'
#include <mutex>
using Lock = std::lock_guard<std::mutex>;
typedef std::lock_guard<std::mutex> L2;
std::mutex m, m2;
void f() { Lock g(m); }
void h() { L2 g{m}; }
void i() { Lock g(m); Lock g2(m2); }
struct S { Lock *p; void k(Lock &l); };
X
  out=$("$BIN" --checks='-*,modernize-use-scoped-lock' "$TMP/lock.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "scoped lock through an alias" "$out" "2:14 3:9 5:12 6:12 7:12 "
}
