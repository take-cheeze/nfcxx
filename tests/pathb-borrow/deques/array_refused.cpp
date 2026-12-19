// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// std::array is not described: its element pointers point into the array object itself, and a contract can name only
// the offset of the first element, not the one an index selects, so no first-party code uses it under the checker.
#include <array>
int main() {
  std::array<int, 4> a{};
  a[1] = 3;
  return a[0];
}
