# Per-check audit of hicpp-* to zircon-*. Expected lines are clang-tidy 23's.
mkdir -p "$TMP/audit2"

audit2_case() {
  local label="$1" checks="$2" file="$3" got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$checks" "$TMP/audit2/$file" -- -std=c++17 | sed -n "s#^.*/$file:##p" |
    grep ': warning: ' | sed 's/: warning: .*\[/ [/' | LC_ALL=C sort -t: -k1n -k2n)" || true
  assert_eq "audit2 $label" "$got" "$want"
}

cat > "$TMP/audit2/tok.cpp" <<'EOF'
#include <assert.h>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
namespace a { namespace b {
int c;
} }
struct S { int x; };
typedef decltype(nullptr) N;
int legacy(void);
void unnamed(int, char) {}
void sizes(std::vector<int> &v, std::string s, const std::string &r) {
  if (v.size() == 0) {}
  if (v.size()) {}
  if (!s.length()) {}
  if (0 != r.size()) {}
  if (s == "") {}
  bool keep = v.size() > 2 && !r.empty();
  for (std::size_t j = 0; j < v.size() && v[j]; ++j) {}
  (void)keep;
}
void strings(std::string s, std::string t) {
  std::string u = s.c_str();
  if (s.compare(t) == 0) {}
  if (0 == s.compare("x")) {}
  int order = s.compare(t);
  if (s.find("a") == 0) {}
  (void)order;
}
void smart(std::unique_ptr<S> p, std::unique_ptr<S> *pp) {
  p.get()->x = 1;
  (*p.get()).x = 2;
  if (p.get() != nullptr) {}
  p.reset(new S);
  std::unique_ptr<S> q(new S);
  std::shared_ptr<S> r = std::shared_ptr<S>(new S);
  (*pp)->x = 3;
}
void casts(int i, const int c, char *s) {
  int a = static_cast<int>(i);
  int b = (int)i;
  int d = int(c);
  char *t = static_cast<char *>(s);
  long e = static_cast<long>(i);
  bool f = static_cast<bool>(1);
  bool g = (bool)0;
  bool h = i;
}
struct B { bool on; B() : on(0) {} };
int *ptr_fn(bool);
bool flag_fn() { return 1; }
void literals(int x) {
  bool a = 1;
  int *p = 0;
  int *arr[] = {0, NULL};
  ptr_fn(0);
  if (p == 0) {}
  if (x == 0) {}
}
int *get();
int &ref();
void autos() {
  auto p = get();
  auto &r = ref();
  auto const q = get();
  auto *ok = get();
}
void traits() {
  bool x = std::is_integral<int>::value;
  typename std::remove_const<const int>::type y = 0;
  bool z = std::is_integral_v<int>;
}
int boolean(int x, bool a, bool b) {
  if (a == true) {}
  if (b != false) {}
  bool c = x > 0 ? true : false;
  if (false) {}
  if (a && true) {}
  if (x > 1) return true; else return false;
}
constexpr int k = 4;
int runtime();
void asserts(int v) {
  assert(sizeof(int) == 4);
  assert(k == 4);
  assert(2 > 1 && "why");
  assert(false);
  assert(v > 0);
  assert(runtime() == 0);
  assert(!"unreachable");
}
struct OnlyNew { void *operator new(std::size_t); };
struct OnlyDelete { void operator delete(void *); };
struct Both { void *operator new(std::size_t); void operator delete(void *); };
void redundant(int x, int y, bool q) {
  x < x;
  x - x;
  x / x;
  x & x;
  x | y;
  x + x;
  (x | 1) == (x | 1);
  q ? x : x;
  x < y && y > x;
}
void fp(void (*f)()) { (**f)(); (*f)(); }
void order(std::map<std::string, int, std::less<std::string>> &m, std::function<bool(int, int)> g = std::greater<int>()) {}
EOF
audit2_case 'tok' 'readability-container-size-empty,readability-redundant-string-cstr,readability-string-compare,readability-redundant-smartptr-get,modernize-make-unique,modernize-make-shared,readability-redundant-casting,modernize-use-bool-literals,modernize-use-nullptr,readability-qualified-auto,modernize-type-traits,readability-simplify-boolean-expr,misc-static-assert,misc-new-delete-overloads,misc-redundant-expression,modernize-redundant-void-arg,modernize-concat-nested-namespaces,readability-named-parameter,readability-redundant-function-ptr-dereference,modernize-use-transparent-functors' tok.cpp <<'EOF'
10:1 [modernize-concat-nested-namespaces]
15:12 [modernize-redundant-void-arg]
16:17 [readability-named-parameter]
18:7 [readability-container-size-empty]
19:7 [readability-container-size-empty]
20:8 [readability-container-size-empty]
21:12 [readability-container-size-empty]
22:7 [readability-container-size-empty]
28:19 [readability-redundant-string-cstr]
29:7 [readability-string-compare]
30:7 [readability-string-compare]
36:3 [readability-redundant-smartptr-get]
37:5 [readability-redundant-smartptr-get]
38:7 [readability-redundant-smartptr-get]
39:5 [modernize-make-unique]
40:22 [modernize-make-unique]
41:26 [modernize-make-shared]
45:11 [readability-redundant-casting]
46:11 [readability-redundant-casting]
48:13 [readability-redundant-casting]
50:12 [modernize-use-bool-literals]
51:12 [modernize-use-bool-literals]
54:30 [modernize-use-bool-literals]
56:25 [modernize-use-bool-literals]
58:12 [modernize-use-bool-literals]
59:12 [modernize-use-nullptr]
60:17 [modernize-use-nullptr]
60:20 [modernize-use-nullptr]
61:10 [modernize-use-bool-literals]
62:12 [modernize-use-nullptr]
68:3 [readability-qualified-auto]
70:3 [readability-qualified-auto]
74:12 [modernize-type-traits]
75:12 [modernize-type-traits]
79:12 [readability-simplify-boolean-expr]
80:12 [readability-simplify-boolean-expr]
81:20 [readability-simplify-boolean-expr]
82:7 [readability-simplify-boolean-expr]
83:12 [readability-simplify-boolean-expr]
84:21 [readability-simplify-boolean-expr]
89:3 [misc-static-assert]
90:3 [misc-static-assert]
91:3 [misc-static-assert]
97:24 [misc-new-delete-overloads]
98:26 [misc-new-delete-overloads]
101:5 [misc-redundant-expression]
102:5 [misc-redundant-expression]
103:5 [misc-redundant-expression]
104:5 [misc-redundant-expression]
107:11 [misc-redundant-expression]
108:9 [misc-redundant-expression]
111:25 [readability-redundant-function-ptr-dereference]
112:39 [modernize-use-transparent-functors]
112:101 [modernize-use-transparent-functors]
EOF

