// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// vector<std::pair<const int &, const int &>>::emplace_back(a, b) keeps references to the locals in a vector: the store itself is not described.
#include <utility>
#include <vector>
using P = std::pair<const int &, const int &>;
void fill(std::vector<P> &v) {
  int a = 1, b = 2;
  v.emplace_back(a, b);
}
int main() { return 0; }
