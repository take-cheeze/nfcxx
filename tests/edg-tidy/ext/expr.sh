# expr: sourced by ../run.sh (uses $BIN, $TMP and the assert_ helpers).
# Expected positions are clang-tidy 23's.

# expr_case CHECK FILE EXPECTED-LINE:COL...
expr_case() {
  local check="$1" file="$2" got
  got=$("$BIN" --semantic "--checks=-*,$check" "$file" -- -std=c++17 2>&1 | grep -F "[$check]" |
    sed -E 's/^[^:]*:([0-9]+):([0-9]+):.*/\1:\2/' | sort -t: -k1,1n -k2,2n | tr '\n' ' ' || true)
  assert_eq "$check in $(basename "$file")" "${got% }" "$3"
}

cat > "$TMP/chained.cpp" <<'EXPR_EOF'
#include <vector>
#define LT(a,b) a < b
#define IN(a,b,c) (a < b < c)
struct V { bool operator<(const V &) const; };
struct P { int x; int size() const; };
bool f(int a, int b, int c, std::vector<int> v, P p, V u, V w) {
  bool r = a < b < c;
  r = (a < b) < c;
  r = a < b == c < a;
  r = a == b < c;
  r = a == b == c;
  r = p.x < v[0] <= p.size();
  r = a < b && b < c;
  r = static_cast<int>(a < b) < c;
  r = LT(a, b) < c;
  r = IN(a, b, c);
  r = (u < w) < true;
  r = a + b < c > 0;
  r = !(a < b) < c;
  r = a < b != true;
  return r;
}
template <class T> bool g(T a, T b, T c) { return a < b < c; }
bool h() { return g(1,2,3); }
EXPR_EOF
expr_case bugprone-chained-comparison "$TMP/chained.cpp" \
  "7:12 9:7 10:7 11:7 12:7 15:10 16:10 18:7 20:7 23:51"

cat > "$TMP/concat.cpp" <<'EXPR_EOF'
#include <string>
#include <vector>
struct N { std::string name; };
std::string cat(const std::string &);
void f(std::string a, std::string b, std::vector<std::string> v, N n) {
  std::string s, t = a + " " + b;
  s = s + a;
  for (int i = 0; i < 3; ++i) {
    s = s + a;
    s = a + s;
    s = s + "x" + b;
    s = a + b;
    s += a;
    s += a + b;
    s += a + "y";
    t = "p" + a + "q" + b + "r";
    t = n.name + "q" + n.name;
    t = n.name + a;
    cat(a + "/");
    cat((a + "/" + b).c_str());
    std::string u = a + ", " + b + ')';
    t = std::to_string(i) + " * " + t;
    t = t.empty() ? a : a + " + " + t;
    std::wstring w; w = w + L"z";
  }
  int k = 0;
  while (k++ < 2) s = s + 'c';
  do { s = s + a; } while (--k);
  for (auto &x : v) t = x + "," + x;
  for (auto &x : v) { auto l = [&] { s = s + x; }; l(); }
}
template <class T> void g(std::string s, int x) { for (;x;) { s = s + "t"; } }
EXPR_EOF
expr_case performance-inefficient-string-concatenation "$TMP/concat.cpp" \
  "9:5 10:5 11:5 11:17 16:23 20:18 21:30 22:5 23:5 23:35 24:21 27:19 28:8 29:33 30:38 32:63"

cat > "$TMP/qauto.cpp" <<'EXPR_EOF'
#include <vector>
#include <string>
struct S { int *p; int *get() const; const int *cget() const; std::vector<int*> v; std::vector<S> items; };
int *gp(); typedef int *IP; IP ip(); void fn();
void f(S s, const S cs, std::vector<int *> v, std::vector<S> items, int x) {
  auto a = gp();
  auto b = s.get();
  auto c = s.cget();
  const auto d = gp();
  auto e = &x;
  auto g = &cs;
  auto h = new int;
  auto i = ip();
  auto j = v[0];
  auto k = s.p;
  for (auto l : v) {}
  for (auto &m : v) {}
  for (const auto &m2 : v) {}
  for (auto &n : items) {}
  for (auto &n2 : s.items) {}
  auto &o = items[0];
  auto &&o2 = items[0];
  auto &o3 = v[0];
  auto const o4 = gp();
  auto o5 = static_cast<int *>(nullptr);
  auto o6 = fn;
  auto o7 = &fn;
  auto o8 = nullptr;
  auto o9 = "str";
  auto [p1, p2] = std::pair<int*, int>{};
  auto *q = gp();
  auto q2 = v.begin();
  auto q3 = v.data();
  auto q4 = std::string().c_str();
  auto q5 = x ? gp() : nullptr;
}
void g2(S *ps) { for (auto &z : ps->items) { auto &zz = z; } auto &r = *ps; }
EXPR_EOF
expr_case readability-qualified-auto "$TMP/qauto.cpp" \
  "6:3 7:3 8:3 9:3 10:3 11:3 12:3 13:3 14:3 15:3 16:8 24:3 25:3 29:3 33:3 34:3 35:3"

