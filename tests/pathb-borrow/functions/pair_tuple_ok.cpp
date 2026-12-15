// EXIT: 0
// std::pair and std::tuple of scalars need no contract: the fields and std::get are checked as ordinary code.
#include <utility>
#include <tuple>
int main() {
  std::pair<int, int> p = std::make_pair(1, 2);
  std::tuple<int, int> t(3, 4);
  int r = p.first + p.second + std::get<0>(t) + std::get<1>(t);
  return r == 10 ? 0 : 1;
}
