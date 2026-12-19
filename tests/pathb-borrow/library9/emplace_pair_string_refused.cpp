// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::string argument of the two-argument emplace_back is not described: the name pattern cannot tell an lvalue (copied) from an rvalue (moved from).
#include <string>
#include <utility>
#include <vector>
int main() {
  std::vector<std::pair<int, std::string>> v;
  std::string s("abc");
  v.emplace_back(1, s);
  return (int)v.size() - 1;
}