cat > "$TMP/use_auto.cpp" <<'EXPR_EOF'
#include <vector>
#include <string>
#include <map>
#include <cstddef>
namespace ns { struct Widget { int x; }; template <class T> struct Box {}; }
struct Cell {}; struct Array { int n; };
typedef long long wide_t;
ns::Widget *gw = static_cast<ns::Widget *>(nullptr);
struct M { Array *a = new Array; };
void f(void *v, int i, std::vector<int> &vec, const void *cv, std::map<int,int> &m) {
  Array *a = static_cast<Array *>(v);
  const Array *b = static_cast<const Array *>(cv);
  const Array *b2 = static_cast<Array *>(v);
  Array *const b3 = reinterpret_cast<Array *>(v);
  ns::Widget *w = static_cast<ns::Widget*>(v);
  ns::Box<int> *bx = new ns::Box<int>();
  ns::Widget *w2 = new ns::Widget;
  Cell *c = new Cell;
  Array *d = new Array[3];
  double len = static_cast<double>(i), e = 0;
  double x = static_cast<double>(i), y = static_cast<double>(i);
  double z = static_cast<double>(i) / 2;
  float fl = static_cast<float>(i);
  std::size_t n = static_cast<std::size_t>(i);
  for (std::size_t k = static_cast<std::size_t>(i); k < n; ++k) {}
  unsigned u = static_cast<unsigned>(i);
  unsigned char uc = static_cast<unsigned char>(i);
  wide_t wt = static_cast<wide_t>(i);
  long long ll = static_cast<long long>(i);
  Array *g = (Array *)v;
  double h = double(i);
  double h2 = (double)i;
  Array *j(static_cast<Array *>(v));
  Array *j2{static_cast<Array *>(v)};
  Array *k2 = static_cast<Array *>(v), *k3 = static_cast<Array *>(v);
  static Array *st = new Array;
  Array &r = static_cast<Array &>(*a);
  Array r2 = static_cast<Array &>(*a);
  std::string str = std::string("x");
  std::vector<int>::iterator it = vec.begin();
  std::vector<int>::const_iterator ci = vec.begin();
  std::map<int,int>::iterator mi = m.find(1);
  for (std::vector<int>::iterator q = vec.begin(); q != vec.end(); ++q) {}
  std::vector<int>::iterator a1 = vec.begin(), a2 = vec.end();
  std::vector<int>::iterator a3;
  auto ok = static_cast<Array *>(v);
  if (Array *q = static_cast<Array *>(v)) {}
  switch (i) { case 1: Array *s = static_cast<Array *>(v); }
  Array *t = i ? static_cast<Array *>(v) : nullptr;
  Array *tt = static_cast<Array *>(v)->n ? a : a;
  volatile double vd = static_cast<double>(i);
}
EXPR_EOF
expr_case modernize-use-auto "$TMP/use_auto.cpp" \
  "11:3 12:9 14:3 15:3 16:3 17:3 19:3 21:3 23:3 24:3 25:8 26:3 27:3 28:3 29:3 30:3 31:3 32:3 33:3 35:3 36:10 37:3 40:3 41:3 42:3 43:8 44:3 47:7 48:24 51:12"

