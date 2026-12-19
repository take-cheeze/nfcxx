// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
#include <utility>
int main() {
  const int a = 1;
  const int *k;
  {
    const int y = 9;
    const int *const q = &y;
    std::pair<const int &, const int *const> p(a, q);
    k = p.second;
  }
  return *k;
}
