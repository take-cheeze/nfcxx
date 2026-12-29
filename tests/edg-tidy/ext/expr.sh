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