cat > "$TMP/use_auto_template.cpp" <<'EXPR_EOF'
#include <algorithm>
#include <cstddef>
#include <memory>
struct Range { int a; };
template <class T> T *alloc(int);
template <class T> T alloc2(int);
struct I { template <class T> T *alloc(int); } *ip;
void f(int k, int n, char *s) {
  Range *r = ip->alloc<Range>(1);
  Range *r2 = alloc<Range>(1);
  std::size_t size2 = static_cast<std::size_t>(std::max(k, n));
  const std::size_t size3 = static_cast<std::size_t>(k);
  Range r3 = alloc2<Range>(1);
  unsigned long r4 = alloc2<unsigned long>(1);
  std::shared_ptr<Range> sp = std::make_shared<Range>();
  const char *b = (const char *)&s[k];
  Range *r5 = ::alloc<Range>(1);
  Range *r6 = alloc<Range>(1)->a ? r : r2;
}
EXPR_EOF
expr_case modernize-use-auto "$TMP/use_auto_template.cpp" \
  "9:3 10:3 11:3 12:9 13:3 14:3 17:3"

# The length limit (5, stars not counted) holds for `new` too.
printf 'struct Cell {};\nvoid f() {\n  int *p = new int(3);\n  int s = static_cast<int>(3.5);\n  Cell *c = new Cell;\n}\n' > "$TMP/use_auto_short.cpp"
expr_case modernize-use-auto "$TMP/use_auto_short.cpp" ""

# Functional casts of arithmetic types, and casts after `>`.
cat > "$TMP/casts.cpp" <<'EXPR_EOF'
#include <cstdint>
#include <cstddef>
#include <string>
typedef long wide_t; using u8 = unsigned char; struct S { S(int); }; enum E { A };
template <class T> struct B { static const int v = 1; };
void sink(long);
extern "C" { void g(double d) { int i = int(d); } }
void f(double d, std::string s, char *p, int k) {
  int a = int(d);
  auto b = std::uint64_t(1);
  auto c = uint8_t(d);
  auto e = wide_t(d);
  auto f = u8(d);
  S x = S(1);
  E y = E(1);
  auto g = std::size_t(k) + 1;
  int h = k > (long)s.size();
  auto j = unsigned(d);
  auto l = std::string(p);
  auto m = int{1};
  auto n = int();
  sink(long(k));
  int arr[int('v')];
  auto o = std::int64_t(1900);
  auto q = char(k);
  auto r = bool(k);
}
struct M { int v; M() : v(int(2.5)) {} };
void g2(std::string s, int k, long n, int *a) { int h = k > (long)s.size(); auto v = (std::streamsize)n; int w = a[(size_t)~k]; }
EXPR_EOF
expr_case google-readability-casting "$TMP/casts.cpp" \
  "9:11 10:12 11:12 12:12 13:12 16:12 17:15 18:12 22:8 23:11 24:12 25:12 26:12 28:27 29:61 29:86 29:116"

# Operands count by their type before the usual conversions.
cat > "$TMP/bitwise.cpp" <<'EXPR_EOF'
#include <cstdint>
enum U1 { P_A = 1, P_B = 2 };
enum : std::uint8_t { P_C = 1, P_D = 2 };
enum class E : int { X = 1 };
const int K = 5; constexpr unsigned M = 3;
void f(char *s, int i, int c, unsigned u, std::uint8_t fl, std::uint32_t w, U1 un, long long q, bool b) {
  int a = s[i] | 0x20;
  a = c >> 6;
  a = c & 63;
  unsigned long long z = 1ULL << (c & 63);
  a = fl & P_A;
  a = fl & P_C;
  a = u & 1;
  a = u & i;
  a = ~c;
  a = ~fl;
  a = ~5;
  a = fl | 8;
  a = P_A | P_B;
  a = P_A | 8;
  a = K & 3;
  a = un & 1;
  a = b & 1;
  a = w >> 3;
  a = w << i;
  a = i << u;
  a |= c;
  a &= 1;
  u |= 1;
  u <<= 2;
  a = fl >> 2;
  a = 1 << 2;
  a = s[0] & 1;
  a = c >> u;
  a = sizeof(int) | 3;
}
#include <array>
#include <vector>
struct C { int v[3]; };
int f(std::vector<std::array<int, 4>> &lits, std::vector<char> &in, const std::vector<char> &small, std::vector<C> &f2, int r, int k, const char *s) {
  int a = lits[k][0] >> 8;
  in[0] &= small[0];
  lits[0][1] |= r << 8;
  C c = f2[~r];
  if (a > 0) { a = k >> 2; }
  return a + c.v[0] + static_cast<char>(s[k] | 0x20);
}
EXPR_EOF
expr_case bugprone-signed-bitwise "$TMP/bitwise.cpp" \
  "7:11 8:7 9:7 10:34 10:35 13:11 14:11 15:8 17:8 18:12 20:13 21:7 22:12 23:11 24:12 25:12 26:7 27:3 28:3 29:8 30:9 31:13 32:7 33:7 34:7 35:21 41:11 42:3 43:3 43:17 44:13 45:20 46:41"

