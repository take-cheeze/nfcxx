// A mutable reference to an element while a const view of an element the index does not name is live: still a conflict.
// EXIT: 1
// DIAG: loan-conflict: t
// ALL: 1
#include <string>
#include <vector>
int f(const std::string &a, bool w) {
  std::vector<std::string> t;
  t.push_back(a);
  t.push_back(a);
  const std::string &x = t[w ? 1 : 0];
  std::string &y = t[1];
  y += a;
  return x.size() == 1;
}
int main() { return f("a", false); }
