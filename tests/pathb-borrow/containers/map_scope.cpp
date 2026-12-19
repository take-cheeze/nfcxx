// EXIT: 1
// DIAG: inactive-loan
// A find() result used after its map's scope ends.
#include <map>
int main() {
  std::map<int, int>::iterator it;
  {
    std::map<int, int> m;
    m[1] = 10;
    it = m.find(1);
  }
  return it->second;
}