# Parenthesized operands, implicit `this` and returned references.
cat > "$TMP/implicit_bool.cpp" <<'EXPR_EOF'
struct V { int *stack; bool whole; };
struct G { int *stack; ~G() { if (stack) return; } };
void f(int *lang, int *al, int fl) {
  if (lang && al) return;
  if (!lang) return;
  if ((fl & 1) || ((fl ^ 2) & 4)) return;
}
struct R { int &at(int); };
struct M { int *p; int n; void g(R &r) { if (p) return; if ((n & 1) && r.at(0)) return; } };
EXPR_EOF
expr_case readability-implicit-bool-conversion "$TMP/implicit_bool.cpp" \
  "2:35 4:7 4:15 5:8 6:7 6:19 9:46 9:61 9:72"

# Shifts are not ranked; an outer pair of parentheses does not cover an inner mix.
cat > "$TMP/math.cpp" <<'EXPR_EOF'
int g(int);
void f(int a, int b, int c, int d, double x, int *p, unsigned long long u) {
  int r = a * b + c;
  r = a + b * c - d;
  r = (a * b + c) / 5;
  r = (a * b) + c;
  r = a << 8 | b;
  r = a & b | c;
  r = a ^ b & c;
  r = a | b << 2;
  r = a + b << 2;
  r = a * b << 2;
  r = a && b || c;
  r = a + b < c * d;
  r = a * b / c + d;
  r = a / b * c;
  r = a % b - c;
  r = g(a * b + c);
  r = p[a * b + c];
  r = ((a * b) + c) * d;
  r = -a * b + c;
  r = static_cast<int>(x) * 2 + 1;
  r = (a + b) * c + d;
  r = sizeof(int) * a + 1;
  r = 2 * 3 + 4;
  r += a * b;
  r = a ? b * c + d : d - a * b;
  double y = x * x + x / 2;
  r = p[0] + *p * 2;
}
EXPR_EOF
expr_case readability-math-missing-parentheses "$TMP/math.cpp" \
  "3:11 4:11 5:8 8:7 9:11 15:7 17:7 18:9 19:9 21:7 22:7 23:7 24:7 25:7 27:11 27:27 28:14 28:22 29:14"

# Temporaries and implicit conversions handed to push.
cat > "$TMP/emplace.cpp" <<'EXPR_EOF'
#include <vector>
#include <string>
#include <utility>
#include <deque>
struct Agg { int a, b; };
struct Ctor { Ctor(int); Ctor(int, int); Ctor(); };
struct Def { int a = 0; };
struct V { V(); int x; };
struct Holder { std::vector<Ctor> cs; std::vector<std::pair<int, int>> ps; std::vector<V> vs; std::vector<std::string> ss; };
void f(std::vector<Agg> &ag, std::vector<Ctor> &c, std::vector<std::pair<int,int>> &p, std::vector<Def> &d, int i, Ctor x, const char *s, std::vector<std::string> &ss, Holder &h) {
  ag.push_back(Agg{1, 2});
  ag.push_back({1, 2});
  c.push_back(Ctor(1));
  c.push_back(Ctor{1, 2});
  c.push_back({1, 2});
  c.push_back(i);
  c.push_back(x);
  c.push_back(Ctor());
  p.push_back({1, 2});
  p.push_back(std::pair<int,int>(1, 2));
  p.push_back(std::make_pair(1, 2));
  d.push_back(Def());
  d.push_back(Def{});
  d.push_back({});
  ss.push_back(std::string("a"));
  ss.push_back(s);
  ss.push_back("x");
  ss.push_back({s, 1});
  h.cs.push_back(Ctor(2));
  h.ps.push_back({i, i});
  h.vs.push_back(V());
  h.ss.push_back(std::string());
}
struct S { std::vector<V> vs; void g(V v) { vs.push_back(V()); vs.push_back(v); this->vs.push_back(V{}); } };
struct Q { Q(int); }; struct R { std::vector<Q> qs; void g() { qs.push_back(Q(1)); } };
EXPR_EOF
expr_case modernize-use-emplace "$TMP/emplace.cpp" \
  "13:5 14:5 15:5 16:5 18:5 19:5 20:5 21:5 22:5 25:6 26:6 27:6 28:6 29:8 30:8 31:8 32:8 34:48 34:90 35:67"

