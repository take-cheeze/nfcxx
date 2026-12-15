// EXIT: 1
// DIAG: loan-conflict
// erase while iterating a map.
#include <map>
int main() {
  std::map<int, int> m;
  m[1] = 10; m[2] = 20;
  int t = 0;
  for (auto &kv : m) {
    t += kv.second;
    m.erase(kv.first);
  }
  return t;
}
