// EXIT: 3
// DIAG: refused: a pointer kept by a call may hold a local address
// The pair keeps the pointer: the address of a local is not external, and the vector outlives it.
#include <utility>
#include <vector>
int main() {
  std::vector<std::pair<int *, int>> v;
  {
    int x = 0;
    int *p = &x;
    v.emplace_back(p, 1);
  }
  return (int)v.size() - 1;
}