# Temporaries and implicit conversions handed to push.
cat > "$TMP/emplace2.cpp" <<'EXPR_EOF'
#include <vector>
#include <string>
#include <memory>
#include <set>
#include <stack>
#include <list>
struct Ctor { Ctor(int); Ctor(int, int); Ctor(); Ctor(int *); };
void f(std::vector<std::vector<int>> &vv, std::vector<std::unique_ptr<int>> &u, std::vector<Ctor> &c, std::set<Ctor> &sc, std::stack<Ctor> &st, std::list<Ctor> &l, std::vector<int> &vi, int n) {
  vv.push_back({1, 2});
  vv.push_back(std::vector<int>(3, 1));
  vv.push_back(std::vector<int>{1, 2});
  vv.push_back({});
  u.push_back(std::unique_ptr<int>(new int(1)));
  u.push_back(std::make_unique<int>(1));
  c.push_back(new int(1));
  c.push_back(Ctor(new int(1)));
  st.push(Ctor(1));
  l.push_front(Ctor(1));
  c.push_back({});
  c.push_back(n ? Ctor(1) : Ctor(2));
  vi.push_back(int(3));
}
EXPR_EOF
expr_case modernize-use-emplace "$TMP/emplace2.cpp" \
  "10:6 12:6 17:6 18:5 19:5"

# misc-const-correctness: conditions, several declarators, names from using-
# declarations, classes written with their bodies, forwarding references.
cat > "$TMP/const-locals.cpp" <<'EXPR_EOF'
#include <string>
#include <vector>
std::string reg(); double g(); int fi(); int *fp(); void use(int); void use(double); void use(const std::string&);
struct P { int made; }; P *findp();
struct Section { int n; void touch(); };
void multi() {
  double f[7], off = g();
  f[0] = off; use(f[0]);
  std::string r = reg(), neg = reg();
  use(r); neg += "x";
  std::string r2 = reg(), neg2 = reg();
  r2 += "x"; use(neg2);
  std::string r3 = reg(), neg3 = reg();
  use(r3); use(neg3);
  std::size_t len, have = fi();
  len = 1; use((int)have + (int)len);
}
void cond() {
  if (P *m = findp()) use(m->made);
  if (P *m2 = findp(); m2) use(m2->made);
  if (int n = fi() ? 0 : 3) use(n);
  while (P *w = findp()) use(w->made);
  switch (int s = fi()) { default: use(s); }
  for (int i = 0; int j = fi(); ) use(j + i);
}
void loops(std::vector<Section> &sections, std::vector<int> &cs) {
  for (Section &s : sections) use(s.n);
  for (Section &s : sections) s.touch();
  int at = 0;
  for (int gg : cs) cs.emplace_back(gg + (at += 16));
  for (int gg : cs) use(gg), at += 8;
}
#define OP(name, expr) case name: { int x = fi(); use(expr); break; }
void macro(int k) {
  switch (k) {
    OP(1, x + 1)
    OP(2, x - 1)
  }
}
void lam(std::vector<long> &d) {
  auto work = [&] { use(1); };
  work();
  auto S = [&](long x) { return x + 1; };
  use((int)S(1));
  for (long x : d) use((int)S(x));
}
void st(const char *ix, const char *saved) {
  struct RestoreIx { const char*& r; const char* v; ~RestoreIx() { r = v; } } restore_ix{ix, saved};
  struct Literals {
    int a = 0;
  } literals;
  use(literals.a);
  struct {
    const char *n; int v;
  } getters[] = {{"a", 0}, {"b", 1}};
  for (auto &gt : getters) use(gt.v);
  struct { const char *n; int v; } one = {"a", 1};
  use(one.v);
  struct N { const char *n; int v; } two[] = {{"a", 0}};
  use(two[0].v);
  struct N three[] = {{"a", 0}};
  use(three[0].v);
  N four[2] = {};
  use(four[0].v);
  P six[] = {{1}, {2}};
  use(six[0].made);
}
EXPR_EOF
expr_case misc-const-correctness "$TMP/const-locals.cpp" \
  "7:3 9:3 13:3 15:3 19:7 20:7 21:7 22:10 23:11 24:8 24:19 27:8 30:8 31:8 36:5 37:5 40:10 41:3 43:3 45:8 48:3 49:3 56:8 57:3 59:3 61:3 63:3 65:3"

