# Real-code differences from clang-tidy 23, third round.  Sourced by run.sh.
# real3_run CHECK FILE: "LINE:COL" of every finding.
real3_run() {
  "$BIN" --semantic --checks="-*,$1" "$TMP/$2" -- -std=c++17 2>/dev/null |
    sed -n 's/^[^:]*:\([0-9]*:[0-9]*\): warning: .*/\1/p' | sort -t: -k1,1n -k2,2n | tr '\n' ' '
}

cat > "$TMP/real3_ranges.cc" <<'SRC'
#include <algorithm>
#include <memory>
#include <optional>
#include <vector>
struct S { std::vector<int> v; S &me(); };
void f1(std::optional<std::vector<int>> &b) { std::find(b->begin(), b->end(), 0); }
void f2(std::unique_ptr<S> &b) { std::find(b->v.begin(), b->v.end(), 0); }
void f3(S a[3], int i) { std::find(a[i].v.begin(), a[i].v.end(), 0); }
void f4(std::vector<std::vector<int>> &a, int i) { std::find(a[i].begin(), a[i].end(), 0); }
void f5(S &s) { std::find(s.me().v.begin(), s.me().v.end(), 0); }
void f8(std::optional<std::vector<int>> &b) { std::find((*b).begin(), (*b).end(), 0); }
void f9(std::vector<int> *b) { std::find((*b).begin(), (*b).end(), 0); }
SRC
assert_eq "use-ranges: not through a call" "$(real3_run llvm-use-ranges real3_ranges.cc)" "8:26 12:32 "

cat > "$TMP/real3_reserve.cc" <<'SRC'
#include <algorithm>
#include <map>
#include <string>
#include <vector>
typedef std::vector<int> Val;
std::vector<int> get();
void a(const std::vector<int> &s) { std::vector<int> ws; for (int c : s) ws.push_back(c); }
void b(const std::map<int, int> &s) { std::vector<int> ws; for (const auto &c : s) ws.push_back(c.second); }
void c(const std::string &s) { std::vector<char> ws; for (char c : s) ws.push_back(c); }
void d() { std::vector<int> ws; for (int c : get()) ws.push_back(c); }
void e(int n, bool bad) { std::vector<int> ws; for (int k = 0; k < n && !bad; ++k) ws.push_back(k); }
void f(const Val &v) { std::vector<int> ws; for (int c : v) ws.push_back(c); }
void g(int n) { std::vector<int> ws; for (int t = 0; t < std::min(n, 3); t++) ws.push_back(t); }
void h(const std::vector<int> &q) { const auto &v = q; std::vector<int> ws; for (int c : v) ws.push_back(c); }
SRC
assert_eq "inefficient-vector-operation: a sized range or a plain bound" \
  "$(real3_run performance-inefficient-vector-operation real3_reserve.cc)" "7:74 8:84 14:93 "
