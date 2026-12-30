
# Mixed access for the cppcoreguidelines member rule; min and max by either operand.
{
  cat >"$TMP/mm.cpp" <<'X'
#include <vector>
#include <string>
#include <cstddef>
struct I { int x; }; const I &insns();
namespace {
class Asm {
 public:
  const I &in = insns();
  std::vector<int> b;
  int lines = 0;
  void mark() { lines++; }
};
}
void f(std::vector<int> &a, std::size_t to, long left, int d, int deepest, int fall) {
  if (to > a.size()) to = a.size();
  if (left < 0) left = 0;
  if (d > deepest) deepest = d;
  if (d + fall > deepest) deepest = d + fall;
  if (to > 3u) { to = 3u; }
  Asm x; x.mark();
}
class Asm2 { public: int y; void g(); };
class K { public: int y; private: int z; };
class M { public: int a; void g(); private: int b; };
struct P { int a; void g(); protected: int b; };
void h(std::string &s, int *p, int n, int m) {
  if (p[0] < n) { p[0] = n; }
  if (n >= s.size()) n = s.size();
  if (n <= m) m = n; else n = m;
  if (n < m) { m = n; n = 0; }
  if (n < m + 1) n = m + 1;
  if (m > n) n = m;
}
X
  out=$("$BIN" --semantic --checks='-*,cppcoreguidelines-non-private-member-variables-in-classes,readability-use-std-min-max' "$TMP/mm.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "members and min/max" "$out" "15:3 16:3 17:3 18:3 19:3 24:23 25:16 25:44 27:3 28:3 31:3 32:3 "
}
