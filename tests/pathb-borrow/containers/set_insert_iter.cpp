// EXIT: 1
// DIAG: loan-conflict
// insert() into a set while iterating it.
#include <set>
int main() {
  std::set<int> s;
  s.insert(1);
  int t = 0;
  for (int v : s) {
    t += v;
    s.insert(v + 1);
  }
  return t;
}
