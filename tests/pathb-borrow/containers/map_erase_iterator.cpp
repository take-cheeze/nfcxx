// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// erase(iterator) has no contract: the erased node is not tracked.
#include <map>
int main() {
  std::map<int, int> m;
  m[1] = 1;
  m.erase(m.begin());
  return 0;
}
