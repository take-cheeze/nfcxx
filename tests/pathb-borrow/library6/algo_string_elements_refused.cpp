// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A vector of strings compares through std::string's operators (library code); only scalar elements are described.
#include <algorithm>
#include <string>
#include <vector>
static int f() {
  std::vector<std::string> v(3);
  return (int)(*std::max_element(v.begin(), v.end()) == v[0]);
}
int main() { return f(); }
