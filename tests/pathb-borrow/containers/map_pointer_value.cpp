// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A map of pointers: insert() keeps a copy that may hold a local's address, so it gets no contract and is refused.
#include <map>
int main() {
  std::map<int, int *> m;
  int x = 1;
  m.insert({1, &x});
  return 0;
}
