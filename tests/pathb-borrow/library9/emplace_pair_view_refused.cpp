// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// vector<std::pair<int, std::string_view>>::emplace_back(1, "lit"): a member that keeps an address is not a copyable member, so no contract.
#include <string_view>
#include <utility>
#include <vector>
int main() {
  std::vector<std::pair<int, std::string_view>> v;
  v.emplace_back(1, "lit");
  return (int)v.size() - 1;
}
