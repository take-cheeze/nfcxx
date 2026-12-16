// `while (true)` and `for (;;)` have no exit but their break and return statements: EDG lowers the test as
// (ne int (const int 1) (const int 0)), and the checker takes only its true arm. A local std::string returned from
// inside the loop is not live on a loop-exit path that does not exist (it was reported as missing-drop: out).
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 3
#include <string>
std::string a(const std::string &s) {
  std::string out;
  size_t i = 0;
  while (true) {
    size_t j = s.find('x', i);
    if (j == std::string::npos) {
      out.append(s, i, std::string::npos);
      return out;
    }
    out.append(s, i, j - i);
    i = j + 1;
  }
}
std::string b(int n) {
  std::string out;
  for (;;) {
    if (n > 3) return out;
    n++;
  }
}
