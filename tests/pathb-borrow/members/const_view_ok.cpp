// A non-const library accessor whose result is only viewed as const (`const std::string &x = t[i]`, `t[j] != y`) is checked as the
// const member of the same name: two such references into one vector coexist. With the non-const operator[] each was an
// exclusive loan of an element the index does not name, and the second was `loan-conflict` (tools/edg-tidy/ext/misses.cc).
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 3
#include <string>
#include <vector>
int f(const std::string &a, bool w) {
  std::vector<std::string> t;
  t.push_back(a);
  t.push_back(a);
  const std::string &x = t[w ? 1 : 0];
  if (t[1] != ")") return 0;
  return x.size() == 1;
}
int main() { return f("a", true); }
