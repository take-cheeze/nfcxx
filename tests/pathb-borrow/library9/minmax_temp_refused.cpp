// EXIT: 1
// DIAG: use-after-scope
// std::minmax of temporaries: they end with the full expression, the pair's references dangle when it is read.
#include <algorithm>
int main() {
  auto p = std::minmax(3, 9);
  return p.first;
}
