// EXIT: 1
// DIAG: loan-conflict
// An unordered_map find() result used after clear().
#include <unordered_map>
int main() {
  std::unordered_map<int, int> m;
  m[1] = 10;
  auto it = m.find(1);
  m.clear();
  return it->second;
}
