// The const view does not outlive the vector.
// EXIT: 1
// DIAG: inactive-loan
// ALL: 1
#include <string>
#include <vector>
int f(const std::string &a, bool w) {
  const std::string *p;
  {
    std::vector<std::string> t;
    t.push_back(a);
    t.push_back(a);
    const std::string &x = t[w ? 1 : 0];
    p = &x;
  }
  return p->size() == 1;
}
int main() { return f("a", false); }
