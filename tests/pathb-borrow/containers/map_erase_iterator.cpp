// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// erase(first, last) has no contract (the range overload; erase(iterator) is described since the sixth batch, library6/erase_iter_ok.cpp).
#include <map>
int main() {
  std::map<int, int> m;
  m[1] = 1;
  m.erase(m.begin(), m.end());
  return 0;
}
