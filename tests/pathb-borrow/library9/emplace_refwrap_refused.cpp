// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// vector<std::reference_wrapper<int>>::emplace_back(local): the element keeps the local's address (an int argument is a scalar read).
#include <functional>
#include <vector>
int main() {
  std::vector<std::reference_wrapper<int>> v;
  {
    int x = 3;
    v.emplace_back(x);
  }
  return v[0].get();
}