cat > "$TMP/const-decls.cpp" <<'EXPR_EOF'
int *fp(); int fi(); struct S{int v;}; 
void m(int *o){
  int x, y = 2;
  x = y;
  int *p = o, q = 2;
  *p = q; p = o;
  int *p2, q2 = 2;
  p2 = o; *p2 = q2;
  int u = 1, *w = o;
  u++; *o = *w;
  int &r = *o, z = 2;
  r++; *o = z;
  const int &cr = *o, z2 = 2;
  *o = z2 + cr;
  int *a1 = o, *a2 = o;
  *a1 = 1; *o = *a2;
  int v1 = 1, &v2 = v1;
  *o = v1 + v2;
  S s1, s2 = {2};
  s1.v = 1; *o = s2.v;
  int arr[2], n = 2;
  arr[0] = n;
  for (int i = 0, e = fi(); i < e; ++i) {}
}
void use(int);
void m2(int *o){
  const int *cp = o, z = 2;
  cp = o; use(z);
  int *const pc = o, z3 = 2;
  *pc = z3;
  int x = 1, *cp2 = o;
  use(x + *cp2);
  int *p = o, *q = o;
  *p = 1; use(*q);
  int *p5 = o, q5 = 2;
  use(*p5 + q5);
  extern int ex; int after = ex;
  use(after);
  int w, v = 3;
  w = 1; use(v + w);
  static int st, st2 = 3;
  st = st2;
}
EXPR_EOF
expr_case misc-const-correctness "$TMP/const-decls.cpp" \
  "3:3 7:3 17:3 21:3 31:3 35:3 37:18 39:3 41:3"

cat > "$TMP/const-ranges.cpp" <<'EXPR_EOF'
#include <vector>
struct S{int v; void t(); int g() const;}; 
void use(int);
void m(){
  int a[] = {1,2};
  for (int &x : a) use(x);
  int b[] = {1,2};
  for (auto &x : b) use(x);
  int c[] = {1,2};
  for (auto &&x : c) use(x);
  int d[] = {1,2};
  for (const int &x : d) use(x);
  int e[] = {1,2};
  for (int x : e) use(x);
  std::vector<int> f{1};
  for (int &x : f) use(x);
  std::vector<int> g{1};
  for (auto &x : g) use(x);
  S h[] = {{1}};
  for (S &x : h) use(x.v);
  std::vector<S> i{{1}};
  for (auto &x : i) use(x.g());
}
EXPR_EOF
expr_case misc-const-correctness "$TMP/const-ranges.cpp" \
  "6:8 8:8 11:3 13:3 14:8 15:3 16:8 17:3 18:8 20:8 21:3 22:8"

cat > "$TMP/const-refs.cpp" <<'EXPR_EOF'
void use(int); int fi(); struct S{int v;}; S fs();
void m(){
  int v = 1;
  int &r = v;
  use(r);
  int w = 2;
  auto &&x = w;
  use(x);
  auto &&y = fi();
  use(y);
  S s = fs();
  auto &sr = s;
  use(sr.v);
}
EXPR_EOF
expr_case misc-const-correctness "$TMP/const-refs.cpp" \
  "3:3 4:3 6:3 11:3 12:3"

cat > "$TMP/const-forward.cpp" <<'EXPR_EOF'
#include <new>
#include <utility>
#include <string>
std::string mk();
template<class T> void take(T &&t) { std::string c = t; (void)c; }
template<class T> void fw(T &&t) { take(std::forward<T>(t)); }
template<class... A> void fwv(A &&...a) { take(std::forward<A>(a)...); }
template<class... A> void pn(void *p, A &&...a) { ::new (p) std::string(std::forward<A>(a)...); }
struct Box { std::string s; template<class... A> void put(void *p, A &&...a) { pn(p, std::forward<A>(a)...); } };
void a() { std::string s1 = mk(); take(s1); }
void b() { std::string s2 = mk(); fw(s2); }
void c() { std::string s3 = mk(); fwv(s3); }
void d(void *p) { std::string s4 = mk(); pn(p, s4); }
void e(void *p, Box &b) { std::string s5 = mk(); b.put(p, s5); }
EXPR_EOF
expr_case misc-const-correctness "$TMP/const-forward.cpp" \
  "5:38 10:12 11:12 12:12 13:19 14:27"

