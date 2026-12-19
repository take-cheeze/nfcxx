// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// vector<std::pair<int &, int>>::emplace_back(a, 2) keeps references to the locals in a vector: the store itself is not described.
#include <utility>
#include <vector>
using P = std::pair<int &, int>;
void fill(std::vector<P> &v) {
  int a = 1, b = 2;
  v.emplace_back(a, 2);
}
int main() { return 0; }
