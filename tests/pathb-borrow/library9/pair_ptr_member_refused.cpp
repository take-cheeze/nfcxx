// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// pair<const int &, const int *const>(a, q): the second member is the pointer VALUE q, not the address of the argument slot, so the
// reference-pair constructor contract must not match it (it gave a false `inactive-loan` error before).
#include <utility>
const int *g(const int &a, const int *const q) {
  std::pair<const int &, const int *const> p(a, q);
  return p.second;
}
int main() { int a = 1, y = 9; return *g(a, &y) == 9 ? 0 : 1; }