cat > "$TMP/audit2/sem.cpp" <<'EOF'
#include <optional>
#include <string>
#include <vector>
struct A { void operator=(const A &); };
struct B { B operator=(const B &); };
struct C { C &operator=(const C &) const; };
struct D { const D &operator=(const D &); };
struct E { E &operator=(E &); };
struct J { virtual J &operator=(const J &); };
struct M { M &&operator=(const M &); };
struct Fine { Fine &operator=(const Fine &); Fine &operator=(Fine &&); };
struct NT { std::string s; };
void throws(int x) {
  if (x == 1) throw new NT;
  if (x == 2) throw NT();
  NT local;
  if (x == 3) throw local;
  try {} catch (NT e) {}
  try {} catch (NT *e) {}
  try {} catch (const NT &e) {}
}
const int f() { return 1; }
const std::string g() { return ""; }
const int declared();
struct Member { NT a; ~Member(); };
struct Explicit { ~Explicit() noexcept(false); };
struct Copy { std::string s; Copy(const std::string &x) : s(x) {} };
struct Value { std::string s; Value(std::string x) : s(x) {} };
std::optional<std::string> wrap() { const std::string s = "b"; return s; }
std::string same() { const std::string s = "c"; return s; }
void vol() { volatile int v = 1; (void)v; }
struct Thrower { ~Thrower() noexcept(false); };
struct Holds { Thrower t; ~Holds(); };
struct Based : Thrower { ~Based(); };
EOF
audit2_case 'sem' 'misc-unconventional-assign-operator,misc-throw-by-value-catch-by-reference,readability-const-return-type,performance-noexcept-destructor,modernize-pass-by-value,performance-no-automatic-move,misc-const-correctness' sem.cpp <<'EOF'
4:12 [misc-unconventional-assign-operator]
5:12 [misc-unconventional-assign-operator]
6:12 [misc-unconventional-assign-operator]
7:12 [misc-unconventional-assign-operator]
8:12 [misc-unconventional-assign-operator]
9:12 [misc-unconventional-assign-operator]
10:12 [misc-unconventional-assign-operator]
14:21 [misc-throw-by-value-catch-by-reference]
17:21 [misc-throw-by-value-catch-by-reference]
18:17 [misc-throw-by-value-catch-by-reference]
19:17 [misc-throw-by-value-catch-by-reference]
22:1 [readability-const-return-type]
23:1 [readability-const-return-type]
27:35 [modernize-pass-by-value]
28:37 [modernize-pass-by-value]
29:71 [performance-no-automatic-move]
31:14 [misc-const-correctness]
33:27 [performance-noexcept-destructor]
34:26 [performance-noexcept-destructor]
EOF

