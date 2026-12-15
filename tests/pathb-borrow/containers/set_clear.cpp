// EXIT: 1
// DIAG: loan-conflict
// A std::set iterator used after clear().
#include <set>
int main() {
  std::set<int> s;
  s.insert(1);
  auto it = s.find(1);
  s.clear();
  return *it;
}
