// EXIT: 1
// DIAG: loan-conflict
// insert() into an unordered_set while iterating it (a rehash invalidates the iterators).
#include <unordered_set>
int main() {
  std::unordered_set<int> s;
  s.insert(1);
  int t = 0;
  for (int v : s) {
    t += v;
    s.insert(v + 1);
  }
  return t;
}
