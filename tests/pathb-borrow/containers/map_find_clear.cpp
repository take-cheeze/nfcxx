// EXIT: 1
// DIAG: loan-conflict
// A find() result used after clear().
#include <map>
int main() {
  std::map<int, int> m;
  m[1] = 10;
  auto it = m.find(1);
  m.clear();
  return it->second;
}