# google-runtime-int leaves format arguments and range-for variables.
cat > "$TMP/runtime-int.cpp" <<'EXPR_EOF'
#include <cstdio>
#include <vector>
void a(long long v, unsigned long long h) {
  char b[64];
  std::snprintf(b, 64, "%lld", static_cast<long long>(v));
  std::snprintf(b, 64, "%llu", (unsigned long long)h);
  printf("%lld", static_cast<long long>(v));
}
void c(long q) {
  for (long o : {q, q}) (void)o;
  std::vector<long> s;
  for (long o2 : s) (void)o2;
  auto x = static_cast<long long>(q);
}
EXPR_EOF
expr_case google-runtime-int "$TMP/runtime-int.cpp" \
  "3:8 3:21 9:8 11:15 13:24"

# An enumerator from a header is no system macro, however it is spelled.
cat > "$TMP/flags.h" <<'EXPR_EOF'
#include <cstdint>
enum : std::uint8_t { P_WRITABLE = 1, P_ENUM = 2 };
EXPR_EOF
cat > "$TMP/flags.cpp" <<'EXPR_EOF'
#include "flags.h"
bool a(std::uint8_t flags) {
  return (flags & (P_WRITABLE | P_ENUM)) != 0;
}
EXPR_EOF
expr_case bugprone-signed-bitwise "$TMP/flags.cpp" \
  "3:19"

# readability-make-member-function-const follows what the body writes.
cat > "$TMP/member-const.cpp" <<'EXPR_EOF'
struct Obj { int k; int get() const; void set(); };
struct Dict : Obj { int n; };
struct Impl { Dict *globals; int r[4]; int sp; Obj *get(Obj *o); };
Obj *vobj(Obj *o);
struct S {
  Impl *f; Obj &ref; Obj o; Obj *p; mutable int cache;
  Obj *a() { return vobj(f->globals); }
  int b() { return f->sp; }
  void c() { f->sp = 1; }
  int d() { return f->r[--f->sp]; }
  Obj *e() { return f->get(f->globals); }
  int &g() { return f->r[0]; }
  Obj *g1() { return p; }
  Obj &g2() { return *p; }
  Obj *g3() { return &o; }
  Obj &g4() { return o; }
  Obj *&g10() { return p; }
  Obj &g11() { return ref; }
  int m1() { return o.get(); }
  void m2() { o.set(); }
  void m3() { ref.set(); }
  int m4() { cache = o.k; return cache; }
  int m5(int x) { while (x) x--; return o.k; }
  void m6() { p->set(); }
};
EXPR_EOF
expr_case readability-make-member-function-const "$TMP/member-const.cpp" \
  "7:8 8:7 9:8 10:7 11:8 12:8 13:8 14:8 19:7 23:7 24:8"

# readability-function-cognitive-complexity: macro expansions, lambdas, unbraced
# bodies.  Scores are clang-tidy 23's.
cat > "$TMP/cognitive.cpp" <<'EXPR_EOF'
#define TRY(x) do { if (!(x)) return 1; } while (0)
#define FN(name) static int name(int a, int b)
FN(deep) {
  if (a) TRY(b);
  for (int i = 0; i < a; ++i)
    if (i && b) continue;
    else if (b) break;
    else return a ? (b ? 1 : 2) : 3;
  do { TRY(a); } while (a && b);
  auto l = [&](int x) {
    switch (x) { case 1: if (x > 1 || x < -1 || (a && b)) return 1; default: break; }
    return x ? 1 : 0;
  };
  try { l(a); } catch (...) { if (a) goto out; }
out:
  if (a) TRY(b); else TRY(a);
  return l(a);
}
EXPR_EOF
got=$("$BIN" '-checks=-*,readability-function-cognitive-complexity' \
  --config='{CheckOptions: {readability-function-cognitive-complexity.Threshold: 0}}' "$TMP/cognitive.cpp" -- -std=c++17 2>&1 |
  sed -nE 's/^[^:]*:([0-9]+:[0-9]+): warning: .* complexity of ([0-9]+) .*/\1=\2/p' | tr '\n' ' ' || true)
assert_eq "cognitive complexity scores" "${got% }" "3:4=41 10:12=6"
