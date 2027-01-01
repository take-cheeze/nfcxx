// The const view is still a loan of the vector's elements: a push_back while it is live is reported.
// EXIT: 1
// DIAG: loan-conflict: t
// ALL: 1
#include <string>
#include <vector>
int f(const std::string &a, bool w) {
  std::vector<std::string> t;
  t.push_back(a);
  const std::string &x = t[w ? 1 : 0];
  t.push_back(a);
  return x.size() == 1;
}
int main() { return f("a", false); }
